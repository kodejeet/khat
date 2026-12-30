# Architecture and internals

This document explains how khat is put together: the process model, the
subsystems and their sequence of operations, what is stored where, and how the
behavior is tested. It complements [operations.md](operations.md) (resource
use, quota, troubleshooting) and [notifications-and-dnd.md](notifications-and-dnd.md).

```
                    ┌──────────────────────── GNOME session ────────────────────────┐
                    │                                                              │
  config.json ──▶   │  daemon_main.cpp ─▶ AppController ─┬─▶ SyncScheduler ─▶ SyncService  │
  oauth-client.json?│        │                    │            │            │      │
                    │        ├─▶ OAuthManager ◀───┼────────────┘ (token)    │      │
                    │        │        │           │                        ▼      │
                    │        │        ▼           │                 GmailClient──┼──▶ Google (HTTPS)
                    │        ├─▶ StateDatabase ◀──┴──▶ NotificationDispatcher      │
                    │        ├─▶ NotificationService ─▶ FreedesktopNotification    │
                    │        ├─▶ SingleInstance ─▶ .../khat/instance.sock          │
                    │        ├─▶ PowerMonitor ─▶ org.freedesktop.login1            │
                    │        │                  └▶ GNOME Shell (notifications, DND)│
                    └─────────────────────────────────────────────────────────────┘
                                  ▲                    ▲
                     NetworkManager │            Secret Service (keyring)
```

## Process model

A single headless resident daemon, `khatd` (`src/daemon/daemon_main.cpp`,
installed at `$PREFIX/libexec/khat/khatd`), uses `QCoreApplication` and owns
OAuth, Gmail, Pub/Sub, SQLite, scheduling, notifications, and atomic
configuration updates. SQLite runs synchronously with a 100 ms lock timeout.
Network and D-Bus replies arrive asynchronously.

Two frontends are independently optional at build/install time:

- **`khat` CLI** (`KHAT_BUILD_CLI`, `src/cli/`): links only `khat_config`,
  `khat_ipc`, `Qt6::Core`, and `Qt6::Network` (no `Qt6Gui`, `Qt6Widgets`,
  `Qt6Sql`, or `Qt6DBus`). Talks to `khatd` over `instance.sock` using
  JSON-lines v2 IPC (and legacy v1 text compatibility). Read-only commands
  never spawn `khatd`.
- **`khat-settings` GUI** (`KHAT_BUILD_GUI`, `src/ui/`): links `khat_ui`,
  `khat_ipc`, `Qt6::Widgets`, and `Qt6::Network` (no `Qt6Sql` or direct
  `Qt6DBus`). Attaches to `khatd` via `ui.attach` over `instance.sock`,
  receives coalesced snapshots (with backpressure), and sends validated
  partial `config_patch` and `account_update` mutations so concurrent CLI and
  GUI edits never overwrite each other. OAuth tokens and message contents stay
  out of the IPC protocol.

For each enabled account with Pub/Sub enabled, `AppController` instantiates a
`PushListener` implementation selected by `pubsub.mode` (`auto|relay|byok|off`):

- **`RelayPush` (Mode A)**: streams wake hints over HTTPS SSE from the
  configured push relay (`relay/server.mjs`), authenticating with an OIDC ID
  token (`openid email`) only — Gmail access/refresh tokens are never sent to
  the relay. Renews Gmail `users.watch` daily.
- **`GmailPush` (Mode B)**: binds directly to that account's own Google Cloud
  Pub/Sub topic and dedicated pull subscription (auto-derived as `khat-<id12>`
  and `<topic>-sub` when a default `project_id` is configured, or set
  explicitly per account). It reuses the Qt network manager with a single
  outstanding HTTPS request for watch registration/renewal, bounded long-poll
  pull, or acknowledgement. A pulled batch is accepted only when every entry
  is well-formed and carries the account's case-folded address and a positive
  history ID; foreign or malformed batches are left unacknowledged, mark the
  listener unhealthy, and fall back to polling. Failure status text includes
  diagnostic hints such as `(IAM 403)`, `(missing 404)`, or `(auth 401)`.

Accepted events request the same account-scoped history sync as **Check now**,
including the existing account filters, deduplication and one queued follow-up.

When a listener is healthy (**Listening**), `SyncScheduler` pauses normal
interval polling for that account and keeps only a 24-hour safety sync while
watch renewal continues. Listener failure, isolation errors, or loss of the
Pub/Sub grant restore ordinary interval polling and schedule an immediate
scoped fallback check; offline state and suspend drop push health, followed by
an immediate check on reconnection or resume. Scheduled polling and Pub/Sub
push have orthogonal persisted pause toggles (`polling_enabled` and
`pubsub.enabled`), and `NotificationDispatcher` is paused only when both are
paused.

Only `khat-settings` links Qt GUI and Widgets. Closing the window ends the GUI
process and releases its memory while `khatd` keeps polling when
**Run in background** (`run_in_background`) is enabled. Disabling
**Run in background** cleanly stops `khatd` (exit 0) when Settings closes; it
is independent of **Start at login** (`khat.service`). Use **System → Quit
khat** or `khat --exit` to stop the daemon immediately.

- **IPC & Daemon Router** (`src/ipc/`, `src/daemon/DaemonCommandRouter.{h,cpp}`):
  uses Qt's `QLocalServer` / `QLocalSocket` with `SO_PEERCRED` UID checks,
  bounded concurrent clients (32), idle timeout (5 s), request/response size
  caps, outbound UI backpressure coalescing, dual v1 text + v2 JSON-lines
  framing, and cancel-on-disconnect for streaming OAuth commands.
- **Single instance** (`src/app/SingleInstance.{h,cpp}`): `khatd` creates
  `$XDG_RUNTIME_DIR/khat` (owner-only) and listens on `instance.sock`, plus
  holds a nonblocking lock on the state directory so different runtime
  directories cannot create two mail checkers for the same profile.
- **UI session** (`src/app/UiSession.{h,cpp}`): manages the single attached
  `khat-settings` socket using `QPointer<QLocalSocket>` guards across
  synchronous disconnect paths, launches `khat-settings --socket <path>` on
  demand, enforces single-window behavior (`already_open: true`), suppresses
  spurious crash logs during shutdown, and handles close/reopen races cleanly.
  `khat-settings` uses `HighDpiScaleFactorRoundingPolicy::PassThrough` and a
  self-pipe `SIGTERM`/`SIGINT` handler for clean exit.
- **Unix signals** (`src/app/UnixSignalHandler.{h,cpp}`): SIGTERM/SIGINT/SIGHUP
  are converted into a normal Qt quit so state is flushed by the regular
  shutdown path.
- **PowerMonitor** (`src/app/PowerMonitor.{h,cpp}`): subscribes to logind's
  `PrepareForSleep`, so the scheduler can pause before suspend and run an
  immediate check on resume. (Manual **Pause** always persists across
  suspend/resume, token refresh, reconnect, config changes, and Pub/Sub events
  until explicitly resumed.)

## Modules

| Directory | Responsibility |
| --- | --- |
| `src/app` | Controller wiring, single-instance socket, UI session manager, suspend/signal handling |
| `src/daemon` | `khatd` entry point and `DaemonCommandRouter` (v1/v2 IPC routing & caching) |
| `src/ipc` | Shared Qt `QLocalSocket` client, protocol codec, daemon launcher, `ServiceControl`, `/proc` matching |
| `src/cli` | Optional `khat` CLI frontend (commands, JSON/human output, legacy flag compatibility) |
| `src/config` | `config.json`, optional `oauth-client.json` override, built-in OAuth client, `AppPaths` |
| `src/auth` | OAuth (PKCE loopback), token client, Secret Service storage, proactive refresh |
| `src/sync` | Scheduler (intervals/backoff), sync job state machine, exponential backoff |
| `src/gmail` | Gmail API client: history/list/metadata/profile requests, error mapping, query building |
| `src/state` | SQLite persistence (accounts, seen messages, history cursor) |
| `src/notify` | Notification content builder, dedupe dispatcher, freedesktop D-Bus backend |
| `src/ui` | Optional `khat-settings` dark Qt6 Widgets frontend and modal account dialogs |
| `src/connectivity` | NetworkManager online/offline indication (simulatable) |
| `src/model` | The `MessageSummary` value type shared by all subsystems |

## Startup sequence

`main()` parses `--settings` / `--background` / `--check-now`, then:

1. The launcher requests a background daemon if needed, sends the command,
   then exits. Only a background invocation can own the session.
2. `AppController` resolves paths (`~/.config/khat`, `~/.local/share/khat`,
   `$XDG_RUNTIME_DIR/khat`) and opens the SQLite state database.
3. OAuth loads saved tokens from Secret Service. A check requested during
   loading runs with the first check for authorized accounts.
4. The single-instance socket forwards commands to the daemon. The daemon
   reports readiness after initialization and command handler registration.
5. `--settings` opens or focuses the helper. `--background` needs no display.

## Configuration files

- `~/.config/khat/config.json`: accounts
  (`{id, email, display_name, enabled, pubsub_topic?, pubsub_subscription?}`),
  `notifications {enabled, include_updates, show_preview, polling_enabled,
  poll_interval_minutes}` (default interval `10` min), and
  `pubsub {enabled, mode, relay_url, project_id}` (`mode`: `auto|relay|byok|off`).
  Explicit Pub/Sub topics and subscriptions must be valid, same-project
  resources unique per account (case-folded). Written atomically by
  `ConfigStore` on every settings change ("Changes are saved automatically").
- `~/.config/khat/oauth-client.json` *(optional)*: a local override for the
  Google OAuth *Desktop* client (fields of a downloaded `client_secret.json`
  are accepted directly). Mode `0600`, never committed;
  `config/oauth-client.example.json` shows the shape. When the file is absent,
  `OAuthManager` uses the built-in public Desktop client. If the file exists
  but is invalid, khat fails closed with a configuration error instead of
  silently falling back.

## OAuth subsystem

`OAuthManager` (`src/auth`) coordinates authorization and token lifetime and
supplies access tokens to the scheduler. The UI never receives them.

- **Client selection**: `builtInOAuthClientConfig()` supplies the public
  Desktop client for the khat app; `OAuthManager::loadOAuthClientConfig()`
  reads `oauth-client.json` instead when it exists. Forks and self-hosters can
  replace the client without rebuilding.
- **Authorization**: fresh state + PKCE per attempt, a temporary loopback HTTP
  server (`src/auth/OAuthLoopbackServer.{h,cpp}`, ephemeral port) receives
  Google's redirect, `OAuthTokenClient` exchanges the code against
  `oauth2.googleapis.com/token`, and a profile read identifies the mailbox
  before an account is accepted: a duplicate mailbox reuses its stored
  account id, and authorizing a different mailbox than the configured one is
  rejected in tests (`reauthorizeRejectsDifferentAccount`).
- **Storage**: `OAuthTokenStore`-based — the production store
  (`SecretServiceTokenStore`) talks to `org.freedesktop.secrets` over
  QtDBus and keeps one collection item per account (`khat token...`,
  attributes `application=khat`), schema `org.freedesktop.Secret.Generic`.
  Tokens are serialized `OAuthToken` JSON inside the item's secret, never in
  files or logs. Tests inject a fake store.
- **Lifetime**: `accessToken()` never hands out an expired (or missing)
  token. Timers run `scheduleProactiveRefresh` ~5 minutes before the known
  expiry (and immediately when an expired token is loaded), so Gmail requests
  almost never start with a 401. Failures that Google marks
  `invalid_grant`/`unauthorized_client` (the refresh token is truly dead)
  raise `authorizationRequired`, drop the cached token, delete the keyring
  item, and the UI shows "use Reauthorize".
- **Revocation**: removing an account calls
  `oauth2.googleapis.com/revoke` for the stored grant and then deletes the
  keyring item.

## Sync subsystem

Two cooperating classes, plus `BackoffPolicy`.

### SyncScheduler (`src/sync/SyncScheduler.cpp`)

- Owns the single-shot check timer and per-account due times; interval clamp
  5–1440 minutes. A scheduled check runs only the accounts whose due time has
  arrived; `checkAccount(accountId)` checks one account for fallback and event
  hints. A check runs while *any* account job is active and finishes when all
  selected accounts reported (`checkFinished`). Manual checks select all
  authorized accounts.
- Each account with a healthy Pub/Sub listener uses the 24-hour safety cadence
  instead of the configured interval. Losing listener health sets the account
  due immediately for a fallback check and restores normal polling.
- A failed result schedules that account using its own `BackoffPolicy` entry
  in `m_accountBackoff` (60 s base doubling, 30-minute cap, `Retry-After`
  respected but capped). Healthy accounts keep their normal or safety cadence
  and still process push hints independently; a later success resets only that
  account's backoff.
- While offline (per `ConnectivityMonitor` or manual simulation), checks are
  *deferred* — no requests happen; reconnecting triggers an immediate check.
- Suspend/resume: checks are paused before suspend and resumed immediately on
  wake.

### SyncService job state machine (`src/sync/SyncService.cpp`)

Each account has at most one active job. Removing it cancels its pending
network reply and discards its temporary candidate IDs.

- **History stage (the fast path)**: with a stored cursor
  (`startHistoryId`), one field-masked `users.history.list` call
  (`historyTypes=messageAdded`, `labelId=INBOX`) returns *exactly* the inbox
  additions since the last check — no full listing, no dependence on Google's
  search index, so manual checks surface fresh mail immediately. The reply's
  `historyId` becomes the next cursor. Multi-page feeds are followed via
  `nextPageToken` with loop protection.
- **Listing stage (baseline and fallback)**: an account without a baseline,
  or whose cursor aged out (Google answers HTTP `404`), runs the
  `in:inbox -category:promotions -category:social -category:forums` query
  (optionally `-category:updates`), bounded by an `after:` date of the last
  successful sync minus a 24-hour overlap. A baseline records the ids as seen
  *without* fetching metadata — existing mail is never notified retroactively.
- **Cursor capture** uses a field-masked profile read before the first
  listing page. Saving this cursor only after a successful scan lets the
  next history request cover arrivals during pagination.
- **Metadata retrieval** uses a temporary SQLite table of unseen IDs.
  The client checks the labels again and emits newly inserted messages
  in groups of up to 32. A failed later group leaves the old cursor in
  place. The next check skips messages already recorded.

- **Overlaps are safe**: `(account_id, message_id)` deduplicates across
  checks, restarts, and the 24-hour overlap window.

## Gmail client layer (`src/gmail`)

- `GmailClient` builds one request at a time against `gmail.googleapis.com`
  (replaceable base URL for tests) with a Bearer token and strict field
  masks, keeping responses small.
- `PushListener` is the abstract push transport interface implemented by
  `RelayPush` (Mode A SSE relay using OIDC ID tokens) and `GmailPush` (Mode B
  per-account watch registration/renewal, bounded long-poll pulls,
  acknowledgement, strict batch isolation, backoff, and health status
  transitions).
- `GmailQuery` composes the search query; int64 fields (internalDate,
  historyId) accept both JSON string and number forms.
- `errorFromReply` maps HTTP outcomes into `GmailErrorKind` (unauthorized,
  rate limited, quota exceeded, forbidden, not found, rate-limit hint via
  `Retry-After`, network, invalid response) so the scheduler and UI can react
  without string matching.

## Notification pipeline (`src/notify`)

1. `SyncService::newMessages(accountId, QList<MessageSummary>)` feeds
   `NotificationDispatcher`.
2. The dispatcher re-checks the database (per-account `notified` flag) so two
   dispatch paths can never double-notify.
3. `buildNotificationContent` composes the display text:
   - **title**: sender display name (falls back to the bare address, then
     "New Gmail message"), truncated with an ellipsis;
   - **body lines**: subject (≤120 chars), preview (≤160 chars, Gmail snippet
     HTML-entity-decoded in a single pass before measuring and cutting at the
     last sentence boundary inside the limit with `…` only when text was
     cut), optional account line; everything is single-lined, Pango-escaped
     once so entities like `&gt;` are never double-escaped, and the click URL is
     `mail.google.com/mail/?authuser=<account>#inbox/<id>`.
4. `NotificationService` hands it to the `NotificationBackend`; the production
   backend talks to `org.freedesktop.Notifications` (hints: default timeout,
   "Open in Gmail" action, normal urgency by default and critical urgency
   for opt-in priority alerts). Khat leaves drawer retention to the desktop. Only a valid notification ID marks delivery. Definite
   local failures can trigger two in-memory retries. Ambiguous timeouts
   remain unconfirmed. A desktop service restart clears click mappings.

## Persistence (`src/state/StateDatabase.{h,cpp}`)

SQLite (`QSQLITE`, WAL mode), one connection per `StateDatabase` instance,
owner-only file permissions, schema in `PRAGMA user_version`:

- **v2** (current): `accounts(account_id PK, email, baseline_done,
  last_sync_epoch, last_attempt_epoch, last_error, history_id)` and
  `seen_messages(account_id, message_id, internal_date, first_seen_epoch,
  notified, PK(account_id, message_id) + date index)`.
- v1 databases gain the `history_id` column by an in-place
  `migrateSchema()` (rows preserved); `history_id 0`/NULL means "no cursor —
  use the listing path".
- Nothing that appears in a notification (sender/subject/snippet) is stored:
  the database keeps ids, timestamps, and flags only. Bodies and attachments
  are never downloaded anywhere in the pipeline.

## Threading re-entrancy notes

- Each sync job owns its `GmailClient`; completion handlers verify the job is
  still registered under the account id, so a removed/replaced account cannot
  resurrect a finished job's callbacks.
- Account-level mutual exclusion: `syncAccount()` refuses an account already
  syncing ("already running"), which is what makes manual checks safe while a
  scheduled check is in flight.
- `OAuthManager::refreshAccessToken()` guards in-flight refreshes the same
  way, so the scheduler's 401 fallback and the proactive timer can never send
  two token requests at once.

## Testing strategy

The QtTest suites in `tests/` exercise
the config store, scheduler (timers/backoff/offline deferral), sync state
machine, dedupe, notification content/dispatch/backend, connectivity, power
bridge, single-instance protocol, unix-signal shutdown, OAuth PKCE/loopback/loop
flows, proactively refreshed tokens, schema migration, and the settings window
(widget tests).

Network-facing classes are driven by local doubles:

- `tests/support/FakeGmailServer.h`: a minimal TCP HTTP/1.1 server speaking
  fake Gmail JSON on loopback — handlers script status/429-`Retry-After`/
  pagination/token flows, and request-history assertions ignore the meta
  profile read via `syncRequestCount()`.
- Fake secret-service: a private D-Bus session serving
  `org.freedesktop.secrets` so real keyrings are never touched.
- `FakeOAuthTokenStore` / `FakeTokenProvider`: in-memory stores so tests never
  write personalized data.

Everything runs with `ctest --test-dir build`; no test contacts Google.
