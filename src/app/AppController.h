#pragma once

#include "config/AppPaths.h"
#include "config/ConfigStore.h"
#include "connectivity/ConnectivityMonitor.h"
#include "state/StateDatabase.h"
#include "sync/SyncScheduler.h"
#include "sync/SyncService.h"

#include <QHash>
#include <QList>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QUrl>

#include <cstdint>
#include <functional>
#include <memory>

class AccessTokenProvider;
class PushListener;
class NotificationBackend;
class NotificationDispatcher;
class NotificationService;
class OAuthManager;
class PowerMonitor;

struct AppControllerOptions
{
    AppPaths paths;
    QUrl gmailApiBaseUrl =
        QUrl(QStringLiteral("https://gmail.googleapis.com/gmail/v1"));
    bool subscribeToSleep = true;
    std::shared_ptr<QNetworkAccessManager> syncNetwork; // Optional test transport.
};

struct OAuthClientStatus
{
    QString source; // "built-in" or "custom-override"
    QString path;
    bool valid = false;
    QString error;
};

// Owns the long-lived background application stack. The settings window is
// created only when requested and may be closed without stopping polling.
class AppController : public QObject
{
    Q_OBJECT

public:
    // A provided token provider bypasses the production OAuth manager. Tests
    // may inject an OAuthManager configured with fake endpoints and storage.
    explicit AppController(
        AppControllerOptions options,
        std::shared_ptr<AccessTokenProvider> tokenProvider = {},
        std::shared_ptr<OAuthManager> oauthManager = {},
        QObject *parent = nullptr);
    ~AppController() override;

    bool initialize(QString *error = nullptr);
    void shutdown();
    bool isInitialized() const { return m_initialized; }

    // Rebuilds account requests after authorization/token changes.
    void reloadAccounts();

    // Compatibility snapshot/command methods used by SettingsWindow and tests.
    // DaemonCommandRouter uses the typed methods below for v2 IPC.
    QJsonObject settingsSnapshot();
    void handleSettingsCommand(const QJsonObject &command);

    // Typed domain operations (single authoritative daemon state).
    using RemovalCallback = std::function<void(
        bool ok, int code, const QString &message, const QString &warning,
        const QString &error)>;
    bool checkNow(QString *message = nullptr, int *code = nullptr);
    bool checkAccount(const QString &accountId, QString *message = nullptr, int *code = nullptr);
    bool setPollingPaused(bool paused, QString *message = nullptr);
    bool setPubSubPaused(bool paused, QString *message = nullptr);
    bool setMonitoringPaused(bool paused, QString *message = nullptr);
    bool updateConfigPatch(const QJsonObject &patch, QString *error = nullptr);
    bool updateAccount(const QString &accountId, const QJsonObject &patch,
                       QString *error = nullptr, int *code = nullptr);
    bool removeAccount(const QString &accountId, QString *error = nullptr, int *code = nullptr,
                       RemovalCallback onComplete = {});
    bool beginAddAccount(QString *error = nullptr, int *code = nullptr, bool openBrowser = true);
    bool beginReauthorizeAccount(const QString &accountId, QString *error = nullptr,
                                 int *code = nullptr, bool openBrowser = true);
    bool cancelAuthorization(QString *message = nullptr);
    bool sendTestNotification(std::function<void(bool ok, const QString &error)> callback,
                              QString *error = nullptr);

    QString resolveAccountId(const QString &selector) const;
    QString pushStatusForAccount(const QString &accountId) const;
    bool hasCachedToken(const QString &accountId) const;
    bool hasPubSubGrant(const QString &accountId) const;
    bool hasPendingOperation() const;
    bool hasPendingRemovals() const { return !m_pendingRemovals.isEmpty(); }
    bool isAuthorizing() const;
    OAuthClientStatus oauthClientStatus() const;
    static bool validateFiles(const AppPaths &paths, QStringList *errors,
                              OAuthClientStatus *oauthStatus = nullptr);

    uint64_t configRevision() const { return m_configRevision; }
    QString accountMessage() const { return m_accountMessage; }
    bool accountMessageIsError() const { return m_accountMessageIsError; }
    QString notificationError() const { return m_notificationError; }
    QString lastNotificationError() const { return m_lastNotificationError; }
    QString lastAuthorizationUrl() const { return m_lastAuthorizationUrl; }
    QString pushStatus() const;
    const AppPaths &paths() const { return m_options.paths; }

    bool isSuspended() const { return m_suspended; }
    bool isPollingPaused() const { return m_pollingPaused; }
    bool isPubSubPaused() const { return m_pubsubPaused; }
    bool isMonitoringPaused() const { return m_pollingPaused; }
    bool isWaitingForAuthorization() const
    {
        return m_accountsAwaitingAuthorization > 0;
    }
    int accountsAwaitingAuthorization() const
    {
        return m_accountsAwaitingAuthorization;
    }

    ConfigStore *configStore() { return &m_config; }
    const ConfigStore *configStore() const { return &m_config; }
    StateDatabase *stateDatabase() { return &m_state; }
    ConnectivityMonitor *connectivityMonitor() { return &m_connectivity; }
    SyncScheduler *scheduler() { return &m_scheduler; }
    OAuthManager *oauthManager() const { return m_oauthManager.get(); }

public slots:
    void suspend();
    void resume();

signals:
    void stopping();
    void settingsChanged();
    void addAccountRequested();
    void reauthorizeAccountRequested(const QString &accountId);
    void accountRemoved(const QString &accountId);
    void removalsFinished();
    void authorizationUrlReady(const QUrl &url);
    void authorizationBrowserFailed(const QUrl &url, const QString &error);
    void authorizationFinished(const QString &accountId, const QString &email, bool newAccount);
    void authorizationFailed(const QString &error);
    void syncBatchFinished();

private:
    void applyConfiguration(const AppConfig &config);
    void setupSleepMonitoring();
    void setupOAuth();
    void updatePush();
    void clearPushListeners(bool clearHealth);
    void setPushOnline();
    void logAccountState();
    void requestAddAccount();
    void requestReauthorizeAccount(const QString &accountId);
    void handleAccountRemoval(const QString &accountId);
    void handleAuthorizationFinished(const QString &accountId, const QString &email,
                                     bool newAccount);
    void handleAuthorizationFailed(const QString &error);
    void handleAuthorizationRequired(const QString &accountId, const QString &error);
    void handleSyncFinished(const SyncResult &result);
    void requestAccountCheck(const QString &accountId);
    void showAccountMessage(const QString &message, bool error = false);
    const AccountConfig *findAccount(const QString &accountId) const;
    QString emailForAccount(const QString &accountId) const;

    struct PendingRemoval
    {
        QString stateError;
        RemovalCallback callback;
    };

    AppControllerOptions m_options;
    ConfigStore m_config;
    StateDatabase m_state;
    QNetworkAccessManager m_network;
    ConnectivityMonitor m_connectivity;
    SyncService m_sync;
    std::shared_ptr<OAuthManager> m_oauthManager;
    std::shared_ptr<AccessTokenProvider> m_tokenProvider;
    SyncScheduler m_scheduler;
    std::unique_ptr<NotificationBackend> m_notificationBackend;
    std::unique_ptr<NotificationService> m_notificationService;
    std::unique_ptr<NotificationDispatcher> m_dispatcher;
    std::unique_ptr<PowerMonitor> m_powerMonitor;
    QList<SyncAccountRequest> m_accountRequests;
    QHash<QString, PushListener *> m_push;
    QHash<quint64, std::function<void(bool, const QString &)>> m_pendingTestNotifications;
    QHash<QString, PendingRemoval> m_pendingRemovals;
    quint64 m_nextTestReceipt = (1ULL << 62);
    uint64_t m_configRevision = 0;
    QString m_accountMessage;
    QString m_notificationError;
    QString m_lastNotificationError;
    QString m_lastAuthorizationUrl;
    bool m_accountMessageIsError = false;
    int m_accountsAwaitingAuthorization = 0;
    bool m_initialized = false;
    bool m_suspended = false;
    bool m_pollingPaused = false;
    bool m_pubsubPaused = false;
    bool m_checkAfterCurrent = false;
    QSet<QString> m_refreshPending;
    QSet<QString> m_retriedUnauthorized;
    QSet<QString> m_queuedAccountChecks;
    bool m_oauthConnected = false;
    bool m_oauthInitialLoadPending = false;
};

Q_DECLARE_METATYPE(AppConfig)
