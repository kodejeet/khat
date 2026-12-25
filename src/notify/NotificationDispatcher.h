#pragma once

#include "config/AppConfig.h"
#include "model/MessageSummary.h"

#include <QObject>
#include <QHash>
#include <QSet>
#include "notify/NotificationContent.h"

class NotificationService;
class StateDatabase;
class SyncService;

// Delivers notifications for newly recorded Gmail messages and records the
// at-most-once notification bookkeeping in the state database.
class NotificationDispatcher : public QObject
{
    Q_OBJECT

public:
    NotificationDispatcher(SyncService *sync, NotificationService *service,
                           StateDatabase *state, QObject *parent = nullptr);

    void setConfig(const NotificationConfig &config);
    void setPaused(bool paused);
    bool isPaused() const { return m_paused; }
    void forgetAccount(const QString &accountId);
    NotificationConfig config() const { return m_config; }

    // Public for deterministic tests; normally invoked by SyncService.
    void processMessages(const QString &accountId, const QList<MessageSummary> &messages);

signals:
    void notificationDelivered(const QString &accountId, const QString &messageId);
    void notificationFailed(const QString &accountId, const QString &messageId,
                            const QString &error);

private slots:
    void handleNewMessages(const QString &accountId,
                           const QList<MessageSummary> &messages);

private:
    struct Pending {
        QString account;
        NotificationContent content;
        int attempts = 0;
    };
    void send(quint64 receipt);
    void resolve(quint64 receipt, bool accepted, bool retryable);
    QHash<quint64, Pending> m_pending;
    QSet<QPair<QString, QString>> m_inFlight;
    quint64 m_serial = 0;
    void fail(const QString &accountId, const QString &messageId, const QString &error);

    SyncService *m_sync;
    NotificationService *m_service;
    StateDatabase *m_state;
    NotificationConfig m_config = defaultAppConfig().notifications;
    bool m_paused = false;
};
