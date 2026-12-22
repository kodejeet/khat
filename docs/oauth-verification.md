# OAuth verification and public distribution

This document records khat's public-distribution setup, the official Google
OAuth verification and security-assessment requirements, and the remaining
blockers. It is a working status page, not a claim of Google approval.

Last reviewed against official Google and App Defense Alliance documentation:
2026-12-23.

## Current status

| Item | Status |
| --- | --- |
| Built-in public Desktop OAuth client | Implemented on `feat/public-distribution`; local `oauth-client.json` is now an optional override |
| Public website and policies | **Live** at `https://kodejeet.github.io/khat/` (served from the `gh-pages` branch); installer at `/install` |
| Google Auth Platform Branding | Homepage, privacy, terms, and authorized domain `kodejeet.github.io` saved (Testing status) |
| Google Auth Platform Data Access | `https://www.googleapis.com/auth/gmail.readonly` (restricted) and `https://www.googleapis.com/auth/pubsub` (sensitive, optional inbox events) saved |
| Google Search Console | URL-prefix property `https://kodejeet.github.io/khat/` verified via HTML meta tag; DNS / root-host ownership is not verified |
| Google OAuth verification | **Not submitted**; app remains External / Testing in the last console inspection |
| Google security assessment (CASA) | **Not initiated**; no assessment fee or assessor engaged |
| Google-owned verification of a custom domain | **Not complete** |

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
reflects those practices and includes the Limited Use disclosure.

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
- Optional Pub/Sub uses a private topic owned by the user; khat pulls from it
  directly and has no developer relay.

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
      privacy-policy URL, terms URL, and authorized domain `kodejeet.github.io`
      (app still in Testing). Add a compliant logo if desired.
- [x] In **Data Access**, declare `gmail.readonly` and the optional Pub/Sub
      scope. Confirm the production project has the Gmail API enabled.
- [x] Verify the Search Console URL-prefix property
      `https://kodejeet.github.io/khat/` with the HTML meta tag kept in
      `site/index.html`.
- [ ] Obtain domain-level verification acceptable to Google: verify ownership
      of the root host/custom domain and the applicable DNS property; a
      `github.io` URL-prefix property may not satisfy Google's ownership check.
- [ ] Review the Google Auth Platform **Audience** page and decide whether to
      publish the app from Testing to In production. Publishing is the point
      at which verification review applies; do not submit with placeholder
      URLs or unresolved domain ownership.
- [ ] Record a demo video showing the real Settings flow, Google consent
      screen, read-only Gmail check, desktop notification, and the absence of
      any write/send/delete actions.
- [ ] Submit verification, respond to Google Trust and Safety, and complete a
      CASA assessment only if Google requires one and after fee approval.
- [ ] Update the site and README once Google approves the app; do not claim
      approval before Google confirms it.

## Blockers

1. **Exact hostname `khat.github.io` is unavailable.** Another GitHub user owns
   the `khat` account. The fallback project Pages path
   `https://kodejeet.github.io/khat/` has a Search Console URL-prefix property
   verified via HTML meta tag, but no DNS/root-host property for
   `kodejeet.github.io` could be verified because GitHub controls that
   subdomain's DNS. Google may reject third-party-hosted homepage/privacy pages
   or require a custom domain controlled by the maintainer; a custom domain is
   the most reliable long-term fix.
2. **New release required for built-in OAuth client.** The existing stable
   release `v0.1.2` predates the built-in Desktop client and updated
   installer. It remains published unchanged until the maintainer approves and
   releases the new branch.
3. **Google console changes and verification submission require maintainer
   authorization.** Publishing the External app, submitting verification,
   accepting Google review terms, completing domain-level verification, and
   any paid CASA assessor engagement are actions for the project owner. No
   approval or completion is claimed here.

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
