#include "app/AppController.h"
#include "auth/AccessTokenProvider.h"
#include "auth/OAuthManager.h"
#include "auth/OAuthTokenStore.h"
#include "config/ConfigStore.h"
#include "ipc/IpcProtocol.h"

#include "support/FakeGmailServer.h"

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <memory>
#include <utility>

namespace {
class FakeTokenProvider final : public AccessTokenProvider
{
public:
    bool accessToken(const QString &accountId, QString *token) const override
    {
        const auto it = tokens.constFind(accountId);
        if (it == tokens.cend()) {
            if (token) {
                token->clear();
            }
            return false;
        }
        if (token) {
            *token = it.value();
        }
        return true;
    }

    QHash<QString, QString> tokens;
};

class FakeOAuthTokenStore final : public OAuthTokenStore
{
public:
    QHash<QString, OAuthToken> tokens;
    int removeCalls = 0;

    void load(const QString &accountId) override
    {
        const bool found = tokens.contains(accountId);
        const OAuthToken token = tokens.value(accountId);
        QTimer::singleShot(0, this, [this, accountId, found, token] {
            emit loaded(accountId, found, token, QString());
        });
    }

    void save(const QString &accountId, const OAuthToken &token) override
    {
        tokens.insert(accountId, token);
        QTimer::singleShot(0, this, [this, accountId] { emit saved(accountId, QString()); });
    }

    void remove(const QString &accountId) override
    {
        ++removeCalls;
        tokens.remove(accountId);
        QTimer::singleShot(0, this, [this, accountId] { emit removed(accountId, QString()); });
    }
};

class ControlledRemoveStore final : public OAuthTokenStore
{
public:
    QHash<QString, OAuthToken> tokens;
    bool failRemove = false;
    std::function<void()> pendingRemove;
    void load(const QString &id) override
    {
        const bool found = tokens.contains(id);
        const OAuthToken tok = tokens.value(id);
        QTimer::singleShot(0, this, [this, id, found, tok] {
            emit loaded(id, found, tok, QString());
        });
    }
    void save(const QString &id, const OAuthToken &tok) override
    {
        tokens.insert(id, tok);
        QTimer::singleShot(0, this, [this, id] { emit saved(id, QString()); });
    }
    void remove(const QString &id) override
    {
        pendingRemove = [this, id] {
            const QString e = failRemove ? QStringLiteral("delete denied") : QString();
            if (e.isEmpty()) {
                tokens.remove(id);
            }
            emit removed(id, e);
        };
    }
};

class DelayedInitialLoadStore final : public OAuthTokenStore
{
public:
    std::function<void()> release;
    void load(const QString &id) override
    {
        release = [this, id] {
            OAuthToken tok;
            tok.accessToken = QStringLiteral("tok-initial");
            tok.refreshToken = QStringLiteral("ref-initial");
            tok.expiresAt = QDateTime::currentDateTimeUtc().addSecs(3600);
            emit loaded(id, true, tok, QString());
        };
    }
    void save(const QString &id, const OAuthToken &) override
    {
        emit saved(id, QString());
    }
    void remove(const QString &id) override { emit removed(id, QString()); }
};

AccountConfig makeAccount(const QString &id, const QString &email)
{
    AccountConfig account;
    account.id = id;
    account.email = email;
    account.displayName = email;
    account.enabled = true;
    return account;
}

void writeConfig(const AppPaths &paths, const AppConfig &config)
{
    ConfigStore store(paths.configFile);
    QString err;
    QVERIFY2(store.save(config, &err), qPrintable(err));
}
} // namespace

class TestAppControllerHeadless : public QObject
{
    Q_OBJECT

private slots:
    void pausedMonitoringSurvivesTriggers()
    {
        FakeGmailServer server;
        QVERIFY(server.start());
        server.handler = [](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
            if (url.path().endsWith(QLatin1String("/users/me/profile"))) {
                return {200, R"({"historyId":"100","emailAddress":"a@example.com"})"};
            }
            return {200, R"({"messages":[]})"};
        };

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath(QStringLiteral("state.db"));

        AppConfig config;
        config.accounts.append(makeAccount(QStringLiteral("acc-1"), QStringLiteral("a@example.com")));
        writeConfig(paths, config);

        auto tokens = std::make_shared<FakeTokenProvider>();
        tokens->tokens.insert(QStringLiteral("acc-1"), QStringLiteral("fake-token"));
        auto net = std::make_shared<FixtureNetwork>(server);

        AppController controller({paths, server.apiBaseUrl(), false, net}, tokens);
        QString err;
        QVERIFY2(controller.initialize(&err), qPrintable(err));
        QTRY_VERIFY_WITH_TIMEOUT(server.requests.size() >= 1, 3000);
        const int baselineRequests = server.requests.size();

        QString msg;
        QVERIFY(controller.setMonitoringPaused(true, &msg));
        QVERIFY(controller.isMonitoringPaused());
        QVERIFY(!controller.scheduler()->isRunning());

        // Trigger config patch while paused.
        QVERIFY2(controller.updateConfigPatch(
                     {{QStringLiteral("notifications"),
                       QJsonObject{{QStringLiteral("show_preview"), false}}}},
                     &err),
                 qPrintable(err));
        QVERIFY(controller.isMonitoringPaused());
        QVERIFY(!controller.scheduler()->isRunning());

        // Trigger reloadAccounts (same path as token refresh).
        controller.reloadAccounts();
        QVERIFY(!controller.scheduler()->isRunning());

        // Trigger suspend/resume while paused.
        controller.suspend();
        controller.resume();
        QVERIFY(controller.isMonitoringPaused());
        QVERIFY(!controller.scheduler()->isRunning());

        // Manual checkNow and checkAccount fail with Busy while paused.
        int code = 0;
        QVERIFY(!controller.checkNow(&msg, &code));
        QCOMPARE(code, static_cast<int>(Ipc::ExitCode::Busy));
        code = 0;
        QVERIFY(!controller.checkAccount(QStringLiteral("acc-1"), &msg, &code));
        QCOMPARE(code, static_cast<int>(Ipc::ExitCode::Busy));

        QTest::qWait(200);
        QCOMPARE(server.requests.size(), baselineRequests);

        // Resuming restores active scheduling.
        QVERIFY(controller.setMonitoringPaused(false, &msg));
        QVERIFY(!controller.isMonitoringPaused());
        QVERIFY(controller.scheduler()->isRunning());
        controller.shutdown();
    }

    void partialConfigPatchDoesNotClobberAndRejectsInvalid()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath(QStringLiteral("state.db"));

        AppController controller({paths, QUrl(QStringLiteral("http://127.0.0.1:1")), false},
                                 std::make_shared<EmptyAccessTokenProvider>());
        QString err;
        QVERIFY2(controller.initialize(&err), qPrintable(err));

        QVERIFY2(controller.updateConfigPatch(
                     {{QStringLiteral("notifications"),
                       QJsonObject{{QStringLiteral("poll_interval_minutes"), 20}}}},
                     &err),
                 qPrintable(err));
        const uint64_t rev1 = controller.configRevision();
        QVERIFY(rev1 >= 1);

        // Patching only show_preview must leave poll_interval_minutes at 20.
        QVERIFY2(controller.updateConfigPatch(
                     {{QStringLiteral("notifications"),
                       QJsonObject{{QStringLiteral("show_preview"), false}}}},
                     &err),
                 qPrintable(err));
        QCOMPARE(controller.configStore()->config().notifications.pollIntervalMinutes, 20);
        QCOMPARE(controller.configStore()->config().notifications.showPreview, false);
        QVERIFY(controller.configRevision() > rev1);

        QVERIFY2(controller.updateConfigPatch(
                     {{QStringLiteral("notifications"),
                       QJsonObject{{QStringLiteral("priority_alerts"), true}}}},
                     &err),
                 qPrintable(err));
        QCOMPARE(controller.configStore()->config().notifications.pollIntervalMinutes, 20);
        QCOMPARE(controller.configStore()->config().notifications.showPreview, false);
        QCOMPARE(controller.configStore()->config().notifications.priorityAlerts, true);

        // Patching run_in_background leaves notifications intact.
        QVERIFY2(controller.updateConfigPatch(
                     {{QStringLiteral("run_in_background"), false}}, &err),
                 qPrintable(err));
        QCOMPARE(controller.configStore()->config().runInBackground, false);
        QCOMPARE(controller.configStore()->config().notifications.pollIntervalMinutes, 20);

        // Reject invalid patches cleanly.
        QVERIFY(!controller.updateConfigPatch({}, &err));
        QVERIFY(!controller.updateConfigPatch({{QStringLiteral("unknown_key"), true}}, &err));
        QVERIFY(!controller.updateConfigPatch({{QStringLiteral("run_in_background"), QStringLiteral("yes")}}, &err));
        QVERIFY(!controller.updateConfigPatch(
            {{QStringLiteral("notifications"),
              QJsonObject{{QStringLiteral("poll_interval_minutes"), 1}}}},
            &err));
        QVERIFY(!controller.updateConfigPatch(
            {{QStringLiteral("notifications"),
              QJsonObject{{QStringLiteral("bogus"), true}}}},
            &err));
        QCOMPARE(controller.configStore()->config().notifications.pollIntervalMinutes, 20);
        controller.shutdown();
    }

    void accountUpdateAndRemoveGuards()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath(QStringLiteral("state.db"));

        AppConfig config;
        config.accounts.append(makeAccount(QStringLiteral("acc-1"), QStringLiteral("a@example.com")));
        writeConfig(paths, config);

        QNetworkAccessManager network;
        auto store = std::make_unique<FakeOAuthTokenStore>();
        auto oauth = std::make_shared<OAuthManager>(std::move(store), &network);
        OAuthClientConfig clientCfg = builtInOAuthClientConfig();
        clientCfg.authUri = QUrl(QStringLiteral("http://127.0.0.1:1/auth"));
        clientCfg.tokenUri = QUrl(QStringLiteral("http://127.0.0.1:1/token"));
        QString clientErr;
        QVERIFY2(oauth->setOAuthClientConfig(clientCfg, &clientErr), qPrintable(clientErr));
        oauth->setBrowserOpener([](const QUrl &) { return true; });

        AppController controller({paths, QUrl(QStringLiteral("http://127.0.0.1:1")), false},
                                 {}, oauth);
        QString err;
        QVERIFY2(controller.initialize(&err), qPrintable(err));
        QTRY_VERIFY_WITH_TIMEOUT(!controller.isAuthorizing(), 1000);

        // Update display name, enabled, and pubsub fields.
        int code = 0;
        QVERIFY2(controller.updateAccount(
                     QStringLiteral("acc-1"),
                     {{QStringLiteral("display_name"), QStringLiteral("Work")},
                      {QStringLiteral("enabled"), false},
                      {QStringLiteral("pubsub_topic"), QStringLiteral("projects/my-khat-proj/topics/inbox-a")},
                      {QStringLiteral("pubsub_subscription"), QStringLiteral("projects/my-khat-proj/subscriptions/inbox-a-sub")}},
                     &err, &code),
                 qPrintable(err));
        const AccountConfig updated = controller.configStore()->config().accounts.first();
        QCOMPARE(updated.displayName, QStringLiteral("Work"));
        QCOMPARE(updated.enabled, false);
        QCOMPARE(updated.pubsubTopic, QStringLiteral("projects/my-khat-proj/topics/inbox-a"));
        QCOMPARE(updated.pubsubSubscription, QStringLiteral("projects/my-khat-proj/subscriptions/inbox-a-sub"));

        // Clear pubsub using null.
        QVERIFY2(controller.updateAccount(
                     QStringLiteral("acc-1"),
                     {{QStringLiteral("pubsub_topic"), QJsonValue::Null},
                      {QStringLiteral("pubsub_subscription"), QJsonValue::Null}},
                     &err, &code),
                 qPrintable(err));
        QVERIFY(controller.configStore()->config().accounts.first().pubsubTopic.isEmpty());
        QVERIFY(controller.configStore()->config().accounts.first().pubsubSubscription.isEmpty());

        // Missing account returns explicit error.
        QVERIFY(!controller.removeAccount(QStringLiteral("does-not-exist"), &err, &code));
        QVERIFY(err.contains(QStringLiteral("not found"), Qt::CaseInsensitive));

        // Active OAuth blocks account removal with ExitCode::Busy.
        QVERIFY2(controller.beginAddAccount(&err, &code, false), qPrintable(err));
        QVERIFY(controller.isAuthorizing());
        QVERIFY(!controller.removeAccount(QStringLiteral("acc-1"), &err, &code));
        QCOMPARE(code, static_cast<int>(Ipc::ExitCode::Busy));

        QString cancelMsg;
        QVERIFY(controller.cancelAuthorization(&cancelMsg));
        QVERIFY(!controller.isAuthorizing());

        // Removing now succeeds cleanly.
        QVERIFY2(controller.removeAccount(QStringLiteral("acc-1"), &err, &code), qPrintable(err));
        QVERIFY(controller.configStore()->config().accounts.isEmpty());
        controller.shutdown();
    }

    void resolveAccountAndValidateFiles()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath(QStringLiteral("state.db"));

        AppConfig config;
        config.accounts.append(makeAccount(QStringLiteral("alpha-1"), QStringLiteral("Alpha@Example.com")));
        config.accounts.append(makeAccount(QStringLiteral("beta-2"), QStringLiteral("beta@example.com")));
        writeConfig(paths, config);

        QStringList errors;
        OAuthClientStatus client;
        const bool ok = AppController::validateFiles(paths, &errors, &client);
        QVERIFY2(ok, qPrintable(errors.join(QStringLiteral("; "))));
        QCOMPARE(client.source, QStringLiteral("built-in"));
        QVERIFY(client.valid);

        AppController controller({paths, QUrl(QStringLiteral("http://127.0.0.1:1")), false},
                                 std::make_shared<EmptyAccessTokenProvider>());
        QString err;
        QVERIFY2(controller.initialize(&err), qPrintable(err));
        QCOMPARE(controller.resolveAccountId(QStringLiteral("alpha@example.com")),
                 QStringLiteral("alpha-1"));
        QCOMPARE(controller.resolveAccountId(QStringLiteral("beta-2")),
                 QStringLiteral("beta-2"));
        QCOMPARE(controller.resolveAccountId(QStringLiteral("alp")),
                 QStringLiteral("alpha-1"));
        QVERIFY(controller.resolveAccountId(QStringLiteral("missing")).isEmpty());

        QFile broken(paths.configFile);
        QVERIFY(broken.open(QIODevice::WriteOnly | QIODevice::Truncate));
        broken.write("{not valid json");
        broken.close();
        errors.clear();
        QVERIFY(!AppController::validateFiles(paths, &errors, &client));
        QVERIFY(!errors.isEmpty());
        controller.shutdown();
    }

    void configSaveFailureEmitsAuthorizationFailed()
    {
        FakeGmailServer server;
        QVERIFY(server.start());
        server.bodyHandler = [](const QUrl &url, const QByteArray &, const QByteArray &) {
            if (url.path() == QStringLiteral("/token")) {
                return FakeGmailServer::Response{
                    200,
                    QByteArrayLiteral(
                        "{\"access_token\":\"tok\",\"refresh_token\":\"ref\","
                        "\"token_type\":\"Bearer\",\"expires_in\":3600,"
                        "\"scope\":\"https://www.googleapis.com/auth/gmail.readonly\"}")};
            }
            if (url.path() == QStringLiteral("/gmail/v1/users/me/profile")) {
                return FakeGmailServer::Response{
                    200,
                    QByteArrayLiteral(
                        "{\"emailAddress\":\"savefail@example.com\",\"historyId\":\"1\"}")};
            }
            if (url.path() == QStringLiteral("/revoke")) {
                return FakeGmailServer::Response{200, QByteArrayLiteral("{}")};
            }
            return FakeGmailServer::Response{404, QByteArrayLiteral("{}")};
        };

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath(QStringLiteral("state.db"));
        writeConfig(paths, defaultAppConfig());

        auto net = std::make_shared<FixtureNetwork>(server);
        auto store = std::make_unique<FakeOAuthTokenStore>();
        auto *storePtr = store.get();
        auto oauth = std::make_shared<OAuthManager>(std::move(store), net.get());
        OAuthClientConfig clientCfg = builtInOAuthClientConfig();
        clientCfg.authUri = server.apiBaseUrl().resolved(QUrl(QStringLiteral("/auth")));
        clientCfg.tokenUri = server.apiBaseUrl().resolved(QUrl(QStringLiteral("/token")));
        clientCfg.revokeUri = server.apiBaseUrl().resolved(QUrl(QStringLiteral("/revoke")));
        QString err;
        QVERIFY2(oauth->setOAuthClientConfig(clientCfg, &err), qPrintable(err));
        oauth->setBrowserOpener([net](const QUrl &url) {
            const QUrlQuery q(url);
            QUrl cb(q.queryItemValue(QStringLiteral("redirect_uri")));
            QUrlQuery cbq;
            cbq.addQueryItem(QStringLiteral("code"), QStringLiteral("c1"));
            cbq.addQueryItem(QStringLiteral("state"), q.queryItemValue(QStringLiteral("state")));
            cb.setQuery(cbq);
            QTimer::singleShot(0, net.get(), [net, cb] {
                auto *r = net->get(QNetworkRequest(cb));
                QObject::connect(r, &QNetworkReply::finished, r, &QObject::deleteLater);
            });
            return true;
        });

        AppController controller({paths, server.apiBaseUrl(), false, net}, {}, oauth);
        QVERIFY2(controller.initialize(&err), qPrintable(err));

        // Replace config.json with a non-empty directory so atomic rename fails even as root.
        QFile::remove(paths.configFile);
        QVERIFY(QDir().mkpath(paths.configFile + QStringLiteral("/block")));

        QSignalSpy failed(&controller, &AppController::authorizationFailed);
        QSignalSpy finished(&controller, &AppController::authorizationFinished);
        int code = 0;
        QVERIFY2(controller.beginAddAccount(&err, &code, true), qPrintable(err));
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        QCOMPARE(finished.count(), 0);
        QVERIFY(failed.first().at(0).toString().contains(QStringLiteral("could not be saved")));
        QTRY_VERIFY_WITH_TIMEOUT(storePtr->removeCalls >= 1, 3000);

        controller.shutdown();
        QDir(paths.configFile).removeRecursively();
    }

    void asyncRemovalTracksCompletionAndShutdownDrain()
    {
        FakeGmailServer server;
        QVERIFY(server.start());
        server.bodyHandler = [](const QUrl &url, const QByteArray &, const QByteArray &) {
            if (url.path() == QStringLiteral("/revoke")) {
                return FakeGmailServer::Response{500, R"({"error":"server_error"})"};
            }
            return FakeGmailServer::Response{404, R"({})"};
        };

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath(QStringLiteral("state.db"));
        AppConfig config;
        config.accounts.append(makeAccount(QStringLiteral("a1"), QStringLiteral("a1@example.com")));
        config.accounts.append(makeAccount(QStringLiteral("a2"), QStringLiteral("a2@example.com")));
        config.accounts.append(makeAccount(QStringLiteral("a3"), QStringLiteral("a3@example.com")));
        writeConfig(paths, config);

        auto net = std::make_shared<FixtureNetwork>(server);
        auto store = std::make_unique<ControlledRemoveStore>();
        auto *storePtr = store.get();
        OAuthToken tok;
        tok.accessToken = QStringLiteral("at");
        tok.refreshToken = QStringLiteral("rt");
        tok.expiresAt = QDateTime::currentDateTimeUtc().addSecs(3600);
        storePtr->tokens.insert(QStringLiteral("a1"), tok);
        storePtr->tokens.insert(QStringLiteral("a2"), tok);
        storePtr->tokens.insert(QStringLiteral("a3"), tok);

        auto oauth = std::make_shared<OAuthManager>(std::move(store), net.get());
        OAuthClientConfig clientCfg = builtInOAuthClientConfig();
        clientCfg.authUri = server.apiBaseUrl().resolved(QUrl(QStringLiteral("/auth")));
        clientCfg.tokenUri = server.apiBaseUrl().resolved(QUrl(QStringLiteral("/token")));
        clientCfg.revokeUri = server.apiBaseUrl().resolved(QUrl(QStringLiteral("/revoke")));
        QString err;
        QVERIFY2(oauth->setOAuthClientConfig(clientCfg, &err), qPrintable(err));

        AppController controller({paths, server.apiBaseUrl(), false, net}, {}, oauth);
        QSignalSpy initDone(oauth.get(), &OAuthManager::initialTokenLoadFinished);
        QVERIFY2(controller.initialize(&err), qPrintable(err));
        QTRY_COMPARE_WITH_TIMEOUT(initDone.count(), 1, 3000);

        QSignalSpy drained(&controller, &AppController::removalsFinished);
        // 1) Revocation fails (warning), local delete succeeds -> ok=true with warning.
        bool done1 = false;
        bool ok1 = false;
        QString warn1;
        int code = 0;
        QVERIFY2(controller.removeAccount(
                     QStringLiteral("a1"), &err, &code,
                     [&](bool ok, int, const QString &, const QString &warning, const QString &) {
                         done1 = true;
                         ok1 = ok;
                         warn1 = warning;
                     }),
                 qPrintable(err));
        QVERIFY(controller.hasPendingOperation());
        QVERIFY(!done1);
        QTRY_VERIFY_WITH_TIMEOUT(static_cast<bool>(storePtr->pendingRemove), 3000);
        QVERIFY(!done1);
        QVERIFY(controller.settingsSnapshot().value("removing").toBool());
        QCOMPARE(drained.count(), 0);
        auto complete1 = std::exchange(storePtr->pendingRemove, {});
        complete1();
        QTRY_VERIFY_WITH_TIMEOUT(done1, 3000);
        QVERIFY(ok1);
        QVERIFY(!warn1.isEmpty());
        QCOMPARE(drained.count(), 1);
        QVERIFY(!controller.settingsSnapshot().value("removing").toBool());
        QVERIFY(!controller.hasPendingOperation());

        // 2) Local Secret Service delete fails -> ok=false.
        storePtr->failRemove = true;
        bool done2 = false;
        bool ok2 = true;
        QString err2;
        QVERIFY2(controller.removeAccount(
                     QStringLiteral("a2"), &err, &code,
                     [&](bool ok, int, const QString &, const QString &, const QString &e) {
                         done2 = true;
                         ok2 = ok;
                         err2 = e;
                     }),
                 qPrintable(err));
        QTRY_VERIFY_WITH_TIMEOUT(static_cast<bool>(storePtr->pendingRemove), 3000);
        auto complete2 = std::exchange(storePtr->pendingRemove, {});
        complete2();
        QTRY_VERIFY_WITH_TIMEOUT(done2, 3000);
        QVERIFY(!ok2);
        QCOMPARE(drained.count(), 2);
        QVERIFY(err2.contains(QStringLiteral("delete denied")));

        // 3) Shutdown while removal is in flight drains callback with Unavailable.
        bool done3 = false;
        int code3 = 0;
        QVERIFY2(controller.removeAccount(
                     QStringLiteral("a3"), &err, &code,
                     [&](bool ok, int c, const QString &, const QString &, const QString &) {
                         QVERIFY(!ok);
                         code3 = c;
                         done3 = true;
                     }),
                 qPrintable(err));
        controller.shutdown();
        QVERIFY(done3);
        QCOMPARE(code3, static_cast<int>(Ipc::ExitCode::Unavailable));
    }

    void checkAccountQueuedDuringInitialTokenLoad()
    {
        FakeGmailServer server;
        QVERIFY(server.start());
        server.handler = [](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
            if (url.path().endsWith(QLatin1String("/users/me/profile"))) {
                return {200, R"({"historyId":"1","emailAddress":"q@example.com"})"};
            }
            return {200, R"({"messages":[]})"};
        };

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath(QStringLiteral("state.db"));
        AppConfig config;
        config.accounts.append(makeAccount(QStringLiteral("acc-q"), QStringLiteral("q@example.com")));
        writeConfig(paths, config);

        auto net = std::make_shared<FixtureNetwork>(server);
        auto store = std::make_unique<DelayedInitialLoadStore>();
        auto *storePtr = store.get();
        auto oauth = std::make_shared<OAuthManager>(std::move(store), net.get());
        AppController controller({paths, server.apiBaseUrl(), false, net}, {}, oauth);
        QString err;
        QVERIFY2(controller.initialize(&err), qPrintable(err));

        // While initial keyring load is still pending, checkAccount must queue cleanly (Ok).
        QString msg;
        int code = -1;
        QVERIFY2(controller.checkAccount(QStringLiteral("acc-q"), &msg, &code), qPrintable(msg));
        QCOMPARE(code, static_cast<int>(Ipc::ExitCode::Ok));

        // Release keyring load -> check runs automatically against FakeGmailServer.
        QVERIFY(static_cast<bool>(storePtr->release));
        storePtr->release();
        QTRY_VERIFY_WITH_TIMEOUT(server.requests.size() >= 1, 3000);
        controller.shutdown();
    }
};

QTEST_GUILESS_MAIN(TestAppControllerHeadless)
#include "test_app_controller_headless.moc"
