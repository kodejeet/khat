#pragma once

#include "ipc/IpcProtocol.h"

#include <QLocalSocket>
#include <QObject>
#include <QString>

namespace Ipc {

// Thin client over Qt's QLocalSocket for communicating with khatd.
// Supports both bounded one-shot JSON-lines v2 requests and streaming sessions
// (e.g., ui.attach and OAuth authorization progress).
class IpcClient final : public QObject
{
    Q_OBJECT

public:
    explicit IpcClient(QString socketPath, QObject *parent = nullptr);
    ~IpcClient() override;

    QString socketPath() const { return m_socketPath; }
    void setMaxLineBytes(int maxBytes) { m_maxLineBytes = maxBytes; }
    bool isConnected() const;

    // Quick synchronous probe to check whether a daemon socket accepts connections.
    static bool isDaemonReachable(const QString &socketPath, int timeoutMs = 250);

    // Sends one JSON-lines v2 request and waits for its terminal reply.
    // Retries briefly if the server is starting up.
    bool sendRequest(const IpcRequest &request, IpcMessage *reply = nullptr,
                     QString *error = nullptr, int timeoutMs = kDefaultTimeoutMs);

    // Sends a legacy v1 single-line text command and waits for "ok"/"error" response.
    bool sendLegacyCommand(const QString &command, QString *response = nullptr,
                           QString *error = nullptr, int timeoutMs = 3000);

    // Connects asynchronously and immediately writes the initial request.
    bool connectAndSend(const IpcRequest &request, int connectTimeoutMs = 3000,
                        QString *error = nullptr);
    bool sendMessage(const IpcRequest &request, QString *error = nullptr);
    void closeGracefully();
    void abort();

signals:
    void eventReceived(const Ipc::IpcMessage &message);
    void replyReceived(const Ipc::IpcMessage &message);
    void disconnected(bool expected);
    void protocolError(const QString &error);

private:
    void handleReadyRead();

    QString m_socketPath;
    QLocalSocket *m_socket = nullptr;
    QByteArray m_buffer;
    int m_maxLineBytes = kMaxUiSnapshotBytes;
    bool m_expectedClose = false;
    bool m_inCallback = false;
};

} // namespace Ipc
