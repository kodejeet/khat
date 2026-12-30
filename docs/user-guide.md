# khat user guide

Connect a Gmail account, send a test alert and choose when khat checks for mail. The screenshots use sample accounts.

## Open khat

| Installed profile | How to get started |
| --- | --- |
| GUI only | Open **khat** from Applications or run `~/.local/bin/khat-settings`. |
| CLI only | Run `khat account add` and finish signing in through your browser. |
| Both | Use either frontend. Run `khat settings open` to bring the window forward. |

Both frontends use the same accounts and preferences. If your terminal cannot find `khat`, try `~/.local/bin/khat`. To change profiles, run the [installer](installation.md#3-install-for-the-current-user) from the modular checkout with `--gui`, `--cli` or `--both`.

## Accounts

![Accounts with three example inboxes and one disabled account](../site/assets/screenshots/khat-settings-accounts.png)

1. Choose **Add Account** and sign in with Google. Review the requested Gmail access. If the browser does not open, use **Copy URL** and open the link on this computer. Keep that link private.
2. Wait for the first successful sync. It records existing messages silently. Send a new message from a different account to test delivery.
3. Select the receiving account and press **Check**. Use **Status → Check now** to check all enabled accounts. Click the desktop alert to open the message in Gmail.

**Disable** pauses one inbox and keeps its settings. **Enable** brings it back. **Reauthorize** refreshes Google access. **Remove** disconnects the selected account, clears its local history and requests revocation. If revocation fails, review [Google permissions](https://myaccount.google.com/permissions). Removing an account leaves the messages in Gmail.

## Edit an account

![Edit account dialog with a display name and example Pub/Sub paths](../site/assets/screenshots/khat-settings-edit.png)

Choose **Edit** to give the selected inbox a display name. Default push is enabled automatically when a production relay or default BYOK project is configured, falling back to polling if unavailable.

For explicit per-account BYOK overrides, expand **Advanced / Custom BYOK Pub/Sub** after following the [Google Cloud setup](google-oauth-setup.md#optional-inbox-events). Enter the full paths for a dedicated topic and pull subscription in the same project (a blank subscription defaults to `<topic>-sub`), choose **Save**, then **Reauthorize** and check **Status → Pub/Sub** for **Listening**. Use **Clear Pub/Sub → Save** to return to defaults.

## Notifications

![Notification switches, a 30-minute interval and the Send test button](../site/assets/screenshots/khat-settings-notifications.png)

- Choose **Send test** to check desktop delivery without waiting for mail. This test works independently of Gmail sync.
- Turn off **Message preview** to hide the snippet. The sender and subject can still appear.
- Open the notification drawer with **Super+V**. **Priority alerts** can bypass Do Not Disturb and may stay on screen until you interact with them. Turn them off for normal banner timing.
- Turn off **Updates category** to skip Gmail’s Updates tab. Promotions, Social, Forums, Spam and Trash are always excluded.
- Set **Check interval** between 5 and 1,440 minutes. The default is 10 minutes. A healthy Pub/Sub listener uses inbox events with a daily safety check. Polling resumes automatically if the listener fails.

Changes save automatically. To pause periodic polling or Pub/Sub independently, use **System → Pause polling** and **System → Pause Pub/Sub**.

## Status

![Status showing monitoring, connection, last and next checks and individual inboxes](../site/assets/screenshots/khat-settings-status.png)

**Last successful sync** shows the most recent success across accounts. Look at the individual inboxes when one account is late. **Next scheduled check** shows when the next check is due. Offline checks wait for connectivity. After repeated failures, khat waits longer between retries.

If the test alert works but mail alerts do not, check that the account is enabled, monitoring is active and the new message arrived after the first sync. Check **Last error** before reauthorizing. If the test alert also fails, review the delivery error on **Notifications**, GNOME notification permissions and Do Not Disturb.

## System

![System controls for background checks, login, pause, quit and diagnostics](../site/assets/screenshots/khat-settings-system.png)

| To do this | Use this control |
| --- | --- |
| Keep receiving alerts after closing Settings | Turn on **Run in background**. With it off, closing Settings also stops the checker. |
| Start the checker on desktop login | Enable **Start at login**. It needs the systemd user service and works independently of the background switch. |
| Pause scheduled polling (keep Pub/Sub active) | Choose **Pause polling**, then **Resume polling** when ready. |
| Pause Pub/Sub push (keep polling active) | Choose **Pause Pub/Sub**, then **Resume Pub/Sub** when ready. |
| Stop khat now | Choose **Quit khat**. This leaves the next login preference unchanged. |

**Ctrl+Tab** and **Ctrl+Shift+Tab** move between sections. **Ctrl+W** and **Ctrl+Q** close the window. The System page also shows the OAuth client, installed profile and version. **Copy** copies the journal command. Run it in a terminal, then press **Ctrl+C** to stop following the logs. Redact addresses, sign-in links and message details before sharing any output.

## Terminal shortcuts

Use these commands with the CLI or Both profile. Replace the example address with one listed by `khat account list`.

```sh
khat account list
khat check --account studio@example.com
khat notify test
khat notify preview off
khat notify priority on
khat notify interval 30
khat status --json
khat service pause
khat service resume
khat pubsub status
khat pubsub pause
khat pubsub resume
khat service background on
khat service autostart status
```

Run `khat help account` for account commands or `man khat` for the full reference. See [troubleshooting](operations.md#status-and-logs) for logs and [removal instructions](installation.md#9-remove-the-application-completely) for uninstall options.
