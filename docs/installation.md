# Install, run, and remove khat

This guide covers a per-user installation on Ubuntu GNOME. It does not install a
system-wide daemon and does not require root after the build dependencies are
present. The build produces a single headless background daemon (`khatd`) and two
independently optional frontends: the command-line tool (`khat`) and the
Settings window (`khat-settings`). Choose one of three installation profiles:

- **CLI only** (`--cli` / `-DKHAT_BUILD_CLI=ON -DKHAT_BUILD_GUI=OFF`): builds
  and installs `khatd`, `khat`, `khat.1`, hicolor icons, `khat.service`, and a
  minimal `NoDisplay=true` desktop entry for GNOME notification identity. Does
  not require `Qt6Gui` or `Qt6Widgets`.
- **GUI only** (`--gui` / `-DKHAT_BUILD_CLI=OFF -DKHAT_BUILD_GUI=ON`): builds
  and installs `khatd`, `khat-settings`, hicolor icons, `khat.service`, and the
  application desktop entry. Works independently without the `khat` CLI.
- **Both** (`--both`, default): installs `khatd`, `khat`, and `khat-settings`.

Always install components from the same build. Closing the Settings window
exits `khat-settings` and releases GUI memory while `khatd` continues
monitoring (when **Run in background** is enabled).

Verified on Ubuntu 26.04.1 LTS, GNOME Shell 50.1, Qt 6.10.2, CMake 4.2.3, and
GCC 15.2. The build requires Qt 6.5 or newer and CMake 3.21 or newer; Ubuntu
24.10 or newer is expected to satisfy those requirements. Ubuntu 24.04's default
Qt 6.4 packages are too old.

## Current status

The build, OAuth account management, Secret Service token storage, Gmail
synchronization, native notifications, settings window, background process,
single-instance socket, and suspend/offline handling are implemented. Automated
tests use local fakes and a private-bus Secret Service fake. On 2026-10-27,
OAuth consent, token exchange, keyring storage, and live read-only Gmail
synchronization were verified with explicit user consent using the project's
Desktop client values supplied through a local override file. Those same
non-confidential Desktop client values are now built into khat as the default
fallback; a normal installation needs no Google Cloud project or local OAuth
client file at all. The application starts idle until you authorize an
account. While Google's OAuth verification is incomplete, Google may show its
unverified-app warning, and a Cloud project in Testing mode expires refresh
tokens after seven days. See [OAuth verification and public distribution](oauth-verification.md).

## 1. Install build dependencies

```sh
sudo apt update
sudo apt install build-essential cmake qt6-base-dev libqt6sql6-sqlite desktop-file-utils xdg-utils
```

`qt6-base-dev` provides Qt Core, GUI, Widgets, Network, SQL, DBus, and Test.
`dbus-daemon` provides `dbus-run-session` for the D-Bus tests and is present on
a normal Ubuntu GNOME installation. The default browser opens via `xdg-open`.
The application uses QtDBus for Secret
Service support, so no `libsecret` development package is required.

Do not install the application with `sudo`. The commands below put it under
`~/.local`.

## 2. Build and test

From the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build
ctest --test-dir build --output-on-failure
```

The default check interval is 180 minutes, and the test suite never contacts
Google. The Gmail tests use a loopback fake server. Notification tests use a
private or fake D-Bus service, and the full suite is run locally with
`ctest --test-dir build`.

If `dbus-run-session` is unavailable, the three D-Bus test executables are not
registered by CMake; all other tests still run. Install `dbus-daemon` first if
you want the complete suite.

### Release size and debugging

Release builds prefer smaller code on GCC and Clang and enable link-time
optimization when supported. Set `-DKHAT_OPTIMIZE_RELEASE=OFF` during
configuration for a comparison build. Use `RelWithDebInfo` for debugging.

`install.sh` strips the installed copies, leaving the build files intact.
It uses up to four build jobs by default. Set `CMAKE_BUILD_PARALLEL_LEVEL=2`
on memory-constrained machines. A manual `cmake --install build --strip`
also strips the installed copies.

## 3. Install for the current user

Alternatively, `install.sh` automates steps 1–3 (plus dependency checks, icon
cache refresh, and enabling the systemd user service):

```sh
./install.sh                       # interactive profile menu (defaults to Both)
./install.sh --cli                 # CLI only (no QtGui/QtWidgets required)
./install.sh --gui                 # GUI only
./install.sh --both                # CLI and GUI (default for non-interactive)
./install.sh --no-systemd          # skip enabling/starting khat.service
./install.sh --prefix="$HOME/.local"
./install.sh --non-interactive
curl -fsSL https://kodejeet.github.io/khat/install | bash -s -- --version=v0.1.32
curl -fsSL https://kodejeet.github.io/khat/install | bash
```

The installer builds and stages into a temporary directory before modifying
`$PREFIX`, backs up existing managed files, and rolls back automatically if
installation fails or is interrupted. On upgrades without an explicit profile
flag, it preserves the previously installed profile from
`$PREFIX/share/khat-meta/profile` and preserves whether `khat.service` was
enabled or disabled.

If a systemd override points the installed unit at another executable, the
scripts refuse to replace or remove that unit. Inspect
`systemctl --user cat khat.service` and check the effective `ExecStart`
before retrying.

When run through `curl`, the installer downloads the latest published release
source archive from GitHub, verifies it extracted a khat source tree, builds it
for the current user, and cleans up its temporary directory. Use
`KHAT_VERSION=v0.1.32` (or `--version=`) to select a specific tag or branch,
and `KHAT_PROFILE=cli|gui|both` to preselect a profile. Older releases that
predate modular frontends (such as `v0.1.32`) automatically build with the
legacy configuration.
The site and policies are at <https://kodejeet.github.io/khat/>.

`uninstall.sh` removes the per-user installation again (see step 9).

Manual per-user install:

Keep the same install prefix used for configuration; the desktop file and
systemd unit contain the absolute installed binary path:

```sh
cmake --install build
```

The default per-user installation creates (depending on profile):

- `~/.local/libexec/khat/khatd` (all profiles — headless daemon)
- `~/.local/bin/khat` (`cli`, `both` — command-line frontend)
- `~/.local/bin/khat-settings` (`gui`, `both` — Settings GUI)
- `~/.local/share/applications/khat.desktop` (full launcher for `gui`/`both`; `NoDisplay=true` notification identity entry for `cli`)
- `~/.local/share/systemd/user/khat.service` (all profiles — runs `khatd --foreground`)
- `~/.local/share/icons/hicolor/<size>x<size>/apps/khat.png` for
  16, 22, 24, 32, 48, 64, 128, 256, and 512 pixel icons (all profiles)
- `~/.local/share/man/man1/khat.1` (`cli`, `both` — `man khat`)
- `~/.local/share/khat-meta/profile` (all profiles — installed profile metadata, separate from `~/.local/share/khat/state.db`)

The desktop entry and notifications use the icon name `khat`, which
resolves through the hicolor theme. The source artwork and the Windows `.ico`
and macOS `.icns` containers are kept in `assets/icons`; the GNOME install rules
install only the PNG size ladder.

`~/.local/bin` is normally on `PATH` on Ubuntu. Run `hash -r` in an already open
shell after the first install. A manual CMake install leaves login startup
unchanged.
The unit lives under `~/.local/share/systemd/user`, which is in systemd's user
unit search path.

## 4. OAuth client (built-in by default)

Normal installations do **not** need a Google Cloud project or an OAuth client
file. khat includes its own public **Desktop app** OAuth client and uses it
whenever `~/.config/khat/oauth-client.json` is absent. Google treats secrets
for installed Desktop clients as non-confidential; the client identifies khat,
and the user still has to approve access in the browser.

A local override file is optional, intended for forks, self-hosters, or people
who want to use their own Google Cloud project:

```sh
install -d -m 700 "$HOME/.config/khat"
install -m 600 config/oauth-client.example.json \
    "$HOME/.config/khat/oauth-client.json"
${EDITOR:-vi} "$HOME/.config/khat/oauth-client.json"
```

Replace every placeholder with values from a Google Cloud **Desktop app** OAuth
client. Alternatively, save Google's downloaded Desktop client JSON as
`oauth-client.json`; the loader accepts its `{"installed": {...}}` wrapper and
supplies the default `revoke_uri` and read-only scope when they are absent. Keep
the scope exactly:

```
https://www.googleapis.com/auth/gmail.readonly
```

If the override file exists but is malformed or contains placeholders, khat
fails with a configuration error and does **not** silently fall back to the
built-in client. Fix or remove the file to continue. Never commit the filled-in
file, access tokens, or refresh tokens. Desktop OAuth client secrets are not
confidential in the same way as server secrets, but an override file is still
kept at mode `0600` and must not be logged. See
[Google Cloud and OAuth setup](google-oauth-setup.md) for the optional
procedure.

## 5. Run

Open **khat** from Applications or run `~/.local/bin/khat-settings` for a GUI
installation. In a CLI-only installation, run `khat account add` and then
`khat status`. See the [illustrated user guide](user-guide.md) for first sync
and all four Settings pages.

Closing Settings stops the checker if **System → Run in background** is off.
Reopening Settings focuses the existing window. **Start at login** separately
controls whether systemd launches the checker at the next desktop login.

The CLI and Both profiles also support the following commands.

```sh
# Detached background process; the terminal returns immediately once the
# daemon has taken over. If a khat instance is already running this is a
# no-op and prints its PID.
khat --background

# Foreground variant for debugging (this is how the systemd unit runs it)
khat --background --foreground

# Request a check, starting the daemon if needed
khat --check-now

# Stop the checker and Settings in the current runtime directory
khat --exit

khat --version
```

`--settings`, `--background`, and `--check-now` are mutually exclusive. The
application makes an immediate check on startup, but the first check for each
account establishes a baseline and does not notify about old mail. Later checks
use Gmail history. If that cursor expires, the fallback scan overlaps the last
success by 24 hours and skips IDs already seen.

## 6. Start automatically in the graphical session

On a fresh installation, `install.sh` tries to enable and start the service
unless you pass `--no-systemd`. Upgrades preserve the previous login setting.
For a manual CMake install, use **System → Start at login** or run these
commands to enable and start the service now.

```sh
systemctl --user daemon-reload
systemctl --user enable --now khat.service
systemctl --user status khat.service
```

The service runs `khatd --foreground` after
`graphical-session.target`, is stopped with that target at logout, and restarts
on failure. It does not require root. The desktop menu entry can be used at the
same time; the second process forwards a request to the running service instead
of creating a duplicate notifier.

khat is a **user service, not a system one**: it runs inside your graphical
session with your user's permissions (so it can read the GNOME Keyring) and is
therefore managed without `sudo`. `systemctl --user status khat` shows its
state, while `sudo systemctl status khat` reports `Unit khat.service could not
be found` by design — there is no root system unit, and there is no reason for
a notifier to have one.

Useful commands:

```sh
systemctl --user is-enabled khat.service
systemctl --user is-active khat.service
systemctl --user restart khat.service
systemctl --user stop khat.service
journalctl --user -u khat.service -b --no-pager
```

If the service cannot find a graphical display, make sure the graphical session
is active and the user manager has the display variables:

```sh
systemctl --user show-environment | grep -E 'DISPLAY|WAYLAND_DISPLAY|DBUS'
systemctl --user import-environment DISPLAY WAYLAND_DISPLAY XAUTHORITY
```

The second command is only needed for unusual sessions that do not import the
display environment; it changes the current user manager environment, not the
system configuration. On the tested Ubuntu GNOME session these variables were
already present.

## 7. Settings and files

All paths are per-user:

| Purpose | Path |
| --- | --- |
| Application settings | `~/.config/khat/config.json` |
| OAuth client override (optional) | `~/.config/khat/oauth-client.json` |
| SQLite state and dedupe | `~/.local/share/khat/state.db` |
| OAuth tokens | Secret Service, not a file in these directories |
| Runtime lock and socket | `$XDG_RUNTIME_DIR/khat/` |
| Desktop entry | `~/.local/share/applications/khat.desktop` |
| Application icons | `~/.local/share/icons/hicolor/*/apps/khat.png` |
| systemd user unit | `~/.local/share/systemd/user/khat.service` |

Settings are saved atomically. The polling interval accepts 5–1440 minutes and
defaults to 180. Updates can be included or excluded, previews can be disabled,
and notifications can be turned off without deleting synchronization state.
Only message IDs and notification bookkeeping are persisted; bodies and
attachments are never stored.

The state directory is mode-restricted by the application. The single-instance
socket lives in a mode-0700 runtime directory with a user-only socket. Do not
loosen these permissions to make commands work.

Refresh tokens are stored as Secret Service items belonging to
`khat`. Keep the login keyring unlocked while the app runs; if Secret
Service is missing or locked, token loading fails and the account is treated as
unauthorized until the keyring is available. Never copy token values into a
terminal, log, or bug report.

## 8. Update an existing installation

Stop the service before replacing the binary, then install again:

```sh
systemctl --user stop khat.service
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$HOME/.local"
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build
systemctl --user daemon-reload
systemctl --user start khat.service
```

Application settings, the optional OAuth client override, OAuth tokens, and
SQLite state are not removed by an upgrade. Back up `config.json`, any
`oauth-client.json` override, and the state database if the account history
matters.

## 9. Remove the application completely

To disconnect Google, remove each account in Settings or use
`khat account remove EMAIL` before uninstalling. Wait for cleanup to finish.
The uninstall script removes installed files and keeps your data by default.
Add `--purge` only to delete local configuration and sync state as well.
Neither mode removes credentials from the desktop keyring.

```sh
./uninstall.sh --prefix="$HOME/.local"
```

For a manual removal, work through the steps below.

Remove accounts through the settings window first. Removing an account deletes
its local synchronization state and its Secret Service token, and the
application attempts to revoke the Google grant before forgetting it. If
revocation cannot be completed, local cleanup still proceeds and the app reports
a warning.

Then stop and disable autostart:

```sh
systemctl --user disable --now khat.service
systemctl --user daemon-reload
systemctl --user reset-failed khat.service
```

Remove the installed program and launchers:

```sh
rm -f "$HOME/.local/bin/khat" "$HOME/.local/bin/khat-settings"
rm -f "$HOME/.local/libexec/khat/khatd" "$HOME/.local/share/man/man1/khat.1"
rm -f "$HOME/.local/share/khat-meta/profile"
rm -f "$HOME/.local/share/applications/khat.desktop"
rm -f "$HOME/.local/share/icons/hicolor/"*/apps/khat.png
rm -f "$HOME/.local/share/systemd/user/khat.service"
rmdir --ignore-fail-on-non-empty "$HOME/.local/share/systemd/user" 2>/dev/null || true
```

Remove application data, including the SQLite database, its WAL/SHM files, any
optional OAuth client override, and any stale runtime socket:

```sh
rm -rf "$HOME/.config/khat"
rm -rf "$HOME/.local/share/khat"
rm -rf "${XDG_RUNTIME_DIR:-$HOME/.cache}/khat"
```

Do not use a broad `rm -rf` on a parent directory. The paths above are specific
to this application and contain no other application's data.

Finally, remove the Google grant and any remaining credential-manager items:

1. Visit <https://myaccount.google.com/permissions>, select the khat OAuth
   client, and remove access. This invalidates refresh tokens even if a local
   copy was missed.
2. If the app is already gone, open GNOME **Passwords and Keys** (Seahorse) and
   delete entries labelled for khat. Do not print token values to the terminal.
3. Optionally delete a custom Google Cloud project or overwritten OAuth client
   if no other application uses it. This does not affect local files.

The uninstall does not remove packages such as Qt or `libsecret`, because other
applications may use them. It also does not remove the `~/.local` prefix.

If the application was installed under `/usr/local` instead, the installed paths
are `/usr/local/bin/khat`, `/usr/local/bin/khat-settings`,
`/usr/local/share/applications/khat.desktop`,
`/usr/local/share/icons/hicolor/*/apps/khat.png`, and
`/usr/local/share/systemd/user/khat.service`; removing those requires
the corresponding administrative permission. The recommended per-user install
never needs root.

## Related documentation

- [Google Cloud and OAuth setup](google-oauth-setup.md)
- [OAuth verification and public distribution](oauth-verification.md)
- [Resource use, API cost, and troubleshooting](operations.md)
- [Notifications and Do Not Disturb](notifications-and-dnd.md)
- [Architecture and internals](architecture.md)
- Website: <https://kodejeet.github.io/khat/> ·
  [Privacy](https://kodejeet.github.io/khat/privacy.html) ·
  [Terms](https://kodejeet.github.io/khat/terms.html) ·
  [Support](https://kodejeet.github.io/khat/support.html)
