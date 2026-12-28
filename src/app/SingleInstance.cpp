#include "app/SingleInstance.h"

#include "ipc/IpcClient.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPointer>
#include <QTimer>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>

#include <memory>
#include <utility>

SingleInstance::SingleInstance(QString runtimeDir, QObject *parent)
    : QObject(parent)
    , m_runtimeDir(QDir::cleanPath(std::move(runtimeDir)))
    , m_socketPath(Ipc::instanceSocketPath(m_runtimeDir))
{
}

SingleInstance::~SingleInstance()
{
    if (m_server) {
        m_server->close();
        QLocalServer::removeServer(m_socketPath);
    }
    m_lock.reset();
    if (m_profileFd >= 0) {
        ::close(m_profileFd);
    }
}

bool SingleInstance::acquire(QString *error, const QString &stateDir)
{
    if (isPrimary()) {
        return true;
    }
    if (m_runtimeDir.isEmpty() || m_runtimeDir == QStringLiteral(".")) {
        if (error) {
            *error = QStringLiteral("The user runtime directory is unavailable.");
        }
        return false;
    }

    QDir directory(m_runtimeDir);
    if (!directory.exists() && !directory.mkpath(QStringLiteral("."))) {
        if (error) {
            *error = QStringLiteral("Cannot create the runtime directory: %1")
                         .arg(m_runtimeDir);
        }
        return false;
    }
    const QString absoluteRuntimeDir = directory.absolutePath();
    if (!QFile::setPermissions(absoluteRuntimeDir,
                               QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner)) {
        if (error) {
            *error = QStringLiteral("Cannot secure the runtime directory: %1")
                         .arg(absoluteRuntimeDir);
        }
        return false;
    }
    m_runtimeDir = absoluteRuntimeDir;
    m_socketPath = Ipc::instanceSocketPath(m_runtimeDir);
    if (!Ipc::isValidSocketPath(m_socketPath)) {
        if (error) {
            *error = QStringLiteral("The runtime socket path is too long.");
        }
        return false;
    }

    m_lock = std::make_unique<QLockFile>(m_runtimeDir + QStringLiteral("/instance.lock"));
    // A daemon can legitimately own this lock for the whole login session.
    m_lock->setStaleLockTime(0);
    if (!m_lock->tryLock(0)) {
        if (error) {
            *error = m_lock->error() == QLockFile::LockFailedError
                ? QStringLiteral("Another khat instance is already running.")
                : QStringLiteral("Cannot acquire the khat instance lock: %1")
                      .arg(m_lock->error() == QLockFile::PermissionError
                               ? QStringLiteral("permission denied")
                               : QStringLiteral("unavailable"));
        }
        m_lock.reset();
        return false;
    }

    // Runtime files can disappear, and shell and desktop clients can have
    // different XDG_RUNTIME_DIR values. Keep an independent kernel lock on
    // the directory containing the mail state. No polling or stale lock file.
    if (!stateDir.isEmpty()) {
        if (QDir().mkpath(stateDir)) {
            m_profileFd = ::open(QFile::encodeName(stateDir).constData(),
                                 O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        }
        if (m_profileFd < 0 || ::flock(m_profileFd, LOCK_EX | LOCK_NB) != 0) {
            if (error) {
                *error = m_profileFd >= 0 && errno == EWOULDBLOCK
                    ? QStringLiteral("Another khat instance owns this mail profile.")
                    : QStringLiteral("Cannot lock the khat state directory.");
            }
            if (m_profileFd >= 0) {
                ::close(m_profileFd);
            }
            m_profileFd = -1;
            m_lock.reset();
            return false;
        }
    }

    // Only the profile owner may replace a stale endpoint.
    QLocalServer::removeServer(m_socketPath);
    m_server = new QLocalServer(this);
    m_server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_server->listen(m_socketPath)) {
        if (error) {
            *error = QStringLiteral("Cannot listen for khat commands: %1")
                         .arg(m_server->errorString());
        }
        delete m_server;
        m_server = nullptr;
        if (m_profileFd >= 0) {
            ::close(m_profileFd);
        }
        m_profileFd = -1;
        m_lock.reset();
        return false;
    }
    connect(m_server, &QLocalServer::newConnection, this,
            &SingleInstance::handleNewConnection);
    return true;
}

bool SingleInstance::isPrimary() const
{
    return m_lock && m_lock->isLocked() && m_server && m_server->isListening();
}

void SingleInstance::setCommandHandler(CommandHandler handler)
{
    m_commandHandler = std::move(handler);
}

void SingleInstance::setJsonHandler(JsonHandler handler)
{
    m_jsonHandler = std::move(handler);
}

void SingleInstance::setStreamHandler(StreamHandler handler)
{
    m_streamHandler = std::move(handler);
}

bool SingleInstance::sendCommand(const QString &command, QString *response,
                                 QString *error, int timeoutMs)
{
    Ipc::IpcClient client(m_socketPath);
    return client.sendLegacyCommand(command, response, error, timeoutMs);
}

bool SingleInstance::verifyPeerUid(QLocalSocket *socket) const
{
#ifdef SO_PEERCRED
    const qintptr descriptor = socket->socketDescriptor();
    if (descriptor < 0) {
        return false;
    }
    ucred credentials{};
    socklen_t length = sizeof(credentials);
    if (::getsockopt(static_cast<int>(descriptor), SOL_SOCKET, SO_PEERCRED,
                     &credentials, &length)
        != 0) {
        return false;
    }
    return credentials.uid == ::geteuid();
#else
    Q_UNUSED(socket)
    return true;
#endif
}

void SingleInstance::handleNewConnection()
{
    if (!m_server) {
        return;
    }
    while (QLocalSocket *socket = m_server->nextPendingConnection()) {
        if (m_activeClients >= Ipc::kMaxConcurrentClients || !verifyPeerUid(socket)) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        ++m_activeClients;
        auto buffer = std::make_shared<QByteArray>();
        auto slotReleased = std::make_shared<bool>(false);
        const QPointer<SingleInstance> safeSelf(this);
        auto releaseSlot = [safeSelf, slotReleased] {
            if (*slotReleased) {
                return;
            }
            *slotReleased = true;
            if (safeSelf && safeSelf->m_activeClients > 0) {
                --safeSelf->m_activeClients;
            }
        };
        auto *idleTimer = new QTimer(socket);
        idleTimer->setSingleShot(true);
        idleTimer->start(Ipc::kClientIdleTimeoutMs);
        connect(idleTimer, &QTimer::timeout, socket, [socket] {
            if (!socket->property("commandHandled").toBool()) {
                socket->abort();
            }
        });
        // Context is `socket` (not `this`) so handing a stream socket off via
        // socket->disconnect(this, ...) preserves slot accounting until close.
        connect(socket, &QLocalSocket::disconnected, socket, releaseSlot);
        connect(socket, &QObject::destroyed, socket, releaseSlot);
        connect(socket, &QLocalSocket::disconnected, this, [socket] {
            socket->deleteLater();
        });
        connect(socket, &QLocalSocket::readyRead, this,
                [this, socket, buffer, idleTimer] {
                    if (socket->property("commandHandled").toBool()) {
                        return;
                    }
                    buffer->append(socket->readAll());
                    if (buffer->size() > Ipc::kMaxCliRequestBytes + 2) {
                        idleTimer->stop();
                        socket->setProperty("commandHandled", true);
                        const bool looksJson = buffer->trimmed().startsWith('{');
                        if (looksJson) {
                            QPointer<QLocalSocket> safeSock(socket);
                            const QByteArray reply = Ipc::encodeIpcReply(
                                0, false, static_cast<int>(Ipc::ExitCode::Usage), {}, {},
                                QStringLiteral("IPC request exceeded the size limit."));
                            if (safeSock) {
                                safeSock->write(reply);
                            }
                            if (safeSock) {
                                safeSock->flush();
                            }
                            if (safeSock) {
                                safeSock->disconnectFromServer();
                            }
                        } else {
                            handleCommand(socket, QByteArray());
                        }
                        return;
                    }

                    const int newline = buffer->indexOf('\n');
                    if (newline < 0) {
                        return;
                    }
                    idleTimer->stop();
                    QByteArray line = buffer->left(newline);
                    if (line.endsWith('\r')) {
                        line.chop(1);
                    }
                    socket->setProperty("commandHandled", true);
                    if (line.trimmed().startsWith('{')) {
                        handleJsonLine(socket, line);
                    } else {
                        handleCommand(socket, line);
                    }
                });
    }
}

void SingleInstance::handleCommand(QLocalSocket *socket, const QByteArray &line)
{
    const QString command = QString::fromUtf8(line).trimmed();
    bool accepted = false;
    QString message;

    if (command.isEmpty()) {
        message = QStringLiteral("The command is empty or too long.");
    } else if (!m_commandHandler) {
        message = QStringLiteral("The notifier is still starting.");
    } else {
        accepted = m_commandHandler(command, &message);
        if (!accepted && message.isEmpty()) {
            message = QStringLiteral("The command failed.");
        }
    }

    QByteArray response = accepted ? QByteArrayLiteral("ok") : QByteArrayLiteral("error");
    const QString clean = Ipc::sanitizeLineText(message, 512);
    if (!clean.isEmpty()) {
        response += ' ';
        response += clean.toUtf8();
    }
    response += '\n';

    QPointer<QLocalSocket> safeSock(socket);
    if (safeSock) {
        safeSock->write(response);
    }
    if (safeSock) {
        safeSock->flush();
    }
    if (safeSock) {
        safeSock->disconnectFromServer();
    }
}

void SingleInstance::handleJsonLine(QLocalSocket *socket, const QByteArray &line)
{
    QPointer<QLocalSocket> safeSock(socket);
    Ipc::IpcRequest request;
    QString parseError;
    if (!Ipc::decodeIpcRequest(line, &request, &parseError)) {
        if (safeSock) {
            safeSock->write(Ipc::encodeIpcReply(
                0, false, static_cast<int>(Ipc::ExitCode::Usage), {}, {}, parseError));
        }
        if (safeSock) {
            safeSock->flush();
        }
        if (safeSock) {
            safeSock->disconnectFromServer();
        }
        return;
    }

    if (m_streamHandler) {
        QString streamError;
        // Disconnect framing handler before handing socket off so the stream
        // owner receives subsequent lines cleanly without double handling.
        const bool isStream = m_streamHandler(socket, request, &streamError);
        if (isStream) {
            if (safeSock) {
                safeSock->disconnect(this, nullptr, nullptr, nullptr);
            }
            // Active-client slot stays held until the streaming socket closes or
            // is destroyed (tracked by the socket-context releaseSlot handler).
            return;
        }
        if (!streamError.isEmpty()) {
            if (safeSock) {
                safeSock->write(Ipc::encodeIpcReply(
                    request.id, false, static_cast<int>(Ipc::ExitCode::Error), {}, {},
                    Ipc::sanitizeLineText(streamError, 512)));
            }
            if (safeSock) {
                safeSock->flush();
            }
            if (safeSock) {
                safeSock->disconnectFromServer();
            }
            return;
        }
    }

    if (!m_jsonHandler) {
        if (safeSock) {
            safeSock->write(Ipc::encodeIpcReply(
                request.id, false, static_cast<int>(Ipc::ExitCode::Unavailable), {}, {},
                QStringLiteral("The notifier is still starting.")));
        }
        if (safeSock) {
            safeSock->flush();
        }
        if (safeSock) {
            safeSock->disconnectFromServer();
        }
        return;
    }

    QJsonObject data;
    QString message;
    QString error;
    int code = static_cast<int>(Ipc::ExitCode::Ok);
    const bool ok = m_jsonHandler(request, &data, &message, &error, &code);
    if (!ok && code == static_cast<int>(Ipc::ExitCode::Ok)) {
        code = static_cast<int>(Ipc::ExitCode::Error);
    }
    if (!ok && error.isEmpty()) {
        error = QStringLiteral("The command failed.");
    }
    const QByteArray reply = Ipc::encodeIpcReply(
        request.id, ok, code, data, Ipc::sanitizeLineText(message, 1024),
        Ipc::sanitizeLineText(error, 1024));
    const bool largeReadCmd = request.cmd == QStringLiteral("status.get")
        || request.cmd == QStringLiteral("account.list")
        || request.cmd == QStringLiteral("service.status")
        || request.cmd == QStringLiteral("config.get")
        || request.cmd == QStringLiteral("oauth.status");
    const int maxBytes = largeReadCmd ? Ipc::kMaxCliStatusResponseBytes
                                      : Ipc::kMaxCliResponseBytes;
    if (safeSock) {
        if (reply.size() > maxBytes) {
            safeSock->write(Ipc::encodeIpcReply(
                request.id, false, static_cast<int>(Ipc::ExitCode::Error), {}, {},
                QStringLiteral("The daemon response exceeded the size limit.")));
        } else {
            safeSock->write(reply);
        }
    }
    if (safeSock) {
        safeSock->flush();
    }
    if (safeSock) {
        safeSock->disconnectFromServer();
    }
}
