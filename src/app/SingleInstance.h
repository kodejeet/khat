#pragma once

#include "ipc/IpcProtocol.h"

#include <QObject>
#include <QString>

#include <functional>
#include <memory>

class QLocalServer;
class QLocalSocket;
class QLockFile;

// One process owns a lock and a private Unix socket in the user runtime
// directory. Additional launches can forward legacy commands or JSON-lines v2
// requests (including streaming UI / OAuth sessions) instead of starting a
// second notifier.
class SingleInstance : public QObject
{
    Q_OBJECT

public:
    using CommandHandler = std::function<bool(const QString &command, QString *message)>;
    using JsonHandler = std::function<bool(const Ipc::IpcRequest &request, QJsonObject *data,
                                           QString *message, QString *error, int *code)>;
    // Return true when the handler takes ownership of the QLocalSocket (it must
    // reply on the socket itself and deleteLater() on disconnect).
    using StreamHandler = std::function<bool(QLocalSocket *socket, const Ipc::IpcRequest &request,
                                             QString *error)>;

    explicit SingleInstance(QString runtimeDir, QObject *parent = nullptr);
    ~SingleInstance() override;

    // Creates the runtime directory and acquires both the lock and socket.
    // A false return normally means another instance owns the lock.
    // The state directory also protects a profile shared by two runtime paths.
    bool acquire(QString *error = nullptr, const QString &stateDir = {});
    bool isPrimary() const;
    QString socketPath() const { return m_socketPath; }

    void setCommandHandler(CommandHandler handler);
    void setJsonHandler(JsonHandler handler);
    void setStreamHandler(StreamHandler handler);

    // Sends one legacy v1 request to the primary instance. Reuses IpcClient.
    bool sendCommand(const QString &command, QString *response = nullptr,
                     QString *error = nullptr, int timeoutMs = 3000);

private:
    void handleNewConnection();
    void handleCommand(QLocalSocket *socket, const QByteArray &line);
    void handleJsonLine(QLocalSocket *socket, const QByteArray &line);
    bool verifyPeerUid(QLocalSocket *socket) const;

    QString m_runtimeDir;
    QString m_socketPath;
    std::unique_ptr<QLockFile> m_lock;
    int m_profileFd = -1;
    QLocalServer *m_server = nullptr;
    CommandHandler m_commandHandler;
    JsonHandler m_jsonHandler;
    StreamHandler m_streamHandler;
    int m_activeClients = 0;
};
