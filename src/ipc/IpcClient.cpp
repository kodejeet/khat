#include "ipc/IpcClient.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QPointer>
#include <QTimer>

#include <utility>

namespace Ipc {

namespace {
constexpr int kReconnectDelayMs = 50;
constexpr qint64 kMaxOutboundBacklogBytes = 256 * 1024;
} // namespace

IpcClient::IpcClient(QString socketPath, QObject *parent)
    : QObject(parent)
    , m_socketPath(std::move(socketPath))
{
}

IpcClient::~IpcClient()
{
    abort();
}

bool IpcClient::isConnected() const
{
    return m_socket && m_socket->state() == QLocalSocket::ConnectedState;
}

bool IpcClient::isDaemonReachable(const QString &socketPath, int timeoutMs)
{
    if (!isValidSocketPath(socketPath)) {
        return false;
    }
    QLocalSocket probe;
    probe.connectToServer(socketPath);
    if (probe.waitForConnected(qBound(50, timeoutMs, 2000))) {
        probe.abort();
        return true;
    }
    return false;
}

bool IpcClient::sendRequest(const IpcRequest &request, IpcMessage *reply,
                            QString *error, int timeoutMs)
{
    if (reply) {
        *reply = IpcMessage{};
    }
    if (error) {
        error->clear();
    }
    if (!isValidSocketPath(m_socketPath)) {
        if (error) {
            *error = QStringLiteral("The daemon socket path is invalid.");
        }
        return false;
    }
    const QByteArray payload = encodeIpcRequest(request);
    if (payload.size() > kMaxCliRequestBytes) {
        if (error) {
            *error = QStringLiteral("The IPC request exceeds the size limit.");
        }
        return false;
    }

    QLocalSocket socket;
    QEventLoop loop;
    QTimer deadline;
    QTimer reconnect;
    QByteArray buffer;
    QElapsedTimer elapsed;
    bool done = false;
    bool success = false;
    IpcMessage parsed;
    QString errorText;

    timeoutMs = qBound(100, timeoutMs, 30000);
    deadline.setSingleShot(true);
    reconnect.setSingleShot(true);
    elapsed.start();

    auto finish = [&](bool ok, const QString &err) {
        if (done) {
            return;
        }
        done = true;
        success = ok;
        errorText = err;
        loop.quit();
    };

    auto attempt = [&] {
        if (done) {
            return;
        }
        if (elapsed.elapsed() >= timeoutMs) {
            finish(false, QStringLiteral("Timed out waiting for khatd."));
            return;
        }
        socket.abort();
        buffer.clear();
        socket.connectToServer(m_socketPath);
    };

    connect(&socket, &QLocalSocket::connected, &loop, [&] {
        reconnect.stop();
        socket.write(payload);
        socket.flush();
    });

    connect(&socket, &QLocalSocket::readyRead, &loop, [&] {
        buffer.append(socket.readAll());
        if (buffer.size() > m_maxLineBytes + 2) {
            finish(false, QStringLiteral("The daemon response exceeded the size limit."));
            return;
        }
        const int newline = buffer.indexOf('\n');
        if (newline < 0) {
            return;
        }
        QByteArray line = buffer.left(newline);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        QString decodeError;
        if (!decodeIpcMessage(line, &parsed, &decodeError)) {
            finish(false, decodeError);
            return;
        }
        if (parsed.isEvent) {
            buffer.remove(0, newline + 1);
            return;
        }
        finish(true, QString());
    });

    connect(&socket, &QLocalSocket::errorOccurred, &loop,
            [&](QLocalSocket::LocalSocketError socketError) {
                if (done) {
                    return;
                }
                const bool retryable = socketError == QLocalSocket::ConnectionRefusedError
                    || socketError == QLocalSocket::ServerNotFoundError;
                if (retryable && elapsed.elapsed() + kReconnectDelayMs < timeoutMs) {
                    reconnect.start(kReconnectDelayMs);
                    return;
                }
                if (socketError == QLocalSocket::PeerClosedError && buffer.isEmpty()) {
                    finish(false, QStringLiteral("khatd closed the connection without a reply."));
                    return;
                }
                finish(false, QStringLiteral("Cannot contact khatd: %1").arg(socket.errorString()));
            });

    connect(&reconnect, &QTimer::timeout, &loop, attempt);
    connect(&deadline, &QTimer::timeout, &loop, [&] {
        finish(false, QStringLiteral("Timed out waiting for khatd."));
    });

    deadline.start(timeoutMs);
    attempt();
    if (!done) {
        loop.exec();
    }

    deadline.stop();
    reconnect.stop();
    socket.abort();

    if (!success) {
        if (error) {
            *error = errorText;
        }
        return false;
    }
    if (reply) {
        *reply = parsed;
    }
    return true;
}

bool IpcClient::sendLegacyCommand(const QString &command, QString *response,
                                  QString *error, int timeoutMs)
{
    if (response) {
        response->clear();
    }
    if (error) {
        error->clear();
    }
    if (command.isEmpty() || command.size() > 128 || command.contains(QLatin1Char('\n'))
        || command.contains(QLatin1Char('\r'))) {
        if (error) {
            *error = QStringLiteral("The instance command is invalid.");
        }
        return false;
    }
    if (!isValidSocketPath(m_socketPath)) {
        if (error) {
            *error = QStringLiteral("The daemon socket path is invalid.");
        }
        return false;
    }

    QLocalSocket socket;
    QEventLoop loop;
    QTimer deadline;
    QTimer reconnect;
    QByteArray buffer;
    QElapsedTimer elapsed;
    bool done = false;
    bool success = false;
    QString responseText;
    QString errorText;

    timeoutMs = qBound(100, timeoutMs, 30000);
    deadline.setSingleShot(true);
    reconnect.setSingleShot(true);
    elapsed.start();

    auto finish = [&](bool ok, const QString &text) {
        if (done) {
            return;
        }
        done = true;
        success = ok;
        if (ok) {
            responseText = text;
        } else {
            errorText = text;
        }
        loop.quit();
    };

    auto attempt = [&] {
        if (done) {
            return;
        }
        if (elapsed.elapsed() >= timeoutMs) {
            finish(false, QStringLiteral("Timed out waiting for the khat instance."));
            return;
        }
        socket.abort();
        buffer.clear();
        socket.connectToServer(m_socketPath);
    };

    connect(&socket, &QLocalSocket::connected, &loop, [&] {
        reconnect.stop();
        socket.write(command.toUtf8() + '\n');
        socket.flush();
    });

    connect(&socket, &QLocalSocket::readyRead, &loop, [&] {
        buffer.append(socket.readAll());
        if (buffer.size() > 4096) {
            finish(false, QStringLiteral("The khat instance response was too large."));
            return;
        }
        const int newline = buffer.indexOf('\n');
        if (newline < 0) {
            return;
        }
        QByteArray line = buffer.left(newline);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        const QString text = QString::fromUtf8(line).trimmed();
        if (text == QStringLiteral("ok")) {
            finish(true, QString());
        } else if (text.startsWith(QStringLiteral("ok "))) {
            finish(true, text.mid(3));
        } else if (text == QStringLiteral("error")) {
            finish(false, QStringLiteral("The khat instance rejected the command."));
        } else if (text.startsWith(QStringLiteral("error "))) {
            finish(false, text.mid(6));
        } else {
            finish(false, QStringLiteral("The khat instance sent an invalid response."));
        }
    });

    connect(&socket, &QLocalSocket::errorOccurred, &loop,
            [&](QLocalSocket::LocalSocketError socketError) {
                if (done) {
                    return;
                }
                const bool retryable = socketError == QLocalSocket::ConnectionRefusedError
                    || socketError == QLocalSocket::ServerNotFoundError;
                if (retryable && elapsed.elapsed() + kReconnectDelayMs < timeoutMs) {
                    reconnect.start(kReconnectDelayMs);
                    return;
                }
                if (socketError == QLocalSocket::PeerClosedError && buffer.isEmpty()) {
                    finish(false, QStringLiteral("The khat instance closed the connection "
                                                 "without a response."));
                    return;
                }
                finish(false, QStringLiteral("Cannot contact the khat instance: %1")
                                  .arg(socket.errorString()));
            });

    connect(&reconnect, &QTimer::timeout, &loop, attempt);
    connect(&deadline, &QTimer::timeout, &loop, [&] {
        finish(false, QStringLiteral("Timed out waiting for the khat instance."));
    });

    deadline.start(timeoutMs);
    attempt();
    if (!done) {
        loop.exec();
    }

    deadline.stop();
    reconnect.stop();
    socket.abort();

    if (response) {
        *response = responseText;
    }
    if (!success && error) {
        *error = errorText;
    }
    return success;
}

bool IpcClient::connectAndSend(const IpcRequest &request, int connectTimeoutMs,
                               QString *error)
{
    abort();
    if (!isValidSocketPath(m_socketPath)) {
        if (error) {
            *error = QStringLiteral("The daemon socket path is invalid.");
        }
        return false;
    }

    m_expectedClose = false;
    m_buffer.clear();
    // Do not parent m_socket to `this`: deleting IpcClient synchronously from a
    // socket signal must never destroy the emitting QLocalSocket while Qt's
    // canReadNotification() frame is still on the stack.
    m_socket = new QLocalSocket(nullptr);
    m_socket->connectToServer(m_socketPath);
    if (!m_socket->waitForConnected(qBound(100, connectTimeoutMs, 10000))) {
        if (error) {
            *error = QStringLiteral("Cannot connect to khatd: %1").arg(m_socket->errorString());
        }
        abort();
        return false;
    }

    connect(m_socket, &QLocalSocket::readyRead, this, &IpcClient::handleReadyRead);
    connect(m_socket, &QLocalSocket::disconnected, this, [this] {
        const QPointer<IpcClient> self(this);
        const bool expected = m_expectedClose;
        if (m_socket) {
            QLocalSocket *socket = m_socket;
            m_socket = nullptr;
            socket->disconnect(this);
            socket->deleteLater();
        }
        m_buffer.clear();
        m_inCallback = true;
        emit disconnected(expected);
        if (self) {
            self->m_inCallback = false;
        }
    });

    return sendMessage(request, error);
}

bool IpcClient::sendMessage(const IpcRequest &request, QString *error)
{
    if (!isConnected()) {
        if (error) {
            *error = QStringLiteral("Not connected to khatd.");
        }
        return false;
    }
    const QByteArray payload = encodeIpcRequest(request);
    if (payload.size() > kMaxCliRequestBytes) {
        if (error) {
            *error = QStringLiteral("The IPC request exceeds the size limit.");
        }
        return false;
    }
    if (m_socket->bytesToWrite() > kMaxOutboundBacklogBytes) {
        if (error) {
            *error = QStringLiteral("The daemon connection backlog is full.");
        }
        return false;
    }
    const qint64 written = m_socket->write(payload);
    if (written != payload.size()) {
        if (error) {
            *error = QStringLiteral("Failed to write IPC request.");
        }
        return false;
    }
    m_socket->flush();
    return true;
}

void IpcClient::closeGracefully()
{
    m_expectedClose = true;
    if (!m_socket) {
        return;
    }
    QLocalSocket *socket = m_socket;
    if (socket->state() == QLocalSocket::ConnectedState) {
        socket->flush();
        socket->disconnectFromServer();
    } else {
        m_socket = nullptr;
        socket->abort();
        socket->deleteLater();
    }
}

void IpcClient::abort()
{
    m_expectedClose = true;
    if (m_socket) {
        QLocalSocket *socket = m_socket;
        m_socket = nullptr;
        socket->disconnect(this);
        if (m_inCallback) {
            // Defer abort/destruction until Qt's active socket notification
            // frame unwinds; deleting QLocalSocket synchronously inside a slot
            // triggered by canReadNotification() crashes inside QtNetwork.
            socket->setParent(nullptr);
            QTimer::singleShot(0, socket, [socket] {
                socket->abort();
                socket->deleteLater();
            });
        } else {
            socket->abort();
            delete socket;
        }
    }
    m_buffer.clear();
}

void IpcClient::handleReadyRead()
{
    if (!m_socket) {
        return;
    }
    const QPointer<IpcClient> self(this);
    const bool prevInCallback = m_inCallback;
    m_inCallback = true;
    struct CallbackReset
    {
        QPointer<IpcClient> self;
        bool prev;
        ~CallbackReset()
        {
            if (self) {
                self->m_inCallback = prev;
            }
        }
    } reset{self, prevInCallback};

    m_buffer.append(m_socket->readAll());
    if (m_buffer.size() > m_maxLineBytes + 2) {
        const QString err = QStringLiteral("Incoming daemon message exceeded the size limit.");
        abort();
        emit protocolError(err);
        return;
    }

    while (self && m_socket) {
        const int newline = m_buffer.indexOf('\n');
        if (newline < 0) {
            break;
        }
        if (newline > m_maxLineBytes) {
            const QString err = QStringLiteral("Incoming daemon message exceeded the size limit.");
            abort();
            emit protocolError(err);
            return;
        }
        QByteArray line = m_buffer.left(newline);
        m_buffer.remove(0, newline + 1);
        if (line.endsWith('\r')) {
            line.chop(1);
        }
        IpcMessage message;
        QString decodeError;
        if (!decodeIpcMessage(line, &message, &decodeError)) {
            abort();
            emit protocolError(decodeError);
            return;
        }
        if (message.isEvent) {
            emit eventReceived(message);
        } else {
            emit replyReceived(message);
        }
        if (!self || !m_socket) {
            return;
        }
    }
}

} // namespace Ipc
