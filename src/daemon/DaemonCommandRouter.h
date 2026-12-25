#pragma once

#include "ipc/IpcProtocol.h"
#include "ipc/ServiceControl.h"

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>

#include <functional>

class AppController;
class QLocalSocket;
class UiSession;

// Routes legacy v1 text commands and JSON-lines v2 IPC requests between
// SingleInstance, AppController, UiSession, and ServiceControl.
// Keeps wire-protocol serialization and caching outside AppController.
class DaemonCommandRouter final : public QObject
{
    Q_OBJECT

public:
    using QuitHandler = std::function<void()>;

    DaemonCommandRouter(AppController *controller,
                        UiSession *uiSession,
                        ServiceControl *serviceControl,
                        QuitHandler quitHandler,
                        QObject *parent = nullptr);

    bool handleLegacyCommand(const QString &command, QString *message);
    bool handleJsonRequest(const Ipc::IpcRequest &request, QJsonObject *data,
                           QString *message, QString *error, int *code);
    bool handleStreamRequest(QLocalSocket *socket, const Ipc::IpcRequest &request,
                             QString *error);

    // Lightweight snapshot for UI push (uses cached autostart & skips COUNT(*) queries).
    QJsonObject buildUiSnapshot();
    // Full status payload for explicit CLI status / account.list calls.
    QJsonObject buildFullStatus(bool includeSeenCounts);

    // Configure canonical executable and unit paths used for exact systemd ownership checks.
    void setOwnershipPaths(const QString &daemonExe, const QString &unitPath,
                           const QString &legacyCliExe = {});

    // Refresh cached autostart status asynchronously without blocking the event loop.
    void refreshAutostartCache(bool force = false);

private:
    void wireControllerSignals();
    void finishAuthStream(bool ok, int code, const QJsonObject &data,
                          const QString &message, const QString &error);
    void sendAuthStreamEvent(const QString &event, const QJsonObject &data);
    void refreshSeenCountCache(const QString &accountId);
    bool isOwnedUnit(const ServiceStatus &status) const;
    void applyAutostartActionAsync(
        bool enable,
        std::function<void(bool ok, int code, const QJsonObject &data,
                           const QString &message, const QString &error)> callback);
    void updateAutostartCache(const ServiceStatus &status);
    QJsonObject autostartJson() const;

    AppController *m_controller;
    UiSession *m_uiSession;
    ServiceControl *m_serviceControl;
    QuitHandler m_quitHandler;

    QString m_expectedDaemonExe;
    QString m_expectedUnitPath;
    QString m_expectedLegacyCliExe;

    ServiceStatus m_cachedAutostart;
    bool m_autostartCacheValid = false;
    bool m_autostartRefreshInFlight = false;
    qint64 m_autostartLastRefreshMs = 0;
    QHash<QString, int> m_cachedSeenCounts;
    QPointer<QLocalSocket> m_authSocket;
    qint64 m_authStreamId = 0;
    bool m_authCancelOnDisconnect = false;
};
