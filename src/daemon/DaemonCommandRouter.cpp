#include "daemon/DaemonCommandRouter.h"

#include "app/AppController.h"
#include "app/UiSession.h"
#include "config/ConfigStore.h"
#include "state/StateDatabase.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QLocalSocket>
#include <QTimer>

#include <utility>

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
{
    wireControllerSignals();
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
                const bool cancelled = error.contains(QStringLiteral("cancelled"),
                                                      Qt::CaseInsensitive);
                finishAuthStream(
                    false,
                    static_cast<int>(cancelled ? Ipc::ExitCode::Interrupted
                                               : Ipc::ExitCode::AuthRequired),
                    {}, QString(), error);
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

void DaemonCommandRouter::refreshAutostartCache()
{
    if (!m_serviceControl) {
        m_cachedAutostart = ServiceStatus{};
        m_autostartCacheValid = true;
        return;
    }
    m_cachedAutostart = m_serviceControl->status();
    m_autostartCacheValid = true;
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
    if (!m_autostartCacheValid) {
        refreshAutostartCache();
    }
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
    refreshAutostartCache();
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
    QLocalSocket *socket = m_authSocket.data();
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
        socket->flush();
        socket->disconnectFromServer();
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
            socket->write(Ipc::encodeIpcReply(
                request.id, false, static_cast<int>(Ipc::ExitCode::Busy), {}, {},
                QStringLiteral("A Google authorization is already in progress.")));
            socket->flush();
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            socket->disconnectFromServer();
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
        *message = QStringLiteral("Account removed.");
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
        *data = buildUiSnapshot();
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
            {QStringLiteral("config"), appConfigToJson(m_controller->configStore()->config())},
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
        m_controller->setMonitoringPaused(true, &msg);
        *message = msg;
        return true;
    }
    if (cmd == QStringLiteral("service.resume")) {
        QString msg;
        m_controller->setMonitoringPaused(false, &msg);
        *message = msg;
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
            refreshAutostartCache();
            *data = autostartJson();
            return true;
        }
        QString err;
        bool ok = false;
        if (action == QStringLiteral("enable")) {
            ok = m_serviceControl->enable(&err);
        } else if (action == QStringLiteral("disable")) {
            ok = m_serviceControl->disable(&err);
        } else {
            return setErr(QStringLiteral("Unknown autostart action: %1").arg(action),
                          Ipc::ExitCode::Usage);
        }
        refreshAutostartCache();
        *data = autostartJson();
        if (!ok) {
            return setErr(err, Ipc::ExitCode::Unavailable);
        }
        *message = action == QStringLiteral("enable")
            ? QStringLiteral("Start at login enabled.")
            : QStringLiteral("Start at login disabled.");
        if (m_uiSession) {
            m_uiSession->schedulePublish();
        }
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
