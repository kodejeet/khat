# khat-push relay (Mode A — Production Default)

Minimal, stateless, zero-dependency HTTPS SSE relay enabling instant Gmail push
notifications for arbitrary users and unlimited accounts **without** requiring
each user to create Google Cloud projects or grant the sensitive
`https://www.googleapis.com/auth/pubsub` scope.

## Privacy & Security Model

- Never receives, stores, or proxies Gmail OAuth access tokens or refresh tokens.
- Never fetches or stores email bodies, subjects, senders, or attachments.
- Authenticates desktop clients using a Google OIDC identity token (`openid email`)
  exchanged for a short-lived HMAC-signed session token scoped solely to
  `sha256(email)`.
- Accepts Pub/Sub push deliveries authenticated by Google OIDC Bearer token on
  `POST /pubsub/push`, fans out `{ emailAddress, historyId }` hints strictly to
  matching active SSE streams, and persists nothing.

## Environment Variables (Production / Cloud Run)

- `PORT` — listening port (default `8080`).
- `KHAT_WATCH_TOPIC` — single production Pub/Sub topic
  (`projects/<prod-project>/topics/gmail-events`) with
  `roles/pubsub.publisher` granted once to
  `gmail-api-push@system.gserviceaccount.com`.
- `KHAT_OAUTH_CLIENT_ID` — built-in Desktop OAuth client ID (audience check).
- `KHAT_PUBSUB_AUDIENCE` — expected audience on Pub/Sub push OIDC tokens.
- `KHAT_PUBSUB_SA_EMAIL` — push subscription service account email.
- `KHAT_SESSION_SECRET` — random 32+ byte secret from Secret Manager.

## Local Loopback Test Mode

```sh
node relay/server.mjs --dev-loopback
```

Listens strictly on `127.0.0.1:8787` and accepts `dev:<email>` tokens on
`/v1/session` plus unauthenticated synthetic Pub/Sub pushes on `/pubsub/push`
for local end-to-end verification.
