#include "cli/CliCommands.h"

#include "cli/CliOutput.h"
#include "config/AppConfig.h"
#include "config/ConfigStore.h"
#include "ipc/DaemonLauncher.h"
#include "ipc/IpcClient.h"
#include "ipc/IpcProtocol.h"
#include "ipc/ProcessMatch.h"
#include "ipc/ServiceControl.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>
#include <QThread>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/file.h>
#include <unistd.h>

namespace CliCommands {

namespace {

volatile sig_atomic_t g_interrupted = 0;

void handleSigInt(int)
{
    g_interrupted = 1;
}

int rc(Ipc::ExitCode code)
{
    return static_cast<int>(code);
}

enum class LockResult
{
    Acquired,
    DaemonStarted,
    Busy,
    Error,
};

// Coordinates offline config.json read-modify-write transactions with other
// offline CLI processes and with daemon startup via the same flock(LOCK_EX)
// on the state directory that SingleInstance::acquire() uses.
class ProfileConfigLock final
{
public:
    ProfileConfigLock() = default;
    ~ProfileConfigLock() { release(); }
    ProfileConfigLock(const ProfileConfigLock &) = delete;
    ProfileConfigLock &operator=(const ProfileConfigLock &) = delete;

    LockResult acquire(const QString &stateDir, const QString &socketPath, QString *error)
    {
        if (stateDir.isEmpty()) {
            if (error) {
                *error = QStringLiteral("State directory path is empty.");
            }
            return LockResult::Error;
        }
        if (!QDir().mkpath(stateDir)) {
            if (error) {
                *error = QStringLiteral("Cannot create state directory: %1").arg(stateDir);
            }
            return LockResult::Error;
        }
        m_fd = ::open(QFile::encodeName(stateDir).constData(),
                      O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (m_fd < 0) {
            if (error) {
                *error = QStringLiteral("Cannot open state directory for locking: %1").arg(stateDir);
            }
            return LockResult::Error;
        }
        const QDeadlineTimer deadline(2000);
        for (;;) {
            if (::flock(m_fd, LOCK_EX | LOCK_NB) == 0) {
                return LockResult::Acquired;
            }
            const int savedErr = errno;
            if (savedErr != EWOULDBLOCK && savedErr != EAGAIN) {
                if (error) {
                    *error = QStringLiteral("Cannot lock state directory: %1")
                                 .arg(QString::fromLocal8Bit(std::strerror(savedErr)));
                }
                release();
                return LockResult::Error;
            }
            if (!socketPath.isEmpty() && Ipc::IpcClient::isDaemonReachable(socketPath, 100)) {
                release();
                return LockResult::DaemonStarted;
            }
            if (deadline.remainingTime() <= 0) {
                if (error) {
                    *error = QStringLiteral(
                        "Configuration is busy (another khat process holds the profile lock).");
                }
                release();
                return LockResult::Busy;
            }
            QThread::msleep(25);
        }
    }

    void release()
    {
        if (m_fd >= 0) {
            ::close(m_fd);
            m_fd = -1;
        }
    }

private:
    int m_fd = -1;
};

bool ensureDaemonRunning(const QString &socketPath, bool json, QString *errorOut)
{
    if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        return true;
    }
    const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
    QString launchMsg;
    const auto outcome = DaemonLauncher::launchDetached(socketPath, daemonExe, nullptr, &launchMsg);
    if (outcome == DaemonLauncher::LaunchOutcome::Failed
        && !Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        if (errorOut) {
            *errorOut = launchMsg;
        } else {
            CliOutput::printError(launchMsg, json, Ipc::ExitCode::Unavailable);
        }
        return false;
    }
    return true;
}

bool takeFlag(QStringList *args, const QString &flag, const QString &shortFlag = {})
{
    bool found = false;
    for (int i = args->size() - 1; i >= 0; --i) {
        if (args->at(i) == flag || (!shortFlag.isEmpty() && args->at(i) == shortFlag)) {
            args->removeAt(i);
            found = true;
        }
    }
    return found;
}

bool takeOptionValue(QStringList *args, const QString &opt, QString *value,
                     QString *error, const QString &shortOpt = {})
{
    for (int i = 0; i < args->size(); ++i) {
        const QString &tok = args->at(i);
        if (tok == opt || (!shortOpt.isEmpty() && tok == shortOpt)) {
            if (i + 1 >= args->size()) {
                if (error) {
                    *error = QStringLiteral("Option %1 requires a value.").arg(opt);
                }
                return false;
            }
            *value = args->at(i + 1);
            args->removeAt(i + 1);
            args->removeAt(i);
            return true;
        }
        const QString prefix = opt + QLatin1Char('=');
        if (tok.startsWith(prefix)) {
            *value = tok.mid(prefix.size());
            args->removeAt(i);
            return true;
        }
    }
    return true;
}

bool parseBoolValue(const QString &raw, bool *out)
{
    const QString lower = raw.trimmed().toLower();
    if (lower == QLatin1String("true") || lower == QLatin1String("on")
        || lower == QLatin1String("yes") || lower == QLatin1String("1")
        || lower == QLatin1String("enable") || lower == QLatin1String("enabled")) {
        *out = true;
        return true;
    }
    if (lower == QLatin1String("false") || lower == QLatin1String("off")
        || lower == QLatin1String("no") || lower == QLatin1String("0")
        || lower == QLatin1String("disable") || lower == QLatin1String("disabled")) {
        *out = false;
        return true;
    }
    return false;
}

int resolveLocalAccountIndex(const AppConfig &config, const QString &selector)
{
    const QString trimmed = selector.trimmed();
    if (trimmed.isEmpty()) {
        return -1;
    }
    const QString lowered = trimmed.toCaseFolded();
    for (int i = 0; i < config.accounts.size(); ++i) {
        const auto &a = config.accounts.at(i);
        if (a.id == trimmed || a.email.toCaseFolded() == lowered) {
            return i;
        }
    }
    int prefixIdx = -1;
    int prefixHits = 0;
    for (int i = 0; i < config.accounts.size(); ++i) {
        if (config.accounts.at(i).id.startsWith(trimmed)) {
            prefixIdx = i;
            ++prefixHits;
        }
    }
    return prefixHits == 1 ? prefixIdx : -1;
}

QJsonObject autostartToJson(const ServiceStatus &st)
{
    return {
        {QStringLiteral("available"), st.systemdAvailable},
        {QStringLiteral("installed"), st.unitInstalled},
        {QStringLiteral("enabled"), st.enabled},
        {QStringLiteral("active"), st.active},
        {QStringLiteral("fragmentPath"), st.fragmentPath},
        {QStringLiteral("error"), st.error},
    };
}

QJsonObject buildOfflineStatus(const AppPaths &paths, QString *loadErr)
{
    ConfigStore store(paths.configFile);
    if (!store.load(loadErr)) {
        return {};
    }
    ServiceControl sc;
    const ServiceStatus st = sc.status();
    return {
        {QStringLiteral("versionName"), QStringLiteral(KHAT_VERSION)},
        {QStringLiteral("hasCli"), KHAT_HAS_CLI != 0},
        {QStringLiteral("hasGui"), KHAT_HAS_GUI != 0},
        {QStringLiteral("config"), appConfigToJson(store.config())},
        {QStringLiteral("states"), QJsonArray{}},
        {QStringLiteral("autostart"), autostartToJson(st)},
        {QStringLiteral("configPath"), paths.configFile},
        {QStringLiteral("statePath"), paths.stateFile},
        {QStringLiteral("runtimeDir"), paths.runtimeDir},
    };
}

int fetchStatus(const AppPaths &paths, const QString &socketPath, bool json,
                QJsonObject *out, bool *running)
{
    Ipc::IpcClient client(socketPath);
    client.setMaxLineBytes(Ipc::kMaxCliStatusResponseBytes);
    if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        Ipc::IpcMessage reply;
        QString err;
        if (!client.sendRequest({Ipc::kProtocolVersion, 1, QStringLiteral("status.get"), {}},
                                &reply, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (!reply.ok) {
            CliOutput::printError(reply.error, json, static_cast<Ipc::ExitCode>(reply.code));
            return reply.code ? reply.code : rc(Ipc::ExitCode::Error);
        }
        *out = reply.data;
        *running = true;
        return 0;
    }
    QString loadErr;
    const QJsonObject offline = buildOfflineStatus(paths, &loadErr);
    if (offline.isEmpty()) {
        CliOutput::printError(loadErr, json, Ipc::ExitCode::ConfigError);
        return rc(Ipc::ExitCode::ConfigError);
    }
    *out = offline;
    *running = false;
    return 0;
}

int applyConfigPatch(const AppPaths &paths, const QString &socketPath,
                     const QJsonObject &patch, bool json, const QString &successMessage)
{
    auto sendViaDaemon = [&]() -> int {
        Ipc::IpcClient client(socketPath);
        Ipc::IpcMessage reply;
        QString err;
        if (!client.sendRequest(
                {Ipc::kProtocolVersion, 1, QStringLiteral("config.set"),
                 {{QStringLiteral("patch"), patch}}},
                &reply, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (!reply.ok) {
            CliOutput::printError(reply.error, json, static_cast<Ipc::ExitCode>(reply.code));
            return reply.code ? reply.code : rc(Ipc::ExitCode::ConfigError);
        }
        CliOutput::printMessage(successMessage.isEmpty() ? reply.message : successMessage,
                                json, reply.data);
        return 0;
    };

    if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        return sendViaDaemon();
    }

    // Daemon stopped: serialize offline read-modify-write via the profile lock
    // so concurrent CLI calls cannot lose updates and daemon startup wins cleanly.
    ProfileConfigLock lock;
    QString lockErr;
    const LockResult locked =
        lock.acquire(QFileInfo(paths.stateFile).absolutePath(), socketPath, &lockErr);
    if (locked == LockResult::DaemonStarted) {
        return sendViaDaemon();
    }
    if (locked != LockResult::Acquired) {
        const auto code = (locked == LockResult::Busy) ? Ipc::ExitCode::Busy
                                                       : Ipc::ExitCode::ConfigError;
        CliOutput::printError(lockErr, json, code);
        return rc(code);
    }

    ConfigStore store(paths.configFile);
    QString err;
    if (!store.load(&err)) {
        CliOutput::printError(err, json, Ipc::ExitCode::ConfigError);
        return rc(Ipc::ExitCode::ConfigError);
    }
    if (patch.isEmpty()) {
        CliOutput::printError(QStringLiteral("Configuration patch is empty."), json,
                              Ipc::ExitCode::ConfigError);
        return rc(Ipc::ExitCode::ConfigError);
    }
    QJsonObject merged = appConfigToJson(store.config());
    static const QSet<QString> allowedNotifyKeys{
        QStringLiteral("enabled"),
        QStringLiteral("polling_enabled"),
        QStringLiteral("show_preview"),
        QStringLiteral("include_updates"),
        QStringLiteral("priority_alerts"),
        QStringLiteral("poll_interval_minutes"),
    };
    static const QSet<QString> allowedPubSubKeys{
        QStringLiteral("enabled"),
        QStringLiteral("mode"),
        QStringLiteral("relay_url"),
        QStringLiteral("project_id"),
        QStringLiteral("topic_prefix"),
    };
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        if (it.key() == QStringLiteral("run_in_background")) {
            if (!it.value().isBool()) {
                CliOutput::printError(QStringLiteral("run_in_background must be a boolean."),
                                      json, Ipc::ExitCode::ConfigError);
                return rc(Ipc::ExitCode::ConfigError);
            }
            merged.insert(QStringLiteral("run_in_background"), it.value());
        } else if (it.key() == QStringLiteral("notifications")) {
            if (!it.value().isObject()) {
                CliOutput::printError(QStringLiteral("notifications must be an object."),
                                      json, Ipc::ExitCode::ConfigError);
                return rc(Ipc::ExitCode::ConfigError);
            }
            const QJsonObject np = it.value().toObject();
            if (np.isEmpty()) {
                CliOutput::printError(QStringLiteral("Notification patch is empty."),
                                      json, Ipc::ExitCode::ConfigError);
                return rc(Ipc::ExitCode::ConfigError);
            }
            QJsonObject n = merged.value(QStringLiteral("notifications")).toObject();
            for (auto nit = np.constBegin(); nit != np.constEnd(); ++nit) {
                if (!allowedNotifyKeys.contains(nit.key())) {
                    CliOutput::printError(
                        QStringLiteral("Unknown notification setting: %1.").arg(nit.key()),
                        json, Ipc::ExitCode::ConfigError);
                    return rc(Ipc::ExitCode::ConfigError);
                }
                n.insert(nit.key(), nit.value());
            }
            merged.insert(QStringLiteral("notifications"), n);
        } else if (it.key() == QStringLiteral("pubsub")) {
            if (!it.value().isObject()) {
                CliOutput::printError(QStringLiteral("pubsub must be an object."),
                                      json, Ipc::ExitCode::ConfigError);
                return rc(Ipc::ExitCode::ConfigError);
            }
            const QJsonObject pp = it.value().toObject();
            if (pp.isEmpty()) {
                CliOutput::printError(QStringLiteral("Pub/Sub patch is empty."),
                                      json, Ipc::ExitCode::ConfigError);
                return rc(Ipc::ExitCode::ConfigError);
            }
            QJsonObject p = merged.value(QStringLiteral("pubsub")).toObject();
            for (auto pit = pp.constBegin(); pit != pp.constEnd(); ++pit) {
                if (!allowedPubSubKeys.contains(pit.key())) {
                    CliOutput::printError(
                        QStringLiteral("Unknown pubsub setting: %1.").arg(pit.key()),
                        json, Ipc::ExitCode::ConfigError);
                    return rc(Ipc::ExitCode::ConfigError);
                }
                p.insert(pit.key(), pit.value().isNull() ? QJsonValue(QString()) : pit.value());
            }
            merged.insert(QStringLiteral("pubsub"), p);
        } else {
            CliOutput::printError(
                QStringLiteral("Unknown configuration setting: %1.").arg(it.key()),
                json, Ipc::ExitCode::ConfigError);
            return rc(Ipc::ExitCode::ConfigError);
        }
    }
    AppConfig updated;
    QStringList errs;
    if (!appConfigFromJson(merged, &updated, &errs)) {
        CliOutput::printError(errs.join(QStringLiteral(" ")), json, Ipc::ExitCode::ConfigError);
        return rc(Ipc::ExitCode::ConfigError);
    }
    if (!store.save(updated, &err)) {
        CliOutput::printError(err, json, Ipc::ExitCode::ConfigError);
        return rc(Ipc::ExitCode::ConfigError);
    }
    CliOutput::printMessage(successMessage, json,
                            {{QStringLiteral("config"), appConfigToJson(updated)}});
    return 0;
}

int applyAccountPatch(const AppPaths &paths, const QString &socketPath,
                      const QString &selector, const QJsonObject &patch,
                      bool json, const QString &successMessage)
{
    auto sendViaDaemon = [&]() -> int {
        Ipc::IpcClient client(socketPath);
        Ipc::IpcMessage reply;
        QString err;
        if (!client.sendRequest(
                {Ipc::kProtocolVersion, 1, QStringLiteral("account.update"),
                 {{QStringLiteral("account"), selector},
                  {QStringLiteral("patch"), patch}}},
                &reply, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (!reply.ok) {
            CliOutput::printError(reply.error, json, static_cast<Ipc::ExitCode>(reply.code));
            return reply.code ? reply.code : rc(Ipc::ExitCode::Error);
        }
        CliOutput::printMessage(successMessage.isEmpty() ? reply.message : successMessage,
                                json, reply.data);
        return 0;
    };

    if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        return sendViaDaemon();
    }

    ProfileConfigLock lock;
    QString lockErr;
    const LockResult locked =
        lock.acquire(QFileInfo(paths.stateFile).absolutePath(), socketPath, &lockErr);
    if (locked == LockResult::DaemonStarted) {
        return sendViaDaemon();
    }
    if (locked != LockResult::Acquired) {
        const auto code = (locked == LockResult::Busy) ? Ipc::ExitCode::Busy
                                                       : Ipc::ExitCode::ConfigError;
        CliOutput::printError(lockErr, json, code);
        return rc(code);
    }

    ConfigStore store(paths.configFile);
    QString err;
    if (!store.load(&err)) {
        CliOutput::printError(err, json, Ipc::ExitCode::ConfigError);
        return rc(Ipc::ExitCode::ConfigError);
    }
    if (patch.isEmpty()) {
        CliOutput::printError(QStringLiteral("No account changes provided."), json,
                              Ipc::ExitCode::Usage);
        return rc(Ipc::ExitCode::Usage);
    }
    AppConfig config = store.config();
    const int idx = resolveLocalAccountIndex(config, selector);
    if (idx < 0) {
        CliOutput::printError(QStringLiteral("Account not found: %1").arg(selector),
                              json, Ipc::ExitCode::Error);
        return rc(Ipc::ExitCode::Error);
    }
    AccountConfig &account = config.accounts[idx];
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        if (it.key() == QStringLiteral("enabled")) {
            if (!it.value().isBool()) {
                CliOutput::printError(QStringLiteral("enabled must be a boolean."), json,
                                      Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            account.enabled = it.value().toBool();
        } else if (it.key() == QStringLiteral("display_name")) {
            if (!it.value().isString()) {
                CliOutput::printError(QStringLiteral("display_name must be a string."), json,
                                      Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            account.displayName = it.value().toString().trimmed();
        } else if (it.key() == QStringLiteral("pubsub_topic")) {
            if (it.value().isNull()) {
                account.pubsubTopic.clear();
            } else if (it.value().isString()) {
                account.pubsubTopic = it.value().toString().trimmed();
            } else {
                CliOutput::printError(QStringLiteral("pubsub_topic must be a string or null."),
                                      json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
        } else if (it.key() == QStringLiteral("pubsub_subscription")) {
            if (it.value().isNull()) {
                account.pubsubSubscription.clear();
            } else if (it.value().isString()) {
                account.pubsubSubscription = it.value().toString().trimmed();
            } else {
                CliOutput::printError(
                    QStringLiteral("pubsub_subscription must be a string or null."), json,
                    Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
        } else {
            CliOutput::printError(QStringLiteral("Unknown account setting: %1.").arg(it.key()),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
    }
    const QStringList errs = validateAppConfig(config);
    if (!errs.isEmpty()) {
        CliOutput::printError(errs.join(QStringLiteral(" ")), json, Ipc::ExitCode::ConfigError);
        return rc(Ipc::ExitCode::ConfigError);
    }
    if (!store.save(config, &err)) {
        CliOutput::printError(err, json, Ipc::ExitCode::ConfigError);
        return rc(Ipc::ExitCode::ConfigError);
    }
    CliOutput::printMessage(successMessage, json);
    return 0;
}

int runValidateConfig(const AppPaths &paths, const QString &socketPath, bool json)
{
    if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        Ipc::IpcClient client(socketPath);
        Ipc::IpcMessage reply;
        QString err;
        if (!client.sendRequest({Ipc::kProtocolVersion, 1, QStringLiteral("config.validate"), {}},
                                &reply, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (json) {
            QJsonObject obj = reply.data;
            obj.insert(QStringLiteral("ok"), reply.ok);
            obj.insert(QStringLiteral("code"), reply.code);
            CliOutput::printJson(obj);
        } else if (reply.ok) {
            QTextStream(stdout) << reply.message << '\n';
        } else {
            CliOutput::printError(reply.error, false, static_cast<Ipc::ExitCode>(reply.code));
        }
        return reply.ok ? 0 : (reply.code ? reply.code : rc(Ipc::ExitCode::ConfigError));
    }

    const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
    if (daemonExe.isEmpty()) {
        ConfigStore store(paths.configFile);
        QString err;
        const bool ok = store.load(&err);
        if (!ok) {
            CliOutput::printError(err, json, Ipc::ExitCode::ConfigError);
            return rc(Ipc::ExitCode::ConfigError);
        }
        CliOutput::printMessage(QStringLiteral("config.json is valid (khatd unavailable for OAuth check)."),
                                json, {{QStringLiteral("valid"), true}});
        return 0;
    }

    QProcess proc;
    QStringList procArgs{QStringLiteral("--validate-config")};
    if (json) {
        procArgs << QStringLiteral("--json");
    }
    proc.start(daemonExe, procArgs);
    if (!proc.waitForFinished(5000)) {
        proc.kill();
        CliOutput::printError(QStringLiteral("Timed out validating configuration."),
                              json, Ipc::ExitCode::Unavailable);
        return rc(Ipc::ExitCode::Unavailable);
    }
    const QByteArray out = proc.readAllStandardOutput();
    const QByteArray errOut = proc.readAllStandardError();
    if (!out.isEmpty()) {
        QTextStream(stdout) << QString::fromUtf8(out);
    }
    if (!errOut.isEmpty()) {
        QTextStream(stderr) << QString::fromUtf8(errOut);
    }
    return proc.exitCode();
}

int runStreamingOAuth(const QString &socketPath, const QString &cmd,
                      const QString &accountSelector, bool openBrowser,
                      bool wait, bool json)
{
    if (!ensureDaemonRunning(socketPath, json, nullptr)) {
        return rc(Ipc::ExitCode::Unavailable);
    }

    QJsonObject reqArgs{
        {QStringLiteral("open_browser"), openBrowser},
        {QStringLiteral("wait"), wait},
    };
    if (!accountSelector.isEmpty()) {
        reqArgs.insert(QStringLiteral("account"), accountSelector);
    }

    if (!wait) {
        Ipc::IpcClient client(socketPath);
        Ipc::IpcMessage reply;
        QString err;
        if (!client.sendRequest({Ipc::kProtocolVersion, 1, cmd, reqArgs}, &reply, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (!reply.ok) {
            CliOutput::printError(reply.error, json, static_cast<Ipc::ExitCode>(reply.code));
            return reply.code ? reply.code : rc(Ipc::ExitCode::AuthRequired);
        }
        if (json) {
            QJsonObject obj = reply.data;
            obj.insert(QStringLiteral("ok"), true);
            obj.insert(QStringLiteral("message"), reply.message);
            CliOutput::printJson(obj);
        } else {
            QTextStream out(stdout);
            out << reply.message << '\n';
            const QString url = reply.data.value(QStringLiteral("authUrl")).toString();
            if (!url.isEmpty()) {
                out << "Authorization URL: " << url << '\n';
            }
        }
        return 0;
    }

    g_interrupted = 0;
    struct sigaction sa{};
    sa.sa_handler = handleSigInt;
    sigemptyset(&sa.sa_mask);
    struct sigaction prev{};
    ::sigaction(SIGINT, &sa, &prev);

    Ipc::IpcClient client(socketPath);
    client.setMaxLineBytes(Ipc::kMaxCliResponseBytes);
    QString connectErr;
    if (!client.connectAndSend({Ipc::kProtocolVersion, 1, cmd, reqArgs}, 3000, &connectErr)) {
        ::sigaction(SIGINT, &prev, nullptr);
        CliOutput::printError(connectErr, json, Ipc::ExitCode::Unavailable);
        return rc(Ipc::ExitCode::Unavailable);
    }

    QEventLoop loop;
    QTimer sigTimer;
    sigTimer.setInterval(50);
    QTimer overallTimeout;
    overallTimeout.setSingleShot(true);
    overallTimeout.start(5 * 60 * 1000);

    int exitCode = rc(Ipc::ExitCode::Error);
    bool finished = false;
    QString urlSeen;

    auto finish = [&](int code) {
        if (finished) {
            return;
        }
        finished = true;
        exitCode = code;
        loop.quit();
    };

    QObject::connect(&sigTimer, &QTimer::timeout, &loop, [&] {
        if (g_interrupted) {
            Ipc::IpcClient cancelClient(socketPath);
            Ipc::IpcMessage dummy;
            cancelClient.sendRequest({Ipc::kProtocolVersion, 2, QStringLiteral("account.cancel"), {}},
                                     &dummy, nullptr, 1500);
            client.abort();
            CliOutput::printError(QStringLiteral("Authorization cancelled."),
                                  json, Ipc::ExitCode::Interrupted);
            finish(rc(Ipc::ExitCode::Interrupted));
        }
    });
    sigTimer.start();

    QObject::connect(&overallTimeout, &QTimer::timeout, &loop, [&] {
        Ipc::IpcClient cancelClient(socketPath);
        Ipc::IpcMessage dummy;
        cancelClient.sendRequest({Ipc::kProtocolVersion, 2, QStringLiteral("account.cancel"), {}},
                                 &dummy, nullptr, 1500);
        client.abort();
        CliOutput::printError(QStringLiteral("Timed out waiting for Google authorization."),
                              json, Ipc::ExitCode::AuthRequired);
        finish(rc(Ipc::ExitCode::AuthRequired));
    });

    QObject::connect(&client, &Ipc::IpcClient::eventReceived, &loop,
                     [&](const Ipc::IpcMessage &msg) {
                         if (msg.event == QStringLiteral("url")) {
                             urlSeen = msg.data.value(QStringLiteral("url")).toString();
                             if (!urlSeen.isEmpty()) {
                                 if (json) {
                                     CliOutput::printJson({
                                         {QStringLiteral("event"), QStringLiteral("url")},
                                         {QStringLiteral("url"), urlSeen},
                                     });
                                     std::fflush(stdout);
                                 } else {
                                     QTextStream(stdout)
                                         << "Authorization URL:\n  " << urlSeen << '\n'
                                         << Qt::flush;
                                 }
                             }
                         } else if (msg.event == QStringLiteral("progress")) {
                             const QString text = msg.data.value(QStringLiteral("message")).toString();
                             if (json) {
                                 if (msg.data.value(QStringLiteral("browserLaunchFailed")).toBool()) {
                                     QJsonObject evt = msg.data;
                                     evt.insert(QStringLiteral("event"), QStringLiteral("progress"));
                                     CliOutput::printJson(evt);
                                     std::fflush(stdout);
                                 }
                             } else if (!text.isEmpty()) {
                                 QTextStream(stderr) << text << '\n' << Qt::flush;
                             }
                         }
                     });

    QObject::connect(&client, &Ipc::IpcClient::replyReceived, &loop,
                     [&](const Ipc::IpcMessage &msg) {
                         if (msg.ok) {
                             QJsonObject extra = msg.data;
                             if (!urlSeen.isEmpty() && !extra.contains(QStringLiteral("authUrl"))) {
                                 extra.insert(QStringLiteral("authUrl"), urlSeen);
                             }
                             CliOutput::printMessage(msg.message, json, extra);
                             finish(0);
                         } else {
                             const auto c = msg.code ? static_cast<Ipc::ExitCode>(msg.code)
                                                     : Ipc::ExitCode::AuthRequired;
                             CliOutput::printError(msg.error, json, c);
                             finish(rc(c));
                         }
                     });

    QObject::connect(&client, &Ipc::IpcClient::protocolError, &loop, [&](const QString &err) {
        CliOutput::printError(err, json, Ipc::ExitCode::Error);
        finish(rc(Ipc::ExitCode::Error));
    });

    QObject::connect(&client, &Ipc::IpcClient::disconnected, &loop, [&](bool) {
        if (!finished) {
            CliOutput::printError(QStringLiteral("Daemon disconnected during authorization."),
                                  json, Ipc::ExitCode::Unavailable);
            finish(rc(Ipc::ExitCode::Unavailable));
        }
    });

    if (!finished) {
        loop.exec();
    }
    ::sigaction(SIGINT, &prev, nullptr);
    return exitCode;
}

int runCheck(const QString &socketPath, const QString &account, bool json)
{
    if (!ensureDaemonRunning(socketPath, json, nullptr)) {
        return rc(Ipc::ExitCode::Unavailable);
    }
    QJsonObject reqArgs;
    if (!account.isEmpty()) {
        reqArgs.insert(QStringLiteral("account"), account);
    }
    Ipc::IpcClient client(socketPath);
    Ipc::IpcMessage reply;
    QString err;
    if (!client.sendRequest({Ipc::kProtocolVersion, 1, QStringLiteral("sync.check"), reqArgs},
                            &reply, &err)) {
        CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
        return rc(Ipc::ExitCode::Unavailable);
    }
    if (!reply.ok) {
        const auto code = reply.code ? static_cast<Ipc::ExitCode>(reply.code) : Ipc::ExitCode::Error;
        CliOutput::printError(reply.error, json, code);
        return rc(code);
    }
    CliOutput::printMessage(reply.message, json);
    return 0;
}

int runNotifyTest(const QString &socketPath, bool json)
{
    if (!ensureDaemonRunning(socketPath, json, nullptr)) {
        return rc(Ipc::ExitCode::Unavailable);
    }
    Ipc::IpcClient client(socketPath);
    client.setMaxLineBytes(Ipc::kMaxCliResponseBytes);
    QString connectErr;
    if (!client.connectAndSend({Ipc::kProtocolVersion, 1, QStringLiteral("notify.test"), {}},
                               3000, &connectErr)) {
        CliOutput::printError(connectErr, json, Ipc::ExitCode::Unavailable);
        return rc(Ipc::ExitCode::Unavailable);
    }

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    timeout.start(15000);
    int exitCode = rc(Ipc::ExitCode::Error);
    bool finished = false;
    auto finish = [&](int code) {
        if (!finished) {
            finished = true;
            exitCode = code;
            loop.quit();
        }
    };

    QObject::connect(&timeout, &QTimer::timeout, &loop, [&] {
        client.abort();
        CliOutput::printError(QStringLiteral("Timed out waiting for notification server."),
                              json, Ipc::ExitCode::Unavailable);
        finish(rc(Ipc::ExitCode::Unavailable));
    });
    QObject::connect(&client, &Ipc::IpcClient::replyReceived, &loop,
                     [&](const Ipc::IpcMessage &msg) {
                         if (msg.ok) {
                             CliOutput::printMessage(msg.message, json);
                             finish(0);
                         } else {
                             const auto c = msg.code ? static_cast<Ipc::ExitCode>(msg.code)
                                                     : Ipc::ExitCode::Error;
                             CliOutput::printError(msg.error, json, c);
                             finish(rc(c));
                         }
                     });
    QObject::connect(&client, &Ipc::IpcClient::protocolError, &loop, [&](const QString &err) {
        CliOutput::printError(err, json, Ipc::ExitCode::Error);
        finish(rc(Ipc::ExitCode::Error));
    });
    QObject::connect(&client, &Ipc::IpcClient::disconnected, &loop, [&](bool) {
        if (!finished) {
            CliOutput::printError(QStringLiteral("Daemon disconnected during test notification."),
                                  json, Ipc::ExitCode::Unavailable);
            finish(rc(Ipc::ExitCode::Unavailable));
        }
    });
    if (!finished) {
        loop.exec();
    }
    return exitCode;
}

int runAccountCommand(QStringList args, const AppPaths &paths, const QString &socketPath, bool json)
{
    if (args.isEmpty()) {
        CliOutput::printHelp(QStringLiteral("account"));
        return rc(Ipc::ExitCode::Usage);
    }
    const QString sub = args.takeFirst();
    if (sub == QStringLiteral("list")) {
        QJsonObject status;
        bool running = false;
        const int code = fetchStatus(paths, socketPath, json, &status, &running);
        if (code != 0) {
            return code;
        }
        CliOutput::printAccounts(status, running, json);
        return 0;
    }
    if (sub == QStringLiteral("add")) {
        const bool noOpen = takeFlag(&args, QStringLiteral("--no-open"));
        const bool noWait = takeFlag(&args, QStringLiteral("--no-wait"));
        if (!args.isEmpty()) {
            CliOutput::printError(QStringLiteral("Unexpected arguments for account add."),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        return runStreamingOAuth(socketPath, QStringLiteral("account.add"), {},
                                 !noOpen, !noWait, json);
    }
    if (sub == QStringLiteral("reauthorize")) {
        const bool noOpen = takeFlag(&args, QStringLiteral("--no-open"));
        const bool noWait = takeFlag(&args, QStringLiteral("--no-wait"));
        if (args.size() != 1) {
            CliOutput::printError(QStringLiteral("Usage: khat account reauthorize <id|email> [--no-open] [--no-wait]"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        return runStreamingOAuth(socketPath, QStringLiteral("account.reauthorize"),
                                 args.first(), !noOpen, !noWait, json);
    }
    if (sub == QStringLiteral("cancel")) {
        if (!Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
            CliOutput::printMessage(QStringLiteral("No authorization in progress."), json);
            return 0;
        }
        Ipc::IpcClient client(socketPath);
        Ipc::IpcMessage reply;
        QString err;
        if (!client.sendRequest({Ipc::kProtocolVersion, 1, QStringLiteral("account.cancel"), {}},
                                &reply, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (!reply.ok) {
            CliOutput::printError(reply.error, json, static_cast<Ipc::ExitCode>(reply.code));
            return reply.code ? reply.code : rc(Ipc::ExitCode::Error);
        }
        CliOutput::printMessage(reply.message, json);
        return 0;
    }
    if (sub == QStringLiteral("remove")) {
        const bool yes = takeFlag(&args, QStringLiteral("--yes"), QStringLiteral("-y"));
        if (args.size() != 1) {
            CliOutput::printError(QStringLiteral("Usage: khat account remove <id|email> [--yes]"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        const QString target = args.first();
        if (!yes) {
            if (!::isatty(STDIN_FILENO)) {
                CliOutput::printError(
                    QStringLiteral("Refusing to remove '%1' non-interactively without --yes.")
                        .arg(target),
                    json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            QTextStream(stdout) << "Remove account '" << target << "' and its local history? [y/N] "
                                << Qt::flush;
            std::string line;
            if (!std::getline(std::cin, line)
                || (line != "y" && line != "Y" && line != "yes" && line != "YES")) {
                CliOutput::printMessage(QStringLiteral("Cancelled."), json);
                return 0;
            }
        }
        if (!ensureDaemonRunning(socketPath, json, nullptr)) {
            return rc(Ipc::ExitCode::Unavailable);
        }
        Ipc::IpcClient client(socketPath);
        client.setMaxLineBytes(Ipc::kMaxCliResponseBytes);
        QString connectErr;
        if (!client.connectAndSend(
                {Ipc::kProtocolVersion, 1, QStringLiteral("account.remove"),
                 {{QStringLiteral("account"), target}, {QStringLiteral("wait"), true}}},
                3000, &connectErr)) {
            CliOutput::printError(connectErr, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        timeout.start(30000);
        int exitCode = rc(Ipc::ExitCode::Error);
        bool finished = false;
        auto finish = [&](int code) {
            if (!finished) {
                finished = true;
                exitCode = code;
                loop.quit();
            }
        };
        QObject::connect(&timeout, &QTimer::timeout, &loop, [&] {
            client.abort();
            CliOutput::printError(
                QStringLiteral("Timed out waiting for account removal to finish."),
                json, Ipc::ExitCode::Unavailable);
            finish(rc(Ipc::ExitCode::Unavailable));
        });
        QObject::connect(&client, &Ipc::IpcClient::replyReceived, &loop,
                         [&](const Ipc::IpcMessage &msg) {
                             if (msg.ok) {
                                 const QString warning =
                                     msg.data.value(QStringLiteral("warning")).toString();
                                 if (!json && !warning.isEmpty()) {
                                     QTextStream(stderr)
                                         << "warning: " << warning << '\n' << Qt::flush;
                                 }
                                 CliOutput::printMessage(msg.message, json, msg.data);
                                 finish(0);
                             } else {
                                 const auto c = msg.code
                                     ? static_cast<Ipc::ExitCode>(msg.code)
                                     : Ipc::ExitCode::Error;
                                 CliOutput::printError(msg.error, json, c);
                                 finish(rc(c));
                             }
                         });
        QObject::connect(&client, &Ipc::IpcClient::protocolError, &loop,
                         [&](const QString &err) {
                             CliOutput::printError(err, json, Ipc::ExitCode::Error);
                             finish(rc(Ipc::ExitCode::Error));
                         });
        QObject::connect(&client, &Ipc::IpcClient::disconnected, &loop, [&](bool) {
            if (!finished) {
                CliOutput::printError(
                    QStringLiteral("Daemon disconnected during account removal."),
                    json, Ipc::ExitCode::Unavailable);
                finish(rc(Ipc::ExitCode::Unavailable));
            }
        });
        if (!finished) {
            loop.exec();
        }
        return exitCode;
    }
    if (sub == QStringLiteral("enable") || sub == QStringLiteral("disable")) {
        if (args.size() != 1) {
            CliOutput::printError(QStringLiteral("Usage: khat account %1 <id|email>").arg(sub),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        const bool enable = sub == QStringLiteral("enable");
        return applyAccountPatch(paths, socketPath, args.first(),
                                 {{QStringLiteral("enabled"), enable}}, json,
                                 enable ? QStringLiteral("Account enabled.")
                                        : QStringLiteral("Account disabled."));
    }
    if (sub == QStringLiteral("rename")) {
        if (args.size() != 2) {
            CliOutput::printError(QStringLiteral("Usage: khat account rename <id|email> <display-name>"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        return applyAccountPatch(paths, socketPath, args.at(0),
                                 {{QStringLiteral("display_name"), args.at(1)}}, json,
                                 QStringLiteral("Account display name updated."));
    }
    if (sub == QStringLiteral("pubsub")) {
        if (args.isEmpty()) {
            CliOutput::printError(QStringLiteral("Usage: khat account pubsub status|set|clear ..."),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        const QString psub = args.takeFirst();
        if (psub == QStringLiteral("status")) {
            QJsonObject status;
            bool running = false;
            const int code = fetchStatus(paths, socketPath, json, &status, &running);
            if (code != 0) {
                return code;
            }
            const QString filter = args.isEmpty() ? QString() : args.first();
            const QJsonArray accounts = status.value(QStringLiteral("config")).toObject()
                                            .value(QStringLiteral("accounts")).toArray();
            QHash<QString, QJsonObject> states;
            for (const QJsonValue &v : status.value(QStringLiteral("states")).toArray()) {
                const QJsonObject o = v.toObject();
                states.insert(o.value(QStringLiteral("id")).toString(), o);
            }
            QJsonArray outArr;
            for (const QJsonValue &v : accounts) {
                const QJsonObject a = v.toObject();
                const QString id = a.value(QStringLiteral("id")).toString();
                const QString email = a.value(QStringLiteral("email")).toString();
                if (!filter.isEmpty() && id != filter
                    && email.compare(filter, Qt::CaseInsensitive) != 0) {
                    continue;
                }
                const QJsonObject st = states.value(id);
                outArr.append(QJsonObject{
                    {QStringLiteral("id"), id},
                    {QStringLiteral("email"), email},
                    {QStringLiteral("topic"), a.value(QStringLiteral("pubsub_topic")).toString()},
                    {QStringLiteral("subscription"), a.value(QStringLiteral("pubsub_subscription")).toString()},
                    {QStringLiteral("status"), st.value(QStringLiteral("push")).toString()},
                    {QStringLiteral("healthy"), st.value(QStringLiteral("pushHealthy")).toBool()},
                    {QStringLiteral("hasGrant"), st.value(QStringLiteral("hasPubSubGrant")).toBool()},
                });
            }
            if (!filter.isEmpty() && outArr.isEmpty()) {
                CliOutput::printError(QStringLiteral("Account not found: %1").arg(filter),
                                      json, Ipc::ExitCode::Error);
                return rc(Ipc::ExitCode::Error);
            }
            if (json) {
                CliOutput::printJson({{QStringLiteral("daemonRunning"), running},
                                      {QStringLiteral("accounts"), outArr}});
            } else if (outArr.isEmpty()) {
                QTextStream(stdout) << "No accounts configured.\n";
            } else {
                QTextStream out(stdout);
                for (const QJsonValue &v : outArr) {
                    const QJsonObject o = v.toObject();
                    const QString topic = o.value(QStringLiteral("topic")).toString();
                    out << o.value(QStringLiteral("email")).toString() << ": ";
                    if (topic.isEmpty()) {
                        out << "not configured\n";
                    } else {
                        out << topic;
                        const QString subName = o.value(QStringLiteral("subscription")).toString();
                        if (!subName.isEmpty()) {
                            out << " (sub: " << subName << ")";
                        }
                        if (running) {
                            const QString ps = o.value(QStringLiteral("status")).toString();
                            if (!ps.isEmpty()) {
                                out << " — " << ps;
                            }
                        }
                        out << '\n';
                    }
                }
            }
            return 0;
        }
        if (psub == QStringLiteral("set")) {
            QString topic;
            QString subscription;
            QString optErr;
            if (!takeOptionValue(&args, QStringLiteral("--topic"), &topic, &optErr)
                || !takeOptionValue(&args, QStringLiteral("--subscription"), &subscription, &optErr)) {
                CliOutput::printError(optErr, json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            if (args.size() != 1 || topic.isEmpty()) {
                CliOutput::printError(
                    QStringLiteral("Usage: khat account pubsub set <id|email> --topic <topic> [--subscription <sub>]"),
                    json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            QJsonObject patch{{QStringLiteral("pubsub_topic"), topic}};
            if (!subscription.isEmpty()) {
                patch.insert(QStringLiteral("pubsub_subscription"), subscription);
            } else {
                patch.insert(QStringLiteral("pubsub_subscription"), QJsonValue::Null);
            }
            return applyAccountPatch(paths, socketPath, args.first(), patch, json,
                                     QStringLiteral("Pub/Sub settings updated. Reauthorize the account if it lacks Pub/Sub permission."));
        }
        if (psub == QStringLiteral("clear")) {
            if (args.size() != 1) {
                CliOutput::printError(QStringLiteral("Usage: khat account pubsub clear <id|email>"),
                                      json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            return applyAccountPatch(paths, socketPath, args.first(),
                                     {{QStringLiteral("pubsub_topic"), QJsonValue::Null},
                                      {QStringLiteral("pubsub_subscription"), QJsonValue::Null}},
                                     json, QStringLiteral("Pub/Sub settings cleared."));
        }
        CliOutput::printError(QStringLiteral("Unknown pubsub subcommand: %1").arg(psub),
                              json, Ipc::ExitCode::Usage);
        return rc(Ipc::ExitCode::Usage);
    }

    CliOutput::printError(QStringLiteral("Unknown account subcommand: %1").arg(sub),
                          json, Ipc::ExitCode::Usage);
    return rc(Ipc::ExitCode::Usage);
}

int runNotifyCommand(QStringList args, const AppPaths &paths, const QString &socketPath, bool json)
{
    if (args.isEmpty()) {
        CliOutput::printHelp(QStringLiteral("notify"));
        return rc(Ipc::ExitCode::Usage);
    }
    const QString sub = args.takeFirst();
    if (sub == QStringLiteral("show")) {
        QJsonObject status;
        bool running = false;
        const int code = fetchStatus(paths, socketPath, json, &status, &running);
        if (code != 0) {
            return code;
        }
        CliOutput::printNotifications(status.value(QStringLiteral("config")).toObject(), json);
        return 0;
    }
    if (sub == QStringLiteral("enable") || sub == QStringLiteral("disable")) {
        const bool enabled = sub == QStringLiteral("enable");
        return applyConfigPatch(paths, socketPath,
                                {{QStringLiteral("notifications"),
                                  QJsonObject{{QStringLiteral("enabled"), enabled}}}},
                                json,
                                enabled ? QStringLiteral("Desktop notifications enabled.")
                                        : QStringLiteral("Desktop notifications disabled."));
    }
    if (sub == QStringLiteral("preview") || sub == QStringLiteral("updates")
        || sub == QStringLiteral("priority")) {
        if (args.size() != 1) {
            CliOutput::printError(QStringLiteral("Usage: khat notify %1 on|off").arg(sub),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        bool val = false;
        if (!parseBoolValue(args.first(), &val)) {
            CliOutput::printError(QStringLiteral("Expected on/off or true/false."),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        const QString key = sub == QStringLiteral("preview")
            ? QStringLiteral("show_preview")
            : (sub == QStringLiteral("updates") ? QStringLiteral("include_updates")
                                                : QStringLiteral("priority_alerts"));
        return applyConfigPatch(paths, socketPath,
                                {{QStringLiteral("notifications"), QJsonObject{{key, val}}}},
                                json,
                                QStringLiteral("Updated %1 to %2.")
                                    .arg(sub, val ? QStringLiteral("on") : QStringLiteral("off")));
    }
    if (sub == QStringLiteral("interval")) {
        if (args.size() != 1) {
            CliOutput::printError(QStringLiteral("Usage: khat notify interval <5..1440>"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        bool ok = false;
        const int minutes = args.first().toInt(&ok);
        if (!ok || minutes < kMinPollIntervalMinutes || minutes > kMaxPollIntervalMinutes) {
            CliOutput::printError(
                QStringLiteral("Interval must be an integer between %1 and %2 minutes.")
                    .arg(kMinPollIntervalMinutes)
                    .arg(kMaxPollIntervalMinutes),
                json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        return applyConfigPatch(paths, socketPath,
                                {{QStringLiteral("notifications"),
                                  QJsonObject{{QStringLiteral("poll_interval_minutes"), minutes}}}},
                                json,
                                QStringLiteral("Check interval set to %1.")
                                    .arg(CliOutput::formatInterval(minutes)));
    }
    if (sub == QStringLiteral("test")) {
        return runNotifyTest(socketPath, json);
    }
    CliOutput::printError(QStringLiteral("Unknown notify subcommand: %1").arg(sub),
                          json, Ipc::ExitCode::Usage);
    return rc(Ipc::ExitCode::Usage);
}

int runConfigCommand(QStringList args, const AppPaths &paths, const QString &socketPath, bool json)
{
    if (args.isEmpty()) {
        CliOutput::printHelp(QStringLiteral("config"));
        return rc(Ipc::ExitCode::Usage);
    }
    const QString sub = args.takeFirst();
    if (sub == QStringLiteral("path")) {
        if (json) {
            CliOutput::printJson({
                {QStringLiteral("configFile"), paths.configFile},
                {QStringLiteral("oauthClientFile"), paths.oauthClientFile},
                {QStringLiteral("stateFile"), paths.stateFile},
                {QStringLiteral("runtimeDir"), paths.runtimeDir},
                {QStringLiteral("socketPath"), socketPath},
            });
        } else {
            QTextStream(stdout)
                << "config:       " << paths.configFile << '\n'
                << "oauth-client: " << paths.oauthClientFile << '\n'
                << "state:        " << paths.stateFile << '\n'
                << "runtime:      " << paths.runtimeDir << '\n'
                << "socket:       " << socketPath << '\n';
        }
        return 0;
    }
    if (sub == QStringLiteral("validate")) {
        return runValidateConfig(paths, socketPath, json);
    }
    if (sub == QStringLiteral("show")) {
        ConfigStore store(paths.configFile);
        QString err;
        if (!store.load(&err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::ConfigError);
            return rc(Ipc::ExitCode::ConfigError);
        }
        CliOutput::printConfig(appConfigToJson(store.config()), paths.configFile, json);
        return 0;
    }
    if (sub == QStringLiteral("get")) {
        if (args.size() != 1) {
            CliOutput::printError(QStringLiteral("Usage: khat config get <key>"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        ConfigStore store(paths.configFile);
        QString err;
        if (!store.load(&err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::ConfigError);
            return rc(Ipc::ExitCode::ConfigError);
        }
        const QString key = args.first();
        const QJsonObject root = appConfigToJson(store.config());
        QJsonValue val = QJsonValue::Undefined;
        if (root.contains(key)) {
            val = root.value(key);
        } else if (key.startsWith(QStringLiteral("notifications."))) {
            const QString child = key.mid(QStringLiteral("notifications.").size());
            const QJsonObject n = root.value(QStringLiteral("notifications")).toObject();
            if (n.contains(child)) {
                val = n.value(child);
            } else if (child == QStringLiteral("priority_alerts")) {
                val = false;
            }
        }
        if (val.isUndefined()) {
            CliOutput::printError(QStringLiteral("Unknown configuration key: %1").arg(key),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        if (json) {
            CliOutput::printJson({{QStringLiteral("key"), key}, {QStringLiteral("value"), val}});
        } else if (val.isBool()) {
            QTextStream(stdout) << (val.toBool() ? "true" : "false") << '\n';
        } else if (val.isDouble()) {
            QTextStream(stdout) << val.toInt() << '\n';
        } else if (val.isString()) {
            QTextStream(stdout) << val.toString() << '\n';
        } else {
            QTextStream(stdout) << QJsonDocument(QJsonObject{{key, val}}).toJson(QJsonDocument::Indented);
        }
        return 0;
    }
    if (sub == QStringLiteral("set")) {
        if (args.size() != 2) {
            CliOutput::printError(QStringLiteral("Usage: khat config set <key> <value>"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        const QString key = args.at(0);
        const QString raw = args.at(1);
        if (key == QStringLiteral("run_in_background")) {
            bool b = false;
            if (!parseBoolValue(raw, &b)) {
                CliOutput::printError(QStringLiteral("run_in_background requires true/false or on/off."),
                                      json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            return applyConfigPatch(paths, socketPath, {{key, b}}, json,
                                    QStringLiteral("Set %1 to %2.").arg(key, b ? "true" : "false"));
        }
        if (key == QStringLiteral("notifications.enabled")
            || key == QStringLiteral("notifications.show_preview")
            || key == QStringLiteral("notifications.include_updates")
            || key == QStringLiteral("notifications.priority_alerts")) {
            bool b = false;
            if (!parseBoolValue(raw, &b)) {
                CliOutput::printError(QStringLiteral("%1 requires true/false or on/off.").arg(key),
                                      json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            const QString child = key.mid(QStringLiteral("notifications.").size());
            return applyConfigPatch(paths, socketPath,
                                    {{QStringLiteral("notifications"), QJsonObject{{child, b}}}},
                                    json,
                                    QStringLiteral("Set %1 to %2.").arg(key, b ? "true" : "false"));
        }
        if (key == QStringLiteral("notifications.poll_interval_minutes")) {
            bool ok = false;
            const int minutes = raw.toInt(&ok);
            if (!ok || minutes < kMinPollIntervalMinutes || minutes > kMaxPollIntervalMinutes) {
                CliOutput::printError(
                    QStringLiteral("notifications.poll_interval_minutes must be between %1 and %2.")
                        .arg(kMinPollIntervalMinutes)
                        .arg(kMaxPollIntervalMinutes),
                    json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            return applyConfigPatch(paths, socketPath,
                                    {{QStringLiteral("notifications"),
                                      QJsonObject{{QStringLiteral("poll_interval_minutes"), minutes}}}},
                                    json,
                                    QStringLiteral("Set %1 to %2.").arg(key).arg(minutes));
        }
        CliOutput::printError(QStringLiteral("Unsupported configuration key: %1").arg(key),
                              json, Ipc::ExitCode::Usage);
        return rc(Ipc::ExitCode::Usage);
    }

    CliOutput::printError(QStringLiteral("Unknown config subcommand: %1").arg(sub),
                          json, Ipc::ExitCode::Usage);
    return rc(Ipc::ExitCode::Usage);
}

int runOAuthCommand(QStringList args, const AppPaths &paths, const QString &socketPath, bool json)
{
    if (args.isEmpty() || args.first() != QStringLiteral("status")) {
        CliOutput::printError(QStringLiteral("Usage: khat oauth status [--json]"),
                              json, Ipc::ExitCode::Usage);
        return rc(Ipc::ExitCode::Usage);
    }
    if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        Ipc::IpcClient client(socketPath);
        client.setMaxLineBytes(Ipc::kMaxCliStatusResponseBytes);
        Ipc::IpcMessage reply;
        QString err;
        if (!client.sendRequest({Ipc::kProtocolVersion, 1, QStringLiteral("oauth.status"), {}},
                                &reply, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (!reply.ok) {
            CliOutput::printError(reply.error, json, static_cast<Ipc::ExitCode>(reply.code));
            return reply.code ? reply.code : rc(Ipc::ExitCode::Error);
        }
        CliOutput::printOAuthStatus(reply.data, true, json);
        return 0;
    }

    // Read-only offline diagnostics via khatd --validate-config --json.
    QJsonObject payload;
    const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
    if (!daemonExe.isEmpty()) {
        QProcess proc;
        proc.start(daemonExe, {QStringLiteral("--validate-config"), QStringLiteral("--json")});
        if (proc.waitForFinished(5000)) {
            const QJsonDocument doc = QJsonDocument::fromJson(proc.readAllStandardOutput());
            if (doc.isObject()) {
                payload.insert(QStringLiteral("client"),
                               doc.object().value(QStringLiteral("oauthClient")).toObject());
            }
        }
    }
    ConfigStore store(paths.configFile);
    QString err;
    if (store.load(&err)) {
        QJsonArray accounts;
        for (const AccountConfig &a : store.config().accounts) {
            accounts.append(QJsonObject{
                {QStringLiteral("id"), a.id},
                {QStringLiteral("email"), a.email},
                {QStringLiteral("enabled"), a.enabled},
                {QStringLiteral("authorized"), QJsonValue::Null},
                {QStringLiteral("pubsubConfigured"), !a.pubsubTopic.isEmpty()},
            });
        }
        payload.insert(QStringLiteral("accounts"), accounts);
    }
    CliOutput::printOAuthStatus(payload, false, json);
    return 0;
}

int runServiceCommand(QStringList args, const AppPaths &paths, const QString &socketPath, bool json)
{
    if (args.isEmpty()) {
        CliOutput::printHelp(QStringLiteral("service"));
        return rc(Ipc::ExitCode::Usage);
    }
    const QString sub = args.takeFirst();
    if (sub == QStringLiteral("status")) {
        QJsonObject status;
        bool running = false;
        const int code = fetchStatus(paths, socketPath, json, &status, &running);
        if (code != 0) {
            return code;
        }
        CliOutput::printStatus(status, running, json);
        return 0;
    }
    if (sub == QStringLiteral("start")) {
        if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
            CliOutput::printMessage(QStringLiteral("khatd is already running."), json);
            return 0;
        }
        ServiceControl sc;
        const ServiceStatus st = sc.status();
        const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
        const QString selfExe = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        if (st.systemdAvailable && st.unitInstalled && st.enabled
            && sc.ownsUnit(st, daemonExe, selfExe)) {
            QString err;
            if (sc.start(&err)) {
                CliOutput::printMessage(QStringLiteral("Started khat.service."), json);
                return 0;
            }
        }
        QString err;
        if (!ensureDaemonRunning(socketPath, json, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        CliOutput::printMessage(QStringLiteral("khatd started."), json);
        return 0;
    }
    if (sub == QStringLiteral("stop") || sub == QStringLiteral("quit")) {
        ServiceControl sc;
        const ServiceStatus st = sc.status();
        const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
        const QString selfExe = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        if (st.active && st.unitInstalled && !sc.ownsUnit(st, daemonExe, selfExe)) {
            CliOutput::printError(QStringLiteral("Another installation owns the active khat.service."),
                                  json, Ipc::ExitCode::Busy);
            return rc(Ipc::ExitCode::Busy);
        }
        if (st.active && st.unitInstalled) {
            sc.stop();
        }
        return stopDaemonProcesses(paths, false, json);
    }
    if (sub == QStringLiteral("restart")) {
        ServiceControl sc;
        const ServiceStatus st = sc.status();
        const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
        const QString selfExe = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        if (st.systemdAvailable && st.unitInstalled && st.active) {
            if (!sc.ownsUnit(st, daemonExe, selfExe)) {
                CliOutput::printError(QStringLiteral("Another installation owns the active khat.service."),
                                      json, Ipc::ExitCode::Busy);
                return rc(Ipc::ExitCode::Busy);
            }
            QString err;
            if (sc.restart(&err)) {
                CliOutput::printMessage(QStringLiteral("Restarted khat.service."), json);
                return 0;
            }
            CliOutput::printError(
                err.isEmpty() ? QStringLiteral("Failed to restart khat.service.") : err,
                json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        const int stopped = stopDaemonProcesses(paths, true, json);
        if (stopped != 0)
            return stopped;
        QString err;
        if (!ensureDaemonRunning(socketPath, json, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        CliOutput::printMessage(QStringLiteral("khatd restarted."), json);
        return 0;
    }
    if (sub == QStringLiteral("pause") || sub == QStringLiteral("resume")) {
        if (!Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
            CliOutput::printError(QStringLiteral("khatd is not running."),
                                  json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        Ipc::IpcClient client(socketPath);
        Ipc::IpcMessage reply;
        QString err;
        const QString cmd = sub == QStringLiteral("pause")
            ? QStringLiteral("service.pause")
            : QStringLiteral("service.resume");
        if (!client.sendRequest({Ipc::kProtocolVersion, 1, cmd, {}}, &reply, &err)) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (!reply.ok) {
            CliOutput::printError(reply.error, json, static_cast<Ipc::ExitCode>(reply.code));
            return reply.code ? reply.code : rc(Ipc::ExitCode::Error);
        }
        CliOutput::printMessage(reply.message, json);
        return 0;
    }
    if (sub == QStringLiteral("background")) {
        if (args.size() != 1) {
            CliOutput::printError(QStringLiteral("Usage: khat service background on|off"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        bool enabled = false;
        if (!parseBoolValue(args.first(), &enabled)) {
            CliOutput::printError(QStringLiteral("Expected on/off or true/false."),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        return applyConfigPatch(paths, socketPath,
                                {{QStringLiteral("run_in_background"), enabled}}, json,
                                enabled ? QStringLiteral("Run in background enabled.")
                                        : QStringLiteral("Run in background disabled."));
    }
    if (sub == QStringLiteral("autostart")) {
        const QString action = args.isEmpty() ? QStringLiteral("status") : args.first();
        if (action != QStringLiteral("status") && action != QStringLiteral("enable")
            && action != QStringLiteral("disable")) {
            CliOutput::printError(QStringLiteral("Usage: khat service autostart status|enable|disable"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
            Ipc::IpcClient client(socketPath);
            Ipc::IpcMessage reply;
            QString err;
            if (!client.sendRequest({Ipc::kProtocolVersion, 1, QStringLiteral("service.autostart"),
                                     {{QStringLiteral("action"), action}}},
                                    &reply, &err, 12000)) {
                CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
                return rc(Ipc::ExitCode::Unavailable);
            }
            if (!reply.ok) {
                const auto c = reply.code ? static_cast<Ipc::ExitCode>(reply.code)
                                          : Ipc::ExitCode::Unavailable;
                CliOutput::printError(reply.error, json, c);
                return rc(c);
            }
            if (action == QStringLiteral("status")) {
                CliOutput::printAutostart(reply.data, json);
            } else {
                CliOutput::printMessage(reply.message, json, reply.data);
            }
            return 0;
        }
        ServiceControl sc;
        const ServiceStatus before = sc.status();
        const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
        const QString selfExe = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        if (action != QStringLiteral("status") && before.unitInstalled
            && !sc.ownsUnit(before, daemonExe, selfExe)) {
            const QString owner = before.fragmentPath.isEmpty()
                ? ServiceControl::parseExecStartExecutable(before.execStart)
                : before.fragmentPath;
            CliOutput::printError(
                QStringLiteral(
                    "Refusing to modify khat.service because it belongs to another installation (%1).")
                    .arg(owner.isEmpty() ? QStringLiteral("unknown") : owner),
                json, Ipc::ExitCode::Busy);
            return rc(Ipc::ExitCode::Busy);
        }
        QString err;
        bool ok = true;
        if (action == QStringLiteral("enable")) {
            ok = sc.enable(&err);
        } else if (action == QStringLiteral("disable")) {
            ok = sc.disable(&err);
        }
        const QJsonObject data = autostartToJson(sc.status());
        if (!ok) {
            CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        if (action == QStringLiteral("status")) {
            CliOutput::printAutostart(data, json);
        } else {
            CliOutput::printMessage(action == QStringLiteral("enable")
                                        ? QStringLiteral("Start at login enabled.")
                                        : QStringLiteral("Start at login disabled."),
                                    json, data);
        }
        return 0;
    }
    if (sub == QStringLiteral("logs")) {
        const QString journalctl = QStandardPaths::findExecutable(QStringLiteral("journalctl"));
        if (journalctl.isEmpty()) {
            CliOutput::printError(QStringLiteral("journalctl is not available."),
                                  json, Ipc::ExitCode::Unavailable);
            return rc(Ipc::ExitCode::Unavailable);
        }
        const bool follow = takeFlag(&args, QStringLiteral("-f"), QStringLiteral("--follow"));
        QString lines = QStringLiteral("50");
        QString optErr;
        if (!takeOptionValue(&args, QStringLiteral("-n"), &lines, &optErr, QStringLiteral("--lines"))) {
            CliOutput::printError(optErr, json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        QByteArray bin = QFile::encodeName(journalctl);
        QByteArray unit = QByteArrayLiteral("khat.service");
        QByteArray nFlag = lines.toLocal8Bit();
        QVector<QByteArray> storage{bin, "--user", "-u", unit, "-n", nFlag};
        if (follow) {
            storage.append("-f");
        }
        QVector<char *> argv;
        for (QByteArray &s : storage) {
            argv.append(s.data());
        }
        argv.append(nullptr);
        ::execv(bin.constData(), argv.data());
        CliOutput::printError(QStringLiteral("Failed to execute journalctl."),
                              json, Ipc::ExitCode::Unavailable);
        return rc(Ipc::ExitCode::Unavailable);
    }

    CliOutput::printError(QStringLiteral("Unknown service subcommand: %1").arg(sub),
                          json, Ipc::ExitCode::Usage);
    return rc(Ipc::ExitCode::Usage);
}

} // namespace

int runForegroundDaemon(const QString &daemonExe)
{
    if (daemonExe.isEmpty()) {
        CliOutput::printError(QStringLiteral("Cannot find the khatd background service binary."),
                              false, Ipc::ExitCode::Unavailable);
        return rc(Ipc::ExitCode::Unavailable);
    }
    const QByteArray exePath = QFile::encodeName(daemonExe);
    QByteArray exeName = QFileInfo(daemonExe).fileName().toLocal8Bit();
    char *const arguments[] = {exeName.data(), const_cast<char *>("--foreground"), nullptr};
    ::execv(exePath.constData(), arguments);
    CliOutput::printError(QStringLiteral("Failed to execute khatd."),
                          false, Ipc::ExitCode::Unavailable);
    return rc(Ipc::ExitCode::Unavailable);
}

int stopDaemonProcesses(const AppPaths &paths, bool quiet, bool json)
{
    // Multiple XDG profiles can use the same binary. Only signal the original
    // lock owner, and recheck its identity before escalating after a timeout.
    const QString lock = paths.runtimeDir + QStringLiteral("/instance.lock");
    const QString socket = Ipc::instanceSocketPath(paths.runtimeDir);
    const pid_t pid = ProcessMatch::readLockFilePid(lock);
    const QString daemon = DaemonLauncher::resolveDaemonExecutable();
    const QString legacy = QCoreApplication::applicationFilePath();
    const auto isOwner = [&] {
        return pid > 1 && pid != ::getpid() && ProcessMatch::readLockFilePid(lock) == pid
            && (ProcessMatch::pidMatchesExecutables(pid, {daemon})
                || (ProcessMatch::pidMatchesExecutables(pid, {legacy})
                    && ProcessMatch::findLegacyDaemons(legacy).contains(pid)));
    };
    if (!isOwner()) {
        if (QFileInfo::exists(socket)) {
            CliOutput::printError(QStringLiteral("Cannot verify the daemon owning this runtime."),
                                  json, Ipc::ExitCode::Busy);
            return rc(Ipc::ExitCode::Busy);
        }
        if (!quiet)
            CliOutput::printMessage(QStringLiteral("khat is not running."), json);
        return 0;
    }

    const auto waitForExit = [&](int timeout) {
        const QDeadlineTimer deadline(timeout);
        while (isOwner() && !deadline.hasExpired())
            QThread::msleep(50);
    };
    Ipc::IpcClient client(socket);
    if (QFileInfo::exists(socket)
        && client.sendLegacyCommand(QStringLiteral("quit"), nullptr, nullptr, 3000))
        waitForExit(3000);
    if (isOwner()) {
        ::kill(pid, SIGTERM);
        waitForExit(3000);
    }
    const bool forced = isOwner();
    if (forced) {
        ::kill(pid, SIGKILL);
        waitForExit(2000);
    }
    if (isOwner()) {
        CliOutput::printError(QStringLiteral("khatd did not stop."), json, Ipc::ExitCode::Error);
        return rc(Ipc::ExitCode::Error);
    }
    if (!quiet) {
        QJsonObject extra;
        if (forced)
            extra.insert(QStringLiteral("forceKilled"), 1);
        CliOutput::printMessage(forced ? QStringLiteral("khat stopped (force-killed 1 process).")
                                       : QStringLiteral("khat stopped."), json, extra);
    }
    return 0;
}

int runSubcommand(const QStringList &rawArgs, const AppPaths &paths)
{
    QStringList args = rawArgs;
    const bool json = takeFlag(&args, QStringLiteral("--json"));
    if (args.isEmpty()) {
        CliOutput::printHelp();
        return rc(Ipc::ExitCode::Usage);
    }

    const QString cmd = args.takeFirst();
    const QString socketPath = Ipc::instanceSocketPath(paths.runtimeDir);

    if (cmd == QStringLiteral("help")) {
        CliOutput::printHelp(args.isEmpty() ? QString() : args.first());
        return 0;
    }
    if (cmd == QStringLiteral("version")) {
        CliOutput::printVersion(json);
        return 0;
    }
    if (cmd == QStringLiteral("status")) {
        QJsonObject status;
        bool running = false;
        const int code = fetchStatus(paths, socketPath, json, &status, &running);
        if (code != 0) {
            return code;
        }
        CliOutput::printStatus(status, running, json);
        return 0;
    }
    if (cmd == QStringLiteral("check")) {
        QString account;
        QString optErr;
        if (!takeOptionValue(&args, QStringLiteral("--account"), &account, &optErr)) {
            CliOutput::printError(optErr, json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        if (!args.isEmpty()) {
            CliOutput::printError(QStringLiteral("Usage: khat check [--account <id|email>] [--json]"),
                                  json, Ipc::ExitCode::Usage);
            return rc(Ipc::ExitCode::Usage);
        }
        return runCheck(socketPath, account, json);
    }
    if (cmd == QStringLiteral("account")) {
        return runAccountCommand(args, paths, socketPath, json);
    }
    if (cmd == QStringLiteral("notify")) {
        return runNotifyCommand(args, paths, socketPath, json);
    }
    if (cmd == QStringLiteral("config")) {
        return runConfigCommand(args, paths, socketPath, json);
    }
    if (cmd == QStringLiteral("oauth")) {
        return runOAuthCommand(args, paths, socketPath, json);
    }
    if (cmd == QStringLiteral("service")) {
        return runServiceCommand(args, paths, socketPath, json);
    }
    if (cmd == QStringLiteral("pubsub")) {
        const QString sub = args.isEmpty() ? QStringLiteral("status") : args.takeFirst();
        if (sub == QStringLiteral("pause") || sub == QStringLiteral("resume")) {
            if (!Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
                return applyConfigPatch(
                    paths, socketPath,
                    {{QStringLiteral("pubsub"),
                      QJsonObject{{QStringLiteral("enabled"), sub == QStringLiteral("resume")}}}},
                    json,
                    sub == QStringLiteral("pause") ? QStringLiteral("Pub/Sub paused.")
                                                   : QStringLiteral("Pub/Sub resumed."));
            }
            Ipc::IpcClient client(socketPath);
            Ipc::IpcMessage reply;
            QString err;
            const QString ipcCmd = sub == QStringLiteral("pause")
                ? QStringLiteral("pubsub.pause")
                : QStringLiteral("pubsub.resume");
            if (!client.sendRequest({Ipc::kProtocolVersion, 1, ipcCmd, {}}, &reply, &err)) {
                CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
                return rc(Ipc::ExitCode::Unavailable);
            }
            if (!reply.ok) {
                CliOutput::printError(reply.error, json, static_cast<Ipc::ExitCode>(reply.code));
                return reply.code ? reply.code : rc(Ipc::ExitCode::Error);
            }
            CliOutput::printMessage(reply.message, json);
            return 0;
        }
        if (sub == QStringLiteral("mode")) {
            if (args.size() != 1) {
                CliOutput::printError(QStringLiteral("Usage: khat pubsub mode auto|relay|byok|off"),
                                      json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            PubSubMode mode;
            if (!pubSubModeFromString(args.first(), &mode)) {
                CliOutput::printError(QStringLiteral("Mode must be auto, relay, byok, or off."),
                                      json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            return applyConfigPatch(
                paths, socketPath,
                {{QStringLiteral("pubsub"),
                  QJsonObject{{QStringLiteral("mode"), pubSubModeToString(mode)}}}},
                json, QStringLiteral("Pub/Sub mode set to %1.").arg(pubSubModeToString(mode)));
        }
        if (sub == QStringLiteral("project")) {
            if (args.size() != 1) {
                CliOutput::printError(QStringLiteral("Usage: khat pubsub project <gcp-project-id|clear>"),
                                      json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            const QString val = (args.first() == QLatin1String("clear")) ? QString() : args.first().trimmed();
            return applyConfigPatch(
                paths, socketPath,
                {{QStringLiteral("pubsub"), QJsonObject{{QStringLiteral("project_id"), val}}}},
                json, val.isEmpty() ? QStringLiteral("Default Pub/Sub project cleared.")
                                    : QStringLiteral("Default Pub/Sub project set to %1.").arg(val));
        }
        if (sub == QStringLiteral("relay")) {
            if (args.size() != 1) {
                CliOutput::printError(QStringLiteral("Usage: khat pubsub relay <https-url|clear>"),
                                      json, Ipc::ExitCode::Usage);
                return rc(Ipc::ExitCode::Usage);
            }
            const QString val = (args.first() == QLatin1String("clear")) ? QString() : args.first().trimmed();
            return applyConfigPatch(
                paths, socketPath,
                {{QStringLiteral("pubsub"), QJsonObject{{QStringLiteral("relay_url"), val}}}},
                json, val.isEmpty() ? QStringLiteral("Pub/Sub relay URL cleared.")
                                    : QStringLiteral("Pub/Sub relay URL set to %1.").arg(val));
        }
        if (sub == QStringLiteral("status")) {
            QJsonObject status;
            bool running = false;
            const int code = fetchStatus(paths, socketPath, json, &status, &running);
            if (code != 0) {
                return code;
            }
            if (json) {
                status.insert(QStringLiteral("daemonRunning"), running);
                CliOutput::printJson(status);
            } else {
                const QJsonObject cfg = status.value(QStringLiteral("config")).toObject();
                const QJsonObject ps = cfg.value(QStringLiteral("pubsub")).toObject();
                const bool enabled = ps.value(QStringLiteral("enabled")).toBool(true);
                const QString mode = ps.value(QStringLiteral("mode")).toString(QStringLiteral("auto"));
                const QString proj = status.value(QStringLiteral("defaultPubSubProject"))
                                         .toString(ps.value(QStringLiteral("project_id")).toString());
                const bool relayCfg = status.value(QStringLiteral("defaultRelayConfigured")).toBool()
                    || !ps.value(QStringLiteral("relay_url")).toString().isEmpty();
                QTextStream out(stdout);
                out << "Pub/Sub: " << (enabled ? "enabled" : "paused")
                    << " (mode: " << mode << ")\n";
                out << "Relay: " << (relayCfg ? "configured" : "not configured") << '\n';
                out << "Default project: " << (proj.isEmpty() ? QStringLiteral("none") : proj) << '\n';
                if (running) {
                    const QString push = status.value(QStringLiteral("push")).toString();
                    if (!push.isEmpty()) {
                        out << "Status: " << push << '\n';
                    }
                }
            }
            return 0;
        }
        CliOutput::printError(QStringLiteral("Usage: khat pubsub status|pause|resume|mode|project|relay"),
                              json, Ipc::ExitCode::Usage);
        return rc(Ipc::ExitCode::Usage);
    }
    if (cmd == QStringLiteral("settings")) {
        const QString sub = args.isEmpty() ? QStringLiteral("open") : args.first();
        if (sub == QStringLiteral("close")) {
            if (!QFileInfo::exists(socketPath)) {
                return 0;
            }
            Ipc::IpcClient client(socketPath);
            QString err;
            if (!client.sendLegacyCommand(QStringLiteral("close-settings"), nullptr, &err)) {
                CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
                return rc(Ipc::ExitCode::Unavailable);
            }
            CliOutput::printMessage(QStringLiteral("Settings closed."), json);
            return 0;
        }
        if (sub == QStringLiteral("open")) {
            if (KHAT_HAS_GUI == 0) {
                CliOutput::printError(
                    QStringLiteral("GUI frontend (khat-settings) is not installed. "
                                   "Re-run install.sh --both (or --gui) to install it."),
                    json, Ipc::ExitCode::NotInstalled);
                return rc(Ipc::ExitCode::NotInstalled);
            }
            if (!ensureDaemonRunning(socketPath, json, nullptr)) {
                return rc(Ipc::ExitCode::Unavailable);
            }
            Ipc::IpcClient client(socketPath);
            QString resp;
            QString err;
            if (!client.sendLegacyCommand(QStringLiteral("show-settings"), &resp, &err)) {
                CliOutput::printError(err, json, Ipc::ExitCode::Unavailable);
                return rc(Ipc::ExitCode::Unavailable);
            }
            CliOutput::printMessage(resp, json);
            return 0;
        }
        CliOutput::printError(QStringLiteral("Usage: khat settings open|close"),
                              json, Ipc::ExitCode::Usage);
        return rc(Ipc::ExitCode::Usage);
    }
    if (cmd == QStringLiteral("privacy")) {
        const bool openBrowser = takeFlag(&args, QStringLiteral("--open"));
        CliOutput::printPrivacy(json);
        if (openBrowser) {
            const QString xdg = QStandardPaths::findExecutable(QStringLiteral("xdg-open"));
            if (!xdg.isEmpty()) {
                QProcess::startDetached(xdg, {QString::fromLatin1(Ipc::kPrivacyPolicyUrl)});
            } else {
                CliOutput::printError(QStringLiteral("xdg-open is not available."),
                                      json, Ipc::ExitCode::Unavailable);
                return rc(Ipc::ExitCode::Unavailable);
            }
        }
        return 0;
    }

    CliOutput::printError(QStringLiteral("Unknown command '%1'. Run 'khat help' for usage.").arg(cmd),
                          json, Ipc::ExitCode::Usage);
    return rc(Ipc::ExitCode::Usage);
}

} // namespace CliCommands
