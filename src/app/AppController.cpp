#include "app/AppController.h"

#include "app/PowerMonitor.h"
#include "auth/AccessTokenProvider.h"
#include "auth/OAuthManager.h"
#include "config/OAuthClientStore.h"
#include "gmail/GmailPush.h"
#include "gmail/PushListener.h"
#include "gmail/RelayPush.h"
#include "auth/SecretServiceTokenStore.h"
#include "ipc/IpcProtocol.h"
#include "notify/FreedesktopNotificationBackend.h"
#include "notify/NotificationBackend.h"
#include "notify/NotificationContent.h"
#include "notify/NotificationDispatcher.h"
#include "notify/NotificationService.h"

#include <QDateTime>
#include <QDebug>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>
#include <utility>

namespace {
bool sameAccountRequests(const QList<SyncAccountRequest> &left,
                         const QList<SyncAccountRequest> &right)
{
    if (left.size() != right.size()) {
        return false;
    }
    for (int i = 0; i < left.size(); ++i) {
        const SyncAccountRequest &a = left.at(i);
        const SyncAccountRequest &b = right.at(i);
        if (a.accountId != b.accountId || a.email != b.email
            || a.includeUpdates != b.includeUpdates) {
            return false;
        }
    }
    return true;
}
} // namespace

AppController::AppController(
    AppControllerOptions options,
    std::shared_ptr<AccessTokenProvider> tokenProvider,
    std::shared_ptr<OAuthManager> oauthManager,
    QObject *parent)
    : QObject(parent)
    , m_options(std::move(options))
    , m_config(m_options.paths.configFile)
    , m_state(m_options.paths.stateFile)
    , m_sync(&m_state, m_options.syncNetwork ? m_options.syncNetwork.get() : &m_network)
    , m_oauthManager(std::move(oauthManager))
    , m_tokenProvider(std::move(tokenProvider))
    , m_scheduler(&m_sync)
{
    if (!m_tokenProvider) {
        if (!m_oauthManager) {
            m_oauthManager = std::make_shared<OAuthManager>(
                std::make_unique<SecretServiceTokenStore>(), &m_network);
            m_oauthManager->setOAuthClientPath(m_options.paths.oauthClientFile);
        }
        m_oauthManager->setGmailApiBaseUrl(m_options.gmailApiBaseUrl);
        m_tokenProvider = m_oauthManager;
    } else {
        m_oauthManager.reset();
    }

    m_notificationBackend = std::make_unique<FreedesktopNotificationBackend>();
    m_notificationService =
        std::make_unique<NotificationService>(m_notificationBackend.get());
    m_dispatcher = std::make_unique<NotificationDispatcher>(
        &m_sync, m_notificationService.get(), &m_state);

    connect(m_notificationService.get(), &NotificationService::resolved, this,
            [this](quint64 receipt, bool accepted, bool) {
                if (m_pendingTestNotifications.contains(receipt)) {
                    auto callback = m_pendingTestNotifications.take(receipt);
                    if (accepted) {
                        m_lastNotificationError.clear();
                        if (callback) {
                            callback(true, QString());
                        }
                    } else {
                        const QString err = m_lastNotificationError.isEmpty()
                            ? QStringLiteral("Notification server did not accept the test alert.")
                            : m_lastNotificationError;
                        if (callback) {
                            callback(false, err);
                        }
                    }
                    emit settingsChanged();
                } else if (accepted && !m_lastNotificationError.isEmpty()) {
                    m_lastNotificationError.clear();
                    emit settingsChanged();
                }
            });
    connect(m_notificationService.get(), &NotificationService::notificationFailed,
            this, [this](const QString &error) {
                m_lastNotificationError = error.simplified().left(500);
                qWarning().noquote() << "Notification delivery failed:" << m_lastNotificationError;
                emit settingsChanged();
            });
    connect(m_notificationService.get(), &NotificationService::urlOpenFailed, this,
            [this] {
                m_lastNotificationError =
                    QStringLiteral("Could not open the Gmail message in a browser.");
                qWarning().noquote() << m_lastNotificationError;
                emit settingsChanged();
            });
    connect(m_dispatcher.get(), &NotificationDispatcher::notificationFailed, this,
            [this](const QString &, const QString &, const QString &error) {
                m_lastNotificationError = error.simplified().left(500);
                qWarning().noquote() << "Notification could not be prepared:" << m_lastNotificationError;
                emit settingsChanged();
            });
}

AppController::~AppController()
{
    shutdown();
}

bool AppController::initialize(QString *error)
{
    if (m_initialized) {
        return true;
    }
    if (m_options.paths.configFile.isEmpty() || m_options.paths.stateFile.isEmpty()) {
        if (error) {
            *error = QStringLiteral("Application configuration and state paths are required.");
        }
        return false;
    }

    QString localError;
    if (!m_config.load(&localError)) {
        if (error) {
            *error = QStringLiteral("Cannot load configuration: %1").arg(localError);
        }
        return false;
    }
    if (!m_state.open(&localError)) {
        if (error) {
            *error = localError;
        }
        return false;
    }

    // A missing network-information backend is not fatal: requests fail with
    // normal backoff and users can still use manual checks.
    if (!m_connectivity.initialize()) {
        qInfo().noquote()
            << "Network reachability information is unavailable; checks will fail open.";
    }

    m_sync.setApiBaseUrl(m_options.gmailApiBaseUrl);
    m_scheduler.setConnectivityMonitor(&m_connectivity);
    connect(&m_connectivity, &ConnectivityMonitor::onlineChanged, this,
            [this](bool online) {
                if (!online) {
                    m_queuedAccountChecks.clear();
                }
                if (!m_pubsubPaused) {
                    setPushOnline();
                }
            });
    m_dispatcher->setConfig(m_config.config().notifications);

    connect(&m_scheduler, &SyncScheduler::checkFinished, this, [this] {
        emit syncBatchFinished();
        if (m_suspended || (m_pollingPaused && m_push.isEmpty())) {
            if (m_scheduler.isRunning() && !m_scheduler.isCheckRunning()) {
                m_scheduler.stop();
            }
            return;
        }
        if (!m_connectivity.isOnline()) {
            m_queuedAccountChecks.clear();
            return;
        }
        if (m_scheduler.isCheckRunning()) {
            return;
        }
        if (m_checkAfterCurrent && !m_accountRequests.isEmpty()) {
            m_checkAfterCurrent = false;
            m_queuedAccountChecks.clear();
            m_scheduler.checkNow();
            return;
        }
        while (!m_queuedAccountChecks.isEmpty() && !m_accountRequests.isEmpty()
               && m_scheduler.isRunning() && !m_scheduler.isCheckRunning()) {
            const QString accountId = *m_queuedAccountChecks.begin();
            m_queuedAccountChecks.remove(accountId);
            if (emailForAccount(accountId).isEmpty()) {
                continue;
            }
            if (m_scheduler.checkAccount(accountId)) {
                break;
            }
        }
    });

    setupOAuth();
    setupSleepMonitoring();

    m_initialized = true;
    applyConfiguration(m_config.config());

    if (m_oauthManager) {
        // Do not start polling until every configured account's stored token
        // has had a chance to load from Secret Service.
        m_oauthInitialLoadPending = true;
        m_oauthManager->loadTokens();
    } else {
        logAccountState();
    }
    return true;
}

void AppController::shutdown()
{
    if (!m_initialized) {
        return;
    }
    clearPushListeners(true);
    m_scheduler.stop();
    for (const auto &request : std::as_const(m_accountRequests)) {
        m_sync.cancelAccount(request.accountId);
    }
    m_pendingTestNotifications.clear();
    if (!m_pendingRemovals.isEmpty()) {
        const auto pending = std::exchange(m_pendingRemovals, {});
        for (auto it = pending.constBegin(); it != pending.constEnd(); ++it) {
            if (it.value().callback) {
                it.value().callback(
                    false, static_cast<int>(Ipc::ExitCode::Unavailable), QString(), QString(),
                    QStringLiteral("Account removal was interrupted because khatd is shutting down."));
            }
        }
    }
    m_queuedAccountChecks.clear();
    m_checkAfterCurrent = false;
    emit stopping();
    m_initialized = false;
}

void AppController::clearPushListeners(bool clearHealth)
{
    const auto pushIds = m_push.keys();
    qDeleteAll(m_push);
    m_push.clear();
    if (clearHealth) {
        for (const QString &id : pushIds) {
            m_scheduler.setAccountPushHealthy(id, false);
        }
    }
}

void AppController::reloadAccounts()
{
    if (m_initialized) {
        applyConfiguration(m_config.config());
    }
}

void AppController::setupSleepMonitoring()
{
    if (!m_options.subscribeToSleep) {
        return;
    }
    m_powerMonitor = std::make_unique<PowerMonitor>();
    connect(m_powerMonitor.get(), &PowerMonitor::aboutToSuspend, this,
            &AppController::suspend);
    connect(m_powerMonitor.get(), &PowerMonitor::resumed, this, &AppController::resume);

    QString sleepError;
    if (!m_powerMonitor->subscribe(&sleepError)) {
        qInfo().noquote() << "Suspend/resume monitoring is unavailable:" << sleepError;
        m_powerMonitor.reset();
    }
}

void AppController::setupOAuth()
{
    if (!m_oauthManager || m_oauthConnected) {
        return;
    }
    m_oauthConnected = true;
    OAuthManager *manager = m_oauthManager.get();

    connect(manager, &OAuthManager::initialTokenLoadFinished, this, [this] {
        if (!m_oauthInitialLoadPending) {
            return;
        }
        m_oauthInitialLoadPending = false;
        applyConfiguration(m_config.config());
        if (!m_queuedAccountChecks.isEmpty()) {
            const auto queued = std::exchange(m_queuedAccountChecks, {});
            if (!m_scheduler.isCheckRunning() && !m_suspended
                && !(m_pollingPaused && m_push.isEmpty())
                && m_connectivity.isOnline() && m_scheduler.isRunning()) {
                for (const QString &accountId : queued) {
                    requestAccountCheck(accountId);
                }
            }
        }
        logAccountState();
    });
    connect(manager, &OAuthManager::tokenCacheChanged, this, [this] {
        if (m_initialized && !m_oauthInitialLoadPending) {
            applyConfiguration(m_config.config());
        }
    });
    connect(manager, &OAuthManager::tokenError, this,
            [this](const QString &accountId, const QString &error) {
                const QString label = emailForAccount(accountId);
                qWarning().noquote()
                    << "Could not load the saved Google authorization for"
                    << (label.isEmpty() ? accountId : label) << ":" << error;
                showAccountMessage(
                    QStringLiteral("Could not load the saved Google authorization for %1: %2")
                        .arg(label.isEmpty() ? accountId : label, error),
                    true);
            });
    connect(manager, &OAuthManager::authorizationStarted, this, [this] {
        m_lastAuthorizationUrl.clear();
        showAccountMessage(
            QStringLiteral("Waiting for Google authorization in your browser..."));
    });
    connect(manager, &OAuthManager::authorizationUrlReady, this, [this](const QUrl &url) {
        m_lastAuthorizationUrl = url.toString(QUrl::FullyEncoded);
        emit authorizationUrlReady(url);
        emit settingsChanged();
    });
    connect(manager, &OAuthManager::browserLaunchFailed, this,
            [this](const QUrl &url, const QString &error) {
                showAccountMessage(error, true);
                emit authorizationBrowserFailed(url, error);
            });
    connect(manager, &OAuthManager::authorizationBusyChanged, this, [this](bool busy) {
        if (!busy) {
            m_lastAuthorizationUrl.clear();
        }
        emit settingsChanged();
    });
    connect(manager, &OAuthManager::authorizationFinished, this,
            &AppController::handleAuthorizationFinished);
    connect(manager, &OAuthManager::authorizationFailed, this,
            &AppController::handleAuthorizationFailed);
    connect(manager, &OAuthManager::authorizationRequired, this,
            &AppController::handleAuthorizationRequired);
    connect(manager, &OAuthManager::tokenRefreshed, this, [this](const QString &accountId) {
        if (m_refreshPending.remove(accountId) && !m_suspended
            && !(m_pollingPaused && m_push.isEmpty())
            && m_scheduler.isRunning()) {
            m_retriedUnauthorized.insert(accountId);
            requestAccountCheck(accountId);
        }
        const QString label = emailForAccount(accountId);
        qInfo().noquote() << "Google authorization refreshed for"
                          << (label.isEmpty() ? accountId : label) << ".";
        if (m_accountMessageIsError) {
            showAccountMessage(QString());
        }
    });
    connect(manager, &OAuthManager::tokenRefreshFailed, this,
            [this](const QString &accountId, const QString &error) {
                const QString label = emailForAccount(accountId);
                qWarning().noquote() << "Could not refresh Google authorization for"
                                     << (label.isEmpty() ? accountId : label) << ":"
                                     << error;
                showAccountMessage(
                    QStringLiteral("Could not refresh Google authorization for %1: %2. "
                                   "The next check will retry.")
                        .arg(label.isEmpty() ? accountId : label, error),
                    true);
            });
    connect(manager, &OAuthManager::tokenStorageError, this,
            [this](const QString &accountId, const QString &error) {
                const QString label = emailForAccount(accountId);
                qWarning().noquote() << "Secure token storage error for"
                                     << (label.isEmpty() ? accountId : label) << ":"
                                     << error;
                showAccountMessage(
                    QStringLiteral("Secure token storage reported an error for %1: %2")
                        .arg(label.isEmpty() ? accountId : label, error),
                    true);
            });
    connect(manager, &OAuthManager::tokenRemoved, this,
            [this, manager](const QString &accountId, const QString &warning) {
                const bool localDeleteFailed = manager->consumeLocalDeleteFailure(accountId);
                if (m_pendingRemovals.contains(accountId)) {
                    PendingRemoval pending = m_pendingRemovals.take(accountId);
                    if (!pending.stateError.isEmpty() || localDeleteFailed) {
                        QStringList parts;
                        if (!pending.stateError.isEmpty()) {
                            parts.append(QStringLiteral("Local sync state cleanup failed: %1")
                                             .arg(pending.stateError));
                        }
                        if (!warning.isEmpty()) {
                            parts.append(warning);
                        } else if (localDeleteFailed) {
                            parts.append(QStringLiteral(
                                "The local Secret Service token could not be deleted."));
                        }
                        const QString err = parts.join(QStringLiteral(" "));
                        showAccountMessage(err, true);
                        if (pending.callback) {
                            pending.callback(false, static_cast<int>(Ipc::ExitCode::Error),
                                             QString(), warning, err);
                        }
                    } else if (!warning.isEmpty()) {
                        const QString msg =
                            QStringLiteral("Account removed with warning: %1").arg(warning);
                        qWarning().noquote() << "Token removal warning:" << warning;
                        showAccountMessage(msg, true);
                        if (pending.callback) {
                            pending.callback(true, static_cast<int>(Ipc::ExitCode::Ok),
                                             msg, warning, QString());
                        }
                    } else {
                        const QString msg = QStringLiteral("Account removed.");
                        showAccountMessage(msg, false);
                        if (pending.callback) {
                            pending.callback(true, static_cast<int>(Ipc::ExitCode::Ok),
                                             msg, QString(), QString());
                        }
                    }
                    emit settingsChanged();
                    if (!hasPendingRemovals())
                        emit removalsFinished();
                    return;
                }
                if (warning.isEmpty()) {
                    showAccountMessage(QStringLiteral("Stored Google authorization removed."));
                } else {
                    qWarning().noquote() << "Token removal warning:" << warning;
                    showAccountMessage(
                        QStringLiteral("The local Google authorization was removed. %1")
                            .arg(warning),
                        true);
                }
                emit settingsChanged();
            });
    connect(&m_sync, &SyncService::syncFinished, this,
            &AppController::handleSyncFinished);
}

void AppController::logAccountState()
{
    if (m_accountRequests.isEmpty() && m_accountsAwaitingAuthorization > 0) {
        qInfo().noquote()
            << "Accounts are configured but not authorized; background checks are idle.";
    } else if (m_accountRequests.isEmpty() && m_config.config().accounts.isEmpty()) {
        qInfo().noquote() << "No accounts are configured; background checks are idle.";
    } else if (m_accountRequests.isEmpty()) {
        qInfo().noquote()
            << "No enabled accounts are authorized; background checks are idle.";
    }
}

void AppController::requestAddAccount()
{
    beginAddAccount(nullptr, nullptr, true);
}

void AppController::requestReauthorizeAccount(const QString &accountId)
{
    beginReauthorizeAccount(accountId, nullptr, nullptr, true);
}

bool AppController::beginAddAccount(QString *error, int *code, bool openBrowser)
{
    emit addAccountRequested();
    if (!m_oauthManager) {
        const QString msg = QStringLiteral("Google authorization is not available in this instance.");
        if (error) {
            *error = msg;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::Unavailable);
        }
        showAccountMessage(msg, true);
        return false;
    }
    if (m_oauthManager->isAuthorizing()) {
        const QString msg = QStringLiteral("A Google authorization is already in progress.");
        if (error) {
            *error = msg;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::Busy);
        }
        showAccountMessage(msg, true);
        return false;
    }
    const bool started = m_oauthManager->beginAddAccount(openBrowser);
    if (!started) {
        if (error && error->isEmpty()) {
            *error = m_accountMessage.isEmpty()
                ? QStringLiteral("Could not start Google authorization.")
                : m_accountMessage;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::AuthRequired);
        }
        return false;
    }
    showAccountMessage(openBrowser
                           ? QStringLiteral("Waiting for Google authorization in your browser...")
                           : QStringLiteral("Open the authorization URL to complete sign-in."));
    return true;
}

bool AppController::beginReauthorizeAccount(const QString &accountId, QString *error,
                                            int *code, bool openBrowser)
{
    emit reauthorizeAccountRequested(accountId);
    if (!m_oauthManager) {
        const QString msg = QStringLiteral("Google authorization is not available in this instance.");
        if (error) {
            *error = msg;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::Unavailable);
        }
        showAccountMessage(msg, true);
        return false;
    }
    if (emailForAccount(accountId).isEmpty()) {
        const QString msg = QStringLiteral("Account not found.");
        if (error) {
            *error = msg;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::Error);
        }
        showAccountMessage(msg, true);
        return false;
    }
    if (m_oauthManager->isAuthorizing()) {
        const QString msg = QStringLiteral("A Google authorization is already in progress.");
        if (error) {
            *error = msg;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::Busy);
        }
        showAccountMessage(msg, true);
        return false;
    }
    if (m_pendingRemovals.contains(accountId)
        || m_oauthManager->isAccountRemovalPending(accountId)) {
        const QString msg = QStringLiteral("Account removal is still in progress. Please try again.");
        if (error) {
            *error = msg;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::Busy);
        }
        showAccountMessage(msg, true);
        return false;
    }
    const bool started = m_oauthManager->beginReauthorizeAccount(accountId, openBrowser);
    if (!started) {
        if (error && error->isEmpty()) {
            *error = m_accountMessage.isEmpty()
                ? QStringLiteral("Could not start Google reauthorization.")
                : m_accountMessage;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::AuthRequired);
        }
        return false;
    }
    showAccountMessage(openBrowser
                           ? QStringLiteral("Waiting for Google authorization in your browser...")
                           : QStringLiteral("Open the authorization URL to complete reauthorization."));
    return true;
}

bool AppController::cancelAuthorization(QString *message)
{
    if (!m_oauthManager || !m_oauthManager->isAuthorizing()) {
        if (message) {
            *message = QStringLiteral("No authorization is currently in progress.");
        }
        return false;
    }
    m_oauthManager->cancelAuthorization();
    if (message) {
        *message = QStringLiteral("Google authorization cancelled.");
    }
    return true;
}

void AppController::handleAccountRemoval(const QString &accountId)
{
    m_refreshPending.remove(accountId);
    m_retriedUnauthorized.remove(accountId);
    m_queuedAccountChecks.remove(accountId);
    m_dispatcher->forgetAccount(accountId);
    m_sync.cancelAccount(accountId);
    if (m_oauthManager) {
        m_oauthManager->setAccounts(m_config.config().accounts);
        m_oauthManager->removeAccountToken(accountId);
    }
    emit accountRemoved(accountId);
}

void AppController::handleAuthorizationFinished(const QString &accountId,
                                                const QString &email,
                                                bool newAccount)
{
    Q_UNUSED(newAccount)
    m_refreshPending.remove(accountId);
    m_retriedUnauthorized.remove(accountId);

    AppConfig config = m_config.config();
    int existing = -1;
    for (int i = 0; i < config.accounts.size(); ++i) {
        if (config.accounts.at(i).id == accountId) {
            existing = i;
            break;
        }
    }
    const bool added = existing < 0;
    if (added) {
        config.accounts.append(AccountConfig{accountId, email, QString(), true});
    }

    QString error;
    if (!m_config.save(config, &error)) {
        qWarning().noquote() << "Could not save the authorized account:" << error;
        if (added && m_oauthManager) {
            // Do not leave a stored token behind when its account could not be
            // written to the configuration.
            m_oauthManager->removeAccountToken(accountId);
        }
        const QString msg = QStringLiteral(
            "Google authorization succeeded, but the account could not be saved: %1")
                                .arg(error);
        showAccountMessage(msg, true);
        emit authorizationFailed(msg);
        return;
    }

    ++m_configRevision;
    if (m_oauthManager) {
        m_oauthManager->setAccounts(config.accounts);
    }
    QString stateError;
    if (!m_state.ensureAccount(accountId, email, &stateError)) {
        qWarning().noquote() << "Cannot initialize local state for the account:"
                             << stateError;
    }
    applyConfiguration(config);
    emit authorizationFinished(accountId, email, added);
    emit settingsChanged();
    if (added) {
        showAccountMessage(QStringLiteral("Added %1. The first synchronization runs "
                                          "without notifications.")
                               .arg(email));
    } else {
        showAccountMessage(QStringLiteral("Reauthorized %1.").arg(email));
    }
}

void AppController::handleAuthorizationFailed(const QString &error)
{
    qWarning().noquote() << "Google authorization failed:" << error;
    showAccountMessage(QStringLiteral("Google authorization failed: %1").arg(error), true);
    emit authorizationFailed(error);
}

void AppController::handleAuthorizationRequired(const QString &accountId,
                                                const QString &error)
{
    const QString label = emailForAccount(accountId);
    const QString accountLabel = label.isEmpty() ? accountId : label;
    qWarning().noquote() << "Google authorization requires reauthorization for"
                         << accountLabel << ":" << error;

    QString stateError;
    if (!m_state.markSyncError(
            accountId, QDateTime::currentSecsSinceEpoch(),
            QStringLiteral("Google authorization expired. Reauthorize %1 to resume checks. %2")
                .arg(accountLabel, error),
            &stateError)) {
        qWarning().noquote() << "Could not record the authorization error:" << stateError;
    }
    applyConfiguration(m_config.config());
    emit settingsChanged();
    showAccountMessage(
        QStringLiteral("Google authorization for %1 expired. Reauthorize this account "
                       "to resume checks. (%2)")
            .arg(accountLabel, error),
        true);
}

void AppController::handleSyncFinished(const SyncResult &result)
{
    if (result.success) {
        m_retriedUnauthorized.remove(result.accountId);
        m_refreshPending.remove(result.accountId);
    }
    if (result.success && m_accountMessageIsError) {
        // A previous failure explanation (for example a rejected refresh) is
        // stale as soon as an account synchronizes again; the per-account
        // status in the Accounts tab stays authoritative either way.
        showAccountMessage(QString());
    }
    if (!m_oauthManager || result.errorKind != GmailErrorKind::Unauthorized) {
        return;
    }
    // Permit one immediate retry. If the replacement is also rejected,
    // wait for the scheduler's backoff before attempting another refresh.
    if (m_retriedUnauthorized.remove(result.accountId))
        return;
    m_refreshPending.insert(result.accountId);
    const QString label = emailForAccount(result.accountId);
    qInfo().noquote() << "Gmail rejected the access token for"
                      << (label.isEmpty() ? result.accountId : label)
                      << "; attempting a token refresh.";
    m_oauthManager->refreshAccessToken(result.accountId);
}

void AppController::showAccountMessage(const QString &message, bool error)
{
    m_accountMessage = message;
    m_accountMessageIsError = error;
    emit settingsChanged();
}

const AccountConfig *AppController::findAccount(const QString &accountId) const
{
    for (const AccountConfig &account : m_config.config().accounts) {
        if (account.id == accountId) {
            return &account;
        }
    }
    return nullptr;
}

QString AppController::emailForAccount(const QString &accountId) const
{
    const AccountConfig *account = findAccount(accountId);
    return account ? account->email : QString();
}

void AppController::applyConfiguration(const AppConfig &config)
{
    m_pollingPaused = !config.notifications.pollingEnabled;
    m_pubsubPaused = !config.pubsub.enabled;
    const OAuthClientConfig clientCfg = [this] {
        const QString overridePath = m_options.paths.oauthClientFile;
        if (!overridePath.isEmpty() && QFileInfo::exists(overridePath)) {
            OAuthClientStore store(overridePath);
            if (store.load(nullptr)) {
                return store.config();
            }
        }
        return builtInOAuthClientConfig();
    }();
    if (m_oauthManager) {
        m_oauthManager->setAccounts(config.accounts);
        m_oauthManager->setPubSubConfig(
            config.pubsub.enabled,
            config.pubsub.mode,
            effectivePubSubRelayUrl(config, clientCfg.pubsubRelayUrl),
            effectivePubSubProjectId(config, clientCfg.projectId));
    }
    m_dispatcher->setConfig(config.notifications);
    m_dispatcher->setPaused(m_pollingPaused && m_pubsubPaused);
    m_scheduler.setPollingPaused(m_pollingPaused);
    if (!m_scheduler.setIntervalMinutes(config.notifications.pollIntervalMinutes)) {
        qWarning().noquote() << "Ignoring an invalid polling interval.";
    }

    for (const AccountConfig &account : config.accounts) {
        QString stateError;
        if (!m_state.ensureAccount(account.id, account.email, &stateError)) {
            qWarning().noquote() << "Cannot initialize local state for an account:"
                                 << stateError;
        }
    }

    QList<SyncAccountRequest> requests;
    int missingTokens = 0;
    for (const AccountConfig &account : config.accounts) {
        if (!account.enabled) {
            continue;
        }

        QString token;
        if (!m_tokenProvider->accessToken(account.id, &token) || token.isEmpty()) {
            ++missingTokens;
            continue;
        }

        SyncAccountRequest request;
        request.accountId = account.id;
        request.email = account.email;
        request.accessToken = token;
        request.includeUpdates = config.notifications.includeUpdates;
        requests.append(request);
    }

    const bool accountsChanged = !sameAccountRequests(m_accountRequests, requests);
    const auto previous = m_accountRequests;
    m_scheduler.setAccounts(requests);
    m_accountRequests = requests;
    for (const auto &old : previous) {
        const bool active = std::any_of(requests.cbegin(), requests.cend(),
            [&](const auto &item) { return item.accountId == old.accountId; });
        if (!active) {
            m_queuedAccountChecks.remove(old.accountId);
            m_dispatcher->forgetAccount(old.accountId);
            m_sync.cancelAccount(old.accountId);
        }
    }
    m_accountsAwaitingAuthorization = missingTokens;

    if (m_pubsubPaused) {
        clearPushListeners(true);
    } else {
        updatePush();
    }

    if (requests.isEmpty()) {
        m_checkAfterCurrent = false;
        if (!m_oauthInitialLoadPending) {
            m_queuedAccountChecks.clear();
        }
        m_scheduler.stop();
        return;
    }

    // If scheduled polling is paused AND no push listener is active, stop the
    // scheduler completely so zero background timers or requests run.
    if (m_pollingPaused && m_push.isEmpty()) {
        m_checkAfterCurrent = false;
        m_queuedAccountChecks.clear();
        if (m_scheduler.isRunning()) {
            m_scheduler.stop();
        }
        return;
    }

    if (m_suspended) {
        if (m_scheduler.isRunning() && !m_scheduler.isCheckRunning()) {
            m_scheduler.stop();
        }
        return;
    }

    if (!m_scheduler.isRunning()) {
        m_scheduler.start();
        return;
    }

    if (accountsChanged && !m_pollingPaused) {
        if (m_scheduler.isCheckRunning()) {
            m_checkAfterCurrent = true;
        } else {
            m_scheduler.checkNow();
        }
    }
}

void AppController::updatePush()
{
    if (m_pubsubPaused) {
        clearPushListeners(true);
        return;
    }
    const auto &config = m_config.config();
    const OAuthClientConfig clientCfg = [this] {
        const QString overridePath = m_options.paths.oauthClientFile;
        if (!overridePath.isEmpty() && QFileInfo::exists(overridePath)) {
            OAuthClientStore store(overridePath);
            if (store.load(nullptr)) {
                return store.config();
            }
        }
        return builtInOAuthClientConfig();
    }();
    const QString relayUrl = effectivePubSubRelayUrl(config, clientCfg.pubsubRelayUrl);
    const QString defaultProject = effectivePubSubProjectId(config, clientCfg.projectId);
    const QString defaultRelayTopic = clientCfg.pubsubTopic;

    QSet<QString> keep;
    QSet<QString> fallbackChecks;
    for (const auto &account : config.accounts) {
        if (!config.notifications.enabled || !account.enabled) {
            continue;
        }
        const PubSubMode mode = resolvedPubSubMode(config, account, relayUrl, defaultProject);
        if (mode == PubSubMode::Off) {
            continue;
        }
        QString token;
        if (!m_tokenProvider->accessToken(account.id, &token) || token.isEmpty()) {
            continue;
        }
        auto *network = m_options.syncNetwork ? m_options.syncNetwork.get() : &m_network;
        if (mode == PubSubMode::Relay) {
            keep.insert(account.id);
            auto *&listener = m_push[account.id];
            if (listener && (listener->transportName() != QLatin1String("relay")
                             || listener->relayUrl() != relayUrl
                             || listener->email() != account.email)) {
                delete listener;
                listener = nullptr;
                if (m_scheduler.setAccountPushHealthy(account.id, false)
                    && m_initialized && !m_suspended && !m_pollingPaused) {
                    fallbackChecks.insert(account.id);
                }
            }
            if (!listener) {
                if (m_scheduler.setAccountPushHealthy(account.id, false) && m_initialized
                    && !m_suspended && !m_pollingPaused) {
                    fallbackChecks.insert(account.id);
                }
                listener = new RelayPush(network, account.email, relayUrl, defaultRelayTopic,
                                         m_options.gmailApiBaseUrl, this);
                connect(listener, &PushListener::statusChanged, this, &AppController::settingsChanged);
                connect(listener, &PushListener::healthChanged, this,
                        [this, id = account.id](bool healthy) {
                    if (!m_scheduler.setAccountPushHealthy(id, healthy)) {
                        return;
                    }
                    if (!healthy && m_initialized && !m_suspended && !m_pollingPaused) {
                        requestAccountCheck(id);
                    }
                    emit settingsChanged();
                });
                connect(listener, &PushListener::mailboxChanged, this,
                        [this, id = account.id](qint64 hint) {
                    if (m_scheduler.accountBackoffFailureCount(id) || !m_scheduler.isRunning())
                        return;
                    AccountState state;
                    if (m_state.accountState(id, &state) && state.historyId >= hint)
                        return;
                    requestAccountCheck(id);
                });
            }
            QString idTok;
            m_tokenProvider->idToken(account.id, &idTok);
            listener->setIdentityToken(idTok);
            listener->setToken(token);
            continue;
        }

        // Mode B: BYOK direct Cloud Pub/Sub pull (explicit override or auto-derived).
        const QString topic = resolvedPubSubTopic(config, account, defaultProject);
        const QString subscription = resolvedPubSubSubscription(config, account, defaultProject);
        if (topic.isEmpty() || !m_tokenProvider->hasPubSubGrant(account.id)) {
            continue;
        }
        keep.insert(account.id);
        auto *&listener = m_push[account.id];
        if (listener && (listener->transportName() != QLatin1String("byok")
                         || listener->topic() != topic
                         || listener->email() != account.email
                         || listener->subscription() != subscription)) {
            delete listener;
            listener = nullptr;
            if (m_scheduler.setAccountPushHealthy(account.id, false)
                && m_initialized && !m_suspended && !m_pollingPaused) {
                fallbackChecks.insert(account.id);
            }
        }
        if (!listener) {
            if (m_scheduler.setAccountPushHealthy(account.id, false) && m_initialized
                && !m_suspended && !m_pollingPaused) {
                fallbackChecks.insert(account.id);
            }
            listener = new GmailPush(network, account.email, topic, subscription, this);
            connect(listener, &PushListener::statusChanged, this, &AppController::settingsChanged);
            connect(listener, &PushListener::healthChanged, this,
                    [this, id = account.id](bool healthy) {
                if (!m_scheduler.setAccountPushHealthy(id, healthy)) {
                    return;
                }
                if (!healthy && m_initialized && !m_suspended && !m_pollingPaused) {
                    requestAccountCheck(id);
                }
                emit settingsChanged();
            });
            connect(listener, &PushListener::mailboxChanged, this,
                    [this, id = account.id](qint64 hint) {
                // Pub/Sub can deliver duplicates and out-of-order messages. Do not
                // bypass this account's Gmail rate limit or trust a hint as a cursor.
                if (m_scheduler.accountBackoffFailureCount(id) || !m_scheduler.isRunning())
                    return;
                AccountState state;
                if (m_state.accountState(id, &state) && state.historyId >= hint)
                    return;
                requestAccountCheck(id);
            });
        }
        listener->setToken(token);
    }
    for (const QString &id : m_push.keys()) {
        if (keep.contains(id)) {
            continue;
        }
        auto *listener = m_push.take(id);
        const bool wasHealthy = m_scheduler.setAccountPushHealthy(id, false);
        delete listener;
        if (wasHealthy && m_initialized && !m_suspended && !m_pollingPaused
            && !emailForAccount(id).isEmpty()) {
            fallbackChecks.insert(id);
        }
    }
    setPushOnline();
    for (const QString &id : std::as_const(fallbackChecks)) {
        requestAccountCheck(id);
    }
}

void AppController::requestAccountCheck(const QString &accountId)
{
    if (!m_initialized || m_suspended || (m_pollingPaused && m_push.isEmpty())
        || !m_connectivity.isOnline()
        || m_oauthInitialLoadPending || !m_scheduler.isRunning()) {
        return;
    }
    if (emailForAccount(accountId).isEmpty()) {
        return;
    }
    const bool authorized = std::any_of(
        m_accountRequests.cbegin(), m_accountRequests.cend(),
        [&](const SyncAccountRequest &request) { return request.accountId == accountId; });
    if (!authorized) {
        return;
    }
    if (m_scheduler.isCheckRunning()) {
        m_queuedAccountChecks.insert(accountId);
        return;
    }
    m_scheduler.checkAccount(accountId);
}

void AppController::setPushOnline()
{
    const bool online = !m_suspended && !m_pubsubPaused && m_connectivity.isOnline();
    for (auto *listener : std::as_const(m_push)) {
        listener->setOnline(online);
    }
}

QString AppController::pushStatusForAccount(const QString &accountId) const
{
    const auto &config = m_config.config();
    const AccountConfig *found = nullptr;
    for (const auto &account : config.accounts) {
        if (account.id == accountId) {
            found = &account;
            break;
        }
    }
    if (!found) {
        return QString();
    }
    const OAuthClientConfig clientCfg = [this] {
        const QString overridePath = m_options.paths.oauthClientFile;
        if (!overridePath.isEmpty() && QFileInfo::exists(overridePath)) {
            OAuthClientStore store(overridePath);
            if (store.load(nullptr)) {
                return store.config();
            }
        }
        return builtInOAuthClientConfig();
    }();
    const QString relayUrl = effectivePubSubRelayUrl(config, clientCfg.pubsubRelayUrl);
    const QString defaultProject = effectivePubSubProjectId(config, clientCfg.projectId);
    const PubSubMode mode = resolvedPubSubMode(config, *found, relayUrl, defaultProject);
    if (!config.pubsub.enabled) {
        return QStringLiteral("Paused");
    }
    if (mode == PubSubMode::Off) {
        return QString();
    }
    if (!found->enabled) {
        return QStringLiteral("Disabled");
    }
    if (!config.notifications.enabled) {
        return QStringLiteral("Notifications disabled");
    }
    auto *listener = m_push.value(accountId);
    if (!listener) {
        if (mode == PubSubMode::Byok) {
            return m_tokenProvider->hasPubSubGrant(accountId)
                ? QStringLiteral("Paused")
                : QStringLiteral("Reauthorize for Pub/Sub");
        }
        return QStringLiteral("Paused");
    }
    return listener->status();
}

bool AppController::hasCachedToken(const QString &accountId) const
{
    QString token;
    return m_tokenProvider && m_tokenProvider->accessToken(accountId, &token) && !token.isEmpty();
}

bool AppController::hasPubSubGrant(const QString &accountId) const
{
    return m_tokenProvider && m_tokenProvider->hasPubSubGrant(accountId);
}

bool AppController::hasPendingOperation() const
{
    return isAuthorizing() || hasPendingRemovals();
}

bool AppController::isAuthorizing() const
{
    return m_oauthManager && m_oauthManager->isAuthorizing();
}

QString AppController::pushStatus() const
{
    if (m_pubsubPaused) {
        return QStringLiteral("Paused");
    }
    QStringList states;
    const auto &config = m_config.config();
    for (const auto &account : config.accounts) {
        if (!account.enabled || !config.notifications.enabled) {
            continue;
        }
        const auto status = pushStatusForAccount(account.id);
        if (!status.isEmpty() && !states.contains(status)) {
            states.append(status);
        }
    }
    return states.join(QStringLiteral(", "));
}

void AppController::suspend()
{
    if (!m_initialized || m_suspended) {
        return;
    }
    m_suspended = true;
    m_queuedAccountChecks.clear();
    m_checkAfterCurrent = false;
    setPushOnline();
    if (!m_scheduler.isCheckRunning()) {
        m_scheduler.stop();
    }
    qInfo().noquote() << "Session suspend requested; polling paused.";
}

void AppController::resume()
{
    if (!m_suspended) {
        return;
    }
    m_suspended = false;
    if (m_pollingPaused && m_pubsubPaused) {
        qInfo().noquote() << "Session resumed; polling and Pub/Sub remain paused.";
        emit settingsChanged();
        return;
    }
    if (m_initialized) {
        applyConfiguration(m_config.config());
    }
    qInfo().noquote() << "Session resumed; active channels resumed.";
}

bool AppController::setPollingPaused(bool paused, QString *message)
{
    if (m_pollingPaused == paused) {
        if (message) {
            *message = paused ? QStringLiteral("Scheduled polling is already paused.")
                              : QStringLiteral("Scheduled polling is already active.");
        }
        return true;
    }
    AppConfig updated = m_config.config();
    updated.notifications.pollingEnabled = !paused;
    QString saveError;
    if (!m_config.save(updated, &saveError)) {
        if (message) {
            *message = saveError;
        }
        return false;
    }
    ++m_configRevision;
    m_pollingPaused = paused;
    m_dispatcher->setPaused(m_pollingPaused && m_pubsubPaused);
    m_scheduler.setPollingPaused(paused);
    if (paused) {
        m_queuedAccountChecks.clear();
        m_checkAfterCurrent = false;
        if (m_push.isEmpty()) {
            m_scheduler.stop();
            for (const auto &request : std::as_const(m_accountRequests)) {
                m_sync.cancelAccount(request.accountId);
            }
        }
        if (message) {
            *message = m_push.isEmpty()
                ? QStringLiteral("Scheduled polling paused.")
                : QStringLiteral("Scheduled polling paused; Pub/Sub push remains active.");
        }
    } else {
        if (m_initialized) {
            applyConfiguration(updated);
        }
        if (message) {
            *message = QStringLiteral("Scheduled polling resumed.");
        }
    }
    emit settingsChanged();
    return true;
}

bool AppController::setPubSubPaused(bool paused, QString *message)
{
    if (m_pubsubPaused == paused) {
        if (message) {
            *message = paused ? QStringLiteral("Pub/Sub is already paused.")
                              : QStringLiteral("Pub/Sub is already active.");
        }
        return true;
    }
    AppConfig updated = m_config.config();
    updated.pubsub.enabled = !paused;
    QString saveError;
    if (!m_config.save(updated, &saveError)) {
        if (message) {
            *message = saveError;
        }
        return false;
    }
    ++m_configRevision;
    m_pubsubPaused = paused;
    m_dispatcher->setPaused(m_pollingPaused && m_pubsubPaused);
    if (paused) {
        clearPushListeners(true);
        if (m_pollingPaused) {
            m_scheduler.stop();
        } else if (m_initialized && !m_suspended && !m_accountRequests.isEmpty()) {
            if (!m_scheduler.isRunning()) {
                m_scheduler.start();
            } else {
                m_scheduler.checkNow();
            }
        }
        if (message) {
            *message = m_pollingPaused
                ? QStringLiteral("Pub/Sub paused.")
                : QStringLiteral("Pub/Sub paused; scheduled polling remains active.");
        }
    } else {
        if (m_initialized) {
            applyConfiguration(updated);
        }
        if (message) {
            *message = QStringLiteral("Pub/Sub resumed.");
        }
    }
    emit settingsChanged();
    return true;
}

bool AppController::setMonitoringPaused(bool paused, QString *message)
{
    return setPollingPaused(paused, message);
}

bool AppController::checkNow(QString *message, int *code)
{
    auto setResult = [message, code](const QString &text, Ipc::ExitCode exitCode) {
        if (message) {
            *message = text;
        }
        if (code) {
            *code = static_cast<int>(exitCode);
        }
    };

    if (!m_initialized) {
        setResult(QStringLiteral("The notifier is not initialized."), Ipc::ExitCode::Unavailable);
        return false;
    }
    if (m_pollingPaused && m_push.isEmpty()) {
        setResult(QStringLiteral("Monitoring is paused. Resume polling or Pub/Sub first."),
                  Ipc::ExitCode::Busy);
        return false;
    }
    if (m_suspended) {
        setResult(QStringLiteral("The session is suspended."), Ipc::ExitCode::Busy);
        return false;
    }
    if (m_oauthInitialLoadPending) {
        setResult(QStringLiteral("Gmail check will run as soon as the saved "
                                 "authorizations finish loading."),
                  Ipc::ExitCode::Ok);
        return true;
    }
    if (m_accountRequests.isEmpty()) {
        setResult(QStringLiteral("No authorized accounts are available. Add or "
                                 "reauthorize an account first."),
                  Ipc::ExitCode::AuthRequired);
        return false;
    }
    if (m_scheduler.isCheckRunning()) {
        m_checkAfterCurrent = true;
        setResult(QStringLiteral("A Gmail check is queued after the current one."),
                  Ipc::ExitCode::Ok);
        return true;
    }
    if (!m_connectivity.isOnline()) {
        setResult(QStringLiteral("The computer is offline. The check will run after "
                                 "reconnection."),
                  Ipc::ExitCode::Offline);
        return false;
    }
    if (!m_scheduler.isRunning()) {
        if (!m_scheduler.start()) {
            setResult(QStringLiteral("A Gmail check could not be started."), Ipc::ExitCode::Error);
            return false;
        }
        setResult(QStringLiteral("Gmail check started."), Ipc::ExitCode::Ok);
        return true;
    }
    if (!m_scheduler.checkNow()) {
        setResult(QStringLiteral("A Gmail check could not be started."), Ipc::ExitCode::Error);
        return false;
    }
    setResult(QStringLiteral("Gmail check started."), Ipc::ExitCode::Ok);
    return true;
}

bool AppController::checkAccount(const QString &accountId, QString *message, int *code)
{
    auto setResult = [message, code](const QString &text, Ipc::ExitCode exitCode) {
        if (message) {
            *message = text;
        }
        if (code) {
            *code = static_cast<int>(exitCode);
        }
    };

    if (!m_initialized) {
        setResult(QStringLiteral("The notifier is not initialized."), Ipc::ExitCode::Unavailable);
        return false;
    }
    if (m_pollingPaused && m_push.isEmpty()) {
        setResult(QStringLiteral("Monitoring is paused. Resume polling or Pub/Sub first."),
                  Ipc::ExitCode::Busy);
        return false;
    }
    if (m_suspended) {
        setResult(QStringLiteral("The session is suspended."), Ipc::ExitCode::Busy);
        return false;
    }
    const AccountConfig *account = findAccount(accountId);
    if (!account) {
        setResult(QStringLiteral("Account not found."), Ipc::ExitCode::Error);
        return false;
    }
    if (!account->enabled) {
        setResult(QStringLiteral("Account %1 is disabled.").arg(account->email),
                  Ipc::ExitCode::AuthRequired);
        return false;
    }
    if (m_oauthInitialLoadPending) {
        m_queuedAccountChecks.insert(accountId);
        setResult(QStringLiteral("Gmail check for %1 will run as soon as the saved "
                                 "authorizations finish loading.")
                      .arg(account->email),
                  Ipc::ExitCode::Ok);
        return true;
    }
    const QString email = account->email;
    const bool authorized = std::any_of(
        m_accountRequests.cbegin(), m_accountRequests.cend(),
        [&](const SyncAccountRequest &req) { return req.accountId == accountId; });
    if (!authorized) {
        setResult(QStringLiteral("Account %1 is disabled or not authorized.").arg(email),
                  Ipc::ExitCode::AuthRequired);
        return false;
    }
    if (!m_connectivity.isOnline()) {
        setResult(QStringLiteral("The computer is offline. The check will run after reconnection."),
                  Ipc::ExitCode::Offline);
        return false;
    }
    if (m_scheduler.isCheckRunning()) {
        m_queuedAccountChecks.insert(accountId);
        setResult(QStringLiteral("Check for %1 queued after the current check.").arg(email),
                  Ipc::ExitCode::Ok);
        return true;
    }
    if (!m_scheduler.isRunning() && !m_scheduler.start()) {
        setResult(QStringLiteral("Could not start Gmail check."), Ipc::ExitCode::Error);
        return false;
    }
    if (m_scheduler.isCheckRunning()) {
        // start() launched a full check; ensure account isn't missed.
        setResult(QStringLiteral("Gmail check started for %1.").arg(email), Ipc::ExitCode::Ok);
        return true;
    }
    if (!m_scheduler.checkAccount(accountId)) {
        setResult(QStringLiteral("Could not start Gmail check for %1.").arg(email),
                  Ipc::ExitCode::Error);
        return false;
    }
    setResult(QStringLiteral("Gmail check started for %1.").arg(email), Ipc::ExitCode::Ok);
    return true;
}

bool AppController::updateConfigPatch(const QJsonObject &patch, QString *error)
{
    if (!m_initialized) {
        if (error) {
            *error = QStringLiteral("The notifier is not initialized.");
        }
        return false;
    }
    if (patch.isEmpty()) {
        if (error) {
            *error = QStringLiteral("Configuration patch is empty.");
        }
        return false;
    }

    QJsonObject merged = appConfigToJson(m_config.config());
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        if (it.key() == QStringLiteral("run_in_background")) {
            if (!it.value().isBool()) {
                m_notificationError = QStringLiteral("run_in_background must be a boolean.");
                if (error) {
                    *error = m_notificationError;
                }
                emit settingsChanged();
                return false;
            }
            merged.insert(QStringLiteral("run_in_background"), it.value());
        } else if (it.key() == QStringLiteral("notifications")) {
            if (!it.value().isObject()) {
                m_notificationError = QStringLiteral("notifications must be an object.");
                if (error) {
                    *error = m_notificationError;
                }
                emit settingsChanged();
                return false;
            }
            QJsonObject notifyObj = merged.value(QStringLiteral("notifications")).toObject();
            const QJsonObject notifyPatch = it.value().toObject();
            if (notifyPatch.isEmpty()) {
                m_notificationError = QStringLiteral("Notification patch is empty.");
                if (error) {
                    *error = m_notificationError;
                }
                emit settingsChanged();
                return false;
            }
            static const QSet<QString> allowedNotifyKeys{
                QStringLiteral("enabled"),
                QStringLiteral("polling_enabled"),
                QStringLiteral("show_preview"),
                QStringLiteral("include_updates"),
                QStringLiteral("priority_alerts"),
                QStringLiteral("poll_interval_minutes"),
            };
            for (auto nit = notifyPatch.constBegin(); nit != notifyPatch.constEnd(); ++nit) {
                if (!allowedNotifyKeys.contains(nit.key())) {
                    m_notificationError =
                        QStringLiteral("Unknown notification setting: %1.").arg(nit.key());
                    if (error) {
                        *error = m_notificationError;
                    }
                    emit settingsChanged();
                    return false;
                }
                notifyObj.insert(nit.key(), nit.value());
            }
            merged.insert(QStringLiteral("notifications"), notifyObj);
        } else if (it.key() == QStringLiteral("pubsub")) {
            if (!it.value().isObject()) {
                m_notificationError = QStringLiteral("pubsub must be an object.");
                if (error) {
                    *error = m_notificationError;
                }
                emit settingsChanged();
                return false;
            }
            QJsonObject pubsubObj = merged.value(QStringLiteral("pubsub")).toObject();
            const QJsonObject pubsubPatch = it.value().toObject();
            if (pubsubPatch.isEmpty()) {
                m_notificationError = QStringLiteral("Pub/Sub patch is empty.");
                if (error) {
                    *error = m_notificationError;
                }
                emit settingsChanged();
                return false;
            }
            static const QSet<QString> allowedPubSubKeys{
                QStringLiteral("enabled"),
                QStringLiteral("mode"),
                QStringLiteral("relay_url"),
                QStringLiteral("project_id"),
                QStringLiteral("topic_prefix"),
            };
            for (auto pit = pubsubPatch.constBegin(); pit != pubsubPatch.constEnd(); ++pit) {
                if (!allowedPubSubKeys.contains(pit.key())) {
                    m_notificationError =
                        QStringLiteral("Unknown pubsub setting: %1.").arg(pit.key());
                    if (error) {
                        *error = m_notificationError;
                    }
                    emit settingsChanged();
                    return false;
                }
                pubsubObj.insert(pit.key(), pit.value().isNull() ? QJsonValue(QString()) : pit.value());
            }
            merged.insert(QStringLiteral("pubsub"), pubsubObj);
        } else {
            m_notificationError = QStringLiteral("Unknown configuration setting: %1.").arg(it.key());
            if (error) {
                *error = m_notificationError;
            }
            emit settingsChanged();
            return false;
        }
    }

    AppConfig updated;
    QStringList errors;
    if (!appConfigFromJson(merged, &updated, &errors)) {
        m_notificationError = errors.join(QStringLiteral(" "));
        if (error) {
            *error = m_notificationError;
        }
        emit settingsChanged();
        return false;
    }

    QString saveError;
    if (!m_config.save(updated, &saveError)) {
        m_notificationError = saveError;
        if (error) {
            *error = saveError;
        }
        emit settingsChanged();
        return false;
    }

    ++m_configRevision;
    m_notificationError.clear();
    applyConfiguration(updated);
    emit settingsChanged();
    return true;
}

bool AppController::updateAccount(const QString &accountId, const QJsonObject &patch,
                                  QString *error, int *code)
{
    auto fail = [this, error, code](const QString &msg, Ipc::ExitCode exitCode) {
        if (error) {
            *error = msg;
        }
        if (code) {
            *code = static_cast<int>(exitCode);
        }
        showAccountMessage(msg, true);
        return false;
    };

    if (!m_initialized) {
        return fail(QStringLiteral("The notifier is not initialized."), Ipc::ExitCode::Unavailable);
    }
    AppConfig config = m_config.config();
    int idx = -1;
    for (int i = 0; i < config.accounts.size(); ++i) {
        if (config.accounts.at(i).id == accountId) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        return fail(QStringLiteral("Account not found."), Ipc::ExitCode::Error);
    }
    if (patch.isEmpty()) {
        return fail(QStringLiteral("No account changes provided."), Ipc::ExitCode::Usage);
    }

    AccountConfig &account = config.accounts[idx];
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        if (it.key() == QStringLiteral("enabled")) {
            if (!it.value().isBool()) {
                return fail(QStringLiteral("enabled must be a boolean."), Ipc::ExitCode::Usage);
            }
            account.enabled = it.value().toBool();
        } else if (it.key() == QStringLiteral("display_name")) {
            if (!it.value().isString()) {
                return fail(QStringLiteral("display_name must be a string."), Ipc::ExitCode::Usage);
            }
            account.displayName = it.value().toString().trimmed();
        } else if (it.key() == QStringLiteral("pubsub_topic")) {
            if (it.value().isNull()) {
                account.pubsubTopic.clear();
            } else if (it.value().isString()) {
                account.pubsubTopic = it.value().toString().trimmed();
            } else {
                return fail(QStringLiteral("pubsub_topic must be a string or null."),
                            Ipc::ExitCode::Usage);
            }
        } else if (it.key() == QStringLiteral("pubsub_subscription")) {
            if (it.value().isNull()) {
                account.pubsubSubscription.clear();
            } else if (it.value().isString()) {
                account.pubsubSubscription = it.value().toString().trimmed();
            } else {
                return fail(QStringLiteral("pubsub_subscription must be a string or null."),
                            Ipc::ExitCode::Usage);
            }
        } else {
            return fail(QStringLiteral("Unknown account setting: %1.").arg(it.key()),
                        Ipc::ExitCode::Usage);
        }
    }

    const QStringList errors = validateAppConfig(config);
    if (!errors.isEmpty()) {
        return fail(errors.join(QStringLiteral(" ")), Ipc::ExitCode::ConfigError);
    }
    QString saveError;
    if (!m_config.save(config, &saveError)) {
        return fail(saveError, Ipc::ExitCode::ConfigError);
    }
    ++m_configRevision;
    applyConfiguration(config);
    emit settingsChanged();
    return true;
}

bool AppController::removeAccount(const QString &accountId, QString *error, int *code,
                                  RemovalCallback onComplete)
{
    auto fail = [this, error, code](const QString &msg, Ipc::ExitCode exitCode) {
        if (error) {
            *error = msg;
        }
        if (code) {
            *code = static_cast<int>(exitCode);
        }
        showAccountMessage(msg, true);
        return false;
    };

    if (!m_initialized) {
        return fail(QStringLiteral("The notifier is not initialized."), Ipc::ExitCode::Unavailable);
    }
    if (accountId.isEmpty()) {
        return fail(QStringLiteral("Account ID is required."), Ipc::ExitCode::Usage);
    }
    if (m_oauthManager && m_oauthManager->isAuthorizing()) {
        return fail(QStringLiteral("Cannot remove an account while Google authorization is in progress."),
                    Ipc::ExitCode::Busy);
    }
    if (m_pendingRemovals.contains(accountId)
        || (m_oauthManager && m_oauthManager->isAccountRemovalPending(accountId))) {
        return fail(QStringLiteral("Account removal is already in progress."),
                    Ipc::ExitCode::Busy);
    }
    AppConfig config = m_config.config();
    if (!config.accounts.removeIf([&](const auto &a) { return a.id == accountId; })) {
        return fail(QStringLiteral("Account not found."), Ipc::ExitCode::Error);
    }
    QString saveError;
    if (!m_config.save(config, &saveError)) {
        return fail(saveError, Ipc::ExitCode::ConfigError);
    }
    ++m_configRevision;
    applyConfiguration(config);
    QString stateError;
    if (!m_state.deleteAccount(accountId, &stateError)) {
        showAccountMessage(stateError, true);
    }
    if (m_oauthManager) {
        m_pendingRemovals.insert(accountId, PendingRemoval{stateError, std::move(onComplete)});
        handleAccountRemoval(accountId);
        emit settingsChanged();
        return true;
    }
    handleAccountRemoval(accountId);
    emit settingsChanged();
    if (onComplete) {
        if (!stateError.isEmpty()) {
            onComplete(false, static_cast<int>(Ipc::ExitCode::Error), QString(), QString(),
                       QStringLiteral("Local sync state cleanup failed: %1").arg(stateError));
        } else {
            onComplete(true, static_cast<int>(Ipc::ExitCode::Ok),
                       QStringLiteral("Account removed."), QString(), QString());
        }
    } else if (!stateError.isEmpty()) {
        if (error) {
            *error = stateError;
        }
        if (code) {
            *code = static_cast<int>(Ipc::ExitCode::Error);
        }
        return false;
    }
    return true;
}

bool AppController::sendTestNotification(
    std::function<void(bool ok, const QString &error)> callback, QString *error)
{
    if (!m_initialized || !m_notificationService) {
        if (error) {
            *error = QStringLiteral("Notification service is unavailable.");
        }
        return false;
    }
    NotificationContent content;
    content.messageId = QStringLiteral("khat-test-notification");
    content.url = QStringLiteral("https://mail.google.com/mail/u/0/#inbox");
    content.summary = QStringLiteral("khat");
    const bool priority = m_config.config().notifications.priorityAlerts;
    content.body = notificationEscapeMarkup(
        priority ? QStringLiteral("Test priority alert — bypasses Do Not Disturb.")
                 : QStringLiteral("Test notification — desktop alerts are working."));
    content.actionLabel = QStringLiteral("Open Gmail");
    content.urgency = 1;
    if (priority) {
        applyPriorityAlertMetadata(&content);
    }
    content.receipt = ++m_nextTestReceipt;

    m_pendingTestNotifications.insert(content.receipt, std::move(callback));
    QString notifyError;
    if (!m_notificationService->notify(content, &notifyError)) {
        m_pendingTestNotifications.remove(content.receipt);
        m_lastNotificationError = notifyError.simplified().left(500);
        if (error) {
            *error = m_lastNotificationError;
        }
        emit settingsChanged();
        return false;
    }
    return true;
}

QString AppController::resolveAccountId(const QString &selector) const
{
    const QString trimmed = selector.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }
    const QString lowered = trimmed.toCaseFolded();
    const auto &accounts = m_config.config().accounts;
    for (const AccountConfig &account : accounts) {
        if (account.id == trimmed || account.email.toCaseFolded() == lowered) {
            return account.id;
        }
    }
    QString prefixMatch;
    int prefixHits = 0;
    for (const AccountConfig &account : accounts) {
        if (account.id.startsWith(trimmed)) {
            prefixMatch = account.id;
            ++prefixHits;
        }
    }
    return prefixHits == 1 ? prefixMatch : QString();
}

OAuthClientStatus AppController::oauthClientStatus() const
{
    OAuthClientStatus status;
    const QString overridePath = m_options.paths.oauthClientFile;
    if (overridePath.isEmpty() || !QFileInfo::exists(overridePath)) {
        status.source = QStringLiteral("built-in");
        const QStringList errors = validateOAuthClientConfig(builtInOAuthClientConfig());
        status.valid = errors.isEmpty();
        if (!status.valid) {
            status.error = errors.join(QStringLiteral(" "));
        }
        return status;
    }
    status.source = QStringLiteral("custom-override");
    status.path = overridePath;
    OAuthClientStore store(overridePath);
    QString err;
    status.valid = store.load(&err);
    status.error = err;
    return status;
}

bool AppController::validateFiles(const AppPaths &paths, QStringList *errors,
                                  OAuthClientStatus *oauthStatus)
{
    QStringList allErrors;
    ConfigStore configStore(paths.configFile);
    QString configErr;
    if (!configStore.load(&configErr)) {
        allErrors << QStringLiteral("config.json: %1").arg(configErr);
    }

    OAuthClientStatus client;
    if (paths.oauthClientFile.isEmpty() || !QFileInfo::exists(paths.oauthClientFile)) {
        client.source = QStringLiteral("built-in");
        const QStringList clientErrors = validateOAuthClientConfig(builtInOAuthClientConfig());
        client.valid = clientErrors.isEmpty();
        client.error = clientErrors.join(QStringLiteral(" "));
    } else {
        client.source = QStringLiteral("custom-override");
        client.path = paths.oauthClientFile;
        OAuthClientStore store(paths.oauthClientFile);
        QString clientErr;
        client.valid = store.load(&clientErr);
        client.error = clientErr;
    }
    if (!client.valid) {
        allErrors << QStringLiteral("oauth-client: %1").arg(client.error);
    }
    if (oauthStatus) {
        *oauthStatus = client;
    }
    if (errors) {
        *errors = allErrors;
    }
    return allErrors.isEmpty();
}

QJsonObject AppController::settingsSnapshot()
{
    const AppConfig &cfg = m_config.config();
    const OAuthClientConfig clientCfg = [this] {
        const QString overridePath = m_options.paths.oauthClientFile;
        if (!overridePath.isEmpty() && QFileInfo::exists(overridePath)) {
            OAuthClientStore store(overridePath);
            if (store.load(nullptr)) {
                return store.config();
            }
        }
        return builtInOAuthClientConfig();
    }();
    const QString relayUrl = effectivePubSubRelayUrl(cfg, clientCfg.pubsubRelayUrl);
    const QString defaultProject = effectivePubSubProjectId(cfg, clientCfg.projectId);

    // Never serialize the scheduler's requests or OAuth tokens/secrets.
    QJsonArray states;
    for (const auto &state : m_state.accountStates()) {
        const AccountConfig *acc = findAccount(state.accountId);
        const PubSubMode effectiveMode = acc
            ? resolvedPubSubMode(cfg, *acc, relayUrl, defaultProject)
            : PubSubMode::Off;
        const QString effectiveTopic = acc
            ? resolvedPubSubTopic(cfg, *acc, defaultProject, clientCfg.pubsubTopic)
            : QString();
        const QString effectiveSub = (acc && effectiveMode == PubSubMode::Byok)
            ? resolvedPubSubSubscription(cfg, *acc, defaultProject)
            : QString();
        auto *listener = m_push.value(state.accountId);
        states.append(QJsonObject{
            {"id", state.accountId},
            {"last", state.lastSyncEpoch},
            {"lastAttempt", state.lastAttemptEpoch},
            {"baseline", state.baselineDone},
            {"historyId", state.historyId},
            {"push", pushStatusForAccount(state.accountId)},
            {"pushHealthy", m_scheduler.isAccountPushHealthy(state.accountId)},
            {"pushTransport", listener ? listener->transportName() : QString()},
            {"pubsubMode", pubSubModeToString(effectiveMode)},
            {"effectivePubSubTopic", effectiveTopic},
            {"effectivePubSubSubscription", effectiveSub},
            {"hasPubSubGrant", hasPubSubGrant(state.accountId)},
            {"authorized", hasCachedToken(state.accountId)},
            {"nextDue", m_scheduler.accountNextCheckEpoch(state.accountId)},
            {"error", state.lastError.left(500)},
        });
    }
    const OAuthClientStatus client = oauthClientStatus();
    return {{"version", 1},
            {"revision", static_cast<qint64>(m_configRevision)},
            {"config", appConfigToJson(cfg)},
            {"states", states},
            {"busy", isAuthorizing()},
            {"removing", hasPendingRemovals()},
            {"authUrl", m_lastAuthorizationUrl},
            {"message", m_accountMessage.left(1024)},
            {"error", m_accountMessageIsError},
            {"notificationError", m_notificationError.left(1024)},
            {"lastNotificationError", m_lastNotificationError.left(500)},
            {"online", m_connectivity.isOnline()},
            {"connection", m_connectivity.stateText()},
            {"push", pushStatus()},
            {"pubsubMode", pubSubModeToString(cfg.pubsub.mode)},
            {"defaultPubSubProject", defaultProject},
            {"defaultRelayConfigured", !relayUrl.isEmpty()},
            {"next", m_scheduler.nextCheckEpoch()},
            {"success", m_scheduler.lastSuccessEpoch()},
            {"lastError", m_scheduler.lastError().left(500)},
            {"running", m_scheduler.isRunning()},
            {"paused", m_pollingPaused},
            {"pollingPaused", m_pollingPaused},
            {"pubsubPaused", m_pubsubPaused},
            {"suspended", m_suspended},
            {"backoff", m_scheduler.backoffFailureCount()},
            {"checking", m_scheduler.isCheckRunning()},
            {"oauthClient", QJsonObject{{"source", client.source},
                                        {"path", client.path},
                                        {"valid", client.valid},
                                        {"error", client.error.left(500)}}}};
}

void AppController::handleSettingsCommand(const QJsonObject &command)
{
    if (!m_initialized) {
        return;
    }
    const QString action = command.value("action").toString();
    const QString id = command.value("id").toString();
    QString error;
    if (action == "add") {
        requestAddAccount();
    } else if (action == "reauthorize" && !emailForAccount(id).isEmpty()) {
        requestReauthorizeAccount(id);
    } else if (action == "cancel") {
        cancelAuthorization(&error);
    } else if (action == "check") {
        const bool ok = id.isEmpty() ? checkNow(&error) : checkAccount(id, &error);
        if (!ok) {
            showAccountMessage(error, true);
        }
    } else if (action == "pause") {
        setPollingPaused(true, &error);
    } else if (action == "resume") {
        setPollingPaused(false, &error);
    } else if (action == "pubsub_pause") {
        setPubSubPaused(true, &error);
    } else if (action == "pubsub_resume") {
        setPubSubPaused(false, &error);
    } else if (action == "test_notification") {
        sendTestNotification({}, &error);
    } else if (action == "config_patch") {
        updateConfigPatch(command.value("patch").toObject(), &error);
    } else if (action == "account_update") {
        updateAccount(id, command.value("patch").toObject(), &error);
    } else if (action == "notifications") {
        // Legacy compatibility: require all 4 notification keys when using the
        // old "notifications" action name; new frontends use "config_patch".
        const auto preferences = command.value("notifications").toObject();
        if (!preferences.contains("enabled") || !preferences.contains("show_preview")
            || !preferences.contains("include_updates")
            || !preferences.contains("poll_interval_minutes")) {
            m_notificationError = QStringLiteral("Invalid notification settings.");
            emit settingsChanged();
            return;
        }
        updateConfigPatch({{"notifications", preferences}}, &error);
    } else if (action == "remove") {
        removeAccount(id, &error);
    }
    emit settingsChanged();
}
