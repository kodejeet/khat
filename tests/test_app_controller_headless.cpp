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
};

QTEST_GUILESS_MAIN(TestAppControllerHeadless)
#include "test_app_controller_headless.moc"
