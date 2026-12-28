#include "notify/NotificationDispatcher.h"

#include "notify/NotificationContent.h"
#include "notify/NotificationService.h"
#include "state/StateDatabase.h"
#include "sync/SyncService.h"

#include <QTimer>

NotificationDispatcher::NotificationDispatcher(SyncService *sync,
                                               NotificationService *service,
                                               StateDatabase *state, QObject *parent)
    : QObject(parent)
    , m_sync(sync)
    , m_service(service)
    , m_state(state)
{
    if (m_service)
        connect(m_service, &NotificationService::resolved, this, &NotificationDispatcher::resolve);
    if (m_sync) {
        connect(m_sync, &SyncService::newMessages, this,
                &NotificationDispatcher::handleNewMessages);
    }
}

void NotificationDispatcher::handleNewMessages(const QString &accountId,
                                               const QList<MessageSummary> &messages)
{
    processMessages(accountId, messages);
}

void NotificationDispatcher::processMessages(const QString &accountId,
                                             const QList<MessageSummary> &messages)
{
    if (m_paused || !m_config.enabled || !m_service || !m_state) {
        return;
    }

    AccountState account;
    QString error;
    if (!m_state->accountState(accountId, &account, &error)) {
        for (const MessageSummary &message : messages) {
            fail(accountId, message.id, error);
        }
        return;
    }

    QList<AccountState> accounts = m_state->accountStates(&error);
    const bool showAccount = accounts.size() > 1;

    for (const MessageSummary &message : messages) {
        if (message.id.isEmpty()) {
            fail(accountId, QString(), QStringLiteral("Message has no ID."));
            continue;
        }

        bool alreadyNotified = false;
        if (!m_state->messageWasNotified(accountId, message.id, &alreadyNotified, &error)) {
            fail(accountId, message.id, error);
            continue;
        }
        if (alreadyNotified || m_inFlight.contains({accountId, message.id})) {
            continue;
        }

        auto content = buildNotificationContent(
            message, account.email, m_config.showPreview, showAccount,
            m_config.priorityAlerts);
        content.receipt = ++m_serial;
        m_inFlight.insert({accountId, message.id});
        m_pending.insert(content.receipt, {accountId, content});
        send(content.receipt);
    }
}

void NotificationDispatcher::forgetAccount(const QString &accountId)
{
    for (auto it = m_pending.begin(); it != m_pending.end();) {
        if (it->account != accountId) {
            ++it;
            continue;
        }
        m_inFlight.remove({accountId, it->content.messageId});
        it = m_pending.erase(it);
    }
}

void NotificationDispatcher::setConfig(const NotificationConfig &config)
{
    if (!config.enabled || (m_config.showPreview && !config.showPreview)) {
        // Never retry a preview after it has been disabled.
        m_pending.clear();
        m_inFlight.clear();
    }
    m_config = config;
}

void NotificationDispatcher::setPaused(bool paused)
{
    if (m_paused == paused) {
        return;
    }
    m_paused = paused;
    if (m_paused) {
        // Cancel any pending retry timers so pausing guarantees no queued email
        // previews are shown until monitoring is resumed.
        m_pending.clear();
        m_inFlight.clear();
    }
}

void NotificationDispatcher::send(quint64 receipt)
{
    if (m_paused) {
        return;
    }
    auto it = m_pending.find(receipt);
    if (it == m_pending.end())
        return;
    ++it->attempts;
    const auto content = it->content;
    QString error;
    if (!m_service->notify(content, &error))
        resolve(receipt, false, true);
}

void NotificationDispatcher::resolve(quint64 receipt, bool accepted, bool retryable)
{
    if (m_paused || !m_pending.contains(receipt))
        return;
    const auto pending = m_pending.value(receipt);
    const QString id = pending.content.messageId;
    if (!accepted && retryable && pending.attempts < 3 && m_pending.size() <= 256) {
        QTimer::singleShot(pending.attempts == 1 ? 2000 : 10000, this,
                           [this, receipt] { send(receipt); });
        fail(pending.account, id, QStringLiteral("Desktop unavailable. Retrying notification."));
        return;
    }
    m_pending.remove(receipt);
    m_inFlight.remove({pending.account, id});
    QString error;
    if (!accepted)
        fail(pending.account, id, QStringLiteral("Desktop did not confirm the notification."));
    else if (!m_state->markNotified(pending.account, id, &error))
        fail(pending.account, id, error);
    else
        emit notificationDelivered(pending.account, id);
}

void NotificationDispatcher::fail(const QString &accountId, const QString &messageId,
                                  const QString &error)
{
    emit notificationFailed(accountId, messageId, error);
}
