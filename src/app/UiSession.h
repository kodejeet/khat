#pragma once

#include "ipc/IpcProtocol.h"

#include <QLocalSocket>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTimer>

#include <functional>

// Manages the single attached khat-settings window over a QLocalSocket handed
// off by SingleInstance. Also launches khat-settings on demand when the CLI or
// another component requests "show-settings".
class UiSession final : public QObject
{
    Q_OBJECT

public:
    using SnapshotProvider = std::function<QJsonObject()>;
    using CommandHandler = std::function<bool(const Ipc::IpcRequest &request, QJsonObject *data,
                                              QString *message, QString *error, int *code)>;

    explicit UiSession(QString socketPath, SnapshotProvider snapshotProvider,
                       QObject *parent = nullptr);
    ~UiSession() override;

    void setSettingsExecutable(QString path) { m_settingsExecutable = std::move(path); }
    void setCommandHandler(CommandHandler handler) { m_commandHandler = std::move(handler); }

    bool isAttached() const { return m_socket != nullptr; }
    bool isRunning() const { return m_socket != nullptr || m_child.state() != QProcess::NotRunning; }
    qint64 childProcessId() const { return m_child.processId(); }

    // Launches khat-settings or raises the already-attached window.
    bool open(QString *error = nullptr, int *code = nullptr);
    // Requests the attached window to close (without stopping khatd).
    void close();
    // Notifies attached GUI that khatd itself is shutting down cleanly.
    void notifyDaemonQuitting();
    // Schedules a coalesced snapshot push (safe to call on frequent signals).
    void schedulePublish();

    // Accepts an incoming "ui.attach" socket from SingleInstance.
    // Always returns true (takes ownership of socket); closes newcomer cleanly
    // with already_open=true if a window is already attached.
    bool attach(QLocalSocket *socket, const Ipc::IpcRequest &request);

signals:
    void sessionClosed();

private:
    void publish();
    void handleSocketReadyRead();
    void handleSocketDisconnected();
    void sendEvent(const QString &event, const QJsonObject &data = {});

    QString m_socketPath;
    QString m_settingsExecutable;
    SnapshotProvider m_snapshotProvider;
    CommandHandler m_commandHandler;
    QPointer<QLocalSocket> m_socket;
    QByteArray m_buffer;
    QProcess m_child;
    QTimer m_update;
    QTimer m_closeTimeout;
    qint64 m_activation = 0;
    qint64 m_streamId = 0;
    bool m_closing = false;
    bool m_daemonQuitting = false;
    bool m_childClosing = false;
    bool m_reopen = false;
    bool m_dirty = false;
    bool m_activate = false;
};
