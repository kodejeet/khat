#pragma once

#include "sync/BackoffPolicy.h"
#include "sync/SyncService.h"

#include <QHash>
#include <QList>
#include <QMetaObject>
#include <QObject>
#include <QSet>
#include <QTimer>

class ConnectivityMonitor;

class SyncScheduler : public QObject
{
    Q_OBJECT

public:
    static constexpr int kPushSafetyIntervalMinutes = 24 * 60;

    explicit SyncScheduler(SyncService *sync, QObject *parent = nullptr);

    // Optional. When set, checks are deferred while offline and an immediate
    // check starts when connectivity returns.
    void setConnectivityMonitor(ConnectivityMonitor *monitor);

    // Returns false for intervals outside 5–1440 minutes.
    bool setIntervalMinutes(int minutes);
    int intervalMinutes() const { return m_intervalMinutes; }

    void setAccounts(const QList<SyncAccountRequest> &accounts);
    QList<SyncAccountRequest> accounts() const { return m_accounts; }

    // A healthy Pub/Sub listener switches that account to fallback-only mode:
    // regular interval polling stops and only the daily safety sync remains.
    // When the listener fails, the account returns to normal polling.
    bool setAccountPushHealthy(const QString &accountId, bool healthy);
    bool isAccountPushHealthy(const QString &accountId) const
    {
        return m_pushHealthy.contains(accountId);
    }

    // Primarily used by tests to exercise the safety cadence quickly.
    bool setPushSafetyIntervalMs(int intervalMs);
    qint64 pushSafetyIntervalMs() const { return m_pushSafetyIntervalMs; }

    bool start();
    void stop();
    void setPollingPaused(bool paused);
    bool isPollingPaused() const { return m_pollingPaused; }
    bool checkNow();
    bool checkAccount(const QString &accountId);

    bool isRunning() const { return m_active; }
    bool isCheckRunning() const { return m_checkRunning; }
    bool isCheckDeferredForOffline() const { return m_offlineDeferred; }
    qint64 lastCheckEpoch() const { return m_lastCheckEpoch; }
    qint64 lastSuccessEpoch() const { return m_lastSuccessEpoch; }
    qint64 nextCheckEpoch() const { return m_nextCheckEpoch; }
    qint64 accountNextCheckEpoch(const QString &accountId) const;
    QString lastError() const { return m_lastError; }
    QList<SyncResult> lastResults() const { return m_lastResults; }
    int backoffFailureCount() const;
    int accountBackoffFailureCount(const QString &accountId) const;

signals:
    void checkStarted();
    void checkFinished(const QList<SyncResult> &results);
    void checkDeferred();
    void scheduleChanged();
    void runningChanged();

private slots:
    void runCheck();
    void handleSyncFinished(const SyncResult &result);
    void handleOnlineChanged(bool online);

private:
    void beginCheck(const QList<SyncAccountRequest> &accounts);
    void finishCheck();
    void scheduleEarliest();
    void deferForOffline();
    qint64 intervalMs() const;
    const SyncAccountRequest *findAccount(const QString &accountId) const;

    SyncService *m_sync;
    ConnectivityMonitor *m_connectivity = nullptr;
    QMetaObject::Connection m_connectivityConnection;
    QTimer m_timer;
    QList<SyncAccountRequest> m_accounts;
    QSet<QString> m_pushHealthy;
    QHash<QString, qint64> m_dueAtMs;
    QList<SyncAccountRequest> m_activeCheckAccounts;
    QSet<QString> m_pendingAccounts;
    QList<SyncResult> m_results;
    QList<SyncResult> m_lastResults;
    QHash<QString, BackoffPolicy> m_accountBackoff;
    int m_intervalMinutes = 10;
    qint64 m_pushSafetyIntervalMs =
        static_cast<qint64>(kPushSafetyIntervalMinutes) * 60 * 1000;
    bool m_active = false;
    bool m_pollingPaused = false;
    bool m_checkRunning = false;
    bool m_offlineDeferred = false;
    qint64 m_lastCheckEpoch = 0;
    qint64 m_lastSuccessEpoch = 0;
    qint64 m_nextCheckEpoch = 0;
    QString m_lastError;
};

Q_DECLARE_METATYPE(QList<SyncResult>)
