# Resource use, API cost, and troubleshooting

This document covers what khat sends to Google, how much it stores, how to
diagnose common failures, and how it behaves with suspend, logout, and Do Not
Disturb.

All figures below are estimates based on the current implementation and
Google's published limits on 2026-10-26. They are not a promise of future quota,
billing, or notification behavior.

## Check lifecycle

Each account is synchronized independently and has its own next-due time. A
scheduled timer runs the accounts that are due; manual **Check now** selects all
enabled accounts that have an access token. An account with a healthy Pub/Sub
listener uses the fallback-only mode described below.

1. **Startup check.** The scheduler performs an immediate check when it starts.
   If an account has never completed a successful synchronization, the first
   successful one is a **baseline**.
2. **Baseline.** The app lists every message matching the Gmail query and records
   those IDs as already seen. It does not fetch metadata and does not notify.
   Existing mail therefore cannot produce a burst of notifications.
3. **Regular check.** If the account has a stored history cursor, the app asks
   Gmail's change feed (`users.history.list`, type `messageAdded`, label
   `INBOX`) for messages that arrived since the previous check — this also
   makes manual "Check Now" immediate instead of depending on Google's message
   search index catching up. IDs already recorded are skipped. If Google
   returns HTTP 404 (the cursor is older than the retention window), the app
   falls back to listing matching messages from the last successful
   synchronization minus a 24-hour overlap. Only unseen IDs get one metadata
   request each. New rows are inserted before notifications are dispatched.
4. **History cursor capture.** Before listing messages, the app fetches
   the current `historyId` and commits it after a successful scan. History
   checks use the cursor from the final page of the change feed.
5. **Notification.** A new matching message produces one notification. A
   message ID is unique per account, so repeated checks and restarts do not
   notify twice.
6. **Next check.** A successful check schedules that account after the
   configured interval (5–1440 minutes, default 10) or, while its Pub/Sub
   listener is healthy, after the 24-hour safety interval. A failed account
   uses bounded exponential backoff while successful accounts keep their normal
   cadence; a later success resets the backoff.

The query is:

```
in:inbox -category:promotions -category:social -category:forums
```

When **Include Updates** is off, `-category:updates` is appended. Gmail excludes
Spam and Trash by default. The app also re-checks `INBOX`, `SPAM`, `TRASH`, and
category labels after fetching metadata, so a message that is archived or
reclassified between listing and fetching is not notified.

Read/unread state does not matter: a newly received matching message is
notified even if you read it before the next poll. Sent mail and drafts are not
in the query result set.

## API requests and quota

Gmail API quotas are measured in quota units, not requests. The current
per-method costs used by this app are:

| Operation | Quota units | When |
| --- | ---: | --- |
| `users.history.list` | 5 per page | Every check that has a valid cursor (plus extra pages if needed) |
| `users.messages.list` | 5 per page | Baseline checks and after a history cursor aged out (plus extra pages) |
| `users.messages.get` (`format=metadata`) | 20 per message | Only for a not-yet-seen matching message |
| `users.getProfile` (field-masked) | 1 | Once per interactive authorization, plus once per listing-based check to capture the history cursor |

Google's published limits checked for this project are 1,200,000 units/minute
per project, 6,000 units/minute per user per project, and a daily billing
threshold of 80,000,000 units per project. See
<https://developers.google.com/workspace/gmail/api/reference/quota>. Google may
adjust these limits and describes the daily figure as a billing threshold rather
than a hard free quota.

### Default-volume estimate

A 10-minute interval gives 144 scheduled checks per account per day, excluding
the startup check, manual checks, reconnects, and retries. Counting one startup
check, an account with a valid cursor uses roughly 145 history requests per day
when no new mail arrives; listing-based checks (the baseline, or after a cursor
aged out) cost the same per check. These estimates assume polling; an account
with a healthy Pub/Sub listener normally uses only one safety history check per
day plus event-driven checks:

| Scenario per day | Requests | Quota units |
| --- | ---: | ---: |
| No new matching mail | 145 history (or list) | 725 |
| 20 new matching messages | 145 history + 20 metadata (one listing replaces one history call and adds one profile read) | 1,125 |
| 100 new matching messages | 145 history + 100 metadata | 2,725 |

These numbers assume one list page per check. More than 100 matching messages
in the 24-hour overlap require another list page (5 units each). A very large
first-run inbox can also need several list pages for the baseline; baseline
pages cost 5 units each and fetch no message metadata. Multiply all numbers by
the number of connected accounts.

Even the 100-new-message example is a tiny fraction of the published per-minute
and daily limits. Pagination, retries, and manual refreshes add requests. Do not
describe polling as free of Google quota or OAuth restrictions.

### OAuth token requests

Token exchange, refresh, and revocation use `oauth2.googleapis.com`, not the
Gmail API, so they are not counted in the Gmail quota-unit table above. They are
still subject to Google's OAuth rate limits and availability. Once an account is
authorized, expect roughly one refresh per account per access-token lifetime
(often about an hour) while the app is running, plus retries after failures. The
automated tests use fake OAuth endpoints and do not make these requests.

### Inbox events and fallback-only polling

khat supports two push transports (`pubsub.mode` = `auto | relay | byok | off`),
and automatically falls back to scheduled interval polling if push is
unconfigured, paused, or failing:

- **Mode A — push relay (`RelayPush`, default when configured):** uses a
  stateless HTTPS SSE relay (`relay/server.mjs`) authenticated with an OIDC ID
  token (`openid email`). Your Gmail `gmail.readonly` token is never sent to
  the relay. khat calls Gmail `users.watch` daily and wakes immediately on
  incoming hints.
- **Mode B — direct BYOK Pub/Sub (`GmailPush`):** uses your own Google Cloud
  project and the `https://www.googleapis.com/auth/pubsub` scope. When a
  default `project_id` is configured, khat auto-derives per-account topics
  (`khat-<id12>`) and subscriptions (`...-sub`) without placing email addresses
  in resource names; explicit overrides remain available per account.

When notifications are enabled, a push transport is ready, and an account's
listener is healthy (**Listening**), khat pauses that account's normal interval
polling. It still renews the Gmail watch daily and performs a daily safety sync.
For direct BYOK pull, the listener keeps one request open at a time (Google may
hold an idle long-poll for up to about 90 seconds). Accepted batches are
acknowledged; only verified own-mailbox events trigger an account-scoped Gmail
check and only a successful sync advances the history cursor.

Listener request failures (reported with clear suffixes such as `(IAM 403)`,
`(missing 404)`, or `(auth 401)`), isolation errors, and loss of the Pub/Sub
grant return the account to ordinary interval polling and trigger an immediate
fallback check. Scheduled polling and Pub/Sub push can also be paused
independently via **System** (`Pause polling` / `Pause Pub/Sub`) or the CLI
(`khat service pause|resume` and `khat pubsub pause|resume`) so pausing either
keeps the other active. Offline state and suspend pause listeners and checks,
then start an immediate check on reconnection or resume. Backoff is tracked
per account so one failing mailbox never suppresses another mailbox's push
hints or polling schedule.

Each subscribed account requires its own topic and dedicated subscription. The
listener rejects a batch without acknowledging it if any entry is malformed or
names a different mailbox, and marks the account unhealthy. Foreign events are
therefore neither acknowledged nor used as notification hints.

### Backoff and offline behavior

- Network errors, HTTP 429, rate-limit/quota 403s, and 5xx responses are
  retryable.
- Retry delays grow 60 s, 120 s, 240 s, and so on, capped at 30 minutes.
- A `Retry-After` header can extend a delay, but never beyond the 30-minute cap.
- Manual checks are refused while a check is already running, preventing
  overlapping jobs.
- While the system reports offline, scheduled checks are deferred and push
  listeners pause without HTTP requests. Reconnecting starts an immediate check
  and re-registers or resumes each listener.
- A misleading "online" signal cannot cause unbounded retries: actual request
  failures still drive backoff.

## Resource use

### Memory

The resident process is `khatd` (installed at `$PREFIX/libexec/khat/khatd`).
With Settings open, count the separate `khat-settings` process too. Compare
PSS in `/proc/<pid>/smaps_rollup` under the same conditions. RSS counts shared
libraries in full for each process. The [local benchmark](../tests/BENCHMARK.md)
includes fake mail and a temporary database, so measure the installed daemon
separately.

A sync stages candidate IDs in a temporary SQLite table and handles up to
32 metadata records per batch. Between checks, timers and D-Bus events
drive the daemon. Closing Settings releases the GUI process.

### Disk

| Data | Location | Approximate size |
| --- | --- | --- |
| App settings | `~/.config/khat/config.json` | Under 1 KiB |
| OAuth client override (optional) | `~/.config/khat/oauth-client.json` | Under 1 KiB; absent unless overridden |
| SQLite state | `~/.local/share/khat/state.db` | Grows with seen messages |
| Tokens | Secret Service / GNOME Keyring | One small item per account |

The SQLite state stores one row per seen message per account: two IDs, two
timestamps, and a notification flag. Including SQLite page and index overhead,
allow roughly 100–200 bytes per message; a 10,000-message history is typically a
few megabytes. There is currently **no automatic pruning** of `seen_messages`.
The database uses WAL mode, so short-lived `state.db-wal` and `state.db-shm`
files can also exist. WAL is checkpointed by SQLite during normal use.

Only message IDs, internal dates, first-seen times, notification flags, and
per-account synchronization status are persisted. Subjects, snippets, senders,
and message bodies are not written to the database. Notification text is sent
over the session bus to GNOME, which may keep its own notification history
according to the desktop's settings.

### Network

A no-new-mail check downloads one field-masked history response (or one
field-masked list response on listing-based checks), typically a few KiB. Each
new message adds one metadata response containing only `From`, `Subject`,
`internalDate`, labels, ID, and `snippet`, typically a few KiB. Exact sizes
depend on Gmail and header lengths. No attachments, MIME parts, or full bodies
are requested. HTTPS certificate validation uses Qt's normal system trust
store.

## Status and logs

The [Status page](user-guide.md#status) shows the most recent successful
sync, next check, connectivity, Pub/Sub, backoff failures and per-account
schedules. Account history persists across restarts. Current connectivity
and scheduling are recomputed when the checker starts.

Closing Settings leaves the checker running only when **Run in background**
is on. **Start at login** controls a separate systemd preference. Use
**Notifications → Send test** to isolate desktop delivery from Gmail sync.
On **System**, **Copy** copies the command for following the user service log.

For the systemd service:

```sh
journalctl --user -u khat.service -b --no-pager
journalctl --user -u khat.service --since "24 hours ago" --no-pager
```

Application logs contain operational errors such as HTTP status, configuration
problems, and notification delivery failures. They must not contain access
tokens, refresh tokens, OAuth client secrets, or email bodies. Do not enable
verbose network logging in a bug report without reviewing it first.

## Troubleshooting

### The app starts but never checks Gmail

If no account is authorized, this is expected: the app starts idle. Confirm at
least one account is present, enabled, and authorized. The refresh token must
be available from Secret Service, so keep the login keyring unlocked while the
app runs. The startup log distinguishes "no accounts", "accounts not
authorized", and "no enabled accounts are authorized".

A local OAuth client file is not required: khat uses its built-in public
Desktop client by default. If you created an optional override at
`~/.config/khat/oauth-client.json`, verify that it has valid non-placeholder
values, mode `0600`, and the exact `gmail.readonly` scope. A malformed override
causes a configuration error instead of silently falling back; fix or remove
it. See [Google Cloud and OAuth setup](google-oauth-setup.md).

### `--check-now` reports no authorized accounts

Either no account is configured, an account is disabled, or no usable access
token is available. Reauthorize the account if its refresh token was revoked or
expired. A Testing-mode OAuth app loses refresh tokens seven days after
consent; see the OAuth guide.

### `Cannot load configuration: ...`

The app refuses to start with malformed or invalid `config.json` rather than
silently overwriting it. Check the reported key, then fix the JSON or move the
file aside if you intentionally want defaults. Settings are validated for
interval bounds, account ID/email uniqueness, the exact OAuth scope, and valid,
unique, same-project Pub/Sub topics and subscriptions. Keep a backup before
editing.

### `Cannot open state database` or SQLite errors

Check that `~/.local/share/khat` exists, is writable by your user, and
has not been replaced with a file. The Qt SQLite driver (`QSQLITE`) must be
available; `qt6-base-dev` normally provides it. Do not loosen permissions to
world-writable. If the database is corrupt, stop the app, back up `state.db` and
any WAL/SHM files, and inspect with the `sqlite3` CLI if installed
(`PRAGMA integrity_check;`). Deleting state causes the next successful check to
become a new baseline, so recent messages will be marked seen without
notifications.

### `invalid_grant`, repeated 401, or "reauthorize"

The refresh token is expired, revoked, or invalid. Common causes: Testing-mode
seven-day expiry, access removed at
<https://myaccount.google.com/permissions>, a deleted or rotated OAuth client,
or an account policy change. Use **Reauthorize**. If a custom OAuth client was
deleted or rotated, update or remove `oauth-client.json`; removing it returns
to the built-in public Desktop client. If the built-in client itself is
unavailable, update khat to a release that contains the current client.

### Secret Service or login keyring unavailable

Refresh tokens are read from and written to the freedesktop Secret Service,
normally GNOME Keyring. If `org.freedesktop.secrets` is missing, the login
keyring is locked, or an unlock prompt is refused, token loading or storage
fails. The account is then treated as unauthorized, or an authorization attempt
stops with a secure-storage error. Unlock the login keyring, confirm the Secret
Service is available on the session bus, and restart the service so stored
tokens are loaded again. Do not disable the keyring or copy tokens into
`config.json` as a workaround.

### `redirect_uri_mismatch`

The OAuth client is probably a **Web application** client rather than a
**Desktop app** client, or the redirect URI sent in the authorization and token
requests differs. The built-in client is a Desktop app; if you added an
override file, replace it with a Desktop client (or remove it to use the
built-in one). The app uses `http://127.0.0.1:<ephemeral-port>` consistently
for both requests.

### `access_denied`, `admin_policy_enforced`, or `org_internal`

The user cancelled consent, the account is not a test user, the app is Internal
but the account is outside the organization, or a Workspace administrator blocks
the scope. Add the account as a test user for Testing mode, or have the
administrator allow the client. The application cannot override these policies.

### Google says "khat hasn't verified this app"

Google displays its unverified-app warning until the app has completed Google's
OAuth verification process. khat's public distribution is still in progress;
see [OAuth verification and public distribution](oauth-verification.md). The
warning is controlled by Google, not by local settings. Continue only if you
trust the source or build you installed, and review the requested read-only
Gmail permission on the consent screen.

### Gmail API disabled or access denied (HTTP 403)

Enable the Gmail API in the same Cloud project as the OAuth client. When using
the built-in client, that project is already configured; if you created a
custom `oauth-client.json` override, enable the Gmail API in that project. A
403 can also mean the wrong account authorized, a missing scope, a Workspace
restriction, or rate limiting. The app's error message distinguishes
rate-limit/quota reasons when Gmail supplies them.

### Rate limits, quota errors, or repeated server failures

The scheduler backs off automatically per account and caps retries at 30
minutes. Check the Cloud console quota usage and Gmail API status. A shorter
polling interval increases requests; the minimum is 5 minutes, and the default
is 10 minutes. Do not repeatedly use `--check-now` during an outage.

### Pub/Sub shows "Isolation error, polling active"

The listener pulled a batch containing a malformed entry or an event for a
different mailbox. Khat did not acknowledge that batch and restored normal
polling for the account. The usual cause is sharing a Pub/Sub subscription or
topic between accounts, devices, or users, or a subscription/topic in the wrong
project. Stop the service, verify each subscribed account has its own valid
`pubsub_topic` and `pubsub_subscription` in the same project, restart, and check
that a fresh pull reaches **Listening** before returning to fallback-only mode.
Do not acknowledge or delete messages to work around a shared subscription.

### Offline behavior

While offline, the app defers checks rather than failing repeatedly. Manual
checks are refused with a message that the check will run after reconnection.
Reconnecting starts a check immediately. If the desktop's online signal is
wrong, real request failures still trigger backoff. Check NetworkManager and
`systemctl --user status khat.service` if checks never resume.

### Notifications do not appear

Check, in order:

1. The **Notifications** tab has desktop notifications enabled.
2. GNOME's global notification banners are enabled:
   `gsettings get org.gnome.desktop.notifications show-banners`.
3. The per-application notification source is enabled in GNOME Settings.
4. A notification service is present on the session bus
   (`org.freedesktop.Notifications`).
5. Do Not Disturb or a busy presence is active.

Normal alerts respect Do Not Disturb. Priority alerts are opt-in. See
[Notifications and Do Not Disturb](notifications-and-dnd.md). Notification
failures leave polling active. Definite local failures may be retried after
2 and 10 seconds while the daemon is running. A timeout may mean the
desktop already displayed the message, so the app avoids retrying it.

### Duplicate notifications

The state database deduplicates by `(account_id, message_id)` and marks a
notification after the backend accepts it. Duplicates should not occur across
normal polling or restarts. Do not delete or replace `state.db` while trying to
fix duplicates; losing it forces a new baseline and can cause messages arriving
before that baseline to be missed. If duplicates persist, record the time,
account count, and whether the database or config was moved, but do not attach
email content.

### Clicking a notification does not open Gmail

The click action opens
`https://mail.google.com/mail/?authuser=<account>#inbox/<message-id>` through the
`xdg-open`. Verify a default browser is configured and that
the browser can open Gmail. The app validates that the URL host is
`mail.google.com`; it does not open arbitrary links from messages.

### The service does not start at login

The unit is installed but not enabled. Run:

```sh
systemctl --user daemon-reload
systemctl --user enable --now khat.service
systemctl --user status khat.service
```

The unit is bound to `graphical-session.target`. If it starts before the
session's notification or keyring services are ready, `Restart=on-failure`
retries according to systemd policy. Check the journal. See
[Install, run, and remove khat](installation.md).

### A second launch exits immediately

That is intentional. One process owns a lock and a private socket; a second
`--settings` asks the first process to show its window, and a second
`--background` pings the owner and exits. If the owner is unhealthy, stop the
stale process and remove only the socket under
`$XDG_RUNTIME_DIR/khat/` if it remains. Do not remove another
application's runtime files.

## Suspend, logout, and Do Not Disturb

- **Suspend/resume:** The app subscribes to logind's `PrepareForSleep` signal.
  It pauses polling before suspend unless a check is already in flight; after
  resume it starts an immediate check. If logind or the signal is unavailable,
  it logs that suspend monitoring is unavailable and continues with normal
  timers. Real suspend was not triggered during development; the bridge was
  tested with a fake logind service.
- **Logout:** The systemd user unit is `PartOf=graphical-session.target` and is
  stopped at logout. SIGTERM/SIGINT/SIGHUP are converted into a normal Qt quit,
  which stops the scheduler, closes the socket and lock, and flushes SQLite
  state. The settings window is not required for shutdown.
- **Do Not Disturb:** GNOME 50.1 combines the global `show-banners` setting with
  the per-application setting, so a per-app preference cannot override global
  DND. Use **Notifications → Priority alerts** for critical banners. Khat
  leaves GNOME settings and notification history under desktop control.

## Try different profiles from a checkout

Run `./test-local gui`, `./test-local cli` or `./test-local both` with Python 3
as your desktop user. Each command runs the installer for that profile under
`~/.local`, replacing the previous binaries. The CLI prints status and the GUI
opens Settings. Accounts and settings carry over between installations.

Run `./test-local reset` for a fresh start. It asks the active daemon to quit,
waits for its profile lock and backs up the account configuration, optional
OAuth client and SQLite history before clearing those files. Run a profile
command again to start with defaults. Login settings, keyring tokens and
Google grants stay in place. Use a separate test account for sign-in and
revocation tests. Signing into the same address can replace its keyring token.

Run `./test-local restore` for the latest backup or `./test-local restore CASE_ID`
for an earlier one. Restore also backs up the current files and leaves khat
stopped. Keep the backups in `${XDG_STATE_HOME:-~/.local/state}/khat-test-backups`
private and remove them when you finish testing.

## Backup, reset, and privacy

- Back up `config.json` and any optional `oauth-client.json` override as
  sensitive files. Stop the service before copying `state.db`; include
  `state.db-wal` and `state.db-shm` if present, or use
  `sqlite3 state.db ".backup backup.db"` when the CLI is available. A copy of
  only the main database while WAL is active can miss recent state.
- To reset synchronization history, stop the service, move `state.db` and its
  WAL/SHM files aside, and restart. The next successful check becomes a new
  baseline and will not notify about existing messages. Keep the config and
  tokens if you only want a baseline reset.
- The default grant is `gmail.readonly`. [Optional inbox events](google-oauth-setup.md#optional-inbox-events)
  also use Cloud Pub/Sub and a dedicated user-owned topic and subscription per
  account. The polling estimates above exclude watch renewal, pull,
  acknowledgement, safety-sync and event-triggered traffic. The app does not
  store bodies, does not send telemetry, and has no backend. Google still
  receives API requests, and GNOME's notification service receives the sender,
  subject, and optional snippet for display. Disable previews if lock-screen or
  notification-history exposure is a concern.
- Remove the Google grant at <https://myaccount.google.com/permissions> when
  retiring the app, then delete local data using the uninstall steps.

## Related documentation

- [Install, run, and remove khat](installation.md)
- [Google Cloud and OAuth setup](google-oauth-setup.md)
- [OAuth verification and public distribution](oauth-verification.md)
- [Notifications and Do Not Disturb](notifications-and-dnd.md)
- [Architecture and internals](architecture.md)

## Refresh the Settings screenshots

Build with `KHAT_BUILD_GUI=ON` and `BUILD_TESTING=ON`. From the source root,
run the Settings test with a separate output directory.

```sh
QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR=2 KHAT_SCREENSHOT_DIR=build/screenshots \
  ./build/tests/test-settings-window renderSettings
```

The test renders the real Qt widgets with fixed example addresses and times.
It does not attach to a running checker. Inspect the five PNGs before replacing
the matching files in `site/assets/screenshots`. The combined CI build also
provides these files in the `settings-screenshots` artifact.
