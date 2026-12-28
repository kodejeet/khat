#include "daemon/DaemonCommandRouter.h"

#include "app/AppController.h"
#include "app/UiSession.h"
#include "config/ConfigStore.h"
#include "state/StateDatabase.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonArray>
#include <QLocalSocket>
#include <QTimer>

#include <utility>

namespace {
constexpr qint64 kAutostartCacheTtlMs = 5000;

bool sameServiceStatus(const ServiceStatus &a, const ServiceStatus &b)
{
    return a.systemdAvailable == b.systemdAvailable
        && a.unitInstalled == b.unitInstalled
        && a.enabled == b.enabled
        && a.active == b.active
        && a.fragmentPath == b.fragmentPath
        && a.execStart == b.execStart
        && a.error == b.error;
}
} // namespace

DaemonCommandRouter::DaemonCommandRouter(AppController *controller,
                                         UiSession *uiSession,
                                         ServiceControl *serviceControl,
                                         QuitHandler quitHandler,
                                         QObject *parent)
    : QObject(parent)
    , m_controller(controller)
    , m_uiSession(uiSession)
    , m_serviceControl(serviceControl)
    , m_quitHandler(std::move(quitHandler))
    , m_expectedDaemonExe(QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath())
{
    wireControllerSignals();
    if (m_serviceControl) {
        refreshAutostartCache(true);
    }
}

void DaemonCommandRouter::setOwnershipPaths(const QString &daemonExe,
                                            const QString &legacyCliExe)
{
    m_expectedDaemonExe = daemonExe;
    m_expectedLegacyCliExe = legacyCliExe;
}

bool DaemonCommandRouter::isOwnedUnit(const ServiceStatus &status) const
{
    return !status.unitInstalled || (m_serviceControl && m_serviceControl->ownsUnit(
        status, m_expectedDaemonExe, m_expectedLegacyCliExe));
}

void DaemonCommandRouter::wireControllerSignals()
{
    if (!m_controller) {
        return;
    }
    connect(m_controller, &AppController::authorizationUrlReady, this,
            [this](const QUrl &url) {
                sendAuthStreamEvent(QStringLiteral("url"),
                                    {{QStringLiteral("url"), url.toString(QUrl::FullyEncoded)}});
            });
    connect(m_controller, &AppController::authorizationBrowserFailed, this,
            [this](const QUrl &url, const QString &error) {
                sendAuthStreamEvent(
                    QStringLiteral("progress"),
                    {{QStringLiteral("message"), error},
                     {QStringLiteral("url"), url.toString(QUrl::FullyEncoded)},
                     {QStringLiteral("browserLaunchFailed"), true}});
            });
    connect(m_controller, &AppController::authorizationFinished, this,
            [this](const QString &accountId, const QString &email, bool newAccount) {
                finishAuthStream(
                    true, static_cast<int>(Ipc::ExitCode::Ok),
                    {{QStringLiteral("id"), accountId},
                     {QStringLiteral("email"), email},
                     {QStringLiteral("new"), newAccount}},
                    newAccount ? QStringLiteral("Added %1.").arg(email)
                               : QStringLiteral("Reauthorized %1.").arg(email),
                    QString());
            });
    connect(m_controller, &AppController::authorizationFailed, this,
            [this](const QString &error) {
                Ipc::ExitCode exitCode = Ipc::ExitCode::AuthRequired;
                if (error.contains(QStringLiteral("cancelled"), Qt::CaseInsensitive)) {
                    exitCode = Ipc::ExitCode::Interrupted;
                } else if (error.contains(QStringLiteral("could not be saved"),
                                          Qt::CaseInsensitive)) {
                    exitCode = Ipc::ExitCode::ConfigError;
                }
                finishAuthStream(false, static_cast<int>(exitCode), {}, QString(), error);
            });
    connect(m_controller, &AppController::accountRemoved, this,
            [this](const QString &accountId) {
                m_cachedSeenCounts.remove(accountId);
            });
    connect(m_controller, &AppController::syncBatchFinished, this, [this] {
        // Invalidate seen counts after syncs so the next explicit status call
        // refreshes them without querying COUNT(*) on every timer tick.
        m_cachedSeenCounts.clear();
    });
}

void DaemonCommandRouter::updateAutostartCache(const ServiceStatus &status)
{
    const bool changed = !m_autostartCacheValid || !sameServiceStatus(m_cachedAutostart, status);
    m_cachedAutostart = status;
    m_autostartCacheValid = true;
    m_autostartLastRefreshMs = QDateTime::currentMSecsSinceEpoch();
    if (changed && m_uiSession) {
        m_uiSession->schedulePublish();
    }
}

void DaemonCommandRouter::refreshAutostartCache(bool force)
{
    if (!m_serviceControl) {
        m_cachedAutostart = ServiceStatus{};
        m_autostartCacheValid = true;
        m_autostartLastRefreshMs = QDateTime::currentMSecsSinceEpoch();
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_autostartRefreshInFlight) {
        return;
    }
    if (!force && m_autostartCacheValid
        && (now - m_autostartLastRefreshMs) < kAutostartCacheTtlMs) {
        return;
    }
    m_autostartRefreshInFlight = true;
    m_serviceControl->statusAsync(this, [this](ServiceStatus status) {
        m_autostartRefreshInFlight = false;
        updateAutostartCache(status);
    });
}

void DaemonCommandRouter::applyAutostartActionAsync(
    bool enable,
    std::function<void(bool ok, int code, const QJsonObject &data,
                       const QString &message, const QString &error)> callback)
{
    if (!m_serviceControl) {
        if (callback) {
            callback(false, static_cast<int>(Ipc::ExitCode::Unavailable), {}, {},
                     QStringLiteral("Service control is unavailable."));
        }
        return;
    }
    m_serviceControl->statusAsync(this, [this, enable, callback = std::move(callback)](
                                            ServiceStatus current) mutable {
        updateAutostartCache(current);
        if (!current.systemdAvailable) {
            const QString err = current.error.isEmpty()
                ? QStringLiteral("systemd user services are not available on this system.")
                : current.error;
            if (callback) {
                callback(false, static_cast<int>(Ipc::ExitCode::Unavailable), autostartJson(),
                         {}, err);
            }
            return;
        }
        if (!isOwnedUnit(current)) {
            const QString owner = current.fragmentPath.isEmpty()
                ? ServiceControl::parseExecStartExecutable(current.execStart)
                : current.fragmentPath;
            const QString err = QStringLiteral(
                "Refusing to modify khat.service because it belongs to another installation (%1).")
                                    .arg(owner.isEmpty() ? QStringLiteral("unknown") : owner);
            m_cachedAutostart.error = err;
            if (m_uiSession) {
                m_uiSession->schedulePublish();
            }
            if (callback) {
                callback(false, static_cast<int>(Ipc::ExitCode::Busy), autostartJson(), {}, err);
            }
            return;
        }
        m_serviceControl->setEnabledAsync(
            enable, this,
            [this, enable, callback = std::move(callback)](bool ok, const QString &err) mutable {
                m_serviceControl->statusAsync(
                    this,
                    [this, enable, ok, err, callback = std::move(callback)](
                        ServiceStatus refreshed) mutable {
                        if (!ok && refreshed.error.isEmpty()) {
                            refreshed.error = err;
                        }
                        updateAutostartCache(refreshed);
                        if (callback) {
                            callback(ok,
                                     static_cast<int>(ok ? Ipc::ExitCode::Ok
                                                         : Ipc::ExitCode::Unavailable),
                                     autostartJson(),
                                     ok ? (enable ? QStringLiteral("Start at login enabled.")
                                                  : QStringLiteral("Start at login disabled."))
                                        : QString(),
                                     ok ? QString() : err);
                        }
                    });
            });
    });
}

void DaemonCommandRouter::refreshSeenCountCache(const QString &accountId)
{
    if (!m_controller || !m_controller->stateDatabase() || !m_controller->stateDatabase()->isOpen()) {
        return;
    }
    const int count = m_controller->stateDatabase()->countSeenMessages(accountId);
    if (count >= 0) {
        m_cachedSeenCounts.insert(accountId, count);
    }
}

QJsonObject DaemonCommandRouter::autostartJson() const
{
    return {
        {QStringLiteral("available"), m_cachedAutostart.systemdAvailable},
        {QStringLiteral("installed"), m_cachedAutostart.unitInstalled},
        {QStringLiteral("enabled"), m_cachedAutostart.enabled},
        {QStringLiteral("active"), m_cachedAutostart.active},
        {QStringLiteral("fragmentPath"), m_cachedAutostart.fragmentPath},
        {QStringLiteral("error"), m_cachedAutostart.error},
    };
}

QJsonObject DaemonCommandRouter::buildUiSnapshot()
{
    QJsonObject snapshot = m_controller->settingsSnapshot();
    refreshAutostartCache(false);
    snapshot.insert(QStringLiteral("autostart"), autostartJson());
    snapshot.insert(QStringLiteral("versionName"), QStringLiteral(KHAT_VERSION));
    snapshot.insert(QStringLiteral("hasCli"), KHAT_HAS_CLI != 0);
    snapshot.insert(QStringLiteral("hasGui"), KHAT_HAS_GUI != 0);
    snapshot.insert(QStringLiteral("pid"), QCoreApplication::applicationPid());
    snapshot.insert(QStringLiteral("pendingOperation"), m_controller->hasPendingOperation());
    return snapshot;
}

QJsonObject DaemonCommandRouter::buildFullStatus(bool includeSeenCounts)
{
    refreshAutostartCache(false);
    QJsonObject snapshot = m_controller->settingsSnapshot();
    snapshot.insert(QStringLiteral("autostart"), autostartJson());
    snapshot.insert(QStringLiteral("versionName"), QStringLiteral(KHAT_VERSION));
    snapshot.insert(QStringLiteral("hasCli"), KHAT_HAS_CLI != 0);
    snapshot.insert(QStringLiteral("hasGui"), KHAT_HAS_GUI != 0);
    snapshot.insert(QStringLiteral("pid"), QCoreApplication::applicationPid());
    snapshot.insert(QStringLiteral("pendingOperation"), m_controller->hasPendingOperation());
    snapshot.insert(QStringLiteral("configPath"), m_controller->paths().configFile);
    snapshot.insert(QStringLiteral("statePath"), m_controller->paths().stateFile);
    snapshot.insert(QStringLiteral("runtimeDir"), m_controller->paths().runtimeDir);
    if (includeSeenCounts) {
        QJsonArray states = snapshot.value(QStringLiteral("states")).toArray();
        for (int i = 0; i < states.size(); ++i) {
            QJsonObject entry = states.at(i).toObject();
            const QString id = entry.value(QStringLiteral("id")).toString();
            if (!m_cachedSeenCounts.contains(id)) {
                refreshSeenCountCache(id);
            }
            if (m_cachedSeenCounts.contains(id)) {
                entry.insert(QStringLiteral("seenCount"), m_cachedSeenCounts.value(id));
            }
            states[i] = entry;
        }
        snapshot.insert(QStringLiteral("states"), states);
    }
    return snapshot;
}

void DaemonCommandRouter::sendAuthStreamEvent(const QString &event, const QJsonObject &data)
{
    if (!m_authSocket || m_authSocket->state() != QLocalSocket::ConnectedState) {
        return;
    }
    m_authSocket->write(Ipc::encodeIpcEvent(m_authStreamId, event, data));
    m_authSocket->flush();
}

void DaemonCommandRouter::finishAuthStream(bool ok, int code, const QJsonObject &data,
                                           const QString &message, const QString &error)
{
    QPointer<QLocalSocket> socket = m_authSocket;
    const qint64 id = m_authStreamId;
    m_authSocket.clear();
    m_authStreamId = 0;
    m_authCancelOnDisconnect = false;
    if (!socket) {
        return;
    }
    if (socket->state() == QLocalSocket::ConnectedState) {
        socket->write(Ipc::encodeIpcReply(
            id, ok, code, data, Ipc::sanitizeLineText(message, 1024),
            Ipc::sanitizeLineText(error, 1024)));
        if (socket) {
            socket->flush();
        }
        if (socket) {
            socket->disconnectFromServer();
        }
    }
}

bool DaemonCommandRouter::handleLegacyCommand(const QString &command, QString *message)
{
    if (command == QStringLiteral("show-settings")) {
        int code = 0;
        if (!m_uiSession || !m_uiSession->open(message, &code)) {
            if (message && message->isEmpty()) {
                *message = QStringLiteral("The settings window is unavailable.");
            }
            return false;
        }
        if (message) {
            *message = QStringLiteral("Settings opened.");
        }
        return true;
    }
    if (command == QStringLiteral("close-settings")) {
        if (m_uiSession) {
            m_uiSession->close();
        }
        return true;
    }
    if (command == QStringLiteral("check-now")) {
        return m_controller->checkNow(message);
    }
    if (command == QStringLiteral("quit")) {
        if (message) {
            *message = QStringLiteral("Stopping khat.");
        }
        if (m_quitHandler) {
            QTimer::singleShot(0, this, m_quitHandler);
        }
        return true;
    }
    if (command == QStringLiteral("ping")) {
        if (message) {
            *message = QStringLiteral("khat is already running (PID %1).")
                           .arg(QCoreApplication::applicationPid());
        }
        return true;
    }
    if (message) {
        *message = QStringLiteral("Unknown command.");
    }
    return false;
}

bool DaemonCommandRouter::handleStreamRequest(QLocalSocket *socket,
                                              const Ipc::IpcRequest &request,
                                              QString *error)
{
    if (request.cmd == QStringLiteral("ui.attach")) {
        if (!m_uiSession) {
            if (error) {
                *error = QStringLiteral("UI session handling is unavailable.");
            }
            return false;
        }
        return m_uiSession->attach(socket, request);
    }

    if (request.cmd == QStringLiteral("notify.test")) {
        QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        QPointer<QLocalSocket> safeSocket(socket);
        const qint64 reqId = request.id;
        QString startErr;
        const bool started = m_controller->sendTestNotification(
            [safeSocket, reqId](bool ok, const QString &notifyErr) {
                if (!safeSocket || safeSocket->state() != QLocalSocket::ConnectedState) {
                    return;
                }
                safeSocket->write(Ipc::encodeIpcReply(
                    reqId, ok,
                    static_cast<int>(ok ? Ipc::ExitCode::Ok : Ipc::ExitCode::Error),
                    {},
                    ok ? QStringLiteral("Test notification sent.") : QString(),
                    ok ? QString() : Ipc::sanitizeLineText(notifyErr, 512)));
                safeSocket->flush();
                safeSocket->disconnectFromServer();
            },
            &startErr);
        if (!started) {
            if (safeSocket && safeSocket->state() == QLocalSocket::ConnectedState) {
                safeSocket->write(Ipc::encodeIpcReply(
                    reqId, false, static_cast<int>(Ipc::ExitCode::Error), {}, {},
                    Ipc::sanitizeLineText(startErr, 512)));
                safeSocket->flush();
                safeSocket->disconnectFromServer();
            }
        }
        return true;
    }

    if (request.cmd == QStringLiteral("account.add")
        || request.cmd == QStringLiteral("account.reauthorize")) {
        const bool wait = request.args.value(QStringLiteral("wait")).toBool(true);
        if (!wait) {
            return false; // handled as one-shot in handleJsonRequest
        }
        if (m_controller->isAuthorizing()) {
            QPointer<QLocalSocket> safeSock(socket);
            if (safeSock) {
                safeSock->write(Ipc::encodeIpcReply(
                    request.id, false, static_cast<int>(Ipc::ExitCode::Busy), {}, {},
                    QStringLiteral("A Google authorization is already in progress.")));
            }
            if (safeSock) {
                safeSock->flush();
            }
            if (safeSock) {
                QObject::connect(safeSock, &QLocalSocket::disconnected, safeSock, &QObject::deleteLater);
                safeSock->disconnectFromServer();
            }
            return true;
        }

        const bool openBrowser = request.args.value(QStringLiteral("open_browser")).toBool(true);
        m_authSocket = socket;
        m_authStreamId = request.id;
        m_authCancelOnDisconnect = true;
        QObject::connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
            if (m_authSocket == socket) {
                const bool shouldCancel = m_authCancelOnDisconnect;
                m_authSocket.clear();
                m_authStreamId = 0;
                m_authCancelOnDisconnect = false;
                if (shouldCancel && m_controller->isAuthorizing()) {
                    m_controller->cancelAuthorization();
                }
            }
            socket->deleteLater();
        });

        QString startErr;
        int code = static_cast<int>(Ipc::ExitCode::AuthRequired);
        bool started = false;
        if (request.cmd == QStringLiteral("account.add")) {
            started = m_controller->beginAddAccount(&startErr, &code, openBrowser);
        } else {
            const QString selector = request.args.value(QStringLiteral("account")).toString();
            const QString id = m_controller->resolveAccountId(selector);
            if (id.isEmpty()) {
                finishAuthStream(false, static_cast<int>(Ipc::ExitCode::Error), {}, {},
                                 QStringLiteral("Account not found: %1").arg(selector));
                return true;
            }
            started = m_controller->beginReauthorizeAccount(id, &startErr, &code, openBrowser);
        }
        if (!started) {
            finishAuthStream(false, code, {}, {}, startErr);
            return true;
        }
        sendAuthStreamEvent(
            QStringLiteral("progress"),
            {{QStringLiteral("message"),
              openBrowser ? QStringLiteral("Waiting for Google authorization in your browser...")
                          : QStringLiteral("Open the authorization URL to complete sign-in.")}});
        return true;
    }

    if (request.cmd == QStringLiteral("account.remove")) {
        const bool wait = request.args.value(QStringLiteral("wait")).toBool(true);
        if (!wait) {
            return false; // handled as one-shot in handleJsonRequest
        }
        QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        QPointer<QLocalSocket> safeSocket(socket);
        const qint64 reqId = request.id;
        auto sendReply = [safeSocket, reqId](bool ok, int exitCode, const QJsonObject &data,
                                             const QString &msg, const QString &err) {
            if (!safeSocket || safeSocket->state() != QLocalSocket::ConnectedState) {
                return;
            }
            safeSocket->write(Ipc::encodeIpcReply(
                reqId, ok, exitCode, data, Ipc::sanitizeLineText(msg, 1024),
                Ipc::sanitizeLineText(err, 1024)));
            safeSocket->flush();
            safeSocket->disconnectFromServer();
        };

        const QString selector = request.args.value(QStringLiteral("account")).toString();
        const QString id = m_controller->resolveAccountId(selector);
        if (id.isEmpty()) {
            sendReply(false, static_cast<int>(Ipc::ExitCode::Error), {}, {},
                      QStringLiteral("Account not found: %1").arg(selector));
            return true;
        }
        QString startErr;
        int exitCode = static_cast<int>(Ipc::ExitCode::Error);
        const bool started = m_controller->removeAccount(
            id, &startErr, &exitCode,
            [sendReply](bool ok, int code, const QString &msg, const QString &warning,
                        const QString &err) {
                QJsonObject data;
                if (!warning.isEmpty()) {
                    data.insert(QStringLiteral("warning"), warning);
                }
                sendReply(ok, code, data, msg, err);
            });
        if (!started) {
            sendReply(false, exitCode, {}, {}, startErr);
        }
        return true;
    }

    if (request.cmd == QStringLiteral("service.autostart")) {
        const QString action =
            request.args.value(QStringLiteral("action")).toString(QStringLiteral("status"));
        QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        QPointer<QLocalSocket> safeSocket(socket);
        const qint64 reqId = request.id;
        auto sendReply = [safeSocket, reqId](bool ok, int exitCode, const QJsonObject &data,
                                             const QString &msg, const QString &err) {
            if (!safeSocket || safeSocket->state() != QLocalSocket::ConnectedState) {
                return;
            }
            safeSocket->write(Ipc::encodeIpcReply(
                reqId, ok, exitCode, data, Ipc::sanitizeLineText(msg, 1024),
                Ipc::sanitizeLineText(err, 1024)));
            safeSocket->flush();
            safeSocket->disconnectFromServer();
        };
        if (!m_serviceControl) {
            sendReply(false, static_cast<int>(Ipc::ExitCode::Unavailable), {}, {},
                      QStringLiteral("Service control is unavailable."));
            return true;
        }
        if (action == QStringLiteral("status")) {
            m_serviceControl->statusAsync(
                this, [this, sendReply](ServiceStatus st) {
                    updateAutostartCache(st);
                    sendReply(true, static_cast<int>(Ipc::ExitCode::Ok), autostartJson(),
                              QString(), QString());
                });
            return true;
        }
        if (action == QStringLiteral("enable") || action == QStringLiteral("disable")) {
            applyAutostartActionAsync(action == QStringLiteral("enable"), sendReply);
            return true;
        }
        sendReply(false, static_cast<int>(Ipc::ExitCode::Usage), {}, {},
                  QStringLiteral("Unknown autostart action: %1").arg(action));
        return true;
    }

    return false;
}

bool DaemonCommandRouter::handleJsonRequest(const Ipc::IpcRequest &request, QJsonObject *data,
                                            QString *message, QString *error, int *code)
{
    auto setErr = [error, code](const QString &text, Ipc::ExitCode exitCode) {
        if (error) {
            *error = text;
        }
        if (code) {
            *code = static_cast<int>(exitCode);
        }
        return false;
    };

    const QString &cmd = request.cmd;
    const QJsonObject &args = request.args;

    if (cmd == QStringLiteral("status.get")) {
        *data = buildFullStatus(true);
        return true;
    }
    if (cmd == QStringLiteral("account.list")) {
        *data = buildFullStatus(true);
        return true;
    }
    if (cmd == QStringLiteral("sync.check")) {
        const QString selector = args.value(QStringLiteral("account")).toString();
        if (selector.isEmpty()) {
            QString msg;
            int exitCode = 0;
            const bool ok = m_controller->checkNow(&msg, &exitCode);
            if (code) {
                *code = exitCode;
            }
            if (ok) {
                *message = msg;
            } else {
                *error = msg;
            }
            return ok;
        }
        const QString id = m_controller->resolveAccountId(selector);
        if (id.isEmpty()) {
            return setErr(QStringLiteral("Account not found: %1").arg(selector),
                          Ipc::ExitCode::Error);
        }
        QString msg;
        int exitCode = 0;
        const bool ok = m_controller->checkAccount(id, &msg, &exitCode);
        if (code) {
            *code = exitCode;
        }
        if (ok) {
            *message = msg;
        } else {
            *error = msg;
        }
        return ok;
    }
    if (cmd == QStringLiteral("account.add")) {
        const bool openBrowser = args.value(QStringLiteral("open_browser")).toBool(true);
        QString err;
        int exitCode = 0;
        if (!m_controller->beginAddAccount(&err, &exitCode, openBrowser)) {
            if (code) {
                *code = exitCode;
            }
            *error = err;
            return false;
        }
        *data = {{QStringLiteral("authUrl"), m_controller->lastAuthorizationUrl()}};
        *message = QStringLiteral("Authorization started.");
        return true;
    }
    if (cmd == QStringLiteral("account.reauthorize")) {
        const QString selector = args.value(QStringLiteral("account")).toString();
        const QString id = m_controller->resolveAccountId(selector);
        if (id.isEmpty()) {
            return setErr(QStringLiteral("Account not found: %1").arg(selector),
                          Ipc::ExitCode::Error);
        }
        const bool openBrowser = args.value(QStringLiteral("open_browser")).toBool(true);
        QString err;
        int exitCode = 0;
        if (!m_controller->beginReauthorizeAccount(id, &err, &exitCode, openBrowser)) {
            if (code) {
                *code = exitCode;
            }
            *error = err;
            return false;
        }
        *data = {{QStringLiteral("authUrl"), m_controller->lastAuthorizationUrl()}};
        *message = QStringLiteral("Reauthorization started.");
        return true;
    }
    if (cmd == QStringLiteral("account.cancel")) {
        QString msg;
        if (!m_controller->cancelAuthorization(&msg)) {
            return setErr(msg, Ipc::ExitCode::Error);
        }
        *message = msg;
        return true;
    }
    if (cmd == QStringLiteral("account.remove")) {
        const QString selector = args.value(QStringLiteral("account")).toString();
        const QString id = m_controller->resolveAccountId(selector);
        if (id.isEmpty()) {
            return setErr(QStringLiteral("Account not found: %1").arg(selector),
                          Ipc::ExitCode::Error);
        }
        QString err;
        int exitCode = 0;
        if (!m_controller->removeAccount(id, &err, &exitCode)) {
            if (code) {
                *code = exitCode;
            }
            *error = err;
            return false;
        }
        const bool pending = m_controller->hasPendingOperation();
        if (pending) {
            *data = {{QStringLiteral("pending"), true}};
            *message = QStringLiteral("Account removal started.");
        } else {
            *message = QStringLiteral("Account removed.");
        }
        return true;
    }
    if (cmd == QStringLiteral("account.update")) {
        const QString selector = args.value(QStringLiteral("account")).toString();
        const QString id = m_controller->resolveAccountId(selector);
        if (id.isEmpty()) {
            return setErr(QStringLiteral("Account not found: %1").arg(selector),
                          Ipc::ExitCode::Error);
        }
        const QJsonObject patch = args.value(QStringLiteral("patch")).toObject();
        QString err;
        int exitCode = 0;
        if (!m_controller->updateAccount(id, patch, &err, &exitCode)) {
            if (code) {
                *code = exitCode;
            }
            *error = err;
            return false;
        }
        // Return a compact acknowledgment so large configs never breach the
        // 64 KiB mutation reply cap after succeeding on disk.
        *data = {
            {QStringLiteral("id"), id},
            {QStringLiteral("revision"), static_cast<qint64>(m_controller->configRevision())},
        };
        *message = QStringLiteral("Account updated.");
        return true;
    }
    if (cmd == QStringLiteral("config.get")) {
        *data = {
            {QStringLiteral("config"), appConfigToJson(m_controller->configStore()->config())},
            {QStringLiteral("revision"), static_cast<qint64>(m_controller->configRevision())},
            {QStringLiteral("path"), m_controller->paths().configFile},
        };
        return true;
    }
    if (cmd == QStringLiteral("config.set")) {
        const QJsonObject patch = args.value(QStringLiteral("patch")).toObject();
        QString err;
        if (!m_controller->updateConfigPatch(patch, &err)) {
            return setErr(err, Ipc::ExitCode::ConfigError);
        }
        *data = {
            {QStringLiteral("revision"), static_cast<qint64>(m_controller->configRevision())},
        };
        *message = QStringLiteral("Configuration updated.");
        return true;
    }
    if (cmd == QStringLiteral("config.validate")) {
        QStringList errors;
        OAuthClientStatus client;
        const bool ok = AppController::validateFiles(m_controller->paths(), &errors, &client);
        *data = {
            {QStringLiteral("valid"), ok},
            {QStringLiteral("errors"), QJsonArray::fromStringList(errors)},
            {QStringLiteral("oauthClient"), QJsonObject{
                                                {QStringLiteral("source"), client.source},
                                                {QStringLiteral("path"), client.path},
                                                {QStringLiteral("valid"), client.valid},
                                                {QStringLiteral("error"), client.error},
                                            }},
        };
        if (!ok) {
            return setErr(errors.join(QStringLiteral(" ")), Ipc::ExitCode::ConfigError);
        }
        *message = QStringLiteral("Configuration is valid.");
        return true;
    }
    if (cmd == QStringLiteral("oauth.status")) {
        const OAuthClientStatus client = m_controller->oauthClientStatus();
        QJsonArray accounts;
        for (const AccountConfig &account : m_controller->configStore()->config().accounts) {
            accounts.append(QJsonObject{
                {QStringLiteral("id"), account.id},
                {QStringLiteral("email"), account.email},
                {QStringLiteral("enabled"), account.enabled},
                {QStringLiteral("authorized"), m_controller->hasCachedToken(account.id)},
                {QStringLiteral("pubsubConfigured"), !account.pubsubTopic.isEmpty()},
                {QStringLiteral("hasPubSubGrant"), m_controller->hasPubSubGrant(account.id)},
            });
        }
        *data = {
            {QStringLiteral("client"), QJsonObject{
                                           {QStringLiteral("source"), client.source},
                                           {QStringLiteral("path"), client.path},
                                           {QStringLiteral("valid"), client.valid},
                                           {QStringLiteral("error"), client.error},
                                       }},
            {QStringLiteral("accounts"), accounts},
            {QStringLiteral("message"), m_controller->accountMessage()},
            {QStringLiteral("error"), m_controller->accountMessageIsError()},
        };
        return true;
    }
    if (cmd == QStringLiteral("service.pause")) {
        QString msg;
        m_controller->setPollingPaused(true, &msg);
        *message = msg;
        return true;
    }
    if (cmd == QStringLiteral("service.resume")) {
        QString msg;
        m_controller->setPollingPaused(false, &msg);
        *message = msg;
        return true;
    }
    if (cmd == QStringLiteral("pubsub.pause")) {
        QString msg;
        if (!m_controller->setPubSubPaused(true, &msg)) {
            return setErr(msg, Ipc::ExitCode::ConfigError);
        }
        *message = msg;
        return true;
    }
    if (cmd == QStringLiteral("pubsub.resume")) {
        QString msg;
        if (!m_controller->setPubSubPaused(false, &msg)) {
            return setErr(msg, Ipc::ExitCode::ConfigError);
        }
        *message = msg;
        return true;
    }
    if (cmd == QStringLiteral("pubsub.status")) {
        *data = buildFullStatus(false);
        return true;
    }
    if (cmd == QStringLiteral("service.background")) {
        if (!args.value(QStringLiteral("enabled")).isBool()) {
            return setErr(QStringLiteral("enabled must be a boolean."), Ipc::ExitCode::Usage);
        }
        const bool enabled = args.value(QStringLiteral("enabled")).toBool();
        QString err;
        if (!m_controller->updateConfigPatch({{QStringLiteral("run_in_background"), enabled}}, &err)) {
            return setErr(err, Ipc::ExitCode::ConfigError);
        }
        *message = enabled ? QStringLiteral("Run in background enabled.")
                           : QStringLiteral("Run in background disabled.");
        return true;
    }
    if (cmd == QStringLiteral("service.autostart")) {
        const QString action = args.value(QStringLiteral("action")).toString(QStringLiteral("status"));
        if (!m_serviceControl) {
            return setErr(QStringLiteral("Service control is unavailable."),
                          Ipc::ExitCode::Unavailable);
        }
        if (action == QStringLiteral("status")) {
            refreshAutostartCache(false);
            *data = autostartJson();
            return true;
        }
        if (action != QStringLiteral("enable") && action != QStringLiteral("disable")) {
            return setErr(QStringLiteral("Unknown autostart action: %1").arg(action),
                          Ipc::ExitCode::Usage);
        }
        const bool enable = action == QStringLiteral("enable");
        applyAutostartActionAsync(enable, {});
        *data = {{QStringLiteral("pending"), true}};
        *message = enable ? QStringLiteral("Updating login autostart (enabling)...")
                          : QStringLiteral("Updating login autostart (disabling)...");
        return true;
    }
    if (cmd == QStringLiteral("service.status")) {
        *data = buildFullStatus(false);
        return true;
    }
    if (cmd == QStringLiteral("service.quit")) {
        *message = QStringLiteral("Stopping khat.");
        if (m_quitHandler) {
            QTimer::singleShot(0, this, m_quitHandler);
        }
        return true;
    }
    if (cmd == QStringLiteral("ui.open")) {
        QString err;
        int exitCode = 0;
        if (!m_uiSession || !m_uiSession->open(&err, &exitCode)) {
            if (code) {
                *code = exitCode ? exitCode : static_cast<int>(Ipc::ExitCode::NotInstalled);
            }
            *error = err.isEmpty() ? QStringLiteral("Settings window is unavailable.") : err;
            return false;
        }
        *message = QStringLiteral("Settings opened.");
        return true;
    }
    if (cmd == QStringLiteral("ui.close_remote")) {
        if (m_uiSession) {
            m_uiSession->close();
        }
        *message = QStringLiteral("Settings closed.");
        return true;
    }

    return setErr(QStringLiteral("Unknown command: %1").arg(cmd), Ipc::ExitCode::Usage);
}
