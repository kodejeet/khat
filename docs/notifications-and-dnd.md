# Notifications and GNOME Do Not Disturb

Verified on Ubuntu 26.04.1 LTS with GNOME Shell 50.1 on 2026-10-26.

## Delivery and click behavior

- Delivery uses the freedesktop.org `org.freedesktop.Notifications` session-bus
  interface through QtDBus. No browser is started when a message arrives.
- The notification app name, desktop-entry hint, and icon name are all `khat`.
- Each notification shows the sender (display name when the `From` header has
  one), the subject, an optional Gmail snippet, and the account email only when
  more than one account exists.
- The snippet is collapsed to one line and truncated to 160 UTF-16 code units;
  the subject is limited to 120 and the sender to 120. An ellipsis marks
  truncation.
- Message text is HTML-escaped because GNOME treats the notification body as
  Pango markup. Only the Gmail `snippet` field is fetched, never the full body.
- By default, normal urgency (`1`) is used. The app does not use `resident` or
  `transient`, and never changes global GNOME settings or notification policy.
- Users can explicitly opt in to **Priority alerts** (`notifications.priority_alerts`,
  off by default, via **Settings → Notifications → Priority alerts** or
  `khat notify priority on`). Priority alerts send Freedesktop critical urgency
  (`2`) with `desktop-entry: khat-priority` and `sound-name: message-new-email`,
  then calls `CloseNotification(id)` after 5 seconds so the banner always
  dismisses even when GNOME animations are disabled (`enable-animations = false`),
  the screen is idle, or the pointer moves over it. Calling `CloseNotification`
  also removes the notification from the message tray after 5 seconds.
  (An earlier `replaces_id` urgency-downgrade approach was dropped because with
  `enable-animations = false`, GNOME Shell 50.1 invokes the show `onComplete`
  callback synchronously while `urgency` is still `CRITICAL`, so no auto-hide
  timer ever starts.)
- The notification supplies the `default` action "Open in Gmail". Clicking the
  notification or the action emits `ActionInvoked`; the app opens
  `https://mail.google.com/mail/?authuser=<account>#inbox/<message-id>`.
  URLs are restricted to `https://mail.google.com` before opening. If account
  information is unavailable, the generic `/mail/u/0/` URL is used.
- The dispatcher marks delivery when the desktop returns a notification
  ID. It can retry definite failures twice while running. A timeout stays
  unconfirmed and is never retried automatically. Clicking or closing a
  notification removes its URL. A service restart clears stale URLs.

Server capabilities observed with `gdbus`:

```
actions, body, body-markup, icon-static, persistence, sound
```

## Do Not Disturb investigation

Read-only checks performed:

```sh
gsettings get org.gnome.desktop.notifications show-banners
gsettings get org.gnome.desktop.notifications show-in-lock-screen
gsettings list-recursively org.gnome.desktop.notifications
```

Results on the installed session:

```
show-banners = false
show-in-lock-screen = false
```

GNOME Shell 50.1 provides relocatable per-application settings at
`org.gnome.desktop.notifications.application:/org/gnome/desktop/notifications/application/<id>/`
with keys including:

- `enable` — whether the application's notification source exists;
- `show-banners` — per-application banner preference;
- `enable-sound-alerts`;
- `force-expanded`;
- `show-in-lock-screen`;
- `details-in-lock-screen`.

The Shell 50.1 implementation (`js/ui/messageTray.js`) combines these settings
with the global policy:

```js
get showBanners() {
    return this._masterSettings.get_boolean('show-banners') &&
        this._settings.get_boolean('show-banners');
}
```

It also suppresses banners when the session presence is busy unless the
notification has critical urgency. Therefore a per-application `show-banners`
setting cannot override global DND/banner suppression: both must be true.
`enable` can remove a source entirely, but cannot bypass DND. Critical urgency
is the only documented banner bypass, and this application intentionally does
not use it.

**Conclusion:** there is no supported per-application DND bypass for standard
normal-urgency freedesktop notifications on GNOME Shell 50.1. Global DND is
respected by default. When a user explicitly enables **Priority alerts**, khat
uses critical urgency (`2`) through the dedicated `khat-priority.desktop` entry
so the user can still manage sound, lock-screen visibility, or disable priority
alerts independently under **GNOME Settings → Notifications → khat (Priority)**.
Turning `enable` off for `khat (Priority)` in GNOME Settings still blocks
critical alerts. Extensions such as `Respect Do Not Disturb` or `Notification
Configurator` (urgency clamping) can also suppress or downgrade them.
`Urgency.CRITICAL` does not wake the lock screen or override
`show-in-lock-screen = false`. khat does not set `x-gnome-privacy-scope: system`
because that would bypass `details-in-lock-screen = false` for email content.

The per-application schema applies once GNOME can associate notifications with
an installed desktop entry/application ID. Session/desktop-file integration is
handled with the background-startup work; it does not change the DND finding
above.

## Test coverage

- `test-notifications` uses an in-process fake backend and a fake Gmail server.
  It verifies formatting, escaping/truncation, URL validation, click-to-open,
  preview toggle, notification disable, account labels, dedupe, failure
  handling, and dispatcher/sync integration.
- `test-freedesktop-notification` runs under `dbus-run-session` with a fake
  `org.freedesktop.Notifications` service. It verifies the real QtDBus call
  arguments (normal urgency, actions, body), click activation, and graceful
  failure when no notification server exists. The test disables D-Bus service
  auto-start so it cannot launch a real notification daemon.
- No test changes GSettings/dconf, enables DND bypass, or marks notifications
  critical.
