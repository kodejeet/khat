<h1 align="center">khat</h1>

<p align="center">
  <img src="assets/icons/icon-square.png" alt="khat icon" width="140" />
</p>

<p align="center"><b>Know your inbox without opening a browser.</b> khat sits
quietly in the GNOME session and shows a native desktop notification for new
Gmail mail — instantly on demand, because checks read Google's history feed
instead of waiting for the search index to catch up.</p>

<p align="center">
  <a href="https://kodejeet.github.io/khat/">Website</a> ·
  <a href="https://github.com/kodejeet/kodejeet.github.io">Website repo</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#install">Installation</a> ·
  <a href="#connect-your-gmail-account">Connect your account</a> ·
  <a href="#usage">Usage</a> ·
  <a href="#security-and-privacy">Security &amp; Privacy</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="#contributing">Contributing</a>
</p>

<p align="center">
  <img src="site/assets/screenshots/khat-settings-accounts.png" alt="Accounts in khat Settings on GNOME, showing a synced Gmail account" width="800">
</p>

<p align="center">
  <img src="site/assets/screenshots/khat-settings-notifications.png" alt="Notification switches and a 10-minute check interval" width="394">&nbsp;&nbsp;&nbsp;<img src="site/assets/screenshots/khat-settings-status.png" alt="Status showing the Pub/Sub listener, last sync and next check" width="394">
</p>

<p align="center"><sub>khat Settings on GNOME with a demo email address.</sub></p>

<p align="center">
  <a href="https://github.com/kodejeet/khat/releases"><img src="https://img.shields.io/github/v/release/kodejeet/khat" alt="Release: v0.1.32"></a>
  <a href="#license"><img src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg" alt="License: GPL-3.0-or-later"></a>
  <img src="https://img.shields.io/badge/platform-Linux%20GNOME-blue.svg" alt="Platform: Linux GNOME">
  <img src="https://img.shields.io/badge/Qt-6.5%2B-41CD52.svg" alt="Qt 6.5 or newer">
  <img src="https://img.shields.io/badge/Ubuntu-24.10%2B-E95420.svg" alt="Ubuntu 24.10 or newer">
</p>

- **Small and native** — a single headless C++/Qt 6 daemon (`khatd`) with
  independently optional CLI (`khat`) and Settings GUI (`khat-settings`)
  frontends that load only when used
- **Low-frequency, but instant on demand** — background checks default to every
  3 hours (configurable 5 min – 24 h), and a manual check is immediate because
  khat reads Gmail's change feed instead of waiting for search indexing
- **Optional inbox events** — [use a private Pub/Sub topic and dedicated
  subscription per account](docs/google-oauth-setup.md#optional-inbox-events)
  to wake the existing mail checker. While the listener is healthy, normal
  polling pauses and a daily safety check plus watch renewal continue; failures
  fall back to normal polling.
- **Privacy** — Gmail access stays read-only. The GNOME Keyring stores credentials.
- **Multi-account** — authorize several Gmail accounts, notification shows
  sender, subject, and a short preview; click opens that exact message in Gmail
- **System-aware** — single-instance socket interface, suspend/resume handling,
  systemd user service autostart, and a small settings window

## How it works

khat runs as a small background application. On the first launch you complete
Google's OAuth consent screen in your browser (PKCE, localhost redirect); the
refresh token is stored in the GNOME Keyring. On every check — scheduled or
manual "Check Now" — khat asks Gmail's incremental **history feed** for inbox
messages that arrived since the previous check, downloads only sender /
subject / snippet metadata for unseen messages, and shows a native desktop
notification whose click action opens the message at `mail.google.com`. An
idle check is one small API request; full message bodies and attachments are
never downloaded.

Details of the internals: [docs/architecture.md](docs/architecture.md).

## Install

Per-user install, no root required — builds the latest stable release from
source and starts the systemd user service:

```sh
curl -fsSL https://kodejeet.github.io/khat/install | bash
# Or pick a profile directly:
./install.sh --cli      # lightweight CLI only (no QtGui/QtWidgets required)
./install.sh --gui      # graphical interface only
./install.sh --both     # CLI and GUI (default)
```

Public website and policies: <https://kodejeet.github.io/khat/>.

<details>
<summary>Requirements and alternatives</summary>

- Ubuntu 24.10 or newer (Qt 6.5+; tested on Ubuntu 26.04 LTS). The script
  installs to `~/.local` and needs `build-essential`, `cmake`, and
  `qt6-base-dev`; it points out the package install if anything is missing.
- Git checkout alternative:

  ```sh
  git clone https://github.com/kodejeet/khat.git
  cd khat
  ./install.sh
  ```

- Remove again anytime:

  ```sh
  curl -fsSL https://github.com/kodejeet/khat/raw/main/uninstall.sh | bash
  ```

  (your configured accounts survive a plain uninstall; add `--purge` to erase
  configuration and state as well)

- Website and policies: <https://kodejeet.github.io/khat/> ·
  [Privacy](https://kodejeet.github.io/khat/privacy.html) ·
  [Terms](https://kodejeet.github.io/khat/terms.html) ·
  [Support](https://kodejeet.github.io/khat/support.html)
</details>

## Connect your Gmail account

No Google Cloud project or OAuth client file is required: khat includes its own
Google Desktop OAuth client.

1. Start khat and open Settings:

   ```sh
   ~/.local/bin/khat --settings
   ```

2. Choose **Accounts → Add Account...** and complete Google's consent screen in
   your browser. khat requests read-only Gmail access with PKCE and stores the
   refresh token in the GNOME Keyring.

Google has not yet verified khat. You may see its “unverified
app” warning, and Testing-mode projects can expire authorizations after seven
days. Reauthorize from **Settings → Accounts → Reauthorize...** if needed. A
custom Desktop client can still be supplied at
`~/.config/khat/oauth-client.json` for forks or self-hosted projects; see
[docs/google-oauth-setup.md](docs/google-oauth-setup.md) for the optional
Google Cloud setup.

## Usage

```sh
khat status [--json]            # show daemon, sync, and account status (read-only)
khat check [--account ID|EMAIL] # trigger immediate Gmail check
khat account list|add|remove|reauthorize|enable|disable|rename|pubsub ...
khat notify show|enable|disable|preview|updates|interval|test
khat config show|get|set|validate|path
khat oauth status               # read-only OAuth client & grant diagnostics
khat service status|start|stop|restart|pause|resume|background|autostart|logs
khat settings open|close        # open or close Settings (exit 8 if GUI not installed)
khat privacy [--open]           # privacy summary and documentation links

# Backward-compatible flags:
khat --settings       # open or focus the single Settings window
khat --close-settings # close only the window and keep checking mail
khat --background     # start detached khatd (--foreground execs khatd --foreground)
khat --check-now      # tell khatd to check and notify immediately
khat --exit           # stop khatd (and any legacy khat daemon) for this user
```

Settings uses a unified borderless dark charcoal theme with a sidebar for
**Accounts**, **Notifications**, **Status**, and **System** (run in
background, start at login, pause/resume monitoring, quit khat, OAuth
diagnostics, and links). Ctrl+Tab and Ctrl+Shift+Tab cycle through these
sections.

One `khatd` daemon checks mail for all accounts. Opening Settings starts one
`khat-settings` process over the local socket; reopening focuses it. Closing
the window, Ctrl+Q, and Ctrl+W leave `khatd` running when **Run in background**
is enabled. Use **System → Quit khat** or `khat --exit` to stop both.
See `man khat` for full CLI documentation.

## Documentation

- [Architecture and internals](docs/architecture.md) — modules, sync/auth
  pipeline, storage schema, and the test strategy
- [Install, run, and remove](docs/installation.md) — manual build, per-user
  install, systemd autostart, update, complete uninstall
- [Google Cloud and OAuth setup](docs/google-oauth-setup.md) — built-in
  Desktop OAuth client, optional custom Cloud project, Gmail API, consent
  screen, testing-mode limits
- [OAuth verification and public distribution](docs/oauth-verification.md) —
  restricted-scope verification requirements, CASA analysis, website status,
  and remaining blockers
- [Resource use, API cost, and troubleshooting](docs/operations.md) — request
  and quota estimates, memory/disk use, diagnostics, suspend/logout/DND notes
- [Notifications and Do Not Disturb](docs/notifications-and-dnd.md) — delivery,
  click behavior, and the GNOME DND limitation

## Security and Privacy

- **Read-only**: khat uses the `gmail.readonly` scope and requests message
  metadata and a short snippet only — full bodies and attachments are never
  fetched or stored.
- **Network access** — Google OAuth and Gmail over HTTPS. Opting in to inbox
  events adds the Pub/Sub scope and `pubsub.googleapis.com`. Each account uses
  its own private topic and dedicated subscription; foreign or malformed events
  are never acknowledged and fall back to polling. Khat sends no telemetry.
- **Secrets in the keyring**: OAuth tokens live in the GNOME Keyring and are
  never written to files or logs; state files have owner-only permissions, and
  removing an account revokes the grant.
- **Full policy**: see the [Privacy Policy](https://kodejeet.github.io/khat/privacy.html),
  [Terms of Service](https://kodejeet.github.io/khat/terms.html), and
  [Support](https://kodejeet.github.io/khat/support.html).

## Contributing

Issues and pull requests are welcome — see
[CONTRIBUTING.md](CONTRIBUTING.md) and the
[Code of Conduct](CODE_OF_CONDUCT.md).

## License

khat is licensed under the **GNU GPL v3** (SPDX: `GPL-3.0-or-later`) — see
[LICENSE](LICENSE).
