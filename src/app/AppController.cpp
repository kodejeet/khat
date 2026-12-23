#include "app/AppController.h"

#include "app/PowerMonitor.h"
#include "auth/AccessTokenProvider.h"
#include "auth/OAuthManager.h"
#include "gmail/GmailPush.h"
#include "auth/SecretServiceTokenStore.h"
#include "notify/FreedesktopNotificationBackend.h"
#include "notify/NotificationBackend.h"
#include "notify/NotificationDispatcher.h"
#include "notify/NotificationService.h"

#include <QDateTime>
#include <QDebug>
#include <QJsonArray>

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

    connect(m_notificationService.get(), &NotificationService::notificationFailed,
            this, [](const QString &error) {
                qWarning().noquote() << "Notification delivery failed:" << error;
            });
    connect(m_notificationService.get(), &NotificationService::urlOpenFailed, this,
            [] {
                qWarning().noquote()
                    << "Could not open the Gmail message in a browser.";
            });
    connect(m_dispatcher.get(), &NotificationDispatcher::notificationFailed, this,
            [](const QString &, const QString &, const QString &error) {
                qWarning().noquote() << "Notification could not be prepared:" << error;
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
                setPushOnline();
            });
    m_dispatcher->setConfig(m_config.config().notifications);

    connect(&m_scheduler, &SyncScheduler::checkFinished, this, [this] {
        if (m_suspended) {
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
    const auto pushIds = m_push.keys();
    qDeleteAll(m_push);
    m_push.clear();
    m_scheduler.stop();
    for (const QString &id : pushIds) {
        m_scheduler.setAccountPushHealthy(id, false);
    }
    m_queuedAccountChecks.clear();
    m_checkAfterCurrent = false;
    emit stopping();
    m_initialized = false;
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
        showAccountMessage(
            QStringLiteral("Waiting for Google authorization in your browser..."));
    });
    connect(manager, &OAuthManager::authorizationBusyChanged, this, &AppController::settingsChanged);
    connect(manager, &OAuthManager::authorizationFinished, this,
            &AppController::handleAuthorizationFinished);
    connect(manager, &OAuthManager::authorizationFailed, this,
            &AppController::handleAuthorizationFailed);
    connect(manager, &OAuthManager::authorizationRequired, this,
            &AppController::handleAuthorizationRequired);
    connect(manager, &OAuthManager::tokenRefreshed, this, [this](const QString &accountId) {
        if (m_refreshPending.remove(accountId) && !m_suspended && m_scheduler.isRunning()) {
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
            [this](const QString &, const QString &warning) {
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
    emit addAccountRequested();
    if (!m_oauthManager) {
        showAccountMessage(
            QStringLiteral("Google authorization is not available in this instance."), true);
        return;
    }
    if (m_oauthManager->beginAddAccount()) {
        showAccountMessage(
            QStringLiteral("Waiting for Google authorization in your browser..."));
    }
}

void AppController::requestReauthorizeAccount(const QString &accountId)
{
    emit reauthorizeAccountRequested(accountId);
    if (!m_oauthManager) {
        showAccountMessage(
            QStringLiteral("Google authorization is not available in this instance."), true);
        return;
    }
    if (m_oauthManager->beginReauthorizeAccount(accountId)) {
        showAccountMessage(
            QStringLiteral("Waiting for Google authorization in your browser..."));
    }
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
        showAccountMessage(
            QStringLiteral("Google authorization succeeded, but the account could not be "
                           "saved: %1")
                .arg(error),
            true);
        return;
    }

    if (m_oauthManager) {
        m_oauthManager->setAccounts(config.accounts);
    }
    QString stateError;
    if (!m_state.ensureAccount(accountId, email, &stateError)) {
        qWarning().noquote() << "Cannot initialize local state for the account:"
                             << stateError;
    }
    applyConfiguration(config);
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
            QStringLiteral("Google authorization expired. Select the account under "
                           "Accounts and use Reauthorize to sign in again. %1")
                .arg(error),
            &stateError)) {
        qWarning().noquote() << "Could not record the authorization error:" << stateError;
    }
    applyConfiguration(m_config.config());
    emit settingsChanged();
    showAccountMessage(
        QStringLiteral("Google authorization for %1 expired. Select the account in the "
                       "Accounts tab and use Reauthorize to sign in again. (%2)")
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

QString AppController::emailForAccount(const QString &accountId) const
{
    for (const AccountConfig &account : m_config.config().accounts) {
        if (account.id == accountId) {
            return account.email;
        }
    }
    return QString();
}

void AppController::applyConfiguration(const AppConfig &config)
{
    if (m_oauthManager) {
        m_oauthManager->setAccounts(config.accounts);
    }
    m_dispatcher->setConfig(config.notifications);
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
    updatePush();

    if (requests.isEmpty()) {
        m_checkAfterCurrent = false;
        m_queuedAccountChecks.clear();
        m_scheduler.stop();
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

    if (accountsChanged) {
        if (m_scheduler.isCheckRunning()) {
            m_checkAfterCurrent = true;
        } else {
            m_scheduler.checkNow();
        }
    }
}

void AppController::updatePush()
{
    const auto &config = m_config.config();
    QSet<QString> keep;
    QSet<QString> fallbackChecks;
    for (const auto &account : config.accounts) {
        if (!config.notifications.enabled || !account.enabled || account.pubsubTopic.isEmpty()
            || !m_tokenProvider->hasPubSubGrant(account.id))
            continue;
        QString token;
        if (!m_tokenProvider->accessToken(account.id, &token) || token.isEmpty())
            continue;
        keep.insert(account.id);
        const QString subscription = resolvedPubSubSubscription(account);
        auto *&listener = m_push[account.id];
        if (listener && (listener->topic() != account.pubsubTopic
                         || listener->email() != account.email
                         || listener->subscription() != subscription)) {
            delete listener;
            listener = nullptr;
            if (m_scheduler.setAccountPushHealthy(account.id, false)
                && m_initialized && !m_suspended) {
                fallbackChecks.insert(account.id);
            }
        }
        if (!listener) {
            if (m_scheduler.setAccountPushHealthy(account.id, false) && m_initialized
                && !m_suspended) {
                fallbackChecks.insert(account.id);
            }
            auto *network = m_options.syncNetwork ? m_options.syncNetwork.get() : &m_network;
            listener = new GmailPush(network, account.email, account.pubsubTopic,
                                     subscription, this);
            connect(listener, &GmailPush::statusChanged, this, &AppController::settingsChanged);
            connect(listener, &GmailPush::healthChanged, this,
                    [this, id = account.id](bool healthy) {
                if (!m_scheduler.setAccountPushHealthy(id, healthy)) {
                    return;
                }
                if (!healthy && m_initialized && !m_suspended) {
                    requestAccountCheck(id);
                }
                emit settingsChanged();
            });
            connect(listener, &GmailPush::mailboxChanged, this,
                    [this, id = account.id](qint64 hint) {
                // Pub/Sub can deliver duplicates and out-of-order messages. Do not
                // bypass an existing Gmail rate limit or trust a hint as a cursor.
                if (m_scheduler.backoffFailureCount() || !m_scheduler.isRunning())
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
        if (wasHealthy && m_initialized && !m_suspended && !emailForAccount(id).isEmpty()) {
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
    if (!m_initialized || m_suspended || !m_connectivity.isOnline()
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
    for (auto *listener : std::as_const(m_push))
        listener->setOnline(!m_suspended && m_connectivity.isOnline());
}

QString AppController::pushStatus() const
{
    QStringList states;
    const auto &config = m_config.config();
    for (const auto &account : config.accounts) {
        if (!account.enabled || account.pubsubTopic.isEmpty() || !config.notifications.enabled)
            continue;
        auto *listener = m_push.value(account.id);
        const auto status = listener ? listener->status() : QStringLiteral("Reauthorize for Pub/Sub");
        if (!states.contains(status))
            states.append(status);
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
    setPushOnline();
    if (!m_initialized || m_accountRequests.isEmpty()) {
        return;
    }
    if (!m_scheduler.isRunning()) {
        m_scheduler.start();
    } else if (m_scheduler.isCheckRunning()) {
        m_checkAfterCurrent = true;
    }
    qInfo().noquote() << "Session resumed; polling resumed.";
}

bool AppController::checkNow(QString *message)
{
    auto setMessage = [message](const QString &text) {
        if (message) {
            *message = text;
        }
    };

    if (!m_initialized) {
        setMessage(QStringLiteral("The notifier is not initialized."));
        return false;
    }
    if (m_suspended) {
        setMessage(QStringLiteral("The session is suspended."));
        return false;
    }
    if (m_oauthInitialLoadPending) {
        // Tokens load asynchronously from Secret Service; do not refuse the
        // request, run it as soon as the load completes.
        // applyConfiguration starts the first check after loading.
        setMessage(QStringLiteral("Gmail check will run as soon as the saved "
                                  "authorizations finish loading."));
        return true;
    }
    if (m_accountRequests.isEmpty()) {
        setMessage(QStringLiteral("No authorized accounts are available. Add or "
                                  "reauthorize an account first."));
        return false;
    }
    if (m_scheduler.isCheckRunning()) {
        m_checkAfterCurrent = true;
        setMessage(QStringLiteral("A Gmail check is queued after the current one."));
        return true;
    }
    if (!m_connectivity.isOnline()) {
        setMessage(QStringLiteral("The computer is offline. The check will run after "
                                  "reconnection."));
        return false;
    }
    if (!m_scheduler.isRunning()) {
        if (!m_scheduler.start()) {
            setMessage(QStringLiteral("A Gmail check could not be started."));
            return false;
        }
        setMessage(QStringLiteral("Gmail check started."));
        return true;
    }
    if (!m_scheduler.checkNow()) {
        setMessage(QStringLiteral("A Gmail check could not be started."));
        return false;
    }
    setMessage(QStringLiteral("Gmail check started."));
    return true;
}

QJsonObject AppController::settingsSnapshot()
{
    // Never serialize the scheduler's requests. They carry bearer tokens.
    QJsonArray states;
    for (const auto &state : m_state.accountStates()) {
        states.append(QJsonObject{{"id", state.accountId}, {"last", state.lastSyncEpoch},
                                  {"baseline", state.baselineDone},
                                  {"error", state.lastError.left(500)}});
    }
    return {{"version", 1}, {"config", appConfigToJson(m_config.config())},
            {"states", states}, {"busy", m_oauthManager && m_oauthManager->isAuthorizing()},
            {"message", m_accountMessage.left(1024)}, {"error", m_accountMessageIsError},
            {"notificationError", m_notificationError.left(1024)},
            {"online", m_connectivity.isOnline()}, {"connection", m_connectivity.stateText()},
            {"push", pushStatus()},
            {"next", m_scheduler.nextCheckEpoch()}, {"success", m_scheduler.lastSuccessEpoch()},
            {"lastError", m_scheduler.lastError().left(500)}, {"running", m_scheduler.isRunning()},
            {"checking", m_scheduler.isCheckRunning()}};
}

void AppController::handleSettingsCommand(const QJsonObject &command)
{
    if (!m_initialized)
        return;
    const QString action = command.value("action").toString();
    const QString id = command.value("id").toString();
    QString error;
    if (action == "add") {
        requestAddAccount();
    } else if (action == "reauthorize" && !emailForAccount(id).isEmpty()) {
        requestReauthorizeAccount(id);
    } else if (action == "check") {
        if (!checkNow(&error))
            showAccountMessage(error, true);
    } else if (action == "notifications" || action == "remove") {
        // Merge with the latest state so a delayed UI action cannot erase an
        // account added while the user was editing preferences.
        auto config = m_config.config();
        if (action == "remove") {
            if (id.isEmpty() || (m_oauthManager && m_oauthManager->isAuthorizing()))
                return;
            if (!config.accounts.removeIf([&](const auto &a) { return a.id == id; }))
                return;
        } else {
            auto data = appConfigToJson(config);
            const auto preferences = command.value("notifications").toObject();
            data.insert("notifications", preferences);
            QStringList errors;
            if (!preferences.contains("enabled") || !preferences.contains("show_preview")
                || !preferences.contains("include_updates")
                || !preferences.contains("poll_interval_minutes")
                || !appConfigFromJson(data, &config, &errors)) {
                m_notificationError = QStringLiteral("Invalid notification settings.");
                emit settingsChanged();
                return;
            }
        }
        if (!m_config.save(config, &error)) {
            if (action == "notifications") {
                m_notificationError = error;
                emit settingsChanged();
            } else {
                showAccountMessage(error, true);
            }
            return;
        }
        if (action == "notifications")
            m_notificationError.clear();
        applyConfiguration(config);
        if (action == "remove") {
            handleAccountRemoval(id);
            if (!m_state.deleteAccount(id, &error))
                showAccountMessage(error, true);
        }
    }
    emit settingsChanged();
}
