# Google Cloud and OAuth setup

Normal khat installations do **not** need a Google Cloud project or a local
OAuth client file: khat includes its own public **Desktop app** OAuth client
and uses it whenever `~/.config/khat/oauth-client.json` is absent. This guide
covers:

- how the built-in client and optional override work;
- the Google Cloud and verification configuration for the khat project;
- how forks or self-hosters can supply their own Desktop client override.

It follows Google's current documentation for **Desktop app** OAuth clients and
the authorization-code flow with PKCE. Checked against Google's published
documentation on 2026-10-26 and re-reviewed on 2026-12-23. Google can change
console labels, quotas, and verification rules; follow the links in this
document if the console differs.

## Current implementation status

- [implemented, mock-tested] OAuth authorization with PKCE and `state`, the
  loopback callback, token exchange, Gmail profile verification, Secret
  Service/Keyring token storage, background refresh, `invalid_grant` handling,
  and Add/Reauthorize/Remove account actions. Tests use loopback fake OAuth and
  Gmail endpoints plus a private-bus Secret Service fake.
- [implemented, tested] The built-in public Desktop client
  (`builtInOAuthClientConfig()`), an optional local `oauth-client.json`
  override, fail-closed validation for a malformed override, placeholder
  detection, HTTPS endpoint validation, and exact-scope validation. See
  `config/oauth-client.example.json`.
- [verified live on 2026-10-27] Consent, token exchange, Secret Service storage,
  Gmail profile lookup, the first Gmail baseline, and a subsequent read-only
  check completed with explicit user consent using the project's Desktop client
  values supplied through a local override file. Those client values are the
  same public client now built into khat; the no-file fallback path itself is
  covered by automated tests rather than a separate consent run. The account,
  mode-0600 config/state files, and an unlocked Secret Service item were
  verified without reading or printing token values. The automated tests still
  never contact Google or write the real keyring. A live notification for a
  newly arrived message has not yet been observed.
- [not submitted] Google OAuth verification is not complete. The app is
  subject to Google's unverified-app warning and restricted-scope policies
  until Google approves it. See
  [OAuth verification and public distribution](oauth-verification.md).

The built-in Desktop client secret is a public installed-app identifier, not a
user credential: Google treats secrets shipped in desktop applications as
non-confidential, and it cannot grant access without the user's explicit
browser consent. User access and refresh tokens never live in source or JSON
files; they are stored in Secret Service/GNOME Keyring. GitHub secret scanning
flags these two public client values as `google_oauth_client_id` and
`google_oauth_client_secret`; those alerts are false positives (and are
resolved as such), and `.github/secret_scanning.yml` excludes only
`src/config/OAuthClientConfig.cpp` from future path scans so the intentional
values do not create recurring noise while the rest of the repository remains
scanned.

Do not paste real user tokens, custom client secrets, or private email content
into this repository, an issue, a chat, or a log. A custom override file, when
present, belongs only at `~/.config/khat/oauth-client.json` with mode `0600`.

## Built-in client and optional local override

`OAuthManager::loadOAuthClientConfig()` selects the client at authorization or
token refresh time:

- **No override file**: use `builtInOAuthClientConfig()`, which points at the
  public khat Desktop client and Google's HTTPS OAuth endpoints.
- **Valid `~/.config/khat/oauth-client.json`**: use that local Desktop client
  instead. Google's downloaded `{"installed": {...}}` wrapper is accepted.
- **Invalid or placeholder override file**: fail with a configuration error.
  Do not silently fall back to the built-in client.

To remove a custom override and return to the built-in client:

```sh
rm -f "$HOME/.config/khat/oauth-client.json"
```

Then reauthorize any account if the custom client's grant is no longer valid.
Never log the contents of the override file or a token.

## What the application requests

The default OAuth scope is

```
https://www.googleapis.com/auth/gmail.readonly
```

That scope is classified by Google as a **restricted** Gmail scope. It permits
reading Gmail messages, but the application deliberately uses only:

- `users.messages.list` with the inbox/category query;
- `users.messages.get` in `metadata` format for `From`, `Subject`,
  `internalDate`, labels, and a short `snippet`;
- `users.getProfile` after authorization to learn the account's email address
- `users.history.list` for changes since the last successful check
- `users.watch` for accounts with inbox events enabled

It does not request send, delete, modify, settings, IMAP/SMTP, or full-mailbox
access. There is no backend server, analytics, or telemetry. The flow uses a
loopback redirect on `127.0.0.1`; no public callback URL is required.

## Optional: use your own Google Cloud project

Skip to [How authorization works](#6-how-authorization-works) if you are using
khat's built-in Desktop client. The following sections are for maintainers
configuring khat's own Google Cloud app or for forks/self-hosters who want to
override the built-in client.

### 1. Create a Google Cloud project

1. Open <https://console.cloud.google.com/projectcreate>.
2. Create a project and select it. The project ID is permanent and does not have
   to match the app name; any ID works.
3. Keep the project ID and project number for your own reference. Optional inbox events use the project ID.

A personal project is sufficient for this application. If you use a Google
Workspace account, your administrator may restrict third-party app access or
restricted Gmail scopes; that policy is outside this application's control.

### 2. Enable the Gmail API

1. Open <https://console.cloud.google.com/apis/library/gmail.googleapis.com>.
2. Confirm the correct project is selected.
3. Click **Enable**.

If the page asks you to enable billing, review Google's current terms. This
application uses no paid service, but Google controls Gmail API quota and
billing policy.

### 3. Configure the OAuth consent screen / Google Auth Platform

Google has renamed parts of this UI to **Google Auth Platform**. The exact
navigation varies, but the required settings are the same.

1. Open <https://console.cloud.google.com/auth/overview>.
2. If prompted, click **Get started** and provide:
   - an app name, such as `khat`;
   - a user support email;
   - a developer contact email;
   - the audience described below.
3. Under **Audience**, choose:
   - **External** for a normal personal Gmail account;
   - **Internal** only when the project belongs to a Google Workspace or Cloud
     Identity organization and every user is inside that organization.
4. For an External app in **Testing**, add each Gmail address that will
   authorize the app under **Test users**. A test user must be added before
   consent; otherwise Google returns an access error.
5. Under **Data access**, add the read-only Gmail scope.

   ```
   https://www.googleapis.com/auth/gmail.readonly
   ```

   For [optional inbox events](#optional-inbox-events), Mode A push relay adds
   `openid email` (ID token only; Gmail tokens are never sent to the relay),
   while Mode B BYOK direct pull adds `https://www.googleapis.com/auth/pubsub`
   in Google Cloud. Leave the local OAuth client scope set to Gmail read-only;
   khat requests `openid email` or `pubsub` as needed when adding or
   reauthorizing an account for push.

You do not need to add a web redirect URI. The application uses a Desktop OAuth
client and an ephemeral loopback port.

#### Testing mode

An External app whose publishing status is **Testing**:

- can have up to 100 test users;
- shows a warning that the app is unverified;
- expires each authorization **seven days after consent**. If the app receives
  an offline refresh token, that refresh token also expires. See
  <https://support.google.com/cloud/answer/15549945>.

For a personal notifier, Testing is the simplest starting point, but you will
need to reauthorize the account with **Reauthorize** about once a week.

#### Production mode and the unverified-app cap

If you publish the app to **In production**:

- the seven-day Testing expiry no longer applies;
- an unverified app that requests restricted scopes still shows the
  "Google hasn't verified this app" warning;
- a project-wide cap of **100 new users** applies for the lifetime of the
  project when the unverified warning is shown. Google states that this cap
  cannot be reset or changed. See
  <https://support.google.com/cloud/answer/15549945#oauth-user-cap>.

Google's help says apps for **personal use with fewer than 100 users** may
continue without verification, with users clicking through the unverified-app
warning. That exception is not a statement that any use is exempt from Google's
API User Data Policy or from Workspace administrator controls. See
<https://support.google.com/cloud/answer/13464323>.

#### Verification and restricted-scope review

If you distribute the app more broadly, or if Google determines that your use
requires review, an app requesting `gmail.readonly` must complete OAuth app
verification. Restricted scopes can also require an annual security assessment
through the App Defense Alliance's CASA framework. See:

- <https://support.google.com/cloud/answer/13464325> (restricted scopes)
- <https://support.google.com/cloud/answer/13464321> (verification requirements)
- <https://support.google.com/cloud/answer/13465431> (security assessment)

Verification and CASA are Google processes; this project does not automate or
guarantee them. They are generally unnecessary for a single-user local build
that stays within the personal-use/testing limits, but Google makes the final
determination. The public-distribution status and analysis are tracked in
[OAuth verification and public distribution](oauth-verification.md).

### 4. Create a Desktop OAuth client

1. Open <https://console.cloud.google.com/auth/clients>.
2. Click **Create client**.
3. Select application type **Desktop app**.
4. Give it a name such as `khat Desktop` and click **Create**.
5. Download the JSON credentials immediately. Depending on when the client was
   created, Google may show the client secret only once. If you lose it, use
   the client-secret rotation action rather than creating unnecessary clients.

Do **not** choose **Web application**. Desktop clients are public clients and
Google recommends PKCE; the loopback redirect can use a random local port. A
web client expects pre-registered HTTPS redirect URIs and will fail with
`redirect_uri_mismatch`.

The downloaded file looks similar to this (values abbreviated):

```json
{
  "installed": {
    "client_id": "1234567890-abc.apps.googleusercontent.com",
    "project_id": "your-project-id",
    "auth_uri": "https://accounts.google.com/o/oauth2/v2/auth",
    "token_uri": "https://oauth2.googleapis.com/token",
    "auth_provider_x509_cert_url": "https://www.googleapis.com/oauth2/v1/certs",
    "client_secret": "GOCSPX-...",
    "redirect_uris": ["http://localhost"]
  }
}
```

The application accepts this downloaded file directly when it is saved as
`oauth-client.json`: the loader unwraps the `installed` object, uses the
default `revoke_uri` and `gmail.readonly` scope when they are absent, and still
rejects token fields. Alternatively, use the flat format in the next section.
Do not commit either file.

### 5. Create the local OAuth client override

This step is optional for normal khat use. Create the configuration directory
and a mode-`0600` file from the example only when supplying your own client:

```sh
install -d -m 700 "$HOME/.config/khat"
install -m 600 config/oauth-client.example.json \
    "$HOME/.config/khat/oauth-client.json"
${EDITOR:-vi} "$HOME/.config/khat/oauth-client.json"
```

Replace all placeholders with values from your Desktop client:

```json
{
  "client_id": "1234567890-abc.apps.googleusercontent.com",
  "client_secret": "GOCSPX-your-desktop-client-secret",
  "auth_uri": "https://accounts.google.com/o/oauth2/v2/auth",
  "token_uri": "https://oauth2.googleapis.com/token",
  "scope": "https://www.googleapis.com/auth/gmail.readonly"
}
```

Fields:

| Field | Required value |
| --- | --- |
| `client_id` | The Desktop client ID; it must end in `.apps.googleusercontent.com` |
| `client_secret` | The Desktop client secret from the same client |
| `auth_uri` | `https://accounts.google.com/o/oauth2/v2/auth` |
| `token_uri` | `https://oauth2.googleapis.com/token` |
| `scope` | Exactly `https://www.googleapis.com/auth/gmail.readonly` |

Notes:

- Google treats desktop client secrets as non-confidential because they ship
  with installed software. The built-in client follows that model, and a local
  override file is still kept at mode `0600` and is never logged. The validator
  requires `client_secret` because a downloaded Desktop client includes one; it
  is not an authorization token.
- The loader accepts either the flat fields above or Google's downloaded
  `{"installed": {...}}` wrapper. It rejects placeholder text, a client ID with
  the wrong suffix, non-HTTPS endpoints (loopback HTTP is allowed only for local
  tests), broader scopes, and token fields such as `access_token` or
  `refresh_token` at either level.
- Keep `oauth-client.json` separate from `config.json`. Account refresh tokens
  belong in Secret Service, never in either JSON file.
- To check only JSON syntax without displaying secrets:

  ```sh
  python3 -m json.tool "$HOME/.config/khat/oauth-client.json" >/dev/null
  ```

  This prints nothing on success. Avoid commands that echo the whole file into
  terminal scrollback or shell history.

## 6. How authorization works

Use the built-in client unless you deliberately created an override above.

1. In **Settings → Accounts**, choose **Add Account**. While the flow is
   running, the account buttons are disabled and the window shows progress.
2. The app generates a random PKCE verifier, an S256 challenge, and a random
   `state` value.
3. It starts a one-shot HTTP listener on `127.0.0.1` with an ephemeral port and
   opens your default browser at Google's authorization endpoint. The app does
   not embed a browser or read browser cookies.
4. Sign in and grant read-only Gmail access. If the app is
   unverified, Google shows its warning screen first.
5. Google redirects the browser to the local listener with a code and the
   original `state`. The app rejects a mismatched state, then exchanges the code
   together with the PKCE verifier and the same loopback redirect URI.
6. The app uses the access token to read the Gmail profile email address, stores
   the refresh token in Secret Service, and keeps the short-lived access token
   in memory.
7. The account is saved to `config.json` and appears in Settings. The first Gmail
   synchronization records a baseline; it does not notify about existing mail.

If the callback `state` is wrong, Google returns no refresh token, the profile
address does not match the account, or Secret Service cannot store the token,
the flow stops with an error in Settings and no account is added. Reauthorization
must resolve to the same normalized email address as the configured account.
Removing an account attempts to revoke the Google grant, deletes the Secret
Service item, and deletes local synchronization state.

The implementation uses the authorization-code flow only. It does not use the
deprecated out-of-band (copy/paste) flow, a custom URI scheme, or the implicit
flow. When polling-only, it does not request an identity scope just to learn the
email address; Mode A push relay requests `openid email` solely to authenticate
against the stateless SSE relay with an OIDC ID token.

## 7. Token lifecycle, revocation, and security

- Access tokens are short-lived. When Gmail returns HTTP 401, the app refreshes
  the access token with the stored refresh token and retries the check. A
  revoked or expired refresh token requires reauthorization; the app clears the
  unusable cached/stored token and reports the account as needing attention.
- Testing-mode refresh tokens expire after seven days. A revoked grant, a
  deleted OAuth client, a changed password under some account policies, and
  other Google security events can also invalidate tokens.
- Removing the app's access at
  <https://myaccount.google.com/permissions> invalidates its tokens even if the
  local copy remains. Remove the grant there if you delete the application or
  lose the keyring item.
- In GNOME, Secret Service is normally provided by GNOME Keyring. Tokens are
  stored as items belonging to `khat`, with labels like
  `khat token for <account-id>`. **Passwords and Keys** (Seahorse) can show or
  delete them. Never print a token to a terminal or paste it into a bug report.
- If the OAuth client secret or a token is exposed, revoke the grant, delete the
  exposed client secret or rotate it in the Cloud console, remove the local
  client file, and authorize again.
- OAuth clients that are unused for six months can be deleted automatically by
  Google. See
  <https://support.google.com/cloud/answer/15549257#unused-client-deletion>.

## 8. What you must provide for real authorization

For a normal installation using the built-in Desktop client:

1. unlock your login keyring;
2. open khat Settings, choose **Add Account**, and complete Google's consent
   screen in your browser;
3. optionally enable the systemd user service after authorization succeeds.

While the Google Cloud app is in Testing mode, your account must be added as a
test user, Google shows the unverified-app warning, and authorizations expire
after seven days. Once the app is published but unverified, the warning and
unverified-user cap still apply. Verification is a Google review process; see
[OAuth verification and public distribution](oauth-verification.md).

For a custom override using your own Google Cloud project, also:

1. create the Google Cloud project and enable the Gmail API;
2. configure the consent screen and add your account as a test user (or
   publish the app);
3. create a **Desktop app** OAuth client;
4. put its values in `~/.config/khat/oauth-client.json` with mode `0600`.

Those steps require your credentials and consent. The automated test suite uses
loopback fake OAuth and Gmail endpoints and a private D-Bus fake Secret Service,
so it never contacts Google or writes to your real keyring. The live
verification used the same Desktop client values supplied through a local
override file and an explicitly consented account. No user token, consent
result, or keyring item exists in this repository.

## Related documentation

- [Install, run, and remove khat](installation.md)
- [OAuth verification and public distribution](oauth-verification.md)
- [Resource use, API cost, and troubleshooting](operations.md)
- [Notifications and Do Not Disturb](notifications-and-dnd.md)
- [Architecture and internals](architecture.md)

## References

- OAuth 2.0 for Desktop Apps:
  <https://developers.google.com/identity/protocols/oauth2/native-app>
- Gmail API usage limits:
  <https://developers.google.com/workspace/gmail/api/reference/quota>
- Gmail API scopes:
  <https://developers.google.com/identity/protocols/oauth2/scopes#gmail>
- Manage app audience and publishing status:
  <https://support.google.com/cloud/answer/15549945>
- Restricted scopes:
  <https://support.google.com/cloud/answer/13464325>
- When verification is not needed:
  <https://support.google.com/cloud/answer/13464323>
- OAuth app verification:
  <https://support.google.com/cloud/answer/13463073>
- Security assessment (CASA):
  <https://support.google.com/cloud/answer/13465431>

## Optional inbox events

khat supports two instant-push modes (`pubsub.mode` = `auto|relay|byok|off`),
falling back to interval polling (default 10 minutes) whenever push is
unconfigured, paused, or failing:

- **Mode A — push relay (recommended for multi-user builds):** deploy
  `relay/server.mjs` behind HTTPS on a verified domain and configure
  `KHAT_DEFAULT_RELAY_URL` (or `khat pubsub relay <https-url>`). khat requests
  `openid email` alongside `gmail.readonly`, sends only the OIDC ID token to
  the relay (never your Gmail token), and wakes immediately on SSE hints.
- **Mode B — BYOK direct Pub/Sub:** set a default project via
  `KHAT_DEFAULT_PUBSUB_PROJECT_ID` or `khat pubsub project <gcp-project-id>` so
  khat auto-derives per-account topics (`khat-<id12>`) and pull subscriptions
  (`...-sub`) without email addresses in resource names, or override resources
  explicitly per account.

For Mode B, use a personal Cloud project and a **dedicated topic and pull
subscription for each mailbox**. The signed-in Google account must be able to
pull and acknowledge messages on its subscription. Khat rejects configurations
where two accounts share a topic or subscription, or where a subscription is in
a different project from its topic.

1. Enable the Cloud Pub/Sub API in the project that owns the desktop OAuth client.
2. For each mailbox, create a private topic and its own pull subscription, for
   example `khat-<id12>` with the default subscription `khat-<id12>-sub`.
   Give the Gmail service account
   `gmail-api-push@system.gserviceaccount.com` the **Pub/Sub Publisher** role
   on that topic only. Do not reuse a topic or subscription for another
   mailbox, device, or user.
3. Select the mailbox in **Accounts → Edit**. Expand **Advanced / Custom BYOK
   Pub/Sub** to enter explicit **Pub/Sub topic** and **Pub/Sub subscription**
   paths and choose **Save** (leave the subscription blank for `<topic-name>-sub`).
   To use the CLI, replace the address and project ID in this example.

   ```sh
   khat account pubsub set studio@example.com --topic projects/your-project-id/topics/khat-gmail-a
   ```

4. Choose **Accounts → Reauthorize** or run `khat account reauthorize studio@example.com`.
   Grant both Gmail read-only and `https://www.googleapis.com/auth/pubsub`.
   The Pub/Sub scope permits management actions subject to the user's Cloud
   permissions. Khat uses it for pull and acknowledgement only. If declined
   during **Add Account**, khat continues with polling automatically. No
   service account key, public webhook, gcloud process, or additional daemon is
   needed.
5. Check **Settings → Status**. Look for **Listening** in the **Pub/Sub** row. The user
   service journal records the first acknowledged event's timing. A new watch
   produces a startup event even without new mail. This measures the route from
   Google publication to acknowledgement. Actual mail delivery also includes
   Gmail processing, the history fetch and desktop notification delivery.

Gmail publishes an address and history ID. The listener pulls a bounded batch
from the account's own subscription and validates every entry before
acknowledging anything. The whole batch is accepted only when every message is
well-formed and has this account's case-insensitive `emailAddress` and a
positive `historyId`. Only accepted batches are acknowledged and may request an
incremental, account-scoped Gmail check when the saved cursor is behind. A
foreign, malformed, or over-limit event is never acknowledged or used as a
hint; the listener reports **Isolation error, polling active**, backs off, and
the account resumes normal polling. Only a successful sync advances the cursor.
Delivery times vary.

When an account has notifications enabled, a Pub/Sub grant, and a healthy
listener (**Listening**), normal interval polling pauses for that account. Khat
keeps renewing the Gmail watch daily and runs a daily safety sync instead.
Listener failures, isolation errors, and loss of the Pub/Sub grant resume the
configured interval polling and trigger an immediate fallback check for the
affected account. Offline state and suspend pause the listener and polling;
reconnection or resume starts an immediate check. When the listener becomes
healthy again, that account returns to fallback-only polling. Manual **Check
now** still checks all authorized accounts.

To go back to polling, remove `pubsub_topic` (and `pubsub_subscription` if set)
while the service is stopped, restart, and reauthorize for Gmail alone.
Previously authorized Google access may remain until revoked in your Google
account. Watch renewals stop. The watch can persist until its expiration.
Delete unused Cloud resources separately when appropriate.

See Google's [Gmail push setup](https://developers.google.com/workspace/gmail/api/guides/push)
and [Pub/Sub pull API](https://docs.cloud.google.com/pubsub/docs/reference/rest/v1/projects.subscriptions/pull).
