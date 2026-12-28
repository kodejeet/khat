#pragma once

#include "gmail/PushListener.h"
#include "sync/BackoffPolicy.h"

#include <QTimer>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

// Mode A default push transport: connects to a lightweight HTTPS SSE relay
// operated under the app's verified domain. The relay never receives Gmail
// OAuth access/refresh tokens or message bodies; it only exchanges a Google
// ID token (openid email) for a short-lived mailbox-scoped session token and
// forwards {historyId} wake-up hints.
class RelayPush final : public PushListener
{
    Q_OBJECT

public:
    RelayPush(QNetworkAccessManager *network,
              QString email,
              QString relayUrl,
              QString watchTopic = QString(),
              QUrl gmailApiBaseUrl = QUrl(QStringLiteral("https://gmail.googleapis.com/gmail/v1")),
              QObject *parent = nullptr);
    ~RelayPush() override;

    void setToken(const QString &token) override;
    void setIdentityToken(const QString &idToken) override;
    void setOnline(bool online) override;
    QString status() const override { return m_status; }
    bool isHealthy() const override { return m_healthy; }
    QString email() const override { return m_email; }
    QString transportName() const override { return QStringLiteral("relay"); }
    QString topic() const override { return m_watchTopic; }
    QString relayUrl() const override { return m_relayUrl; }

private:
    enum class Operation { Session, Watch, Stream };

    void next();
    void cancel();
    void startSession();
    void startWatch();
    void startStream();
    void handleReplyFinished(Operation op, QNetworkReply *reply);
    void handleStreamReadyRead(QNetworkReply *reply);
    void consumeSseBlock(const QByteArray &block);
    void retry(int httpStatus, int retryAfter = 0, const QString &reason = QString());
    void setStatus(const QString &status);
    QString normalizedRelayBase() const;
    QUrl watchEndpoint() const;

    QNetworkAccessManager *const m_network;
    const QString m_email;
    const QString m_relayUrl;
    QString m_watchTopic;
    const QUrl m_gmailApiBaseUrl;
    const bool m_valid = false;
    QString m_token;
    QString m_idToken;
    QString m_sessionToken;
    qint64 m_sessionExpiresAt = 0;
    qint64 m_renewAt = 0;
    QString m_status;
    QByteArray m_sseBuffer;
    QTimer m_timer;
    QTimer m_watchTimer;
    QNetworkReply *m_reply = nullptr;
    QNetworkReply *m_watchReply = nullptr;
    BackoffPolicy m_backoff{2000, 300000};
    bool m_online = false;
    bool m_healthy = false;
};
