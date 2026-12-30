<p align="center">
  <img src="assets/icons/icon-square.png" alt="khat icon" width="140" />
</p>

<h1 align="center">khat</h1>

<p align="center">
  <b>Your inboxes, native and quiet.</b><br>
  A lightweight multi-account Gmail notifier (daemon + GUI) that sits in the background on Linux GNOME.
</p>

<p align="center">
  <a href="https://github.com/kodejeet/khat/releases"><img src="https://img.shields.io/github/v/release/kodejeet/khat" alt="Release: v0.1.5"></a>
  <a href="#license"><img src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue.svg" alt="License: GPL-3.0-or-later"></a>
  <img src="https://img.shields.io/badge/platform-Linux%20GNOME-blue.svg" alt="Platform: Linux GNOME">
  <img src="https://img.shields.io/badge/Qt-6.5%2B-41CD52.svg" alt="Qt 6.5 or newer">
  <img src="https://img.shields.io/badge/Ubuntu-24.10%2B-E95420.svg" alt="Ubuntu 24.10 or newer">
</p>

<p align="center">
  <a href="https://kodejeet.github.io/khat/"><img src="https://img.shields.io/badge/Website-2f855a?style=flat" alt="Website"></a>
  <a href="#install"><img src="https://img.shields.io/badge/Install-1f6feb?style=flat" alt="Installation"></a>
  <a href="docs/user-guide.md"><img src="https://img.shields.io/badge/User%20Guide-4b5563?style=flat" alt="User guide"></a>
  <a href="#connect-your-gmail-account"><img src="https://img.shields.io/badge/Connect%20Account-3b82f6?style=flat" alt="Connect your account"></a>
  <a href="#usage"><img src="https://img.shields.io/badge/Usage-6e7681?style=flat" alt="Usage"></a>
</p>

<p align="center">
  <img src="site/assets/screenshots/khat-settings-accounts.png" alt="Accounts in khat Settings with three sample inboxes" width="800">
</p>

<p align="center">
  <img src="site/assets/screenshots/khat-settings-notifications.png" alt="Notification preferences and a 30-minute check interval" width="394">&nbsp;&nbsp;&nbsp;<img src="site/assets/screenshots/khat-settings-status.png" alt="Status showing the Pub/Sub listener, last sync and next check" width="394">
</p>

<p align="center">
  <a href="docs/user-guide.md#system"><img src="site/assets/screenshots/khat-settings-system.png" alt="System controls and installed profile" width="394"></a>&nbsp;&nbsp;&nbsp;<a href="docs/user-guide.md#edit-an-account"><img src="site/assets/screenshots/khat-settings-edit.png" alt="Account editor and optional Pub/Sub settings" width="376"></a>
</p>

<p align="center"><sub>Modular build with sample accounts · <a href="docs/user-guide.md">Open the illustrated user guide</a></sub></p>

<p align="center">
  <a href="https://github.com/kodejeet/kodejeet.github.io">Website repo</a> ·
  <a href="#how-it-works">How it works</a> ·
  <a href="#security-and-privacy">Security &amp; Privacy</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="#contributing">Contributing</a>
</p>

- **Small and native** — a single headless C++/Qt 6 daemon (`khatd`) with
  independently optional CLI (`khat`) and Settings GUI (`khat-settings`)
  frontends that load only when used
- **Low-frequency, but instant on demand** — background checks default to every
  10 minutes (configurable 5 min – 24 h), and a manual check is immediate
  because khat reads Gmail's change feed instead of waiting for search indexing
- **Automatic inbox events with polling fallback** — when a push relay (Mode A,
  `openid email` ID-token auth — Gmail tokens never leave your device) or a
  default BYOK Google Cloud project (Mode B, auto-derived per-account topics)
  is configured, khat listens for instant wake hints and falls back to interval
  polling automatically on any failure. Pause scheduled polling and Pub/Sub
  independently in **System** or via the CLI. Per-account overrides remain
  available under **Advanced / Custom BYOK Pub/Sub**. See
  [Google Cloud and OAuth setup](docs/google-oauth-setup.md#optional-inbox-events).
- **Privacy** — Gmail access stays read-only. The GNOME Keyring stores credentials.
- **Multi-account** — connect multiple Gmail accounts in one place; each
  notification shows sender, subject, and a short preview, and clicking opens
  that exact message in Gmail
- **Notification history** — open the GNOME drawer with **Super+V**.
  Optional **Priority alerts** can bypass Do Not Disturb and may stay on
  screen until you interact with them.
- **System-aware** — single-instance socket interface, suspend/resume handling,
  systemd user service autostart, and a small settings window

## Install

The installer follows the latest stable release. Version 0.1.5 follows
0.1.32 and includes the profile selector, CLI and Settings shown here.
Existing users can rerun the installer to upgrade.

```sh
curl -fsSL https://kodejeet.github.io/khat/install | bash
```

<details>
<summary><b>VERIFY BEFORE INSTALLING</b></summary>

Download the script and inspect it yourself before running it (run both blocks
in the same shell):

```sh
script="$(mktemp)"
curl -fsSL https://kodejeet.github.io/khat/install -o "$script"
less "$script"
```

Once you have reviewed it, run it and remove the temporary copy:

```sh
bash "$script"
rm "$script"
```

</details>

To select a profile from a source checkout, run one of these commands.

```sh
./install.sh --cli      # lightweight CLI only (no QtGui/QtWidgets required)
./install.sh --gui      # graphical interface only
./install.sh --both     # CLI and GUI (default)
```

Public website and policies: <https://kodejeet.github.io/khat/>.

<details>
<summary><b>ALTERNATIVE METHODS TO INSTALL</b></summary>

- Install with `wget`:

  ```sh
  wget -qO- https://kodejeet.github.io/khat/install | bash
  ```

  The installer script itself still requires `curl` and `tar` to download
  the latest stable release archive.

- Install with Homebrew (Linux):

  ```sh
  brew tap kodejeet/tap
  brew trust kodejeet/tap # required on Homebrew 6+
  brew install khat
  ```

  Installs the version packaged in
  [`kodejeet/homebrew-tap`](https://github.com/kodejeet/homebrew-tap) and
  prints commands to link the desktop entry, systemd user unit, and icons.
  Pass `--HEAD` to track `main`.

- Ubuntu 24.10 or newer (Qt 6.5+; tested on Ubuntu 26.04 LTS). The script
  installs to `~/.local`. See the [installation guide](docs/installation.md)
  for build dependencies, the SQLite plugin and desktop requirements.
- Git checkout alternative:

  ```sh
  git clone https://github.com/kodejeet/khat.git
  cd khat
  ./install.sh
  ```

- To uninstall, run the following from the same checkout.

  ```sh
  ./uninstall.sh
  ```

  A plain uninstall keeps accounts and settings. See the
  [removal guide](docs/installation.md#9-remove-the-application-completely)
  to disconnect Google or purge local state.

- Website and policies: <https://kodejeet.github.io/khat/> ·
  [Privacy](https://kodejeet.github.io/khat/privacy.html) ·
  [Terms](https://kodejeet.github.io/khat/terms.html) ·
  [Support](https://kodejeet.github.io/khat/support.html)
</details>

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

## Connect your Gmail account

No Google Cloud project or OAuth client file is required: khat includes its own
Google Desktop OAuth client.

Open **khat** from Applications or run `~/.local/bin/khat-settings`, then choose
**Accounts → Add Account**. For CLI-only installs, run `khat account add`.
Finish signing in through your browser. khat uses PKCE and stores the refresh
token in GNOME Keyring. The first sync records existing mail silently.

Google has not yet verified khat. You may see its “unverified
app” warning, and Testing-mode projects can expire authorizations after seven
days. Reauthorize from **Settings → Accounts → Reauthorize** if needed. A
custom Desktop client can still be supplied at
`~/.config/khat/oauth-client.json` for forks or self-hosted projects; see
[docs/google-oauth-setup.md](docs/google-oauth-setup.md) for the optional
Google Cloud setup.

## Usage

```sh
khat status [--json]            # show daemon, sync, and account status (read-only)
khat check [--account ID|EMAIL] # trigger immediate Gmail check
khat account list|add|remove|reauthorize|enable|disable|rename|pubsub ...
khat pubsub status|pause|resume|mode|project|relay
khat notify show|enable|disable|preview|updates|priority|interval|test
khat config show|get|set|validate|path
khat oauth status               # read-only OAuth client & grant diagnostics
khat service status|start|stop|restart|pause|resume|background|autostart|logs
khat settings open|close        # open or close Settings (exit 8 if GUI not installed)
khat privacy [--open]           # privacy summary and documentation links

# Backward-compatible flags:
khat --settings       # open or focus the single Settings window
khat --close-settings # close Settings, respecting Run in background
khat --background     # start detached khatd (--foreground execs khatd --foreground)
khat --check-now      # tell khatd to check and notify immediately
khat --exit           # stop the checker in this runtime directory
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

- [Illustrated user guide](docs/user-guide.md) — first sync, account editing, test alerts, background settings and CLI shortcuts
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
  drawer history, and opt-in Priority alerts

## Security and Privacy

- **Read-only**: khat uses the `gmail.readonly` scope and requests message
  metadata and a short snippet only — full bodies and attachments are never
  fetched or stored.
- **Network access** — Google OAuth and Gmail over HTTPS. Mode A push relay
  (when configured) adds `openid email` for ID-token auth and streams wake
  hints only — your Gmail token is never sent to the relay. Mode B BYOK inbox
  events add the Pub/Sub scope and `pubsub.googleapis.com` using auto-derived
  or custom per-account topics and dedicated subscriptions; foreign or
  malformed events are never acknowledged and fall back to polling. Khat sends
  no telemetry.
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
