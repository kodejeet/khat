# OAuth verification and public distribution

This document records khat's public-distribution setup, the official Google
OAuth verification and security-assessment requirements, and the remaining
blockers. It is a working status page, not a claim of Google approval.

Last reviewed against official Google and App Defense Alliance documentation:
2026-12-23. Verification status last checked: 2026-12-24.

## Current status

| Item | Status |
| --- | --- |
| Built-in public Desktop OAuth client | Implemented on `feat/public-distribution`; local `oauth-client.json` is now an optional override |
| Public website and policies | **Live** at `https://kodejeet.github.io/khat/` (served from the `gh-pages` branch); installer at `/install`. The root host `https://kodejeet.github.io/` now redirects to `/khat/`. |
| Google Auth Platform Audience | Published to **In production** (External user type); Google now requires verification |
| Google Auth Platform Branding | Homepage, privacy, terms, and authorized domain `kodejeet.github.io` saved. Re-verification was retried on 2026-12-24 after the 24-hour cooldown; Google still rejected it because the homepage URL is not registered to the owner. |
| Google Auth Platform Data Access | `https://www.googleapis.com/auth/gmail.readonly` (restricted) and `https://www.googleapis.com/auth/pubsub` (sensitive, optional inbox events) saved |
| Google Search Console | URL-prefix properties `https://kodejeet.github.io/` and `https://kodejeet.github.io/khat/` verified via HTML meta tag (the root redirect page also carries the meta tag). Search Console shows the account as verified owner of both. DNS / domain property is not verified. |
| Google OAuth verification | **Branding verification still blocked; verification not submitted.** The 2026-12-24 retry still returned `HOMEPAGE_URL_UNDER_VERIFIED_DOMAIN`. |
| Demo video | **Not recorded** |
| Google security assessment (CASA) | **Not initiated**; no assessment fee or assessor engaged |
| Google-owned verification of a custom domain | **Not complete** |

### Latest branding retry (2026-12-24)

After waiting more than 24 hours from the root Search Console verification,
branding verification was retried in Google Auth Platform → **Branding** on
2026-12-24. Google still rejected it. The Branding verification issues dialog
reported:

> The website of your home page URL "https://kodejeet.github.io/khat/" is not registered to you.
> Verify ownership of your home page, then wait 24 hours before retrying to allow our systems to update.

The underlying compliance check remained `NONCOMPLIANT` with
`HOMEPAGE_URL_UNDER_VERIFIED_DOMAIN`. Search Console still shows the account
as a verified owner of both URL-prefix properties (`https://kodejeet.github.io/`
via HTML tag; `https://kodejeet.github.io/khat/` via HTML tag and parent
property). The persistent rejection suggests Google may not accept the
`github.io` URL-prefix properties alone for branding verification; a custom
domain with a DNS/domain property may be required. No verification submission
was made.

The public website uses the fallback GitHub Pages URL
`https://kodejeet.github.io/khat/` because the exact host `khat.github.io`
cannot be claimed by this project: the GitHub account `khat` already exists,
belongs to another user, and is not an organization controlled by the
maintainer. Setup and docs keep the install endpoint configurable so it can
move to `https://khat.github.io/` if that hostname is ever legitimately
obtained, or to a custom domain.

## Why verification is needed

`gmail.readonly` is a **restricted** Google API scope. Google requires OAuth
app verification for broad public distribution of apps requesting restricted
scopes. Google's guidance describes these exceptions:

- **Personal mode**: restricted to the creator's single Google Account, no
  verification or unverified-app warning, but the project can never be shared
  with other users or converted later. This is not suitable for public
  distribution.
- **Development/testing/staging**: no verification submission, but the app is
  still subject to the unverified-app warning, the project-wide 100-new-user
  cap, and seven-day refresh-token expiry for Testing-mode apps.
- **Limited use under 100 users**: Google help says personal-use apps with
  fewer than 100 users can continue with users clicking through the
  unverified-app warning. This is not a permanent alternative to verification
  and does not grow beyond the 100-user cap.
- **Internal / organization-only**: only available to accounts inside a
  Workspace or Cloud Identity organization; not applicable to public Gmail
  distribution.

Public distribution that removes the unverified-app warning and avoids the
100-user cap therefore requires completing Google's OAuth verification
process for a production External app.

## What verification requires

Google's published verification requirements and submission guide call for:

1. **A production app** published from Testing to In production (the
   submission guide advises separate development/testing and production
   Cloud projects).
2. **Branding** that accurately identifies the app and developer, including
   the app name, user support email, developer contact email, homepage,
   privacy policy, optional terms of service, and authorized domains.
3. **Homepage and privacy policy on a verified domain you own.** Google states
   the homepage must be publicly accessible, describe the app's functionality,
   and link to the privacy policy on the same domain. Google's homepage help
   warns against hosting on third-party platforms where you cannot verify
   ownership of the subdomain. Whether `github.io` hosting is accepted for
   the fallback URL is ultimately Google's decision.
4. **Domain ownership verification** in Google Search Console for every
   authorized domain.
5. **Declared scopes** on the Google Auth Platform **Data Access** page, with
   justification for each restricted scope.
6. **Privacy policy disclosures** covering how Google user data is accessed,
   used, stored, shared, and deleted, plus the Google API Services User Data
   Policy Limited Use statement. The policy must match the URL on the consent
   screen and be linked from the homepage.
7. **A demo video** showing the app's functionality, the complete OAuth flow,
   and how the requested scopes are used.
8. **Restricted-scope review** by Google's Trust and Safety team. If Google
   requires a security assessment, it contacts the developer as the final
   step after the other requirements are complete.

The application's built-in Desktop client is an installed-app public client
with PKCE and a loopback redirect. There is no developer backend, analytics,
telemetry, or server-side storage. The privacy policy at `site/privacy.html`
reflects those practices and includes the Limited Use disclosure. The Settings
window's **Accounts** tab visibly discloses the read-only metadata use and
links to the same privacy policy as an in-product notice.

## Demo video checklist

Google requires a link to a demonstration video that shows the end-to-end app
flow, the complete OAuth consent screen in English with the exact requested
scopes, and the app functionality that uses those scopes. Use a clean demo
Google account (different from the account currently connected to the local
khat profile) and prepare the file without exposing real personal email
addresses, message contents, or tokens.

Suggested recording sequence:

1. Show the khat project page (`https://kodejeet.github.io/khat/`) and its
   privacy-policy link.
2. Open **khat Settings** and show the Accounts tab, including the in-product
   privacy notice and read-only disclosure.
3. Click **Add Account...** and walk through the complete Google sign-in and
   consent flow for Gmail read-only. The default flow requests
   `gmail.readonly`. To demonstrate the optional inbox-events mode (and the
   declared `pubsub` scope), configure a demo account with its own private
   `pubsub_topic` and dedicated `pubsub_subscription` (never shared with
   another mailbox), and use **Reauthorize** so the consent screen shows both
   `gmail.readonly` and `pubsub`. Keep the consent-screen language set to
   **English** and pause so the full consent screen and all requested scopes
   are clearly visible. Grant consent.
4. Return to Settings and show the newly connected account.
5. Show the read-only notification feature: send a test message from a second
   address, run **Check now** or wait for the next check, and show the desktop
   notification. Use a clean demo mailbox/test message without personal data.
6. Show the Status tab and the absence of any send, delete, compose, or modify
   message actions.
7. Optionally show **Remove...** and confirm the app's disconnect/revoke flow.

Keep the video focused (roughly 2–4 minutes is sufficient), with clear English
voiceover or captions.

## Security assessment (CASA) analysis

Google's restricted-scope guidance states that apps must undergo an annual
security assessment when they access restricted-scope data from or through a
server, and that apps that store or transmit restricted-scope data on servers
must complete a security assessment. The assessment uses the App Defense
Alliance's CASA framework and is performed by an independent, Google-approved
assessor; Google says it does not itself charge developers for the assessment,
while assessors negotiate any fees directly with the developer.

khat's architecture is deliberately local-first:

- OAuth tokens are stored in the user's GNOME Keyring/Secret Service, not on a
  developer server.
- Gmail metadata and history cursors stay in local SQLite and in-memory Qt
  state; message bodies and attachments are never fetched or stored.
- There is no developer-operated backend, cloud database, telemetry, crash
  reporter, or server-side proxy. Requests go directly from the desktop app to
  Google over HTTPS.
- Optional Pub/Sub uses a private topic and dedicated subscription owned by the
  user; khat pulls from it directly, acknowledges only verified own-mailbox
  events, and has no developer relay.

That architecture is a reasonable basis to ask Google whether a server-side
CASA assessment applies, but it is **not a confirmed exemption**. Google's
Security Assessment help page also contains a broad statement that apps
requesting restricted scopes must undergo an annual assessment, and Google
assigns the CASA assurance level (AL1/AL2) based on user count, scopes, and
other risk signals. The FAQ mentions a free Tier 2 self-scan path for apps
assigned to that tier, while apps that use a paid authorized assessor pay the
assessor directly. Neither the tier nor an exemption should be assumed before
Google's review team responds.

No paid assessor, scan, or Google Cloud paid service has been engaged for
khat. Any CASA requirement or cost will be evaluated only after Google
responds during verification and with explicit maintainer approval.

## Scope justifications (draft for Data Access)

`https://www.googleapis.com/auth/gmail.readonly`:

> khat is a local GNOME desktop notifier for the user's own Gmail inbox. It
> uses gmail.readonly to call users.messages.list and users.history.list for
> message IDs, and users.messages.get with format=metadata and only
> From/Subject headers, internalDate, labelIds, and the short snippet for
> messages that match the user's inbox/notification preferences. It compares
> this metadata with a local baseline to show desktop notifications. Message
> bodies and attachments are never fetched or stored, and no write, send,
> delete, or label-modification calls are made. gmail.metadata is insufficient
> because it omits the short message snippet used by the optional preview;
> gmail.modify adds write permissions that are not needed. Tokens stay in
> GNOME Keyring; there is no server, telemetry, or sharing.

`https://www.googleapis.com/auth/pubsub`:

> khat is a local GNOME desktop mail notifier. Pub/Sub is optional and
> opt-in: the default mode polls Gmail only and does not request this scope.
> When a user configures their own private Cloud Pub/Sub topic and dedicated
> subscription for an account (with no developer backend and no shared topic
> or subscription), khat uses this scope only for Pub/Sub pull and acknowledge
> on that matching user-owned subscription, while Gmail users.watch publishes
> inbox-change hints to that topic. The hint contains only the account address
> and history ID; khat rejects and never acknowledges foreign or malformed
> events, then reads Gmail with gmail.readonly. No other Pub/Sub administration
> or data access is used.
> Google publishes no narrower Pub/Sub OAuth scope; pubsub is the minimum
> available scope for pull and acknowledge. Tokens remain in GNOME Keyring and
> data stays local.

## Submission checklist and remaining actions

These are the concrete steps to complete after the blockers below:

- [ ] Approve and publish the public-distribution changes and cut a new
      stable release so the built-in OAuth client and updated installer are
      what users download.
- [x] Deploy the prepared `site/` content to the fallback public host
      `https://kodejeet.github.io/khat/`. The exact requested host
      `https://khat.github.io/` still requires control of that hostname or a
      custom domain.
- [x] In Google Auth Platform → **Branding**, save the homepage,
      privacy-policy URL, terms URL, and authorized domain `kodejeet.github.io`.
- [x] In **Data Access**, declare `gmail.readonly` and the optional Pub/Sub
      scope. Confirm the production project has the Gmail API enabled.
- [x] Verify the Search Console URL-prefix property
      `https://kodejeet.github.io/khat/` with the HTML meta tag kept in
      `site/index.html`.
- [x] Publish the app from Testing to **In production** on the **Audience**
      page. Google now reports that verification is required.
- [x] Publish the root host `https://kodejeet.github.io/` (redirecting to
      `/khat/`, with the Search Console verification meta tag) and verify the
      root URL-prefix property in Search Console to address Google's branding
      check finding that the homepage URL was not registered to the owner.
- [x] After Google's 24-hour propagation window (following root verification
      on 2026-12-23), re-ran branding verification in Google Auth Platform on
      2026-12-24. Google still rejected it with the same homepage ownership
      issue (`HOMEPAGE_URL_UNDER_VERIFIED_DOMAIN`).
- [ ] Resolve the persistent branding ownership rejection, likely by moving to
      a custom domain with a DNS/domain property, then re-run branding
      verification and complete data-access verification.
- [ ] Record a demo video showing the real Settings flow, Google consent
      screen, read-only Gmail check, desktop notification, and the absence of
      any write/send/delete actions.
- [ ] Submit verification, respond to Google Trust and Safety, and complete a
      CASA assessment only if Google requires one and after fee approval.
- [ ] Update the site and README once Google approves the app; do not claim
      approval before Google confirms it.

## Blockers

1. **Exact hostname `khat.github.io` is unavailable; custom domain ownership
   is unresolved.** Another GitHub user owns the `khat` account. The fallback
   `https://kodejeet.github.io/` root URL-prefix and
   `https://kodejeet.github.io/khat/` URL-prefix are verified in Search Console
   via HTML meta tags, but a DNS/domain property for `kodejeet.github.io`
   cannot be verified because GitHub controls that subdomain's DNS. Google may
   reject third-party-hosted homepage/privacy pages or require a custom domain
   controlled by the maintainer; a custom domain is the most reliable long-term
   fix.
2. **Branding ownership rejection and demo video.** Google's branding check
   was retried on 2026-12-24, more than 24 hours after both Search Console
   URL-prefix properties were verified, but it still reported `NONCOMPLIANT`
   with `HOMEPAGE_URL_UNDER_VERIFIED_DOMAIN`. Both URL-prefix properties show
   as verified owner in Search Console, so Google may require a custom domain
   with a DNS/domain property. A demo video also still must be recorded before
   verification submission.
3. **New release required for built-in OAuth client.** The existing stable
   release `v0.1.2` predates the built-in Desktop client and updated
   installer. It remains published unchanged until the maintainer approves and
   releases the new branch.
4. **No paid CASA assessor authorized.** Any CASA requirement or cost will be
   evaluated only after Google responds during verification and with explicit
   maintainer approval.

## References

- [When verification is not needed](https://support.google.com/cloud/answer/13464323)
- [Verification requirements](https://support.google.com/cloud/answer/13464321)
- [Submitting your app for verification](https://support.google.com/cloud/answer/13463073)
- [Restricted scope verification](https://support.google.com/cloud/answer/13464325)
- [Security assessment](https://support.google.com/cloud/answer/13465431)
- [OAuth API verification FAQ](https://support.google.com/cloud/answer/13464323#faq)
- [App homepage requirements](https://support.google.com/cloud/answer/13463073#homepage)
- [App privacy policy requirements](https://support.google.com/cloud/answer/13463073#privacy-policy)
- [Google API Services User Data Policy](https://developers.google.com/terms/api-services-user-data-policy)
- [CASA overview](https://appdefensealliance.dev/casa)
- [CASA assurance levels](https://appdefensealliance.dev/casa/casa-assurance-levels)
- [CASA Accelerator](https://appdefensealliance.dev/casa/casa-accelerator)
