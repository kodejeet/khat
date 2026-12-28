#include "sync/SyncScheduler.h"

#include "connectivity/ConnectivityMonitor.h"

#include <QDateTime>
#include <QSet>

#include <algorithm>
#include <limits>
#include <utility>

namespace {
constexpr int kMinIntervalMinutes = 5;
constexpr int kMaxIntervalMinutes = 24 * 60;
constexpr qint64 kMinuteMs = 60 * 1000;
constexpr int kMinSafetyIntervalMs = 1000;
constexpr int kMaxSafetyIntervalMs = 7 * 24 * 60 * 60 * 1000;

qint64 nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}
} // namespace

SyncScheduler::SyncScheduler(SyncService *sync, QObject *parent)
    : QObject(parent)
    , m_sync(sync)
{
    qRegisterMetaType<QList<SyncResult>>("QList<SyncResult>");
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &SyncScheduler::runCheck);
    if (m_sync) {
        connect(m_sync, &SyncService::syncCancelled, this, [this](const QString &id) {
            if (m_pendingAccounts.remove(id) && m_pendingAccounts.isEmpty())
                finishCheck();
        });
        connect(m_sync, &SyncService::syncFinished, this,
                &SyncScheduler::handleSyncFinished);
    }
}

qint64 SyncScheduler::intervalMs() const
{
    return static_cast<qint64>(m_intervalMinutes) * kMinuteMs;
}

const SyncAccountRequest *SyncScheduler::findAccount(const QString &accountId) const
{
    for (const SyncAccountRequest &account : m_accounts) {
        if (account.accountId == accountId) {
            return &account;
        }
    }
    return nullptr;
}

qint64 SyncScheduler::accountNextCheckEpoch(const QString &accountId) const
{
    if (!m_active || m_pollingPaused || !findAccount(accountId)) {
        return 0;
    }
    if (m_connectivity && !m_connectivity->isOnline()) {
        return 0;
    }
    const auto it = m_dueAtMs.constFind(accountId);
    if (it == m_dueAtMs.cend()) {
        return 0;
    }
    return it.value() / 1000;
}

bool SyncScheduler::setIntervalMinutes(int minutes)
{
    if (minutes < kMinIntervalMinutes || minutes > kMaxIntervalMinutes) {
        return false;
    }
    if (m_intervalMinutes == minutes)
        return true;
    m_intervalMinutes = minutes;
    if (m_active && !m_pollingPaused && !m_checkRunning && m_timer.isActive()) {
        const qint64 now = nowMs();
        for (const SyncAccountRequest &account : std::as_const(m_accounts)) {
            if (!m_pushHealthy.contains(account.accountId)) {
                m_dueAtMs.insert(account.accountId, now + intervalMs());
            }
        }
        scheduleEarliest();
    }
    return true;
}

bool SyncScheduler::setPushSafetyIntervalMs(int intervalMs)
{
    if (intervalMs < kMinSafetyIntervalMs || intervalMs > kMaxSafetyIntervalMs) {
        return false;
    }
    if (m_pushSafetyIntervalMs == intervalMs)
        return true;
    m_pushSafetyIntervalMs = intervalMs;
    if (m_active && !m_pollingPaused && !m_checkRunning && m_timer.isActive()) {
        const qint64 now = nowMs();
        for (const SyncAccountRequest &account : std::as_const(m_accounts)) {
            if (m_pushHealthy.contains(account.accountId)) {
                m_dueAtMs.insert(account.accountId, now + m_pushSafetyIntervalMs);
            }
        }
        scheduleEarliest();
    }
    return true;
}

bool SyncScheduler::setAccountPushHealthy(const QString &accountId, bool healthy)
{
    if (accountId.isEmpty()) {
        return false;
    }
    if (!findAccount(accountId)) {
        m_pushHealthy.remove(accountId);
        m_dueAtMs.remove(accountId);
        return false;
    }
    const bool wasHealthy = m_pushHealthy.contains(accountId);
    if (wasHealthy == healthy) {
        return false;
    }
    if (healthy) {
        m_pushHealthy.insert(accountId);
    } else {
        m_pushHealthy.remove(accountId);
    }

    const qint64 now = nowMs();
    if (healthy) {
        // Pause regular polling for this account. If a check is already in
        // flight, finishCheck() applies the mode that is current at completion.
        m_dueAtMs.insert(accountId, now + m_pushSafetyIntervalMs);
    } else {
        // A lost/failed listener resumes normal polling immediately.
        m_dueAtMs.insert(accountId, now);
    }
    if (m_active && !m_checkRunning) {
        scheduleEarliest();
    }
    return true;
}

void SyncScheduler::setConnectivityMonitor(ConnectivityMonitor *monitor)
{
    if (m_connectivity == monitor) {
        return;
    }
    if (m_connectivityConnection) {
        disconnect(m_connectivityConnection);
    }
    m_connectivity = monitor;
    if (m_connectivity) {
        m_connectivityConnection = connect(
            m_connectivity, &ConnectivityMonitor::onlineChanged, this,
            &SyncScheduler::handleOnlineChanged);
        if (!m_connectivity->isOnline()) {
            deferForOffline();
        }
    }
}

int SyncScheduler::backoffFailureCount() const
{
    int maxFailures = 0;
    for (auto it = m_accountBackoff.cbegin(); it != m_accountBackoff.cend(); ++it) {
        maxFailures = qMax(maxFailures, it.value().failureCount());
    }
    return maxFailures;
}

int SyncScheduler::accountBackoffFailureCount(const QString &accountId) const
{
    const auto it = m_accountBackoff.constFind(accountId);
    return it == m_accountBackoff.cend() ? 0 : it.value().failureCount();
}

void SyncScheduler::setAccounts(const QList<SyncAccountRequest> &accounts)
{
    QList<SyncAccountRequest> deduped;
    QSet<QString> ids;
    for (const SyncAccountRequest &account : accounts) {
        if (account.accountId.isEmpty() || ids.contains(account.accountId)) {
            continue;
        }
        ids.insert(account.accountId);
        deduped.append(account);
    }

    QSet<QString> previousIds;
    for (const SyncAccountRequest &account : std::as_const(m_accounts))
        previousIds.insert(account.accountId);
    for (const QString &id : std::as_const(previousIds)) {
        if (!ids.contains(id)) {
            m_pushHealthy.remove(id);
            m_dueAtMs.remove(id);
            m_accountBackoff.remove(id);
        }
    }
    const bool idsChanged = previousIds != ids;
    const qint64 now = nowMs();
    for (const QString &id : std::as_const(ids)) {
        if (!previousIds.contains(id)) {
            m_dueAtMs.insert(id, now);
        }
    }
    m_accounts = deduped;
    // Token rotation and preference updates keep existing due times. Only a
    // changed account set needs to recompute the timer.
    if (idsChanged && m_active && !m_checkRunning) {
        scheduleEarliest();
    }
}

bool SyncScheduler::start()
{
    if (m_active || !m_sync) {
        return false;
    }
    m_active = true;
    m_accountBackoff.clear();
    m_offlineDeferred = false;
    emit runningChanged();
    if (m_connectivity && !m_connectivity->isOnline()) {
        emit checkDeferred();
        deferForOffline();
        return true;
    }
    if (m_pollingPaused) {
        m_timer.stop();
        m_nextCheckEpoch = 0;
        emit scheduleChanged();
        return true;
    }
    beginCheck(m_accounts);
    return true;
}

void SyncScheduler::setPollingPaused(bool paused)
{
    if (m_pollingPaused == paused) {
        return;
    }
    m_pollingPaused = paused;
    if (m_pollingPaused) {
        m_timer.stop();
        m_nextCheckEpoch = 0;
        emit scheduleChanged();
        return;
    }
    if (m_active && !m_checkRunning) {
        const qint64 now = nowMs();
        for (const SyncAccountRequest &account : std::as_const(m_accounts)) {
            if (!m_pushHealthy.contains(account.accountId)) {
                m_dueAtMs.insert(account.accountId, now);
            }
        }
        scheduleEarliest();
    } else {
        emit scheduleChanged();
    }
}

void SyncScheduler::stop()
{
    const bool wasActive = m_active;
    m_active = false;
    m_offlineDeferred = false;
    m_timer.stop();
    m_nextCheckEpoch = 0;
    if (wasActive) {
        emit runningChanged();
        emit scheduleChanged();
    }
}

bool SyncScheduler::checkNow()
{
    if (!m_active || m_checkRunning || !m_sync) {
        return false;
    }
    if (m_connectivity && !m_connectivity->isOnline()) {
        m_offlineDeferred = true;
        emit checkDeferred();
        return false;
    }
    m_timer.stop();
    beginCheck(m_accounts);
    return true;
}

bool SyncScheduler::checkAccount(const QString &accountId)
{
    if (!m_active || m_checkRunning || !m_sync) {
        return false;
    }
    const SyncAccountRequest *account = findAccount(accountId);
    if (!account) {
        return false;
    }
    if (m_connectivity && !m_connectivity->isOnline()) {
        m_offlineDeferred = true;
        emit checkDeferred();
        return false;
    }
    m_timer.stop();
    beginCheck({*account});
    return true;
}

void SyncScheduler::handleOnlineChanged(bool online)
{
    if (!m_active) {
        return;
    }
    if (!online) {
        if (m_checkRunning || m_timer.isActive()) {
            m_offlineDeferred = true;
        }
        m_timer.stop();
        m_nextCheckEpoch = 0;
        emit scheduleChanged();
        return;
    }

    if (m_checkRunning) {
        m_offlineDeferred = true;
        return;
    }
    m_offlineDeferred = false;
    m_timer.stop();
    if (m_pollingPaused) {
        m_nextCheckEpoch = 0;
        emit scheduleChanged();
        return;
    }
    beginCheck(m_accounts);
}

void SyncScheduler::runCheck()
{
    if (!m_active || m_pollingPaused || m_checkRunning || !m_sync) {
        return;
    }
    if (m_connectivity && !m_connectivity->isOnline()) {
        emit checkDeferred();
        deferForOffline();
        return;
    }

    QList<SyncAccountRequest> due;
    if (m_accounts.isEmpty()) {
        beginCheck(due);
        return;
    }
    const qint64 now = nowMs();
    for (const SyncAccountRequest &account : std::as_const(m_accounts)) {
        const auto it = m_dueAtMs.constFind(account.accountId);
        if (it == m_dueAtMs.cend() || it.value() <= now) {
            due.append(account);
        }
    }
    if (due.isEmpty()) {
        scheduleEarliest();
        return;
    }
    beginCheck(due);
}

void SyncScheduler::beginCheck(const QList<SyncAccountRequest> &accounts)
{
    m_timer.stop();
    m_checkRunning = true;
    m_offlineDeferred = false;
    m_pendingAccounts.clear();
    m_results.clear();
    m_activeCheckAccounts = accounts;
    m_lastCheckEpoch = QDateTime::currentSecsSinceEpoch();
    m_nextCheckEpoch = 0;
    m_lastError.clear();
    emit scheduleChanged();
    emit checkStarted();

    if (accounts.isEmpty()) {
        finishCheck();
        return;
    }

    for (const SyncAccountRequest &account : accounts) {
        QString startError;
        if (m_sync->syncAccount(account, &startError)) {
            m_pendingAccounts.insert(account.accountId);
            continue;
        }

        SyncResult failure;
        failure.accountId = account.accountId;
        failure.success = false;
        failure.error = startError;
        failure.errorKind = account.accessToken.isEmpty()
            ? GmailErrorKind::NoToken
            : GmailErrorKind::Internal;
        m_results.append(failure);
        if (m_lastError.isEmpty()) {
            m_lastError = startError;
        }
    }

    if (m_pendingAccounts.isEmpty()) {
        finishCheck();
    }
}

void SyncScheduler::handleSyncFinished(const SyncResult &result)
{
    if (!m_checkRunning || !m_pendingAccounts.contains(result.accountId)) {
        return;
    }
    m_pendingAccounts.remove(result.accountId);
    m_results.append(result);
    if (m_pendingAccounts.isEmpty()) {
        finishCheck();
    }
}

void SyncScheduler::finishCheck()
{
    if (!m_checkRunning) {
        return;
    }
    m_checkRunning = false;
    m_lastResults = m_results;

    bool allSuccess = true;
    for (const SyncResult &result : std::as_const(m_results)) {
        if (!result.success) {
            allSuccess = false;
            if (m_lastError.isEmpty()) {
                m_lastError = result.error;
            }
        }
    }

    const qint64 finishMs = nowMs();
    if (allSuccess) {
        m_lastSuccessEpoch = finishMs / 1000;
        m_lastError.clear();
    }

    QSet<QString> completedAccounts;
    for (const SyncResult &result : std::as_const(m_results)) {
        completedAccounts.insert(result.accountId);
        if (!findAccount(result.accountId)) {
            m_accountBackoff.remove(result.accountId);
            continue;
        }
        if (result.success) {
            m_accountBackoff.remove(result.accountId);
            const qint64 cadenceMs = m_pushHealthy.contains(result.accountId)
                ? m_pushSafetyIntervalMs
                : intervalMs();
            m_dueAtMs.insert(result.accountId, finishMs + cadenceMs);
        } else {
            const qint64 accountBackoffMs =
                m_accountBackoff[result.accountId].nextDelayMs(result.retryAfterSeconds);
            m_dueAtMs.insert(result.accountId, finishMs + accountBackoffMs);
        }
    }
    // A canceled account may have no result; keep any surviving account
    // scheduled instead of leaving it without a due time.
    for (const SyncAccountRequest &account : std::as_const(m_activeCheckAccounts)) {
        if (!completedAccounts.contains(account.accountId)
            && findAccount(account.accountId)) {
            const qint64 cadenceMs = m_pushHealthy.contains(account.accountId)
                ? m_pushSafetyIntervalMs
                : intervalMs();
            m_dueAtMs.insert(account.accountId, finishMs + cadenceMs);
        }
    }

    const bool reconnect = m_offlineDeferred && m_connectivity
        && m_connectivity->isOnline();
    scheduleEarliest();

    const auto results = m_lastResults;
    emit checkFinished(results);
    if (reconnect && m_offlineDeferred)
        checkNow();
}

void SyncScheduler::deferForOffline()
{
    m_offlineDeferred = m_active;
    m_timer.stop();
    m_nextCheckEpoch = 0;
    emit scheduleChanged();
}

void SyncScheduler::scheduleEarliest()
{
    if (!m_active || m_pollingPaused) {
        m_timer.stop();
        m_nextCheckEpoch = 0;
        emit scheduleChanged();
        return;
    }
    if (m_connectivity && !m_connectivity->isOnline()) {
        deferForOffline();
        return;
    }
    qint64 delayMs = 0;
    if (m_accounts.isEmpty()) {
        delayMs = intervalMs();
    } else {
        const qint64 now = nowMs();
        qint64 earliest = std::numeric_limits<qint64>::max();
        for (const SyncAccountRequest &account : std::as_const(m_accounts)) {
            const auto it = m_dueAtMs.constFind(account.accountId);
            earliest = qMin(earliest, it == m_dueAtMs.cend() ? now : it.value());
        }
        delayMs = qMax<qint64>(0, earliest - now);
    }
    delayMs = qBound<qint64>(1000, delayMs, 2'147'483'647LL);
    m_nextCheckEpoch = QDateTime::currentSecsSinceEpoch()
        + qMax<qint64>(1, delayMs / 1000);
    m_timer.start(static_cast<int>(delayMs));
    emit scheduleChanged();
}
