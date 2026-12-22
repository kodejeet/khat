#include "app/AppController.h"
#include "auth/AccessTokenProvider.h"
#include "gmail/GmailPush.h"
#include "support/FakeGmailServer.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

namespace {
const QString topic = QStringLiteral("projects/notify-test/topics/inbox");
const QString email = QStringLiteral("user@example.org");
const QString sub = QStringLiteral("https://pubsub.googleapis.com/v1/projects/notify-test/subscriptions/inbox-sub");

QByteArray json(const QJsonObject &o)
{
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

QByteArray watch()
{
    return json({{"historyId", "500"}, {"expiration", QString::number(
        QDateTime::currentMSecsSinceEpoch() + 7LL * 86400000)}});
}

QJsonObject pushEvent(QString id, QString address, QString historyId)
{
    const auto payload = json({{"emailAddress", address}, {"historyId", historyId}});
    return {{"ackId", id}, {"message", QJsonObject{{"data", QString::fromLatin1(payload.toBase64())}}}};
}

struct Tokens : AccessTokenProvider {
    bool grant = true;
    bool hasPubSubGrant(const QString &) const override { return grant; }
    bool accessToken(const QString &, QString *token) const override
    {
        *token = "fake";
        return true;
    }
};
}

class TestGmailPush : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("KHAT_TEST_IN_MEMORY", "1"); }

    void configIsOptionalAndPrivate()
    {
        AppConfig config;
        config.accounts = {{"a", email, {}, true}};
        QVERIFY(!appConfigToJson(config)["accounts"].toArray()[0].toObject().contains("pubsub_topic"));
        config.accounts[0].pubsubTopic = topic;
        AppConfig read;
        QVERIFY(appConfigFromJson(appConfigToJson(config), &read, nullptr));
        QCOMPARE(read.accounts.first().pubsubTopic, topic);
        config.accounts.append({"b", "other@example.org", {}, true, topic});
        QVERIFY(!validateAppConfig(config).isEmpty());
        config.accounts.removeLast();
        for (const auto &bad : {"https://bad.invalid", "projects/notify-test/topics/../../x",
                               "projects/notify-test/topics/name?token", "projects/test/topics/x"}) {
            config.accounts[0].pubsubTopic = bad;
            QVERIFY(!validateAppConfig(config).isEmpty());
        }
    }

    void coalescesBatchAndAcknowledges()
    {
        FakeGmailServer server;
        FixtureNetwork network(server);
        server.handler = [](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
            if (url.path().endsWith("/watch"))
                return {200, watch()};
            if (url.path().endsWith(":pull"))
                return {200, json({{"receivedMessages", QJsonArray{
                    pushEvent("a", email, "507"), pushEvent("b", email.toUpper(), "505"),
                    pushEvent("c", "other@example.org", "999"), pushEvent("d", email, "NaN"),
                    QJsonObject{{"ackId","e"}, {"message", QJsonObject{{"data", "%%"}}}}}}})};
            return {200, "{}"};
        };
        GmailPush listener(&network, email, topic);
        QSignalSpy changed(&listener, &GmailPush::mailboxChanged);
        listener.setToken("fake");
        QVERIFY(server.requests.isEmpty());
        listener.setOnline(true);
        QTRY_COMPARE(listener.status(), QString("Listening"));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.first().first().toLongLong(), 507);
        QCOMPARE(server.requests.size(), 3);
        for (const auto &request : std::as_const(server.requests)) {
            QCOMPARE(request.authorization, QByteArray("Bearer fake"));
            QCOMPARE(request.method, QByteArray("POST"));
        }
        QCOMPARE(server.requests[0].url.toString(), QString("https://gmail.googleapis.com/gmail/v1/users/me/watch"));
        const auto body = QJsonDocument::fromJson(server.requests[0].body).object();
        QCOMPARE(body["topicName"].toString(), topic);
        QCOMPARE(body["labelIds"].toArray(), QJsonArray{"INBOX"});
        QCOMPARE(body["labelFilterBehavior"].toString(), QString("include"));
        QCOMPARE(server.requests[1].url.toString(), sub + ":pull");
        QVERIFY(!QJsonDocument::fromJson(server.requests[1].body).object().contains("returnImmediately"));
        QCOMPARE(server.requests[2].url.toString(), sub + ":acknowledge");
        QCOMPARE(QJsonDocument::fromJson(server.requests[2].body).object()["ackIds"].toArray().size(), 5);
        listener.setOnline(false);
        listener.setToken("new");
        listener.setOnline(true);
        QCOMPARE(server.requests.last().url.toString(), sub + ":pull");
        QCOMPARE(server.requests.last().authorization, QByteArray("Bearer new"));
        listener.setOnline(false);
        QTest::qWait(270);
        QCOMPARE(server.requests.size(), 4);
        QCOMPARE(changed.count(), 1);
    }

    void failureBacksOff_data()
    {
        QTest::addColumn<int>("code");
        QTest::addColumn<QByteArray>("body");
        QTest::newRow("denied") << 403 << QByteArray("{}");
        QTest::newRow("quota") << 429 << QByteArray("{}");
        QTest::newRow("bad-json") << 200 << QByteArray("{");
        QTest::newRow("expired") << 200 << QByteArray(R"({"expiration":"123","historyId":"3"})");
        QTest::newRow("oversize") << 200 << QByteArray(300000,'a');
    }

    void failureBacksOff()
    {
        QFETCH(int, code);
        QFETCH(QByteArray, body);
        FakeGmailServer server;
        FixtureNetwork network(server);
        server.handler = [&](const auto &, const auto &) { return FakeGmailServer::Response{code, body}; };
        GmailPush listener(&network, email, topic);
        listener.setToken("fake");
        listener.setOnline(true);
        QTRY_VERIFY(listener.status().startsWith("Retrying"));
        listener.setOnline(true);
        listener.setToken("fake");
        QTest::qWait(250);
        QCOMPARE(server.requests.size(), 1);
    }

    void eventSyncUsesDurableCursor()
    {
        QTemporaryDir dir;
        AppControllerOptions options;
        options.paths = AppPaths::fromConfigDir(dir.path());
        options.paths.stateFile = dir.filePath("state.db");
        options.subscribeToSleep = false;
        FakeGmailServer server;
        auto tokens = std::make_shared<Tokens>();
        options.syncNetwork = std::make_shared<FixtureNetwork>(server);
        AppConfig config;
        config.accounts = {{"a", email, {}, true, topic}};
        ConfigStore store(options.paths.configFile);
        QVERIFY(store.save(config));
        {
            StateDatabase db(options.paths.stateFile);
            QVERIFY(db.open());
            QVERIFY(db.ensureAccount("a", email));
            QVERIFY(db.commitStagedBaseline("a", 1, 499, nullptr));
        }
        int checks = 0, pulls = 0, metadata = 0;
        QStringList cursors;
        server.handler = [&](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
            const auto path = url.path();
            if (path.endsWith("/watch"))
                return {200, watch()};
            if (path.endsWith(":pull")) {
                ++pulls;
                if (pulls > 2)
                    return {200, "{}"};
                return {200, json({{"receivedMessages", QJsonArray{pushEvent("one", email, "501")}}})};
            }
            if (path.endsWith(":acknowledge"))
                return {200, "{}"};
            if (path.endsWith("/history")) {
                ++checks;
                cursors << QUrlQuery(url).queryItemValue("startHistoryId");
                if (checks == 1)
                    return {200, R"({"historyId":"500"})"};
                return {200, R"({"historyId":"502","history":[{"messagesAdded":[{"message":{"id":"abc","labelIds":["INBOX"]}}]}]})"};
            }
            if (path.endsWith("/messages/abc")) {
                ++metadata;
                return {200, R"({"id":"abc","threadId":"def","snippet":"example","internalDate":"1700000000000","labelIds":["INBOX"],"payload":{"headers":[{"name":"Subject","value":"Test"}]}})"};
            }
            return {404, "{}"};
        };
        tokens->grant = false;
        AppController app(options, tokens);
        app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Online);
        QVERIFY(app.initialize());
        QTRY_VERIFY(!app.scheduler()->isCheckRunning());
        QCOMPARE(checks, 1);
        QCOMPARE(pulls, 0);
        QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Reauthorize for Pub/Sub"));
        tokens->grant = true;
        QElapsedTimer elapsed;
        elapsed.start();
        app.reloadAccounts();
        QTRY_VERIFY_WITH_TIMEOUT(metadata == 1 && !app.scheduler()->isCheckRunning(), 2500);
        qInfo() << "Simulated event to completed Gmail sync (ms)" << elapsed.elapsed();
        QCOMPARE(cursors, QStringList({"499", "500"}));
        QCOMPARE(app.scheduler()->lastResults().first().newMessageCount, 1);
        AccountState state;
        QVERIFY(app.stateDatabase()->accountState("a", &state));
        QCOMPARE(state.historyId, 502);
        QTRY_COMPARE(pulls, 3);
        QCOMPARE(checks, 2);
        QCOMPARE(metadata, 1);
        QVERIFY(app.scheduler()->nextCheckEpoch() > QDateTime::currentSecsSinceEpoch());
        app.suspend();
        QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Paused"));
        app.resume();
        QTRY_COMPARE(pulls, 4);
        app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Offline);
        QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Paused"));
        app.shutdown();
        QVERIFY(!app.scheduler()->isRunning());
    }
};
QTEST_GUILESS_MAIN(TestGmailPush)
#include "test_gmail_push.moc"
