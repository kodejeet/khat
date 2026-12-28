#include "app/UiSession.h"

#include "ipc/DaemonLauncher.h"

#include <QLocalSocket>

#include <utility>

namespace {
constexpr qint64 kMaxOutboundUiBacklog = 2 * Ipc::kMaxUiSnapshotBytes;
} // namespace

UiSession::UiSession(QString socketPath, SnapshotProvider snapshotProvider, QObject *parent)
    : QObject(parent)
    , m_socketPath(std::move(socketPath))
    , m_snapshotProvider(std::move(snapshotProvider))
{
    m_child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(&m_child, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_closeTimeout.stop();
            m_closing = m_childClosing = m_reopen = false;
        }
        // systemd stops the cgroup with SIGTERM and daemon shutdown closes the
        // UI socket; do not log expected shutdown termination as a crash.
        if (error == QProcess::Crashed && (m_daemonQuitting || m_closing)) {
            return;
        }
        qWarning("Settings GUI failed: %s", qPrintable(m_child.errorString()));
    });
    connect(&m_child, &QProcess::finished, this, [this] {
        m_childClosing = false;
        if (!m_socket) {
            m_closeTimeout.stop();
            m_update.stop();
            const bool shouldReopen = m_reopen;
            m_closing = m_reopen = m_dirty = m_activate = false;
            if (shouldReopen) {
                QTimer::singleShot(0, this, [this] { open(); });
            }
        }
    });

    m_update.setSingleShot(true);
    connect(&m_update, &QTimer::timeout, this, &UiSession::publish);
    m_closeTimeout.setSingleShot(true);
    connect(&m_closeTimeout, &QTimer::timeout, this, [this] {
        if (m_socket) {
            m_socket->abort();
        }
        if (m_child.state() != QProcess::NotRunning) {
            m_child.kill();
        }
    });
}

UiSession::~UiSession()
{
    notifyDaemonQuitting();
    if (m_child.state() != QProcess::NotRunning) {
        if (!m_child.waitForFinished(1000)) {
            m_child.terminate();
            if (!m_child.waitForFinished(1000)) {
                m_child.kill();
                m_child.waitForFinished(500);
            }
        }
    }
}

void UiSession::schedulePublish()
{
    if (m_socket && !m_closing && !m_update.isActive()) {
        m_update.start(0);
    }
}

bool UiSession::open(QString *error, int *code)
{
    if (m_socket && !m_closing) {
        ++m_activation;
        sendEvent(QStringLiteral("activate"), {{QStringLiteral("activation"), m_activation}});
        return true;
    }
    if (m_closing || (m_childClosing && m_child.state() != QProcess::NotRunning)) {
        m_reopen = true;
        return true;
    }
    m_reopen = false;
    if (m_child.state() != QProcess::NotRunning) {
        // Child is launching and has not attached to instance.sock yet.
        ++m_activation;
        m_activate = true;
        return true;
    }

    const QString exe = m_settingsExecutable.isEmpty()
        ? DaemonLauncher::resolveSettingsExecutable()
        : m_settingsExecutable;
    if (exe.isEmpty()) {
        if (error) {
            *error = QStringLiteral(
                "GUI frontend (khat-settings) is not installed. "
                "Re-run install.sh --both (or --gui) to install it.");
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::NotInstalled);
        }
        return false;
    }

    ++m_activation;
    m_activate = true;
    m_child.start(exe, {QStringLiteral("--socket"), m_socketPath});
    if (!m_child.waitForStarted(1500)) {
        m_activate = false;
        if (error) {
            *error = QStringLiteral("Could not launch khat-settings: %1")
                         .arg(m_child.errorString());
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::Error);
        }
        return false;
    }
    return true;
}

void UiSession::close()
{
    m_reopen = false;
    m_update.stop();
    m_activate = m_dirty = false;
    if (!m_socket && m_child.state() == QProcess::NotRunning) {
        return;
    }
    if (m_closing) {
        return;
    }
    m_closing = true;
    if (m_child.state() != QProcess::NotRunning) {
        m_childClosing = true;
    }
    if (m_socket) {
        QPointer<QLocalSocket> sock = m_socket;
        sendEvent(QStringLiteral("close"));
        if (sock) {
            sock->flush();
        }
    } else if (m_child.state() != QProcess::NotRunning) {
        m_child.terminate();
    }
    m_closeTimeout.start(3000);
}

void UiSession::notifyDaemonQuitting()
{
    m_reopen = false;
    m_update.stop();
    m_closing = true;
    m_daemonQuitting = true;
    if (m_socket) {
        QPointer<QLocalSocket> sock = m_socket;
        sendEvent(QStringLiteral("closing"));
        if (sock) {
            sock->flush();
        }
        // flush() can synchronously trigger disconnected() and clear m_socket.
        if (sock) {
            sock->disconnectFromServer();
        }
    }
}

bool UiSession::attach(QLocalSocket *socket, const Ipc::IpcRequest &request)
{
    if (!socket) {
        return true;
    }
    QPointer<QLocalSocket> safeNew(socket);
    // Single-window enforcement: if a UI is already attached and not closing,
    // raise it and tell the newcomer to exit immediately without creating a window.
    if (m_socket && !m_closing) {
        ++m_activation;
        sendEvent(QStringLiteral("activate"), {{QStringLiteral("activation"), m_activation}});
        if (safeNew) {
            safeNew->write(Ipc::encodeIpcReply(
                request.id, true, static_cast<int>(Ipc::ExitCode::Ok),
                {{QStringLiteral("already_open"), true}},
                QStringLiteral("Settings window raised.")));
            if (safeNew) {
                safeNew->flush();
            }
            if (safeNew) {
                QObject::connect(safeNew, &QLocalSocket::disconnected, safeNew, &QObject::deleteLater);
                safeNew->disconnectFromServer();
            }
        }
        return true;
    }
    if (m_socket) {
        // Old socket is still closing; refuse cleanly and trigger reopen after disconnect.
        m_reopen = true;
        if (safeNew) {
            safeNew->write(Ipc::encodeIpcReply(
                request.id, true, static_cast<int>(Ipc::ExitCode::Ok),
                {{QStringLiteral("already_open"), true}},
                QStringLiteral("Settings window is reopening.")));
            if (safeNew) {
                safeNew->flush();
            }
            if (safeNew) {
                QObject::connect(safeNew, &QLocalSocket::disconnected, safeNew, &QObject::deleteLater);
                safeNew->disconnectFromServer();
            }
        }
        return true;
    }

    m_socket = socket;
    m_streamId = request.id;
    m_buffer.clear();
    m_closing = false;
    m_dirty = false;
    m_closeTimeout.stop();
    if (m_activation == 0) {
        m_activation = 1;
    }
    m_activate = true;

    connect(m_socket, &QLocalSocket::readyRead, this, &UiSession::handleSocketReadyRead);
    connect(m_socket, &QLocalSocket::disconnected, this, &UiSession::handleSocketDisconnected);
    connect(m_socket, &QLocalSocket::bytesWritten, this, [this] {
        if (m_socket && m_socket->bytesToWrite() == 0 && m_dirty && !m_closing) {
            m_update.start(0);
        }
    });

    QPointer<QLocalSocket> sock = m_socket;
    sock->write(Ipc::encodeIpcReply(
        request.id, true, static_cast<int>(Ipc::ExitCode::Ok),
        {{QStringLiteral("already_open"), false},
         {QStringLiteral("activation"), m_activation}},
        QStringLiteral("Attached.")));
    if (sock) {
        sock->flush();
    }
    if (m_socket) {
        publish();
    }
    return true;
}

void UiSession::sendEvent(const QString &event, const QJsonObject &data)
{
    if (!m_socket || m_socket->state() != QLocalSocket::ConnectedState) {
        return;
    }
    if (m_socket->bytesToWrite() > kMaxOutboundUiBacklog) {
        m_socket->abort();
        return;
    }
    m_socket->write(Ipc::encodeIpcEvent(m_streamId, event, data));
}

void UiSession::publish()
{
    if (!m_socket || m_closing || !m_snapshotProvider) {
        return;
    }
    // Coalesce rapid updates while a slow GUI client drains its socket buffer.
    if (m_socket->bytesToWrite() > 0) {
        m_dirty = true;
        if (m_socket->bytesToWrite() > kMaxOutboundUiBacklog) {
            m_socket->abort();
        }
        return;
    }
    m_dirty = false;
    QJsonObject snapshot = m_snapshotProvider();
    snapshot.insert(QStringLiteral("activate"), m_activate);
    if (m_activate) {
        snapshot.insert(QStringLiteral("activation"), m_activation);
    }
    m_activate = false;
    QPointer<QLocalSocket> sock = m_socket;
    sendEvent(QStringLiteral("snapshot"), snapshot);
    if (sock) {
        sock->flush();
    }
}

void UiSession::handleSocketReadyRead()
{
    if (!m_socket) {
        return;
    }
    m_buffer.append(m_socket->readAll());
    if (m_buffer.size() > Ipc::kMaxCliRequestBytes * 2) {
        m_socket->abort();
        return;
    }
    while (m_socket) {
        const int newline = m_buffer.indexOf('\n');
        if (newline < 0) {
            break;
        }
        if (newline > Ipc::kMaxCliRequestBytes) {
            m_socket->abort();
            return;
        }
        QByteArray line = m_buffer.left(newline);
        m_buffer.remove(0, newline + 1);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        Ipc::IpcRequest request;
        QString parseError;
        if (!Ipc::decodeIpcRequest(line, &request, &parseError)) {
            QPointer<QLocalSocket> sock = m_socket;
            if (sock) {
                sock->write(Ipc::encodeIpcReply(
                    0, false, static_cast<int>(Ipc::ExitCode::Usage), {}, {}, parseError));
            }
            if (sock) {
                sock->flush();
            }
            if (sock) {
                sock->abort();
            }
            return;
        }
        if (request.cmd == QStringLiteral("ui.close")) {
            const qint64 shown = request.args.value(QStringLiteral("activation")).toInteger(-1);
            const bool needReopen = shown >= 0 && shown < m_activation;
            m_closing = true;
            if (m_child.state() != QProcess::NotRunning) {
                m_childClosing = true;
            }
            m_reopen = needReopen;
            QPointer<QLocalSocket> sock = m_socket;
            if (sock) {
                sock->write(Ipc::encodeIpcReply(request.id, true, 0));
            }
            if (sock) {
                sock->flush();
            }
            // flush() can trigger disconnected() synchronously and clear m_socket.
            if (sock) {
                sock->disconnectFromServer();
            }
            return;
        }
        if (m_commandHandler) {
            QJsonObject data;
            QString message;
            QString error;
            int code = static_cast<int>(Ipc::ExitCode::Ok);
            const bool ok = m_commandHandler(request, &data, &message, &error, &code);
            if (!m_socket) {
                return;
            }
            if (!ok && code == static_cast<int>(Ipc::ExitCode::Ok)) {
                code = static_cast<int>(Ipc::ExitCode::Error);
            }
            QPointer<QLocalSocket> sock = m_socket;
            sock->write(Ipc::encodeIpcReply(
                request.id, ok, code, data, Ipc::sanitizeLineText(message, 1024),
                Ipc::sanitizeLineText(error, 1024)));
            if (sock) {
                sock->flush();
            }
        }
    }
}

void UiSession::handleSocketDisconnected()
{
    m_closeTimeout.stop();
    m_update.stop();
    if (m_socket) {
        m_socket->deleteLater();
        m_socket = nullptr;
    }
    m_buffer.clear();
    const bool shouldReopen = m_reopen;
    const bool wasClosing = m_closing;
    m_closing = false;
    m_reopen = false;
    m_dirty = false;
    m_activate = false;
    if (shouldReopen) {
        if (m_child.state() != QProcess::NotRunning) {
            m_reopen = true;
            m_childClosing = true;
            return;
        }
        QTimer::singleShot(0, this, [this] { open(); });
        return;
    }
    Q_UNUSED(wasClosing)
    emit sessionClosed();
}
