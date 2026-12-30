#include "cli/CliOutput.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QTextStream>

namespace CliOutput {

void printJson(const QJsonObject &object)
{
    QTextStream out(stdout);
    out << QJsonDocument(object).toJson(QJsonDocument::Compact) << '\n';
}

void printError(const QString &message, bool json, Ipc::ExitCode code)
{
    if (json) {
        printJson({
            {QStringLiteral("ok"), false},
            {QStringLiteral("code"), static_cast<int>(code)},
            {QStringLiteral("error"), message},
        });
        return;
    }
    QTextStream(stderr) << "khat: " << message << '\n';
}

void printMessage(const QString &message, bool json, const QJsonObject &extra)
{
    if (json) {
        QJsonObject obj = extra;
        obj.insert(QStringLiteral("ok"), true);
        obj.insert(QStringLiteral("code"), 0);
        if (!message.isEmpty()) {
            obj.insert(QStringLiteral("message"), message);
        }
        printJson(obj);
        return;
    }
    if (!message.isEmpty()) {
        QTextStream(stdout) << message << '\n';
    }
}

QString formatTimestamp(qint64 epochSeconds)
{
    if (epochSeconds <= 0) {
        return QStringLiteral("never");
    }
    return QDateTime::fromSecsSinceEpoch(epochSeconds).toLocalTime()
        .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString formatInterval(int minutes)
{
    if (minutes % 60 == 0) {
        const int hours = minutes / 60;
        return hours == 1 ? QStringLiteral("1 hour (%1 min)").arg(minutes)
                          : QStringLiteral("%1 hours (%2 min)").arg(hours).arg(minutes);
    }
    if (minutes > 60) {
        return QStringLiteral("%1 min (%2 h %3 min)")
            .arg(minutes)
            .arg(minutes / 60)
            .arg(minutes % 60);
    }
    return QStringLiteral("%1 min").arg(minutes);
}

void printStatus(const QJsonObject &status, bool running, bool json)
{
    if (json) {
        QJsonObject obj = status;
        obj.insert(QStringLiteral("daemonRunning"), running);
        printJson(obj);
        return;
    }

    QTextStream out(stdout);
    const QString ver = status.value(QStringLiteral("versionName")).toString(QStringLiteral(KHAT_VERSION));
    const QString profile = (KHAT_HAS_CLI && KHAT_HAS_GUI) ? QStringLiteral("both")
        : KHAT_HAS_GUI                                     ? QStringLiteral("gui")
                                                           : QStringLiteral("cli");
    out << "khat " << ver << " (" << profile << ")\n";
    out << "Daemon: " << (running ? QStringLiteral("running") : QStringLiteral("stopped"));
    const qint64 pid = status.value(QStringLiteral("pid")).toInteger();
    if (running && pid > 0) {
        out << " (PID " << pid << ")";
    }
    out << '\n';

    const QJsonObject config = status.value(QStringLiteral("config")).toObject();
    const bool runBg = config.value(QStringLiteral("run_in_background")).toBool(true);
    out << "Run in background: " << (runBg ? "on" : "off") << '\n';

    const QJsonObject autostart = status.value(QStringLiteral("autostart")).toObject();
    if (autostart.contains(QStringLiteral("enabled"))) {
        const bool avail = autostart.value(QStringLiteral("available")).toBool();
        const bool installed = autostart.value(QStringLiteral("installed")).toBool();
        const bool enabled = autostart.value(QStringLiteral("enabled")).toBool();
        out << "Start at login: ";
        if (!avail) {
            out << "unavailable";
        } else if (!installed) {
            out << "unit not installed";
        } else {
            out << (enabled ? "enabled" : "disabled");
        }
        out << '\n';
    }

    if (running) {
        const bool paused = status.value("pollingPaused").toBool(status.value("paused").toBool());
        const bool suspended = status.value(QStringLiteral("suspended")).toBool();
        const bool checking = status.value(QStringLiteral("checking")).toBool();
        const bool schedRunning = status.value(QStringLiteral("running")).toBool();
        QString state = QStringLiteral("idle");
        if (paused && (!status.contains("pollingPaused") || !schedRunning
                       || status.value("pubsubPaused").toBool())) {
            state = QStringLiteral("paused");
        } else if (suspended) {
            state = QStringLiteral("suspended");
        } else if (checking) {
            state = QStringLiteral("checking");
        } else if (schedRunning) {
            state = paused ? QStringLiteral("push only") : QStringLiteral("active");
        }
        out << "Monitoring: " << state << '\n';
        out << "Connection: "
            << status.value(QStringLiteral("connection")).toString(QStringLiteral("Unknown")) << '\n';
        out << "Last sync: "
            << formatTimestamp(status.value(QStringLiteral("success")).toInteger()) << '\n';
        out << "Next check: "
            << (paused ? QStringLiteral("paused")
                       : formatTimestamp(status.value(QStringLiteral("next")).toInteger()))
            << '\n';
        const int backoff = status.value(QStringLiteral("backoff")).toInt();
        if (backoff > 0) {
            out << "Backoff failures: " << backoff << '\n';
        }
        const QString push = status.value(QStringLiteral("push")).toString();
        if (!push.isEmpty()) {
            out << "Pub/Sub: " << push << '\n';
        }
        const QString lastErr = status.value(QStringLiteral("lastError")).toString();
        if (!lastErr.isEmpty()) {
            out << "Last error: " << lastErr << '\n';
        }
        const QString notifyErr = status.value(QStringLiteral("lastNotificationError")).toString();
        if (!notifyErr.isEmpty()) {
            out << "Notification error: " << notifyErr << '\n';
        }
    }

    const QJsonObject notify = config.value(QStringLiteral("notifications")).toObject();
    out << "Notifications: "
        << (notify.value(QStringLiteral("enabled")).toBool(true) ? "enabled" : "disabled")
        << ", preview " << (notify.value(QStringLiteral("show_preview")).toBool(true) ? "on" : "off")
        << ", updates " << (notify.value(QStringLiteral("include_updates")).toBool(true) ? "on" : "off")
        << ", priority " << (notify.value(QStringLiteral("priority_alerts")).toBool(false) ? "on" : "off")
        << ", interval "
        << formatInterval(notify.value(QStringLiteral("poll_interval_minutes")).toInt(10))
        << '\n';

    const QJsonArray accounts = config.value(QStringLiteral("accounts")).toArray();
    out << "Accounts: " << accounts.size() << '\n';
    if (!accounts.isEmpty()) {
        out << '\n';
        printAccounts(status, running, false);
    }
}

void printAccounts(const QJsonObject &status, bool running, bool json)
{
    const QJsonObject config = status.value(QStringLiteral("config")).toObject();
    const QJsonArray accounts = config.value(QStringLiteral("accounts")).toArray();
    const QJsonArray states = status.value(QStringLiteral("states")).toArray();

    QHash<QString, QJsonObject> stateMap;
    for (const QJsonValue &val : states) {
        const QJsonObject st = val.toObject();
        stateMap.insert(st.value(QStringLiteral("id")).toString(), st);
    }

    if (json) {
        QJsonArray merged;
        for (const QJsonValue &val : accounts) {
            QJsonObject entry = val.toObject();
            const QString id = entry.value(QStringLiteral("id")).toString();
            if (stateMap.contains(id)) {
                entry.insert(QStringLiteral("state"), stateMap.value(id));
            }
            merged.append(entry);
        }
        printJson({
            {QStringLiteral("daemonRunning"), running},
            {QStringLiteral("accounts"), merged},
        });
        return;
    }

    QTextStream out(stdout);
    if (accounts.isEmpty()) {
        out << "No accounts configured. Add one with: khat account add\n";
        return;
    }
    for (const QJsonValue &val : accounts) {
        const QJsonObject acc = val.toObject();
        const QString id = acc.value(QStringLiteral("id")).toString();
        const QString email = acc.value(QStringLiteral("email")).toString();
        const QString name = acc.value(QStringLiteral("display_name")).toString();
        const bool enabled = acc.value(QStringLiteral("enabled")).toBool(true);
        const QJsonObject st = stateMap.value(id);

        out << email;
        if (!name.isEmpty() && name != email) {
            out << " (" << name << ")";
        }
        out << " [" << (enabled ? "enabled" : "disabled") << "]\n";
        out << "  id: " << id << '\n';
        if (running && !st.isEmpty()) {
            const bool auth = st.value(QStringLiteral("authorized")).toBool();
            out << "  auth: " << (auth ? "authorized" : "needs authorization") << '\n';
            out << "  last sync: " << formatTimestamp(st.value(QStringLiteral("last")).toInteger()) << '\n';
            const qint64 nextDue = st.value(QStringLiteral("nextDue")).toInteger();
            if (nextDue > 0) {
                out << "  next check: " << formatTimestamp(nextDue) << '\n';
            }
            if (st.contains(QStringLiteral("seenCount"))) {
                out << "  seen messages: " << st.value(QStringLiteral("seenCount")).toInt() << '\n';
            }
            const QString err = st.value(QStringLiteral("error")).toString();
            if (!err.isEmpty()) {
                out << "  error: " << err << '\n';
            }
        }
        const QString topic = acc.value(QStringLiteral("pubsub_topic")).toString();
        if (!topic.isEmpty()) {
            const QString sub = acc.value(QStringLiteral("pubsub_subscription")).toString();
            out << "  pubsub topic: " << topic << '\n';
            if (!sub.isEmpty()) {
                out << "  pubsub subscription: " << sub << '\n';
            }
            if (running && !st.isEmpty()) {
                const QString ps = st.value(QStringLiteral("push")).toString();
                if (!ps.isEmpty()) {
                    out << "  pubsub status: " << ps << '\n';
                }
            }
        }
    }
}

void printNotifications(const QJsonObject &config, bool json)
{
    const QJsonObject notify = config.value(QStringLiteral("notifications")).toObject();
    if (json) {
        printJson({{QStringLiteral("notifications"), notify}});
        return;
    }
    QTextStream out(stdout);
    out << "Desktop notifications: "
        << (notify.value(QStringLiteral("enabled")).toBool(true) ? "enabled" : "disabled") << '\n';
    out << "Message preview: "
        << (notify.value(QStringLiteral("show_preview")).toBool(true) ? "on" : "off") << '\n';
    out << "Updates category: "
        << (notify.value(QStringLiteral("include_updates")).toBool(true) ? "on" : "off") << '\n';
    out << "Priority alerts: "
        << (notify.value(QStringLiteral("priority_alerts")).toBool(false)
                ? "on (bypass Do Not Disturb)"
                : "off")
        << '\n';
    out << "Check interval: "
        << formatInterval(notify.value(QStringLiteral("poll_interval_minutes")).toInt(10)) << '\n';
    out << "Always excluded: Promotions, Social, Forums, Spam, Trash\n";
}

void printConfig(const QJsonObject &config, const QString &path, bool json)
{
    if (json) {
        printJson({
            {QStringLiteral("path"), path},
            {QStringLiteral("config"), config},
        });
        return;
    }
    QTextStream out(stdout);
    if (!path.isEmpty()) {
        out << "# " << path << '\n';
    }
    out << QJsonDocument(config).toJson(QJsonDocument::Indented);
}

void printOAuthStatus(const QJsonObject &payload, bool running, bool json)
{
    if (json) {
        QJsonObject obj = payload;
        obj.insert(QStringLiteral("daemonRunning"), running);
        printJson(obj);
        return;
    }
    QTextStream out(stdout);
    const QJsonObject client = payload.value(QStringLiteral("client")).toObject();
    out << "OAuth client source: " << client.value(QStringLiteral("source")).toString() << '\n';
    const QString path = client.value(QStringLiteral("path")).toString();
    if (!path.isEmpty()) {
        out << "OAuth client path: " << path << '\n';
    }
    out << "OAuth client valid: " << (client.value(QStringLiteral("valid")).toBool() ? "yes" : "no") << '\n';
    const QString err = client.value(QStringLiteral("error")).toString();
    if (!err.isEmpty()) {
        out << "OAuth client error: " << err << '\n';
    }
    const QJsonArray accounts = payload.value(QStringLiteral("accounts")).toArray();
    if (!accounts.isEmpty()) {
        out << "Accounts:\n";
        for (const QJsonValue &val : accounts) {
            const QJsonObject acc = val.toObject();
            out << "  " << acc.value(QStringLiteral("email")).toString() << ": ";
            if (!running) {
                out << "token status unavailable (daemon stopped)";
            } else {
                out << (acc.value(QStringLiteral("authorized")).toBool() ? "authorized" : "not authorized");
                if (acc.value(QStringLiteral("pubsubConfigured")).toBool()) {
                    out << ", pubsub grant "
                        << (acc.value(QStringLiteral("hasPubSubGrant")).toBool() ? "present" : "missing");
                }
            }
            out << '\n';
        }
    }
}

void printAutostart(const QJsonObject &autostart, bool json)
{
    if (json) {
        printJson(autostart);
        return;
    }
    QTextStream out(stdout);
    const bool avail = autostart.value(QStringLiteral("available")).toBool();
    const bool installed = autostart.value(QStringLiteral("installed")).toBool();
    const bool enabled = autostart.value(QStringLiteral("enabled")).toBool();
    const bool active = autostart.value(QStringLiteral("active")).toBool();
    if (!avail) {
        out << "Start at login: unavailable (systemctl --user not found)\n";
        return;
    }
    if (!installed) {
        out << "Start at login: unit not installed\n";
        return;
    }
    out << "Start at login: " << (enabled ? "enabled" : "disabled")
        << " (service " << (active ? "active" : "inactive") << ")\n";
    const QString frag = autostart.value(QStringLiteral("fragmentPath")).toString();
    if (!frag.isEmpty()) {
        out << "Unit file: " << frag << '\n';
    }
}

void printPrivacy(bool json)
{
    if (json) {
        printJson({
            {QStringLiteral("summary"),
             QStringLiteral("Gmail access is read-only. Only message metadata is fetched. "
                            "OAuth tokens are stored in the Secret Service keyring.")},
            {QStringLiteral("privacyUrl"), QString::fromLatin1(Ipc::kPrivacyPolicyUrl)},
            {QStringLiteral("termsUrl"), QString::fromLatin1(Ipc::kTermsUrl)},
            {QStringLiteral("supportUrl"), QString::fromLatin1(Ipc::kSupportUrl)},
            {QStringLiteral("docsUrl"), QString::fromLatin1(Ipc::kDocsUrl)},
            {QStringLiteral("googlePermissionsUrl"),
             QString::fromLatin1(Ipc::kGooglePermissionsUrl)},
        });
        return;
    }
    QTextStream out(stdout);
    out << "khat privacy summary\n"
        << "  Gmail access is read-only; bodies and attachments are never fetched.\n"
        << "  OAuth tokens are stored in the desktop Secret Service keyring.\n"
        << "  Local state stores only seen message IDs, history cursors, and timestamps.\n\n"
        << "  Privacy policy:     " << Ipc::kPrivacyPolicyUrl << '\n'
        << "  Terms:              " << Ipc::kTermsUrl << '\n'
        << "  Support:            " << Ipc::kSupportUrl << '\n'
        << "  Documentation:      " << Ipc::kDocsUrl << '\n'
        << "  Google permissions: " << Ipc::kGooglePermissionsUrl << '\n';
}

void printVersion(bool json)
{
    const QString profile = (KHAT_HAS_CLI && KHAT_HAS_GUI) ? QStringLiteral("both")
        : KHAT_HAS_GUI                                     ? QStringLiteral("gui")
                                                           : QStringLiteral("cli");
    if (json) {
        printJson({
            {QStringLiteral("version"), QStringLiteral(KHAT_VERSION)},
            {QStringLiteral("profile"), profile},
            {QStringLiteral("protocolVersion"), Ipc::kProtocolVersion},
            {QStringLiteral("hasCli"), KHAT_HAS_CLI != 0},
            {QStringLiteral("hasGui"), KHAT_HAS_GUI != 0},
        });
        return;
    }
    QTextStream(stdout) << "khat " << QStringLiteral(KHAT_VERSION) << " (" << profile << ")\n";
}

void printShortStatus(const QString &version, bool running, bool hasGui)
{
    QTextStream out(stdout);
    out << "khat " << version << (hasGui ? "" : " (CLI-only)") << '\n'
        << "Daemon: " << (running ? "running" : "stopped") << '\n'
        << "Usage: khat <command> [options]  (try 'khat status', 'khat account list', 'khat help')\n";
}

void printHelp(const QString &topic)
{
    QTextStream out(stdout);
    if (topic == QStringLiteral("account")) {
        out << "Usage: khat account <subcommand> [options]\n\n"
            << "  list [--json]                              List configured accounts\n"
            << "  add [--no-open] [--no-wait] [--json]       Add a Gmail account via OAuth\n"
            << "  reauthorize <id|email> [--no-open] [--no-wait] [--json]\n"
            << "  cancel [--json]                            Cancel active authorization\n"
            << "  remove <id|email> [--yes] [--json]         Remove account and local history\n"
            << "  enable <id|email> [--json]                 Enable monitoring for account\n"
            << "  disable <id|email> [--json]                Disable monitoring for account\n"
            << "  rename <id|email> <name> [--json]          Set account display name\n"
            << "  pubsub status [<id|email>] [--json]        Show Pub/Sub config and health\n"
            << "  pubsub set <id|email> --topic T [--subscription S] [--json]\n"
            << "  pubsub clear <id|email> [--json]           Clear Pub/Sub settings\n";
        return;
    }
    if (topic == QStringLiteral("notify")) {
        out << "Usage: khat notify <subcommand> [options]\n\n"
            << "  show [--json]                              Show notification settings\n"
            << "  enable [--json]                            Enable desktop notifications\n"
            << "  disable [--json]                           Disable desktop notifications\n"
            << "  preview on|off [--json]                    Toggle message snippet preview\n"
            << "  updates on|off [--json]                    Toggle Gmail Updates category\n"
            << "  priority on|off [--json]                   Toggle critical Do Not Disturb bypass\n"
            << "  interval <5..1440> [--json]                Set poll interval in minutes\n"
            << "  test [--json]                              Send a test desktop notification\n";
        return;
    }
    if (topic == QStringLiteral("config")) {
        out << "Usage: khat config <subcommand> [options]\n\n"
            << "  show [--json]                              Show config.json contents\n"
            << "  get <key> [--json]                         Read a single setting value\n"
            << "  set <key> <value> [--json]                 Update a single setting value\n"
            << "  validate [--json]                          Validate config and OAuth client\n"
            << "  path [--json]                              Print config, state, and socket paths\n";
        return;
    }
    if (topic == QStringLiteral("service")) {
        out << "Usage: khat service <subcommand> [options]\n\n"
            << "  status [--json]                            Show daemon and monitoring status\n"
            << "  start [--json]                             Start the background daemon\n"
            << "  stop [--json] | quit [--json]              Stop the background daemon\n"
            << "  restart [--json]                           Restart the background daemon\n"
            << "  pause [--json]                             Pause scheduled polling (Pub/Sub stays active)\n"
            << "  resume [--json]                            Resume scheduled polling\n"
            << "  background on|off [--json]                 Keep khatd running after UI closes\n"
            << "  autostart status|enable|disable [--json]   Manage login autostart unit\n"
            << "  logs [-n <lines>] [-f]                     Follow or read systemd journal logs\n";
        return;
    }
    if (topic == QStringLiteral("pubsub")) {
        out << "Usage: khat pubsub <subcommand> [options]\n\n"
            << "  status [--json]                            Show Pub/Sub mode, defaults, and health\n"
            << "  pause [--json]                             Pause Pub/Sub (polling stays active)\n"
            << "  resume [--json]                            Resume Pub/Sub\n"
            << "  mode auto|relay|byok|off [--json]          Set Pub/Sub transport mode\n"
            << "  project <gcp-project-id|clear> [--json]    Set default BYOK project for auto-derivation\n"
            << "  relay <https-url|clear> [--json]           Set Mode A push relay URL override\n";
        return;
    }

    out << "khat — native Gmail notifications for GNOME\n\n"
        << "Usage:\n"
        << "  khat                                       Open Settings (GUI) or show status (CLI-only)\n"
        << "  khat status [--json]                       Show daemon, sync, and account status\n"
        << "  khat check [--account <id|email>] [--json] Trigger immediate mail check\n"
        << "  khat account <cmd> ...                     Manage Gmail accounts and Pub/Sub\n"
        << "  khat notify <cmd> ...                      Notification preferences and test alert\n"
        << "  khat config <cmd> ...                      Inspect, set, or validate configuration\n"
        << "  khat oauth status [--json]                 Inspect OAuth client and grant status\n"
        << "  khat service <cmd> ...                     Daemon lifecycle, pause, and autostart\n"
        << "  khat pubsub <cmd> ...                      Pub/Sub mode, defaults, and pause/resume\n"
        << "  khat settings open|close                   Open or close khat-settings GUI\n"
        << "  khat privacy [--open] [--json]             Privacy summary and documentation links\n"
        << "  khat help [<topic>]                        Detailed help (account, notify, config, service)\n"
        << "  khat version [--json]                      Print version and installed profile\n\n"
        << "Legacy flags:\n"
        << "  -s, --settings         Open the settings window (exit 8 if GUI is not installed)\n"
        << "      --close-settings   Close Settings without starting khatd\n"
        << "  -b, --background       Start the background daemon\n"
        << "  -f, --foreground       With --background: run in the foreground\n"
        << "  -c, --check-now        Check enabled accounts immediately\n"
        << "  -e, --exit             Stop khatd and any legacy khat daemon\n"
        << "  -h, --help             Show this help\n"
        << "  -v, --version          Show version\n";
}

} // namespace CliOutput
