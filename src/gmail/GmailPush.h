#pragma once

#include "gmail/PushListener.h"
#include "sync/BackoffPolicy.h"

#include <QJsonObject>
#include <QTimer>

class QNetworkAccessManager;
class QNetworkReply;

// One dedicated subscription per account. A hint never advances the durable
// history cursor. Only SyncService commits successfully fetched mail.
class GmailPush final : public PushListener
{
    Q_OBJECT
public:
    GmailPush(QNetworkAccessManager *network, QString email, QString topic,
              QString subscription = QString(), QObject *parent = nullptr);
    ~GmailPush() override;

    void setToken(const QString &token) override;
    void setOnline(bool online) override;
    QString status() const override { return m_status; }
    bool isHealthy() const override { return m_healthy; }
    QString topic() const override { return m_topic; }
    QString subscription() const override { return m_subscription; }
    QString email() const override { return m_email; }
    QString transportName() const override { return QStringLiteral("byok"); }

private:
    enum class Operation { Watch, Pull, Acknowledge };
    void next();
    void cancel();
    void post(Operation op, const QJsonObject &body);
    void finished(Operation op, QNetworkReply *reply);
    void retry(int status, int retryAfter = 0);
    void isolationFailure();
    void setStatus(const QString &status);

    QNetworkAccessManager *const m_network;
    const QString m_email;
    const QString m_topic;
    const QString m_subscription;
    const QString m_subscriptionUrl;
    const bool m_valid = true;
    QString m_token;
    QString m_status;
    QTimer m_timer;
    QNetworkReply *m_reply = nullptr;
    BackoffPolicy m_backoff{2000, 300000};
    qint64 m_renewAt = 0;
    qint64 m_pendingHint = 0;
    qint64 m_firstPublished = 0;
    bool m_online = false;
    bool m_confirmed = false;
    bool m_healthy = false;
};
