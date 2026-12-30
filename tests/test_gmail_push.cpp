#include "app/AppController.h"
#include "auth/AccessTokenProvider.h"
#include "gmail/GmailPush.h"
#include "gmail/RelayPush.h"
#include "support/FakeGmailServer.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QtTest>

namespace {
const QString topic = QStringLiteral("projects/notify-test/topics/inbox");
const QString email = QStringLiteral("user@example.org");
const QString detailSubscription =
    QStringLiteral("projects/notify-test/subscriptions/inbox-custom");
const QString defaultSubscription = QStringLiteral("projects/notify-test/subscriptions/inbox-sub");
const QString topicA = QStringLiteral("projects/notify-test/topics/inbox-a");
const QString topicB = QStringLiteral("projects/notify-test/topics/inbox-b");
const QString emailA = QStringLiteral("one@example.org");
const QString emailB = QStringLiteral("two@example.org");
const QString subscriptionA = QStringLiteral("projects/notify-test/subscriptions/inbox-a-sub");
const QString subscriptionB = QStringLiteral("projects/notify-test/subscriptions/inbox-b-sub");

QString subscriptionUrl(const QString &subscription)
{
    return QStringLiteral("https://pubsub.googleapis.com/v1/") + subscription;
}

QByteArray json(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QByteArray watch()
{
    return json({{"historyId", "500"},
                 {"expiration",
                  QString::number(QDateTime::currentMSecsSinceEpoch() + 7LL * 86400000)}});
}

QJsonObject pushPayloadEvent(const QString &id, const QJsonObject &payload)
{
    const auto bytes = json(payload);
    return {{"ackId", id},
            {"message",
             QJsonObject{{"data", QString::fromLatin1(bytes.toBase64())}}}};
}

QJsonObject pushRawEvent(const QString &id, const QByteArray &raw)
{
    return {{"ackId", id},
            {"message",
             QJsonObject{{"data", QString::fromLatin1(raw.toBase64())}}}};
}

QJsonObject pushEvent(const QString &id, const QString &address, const QString &historyId)
{
    return pushPayloadEvent(id, {{"emailAddress", address}, {"historyId", historyId}});
}

struct Tokens : AccessTokenProvider {
    bool grant = true;
    QSet<QString> noGrant;
    QHash<QString, QString> tokens;

    bool hasPubSubGrant(const QString &accountId) const override
    {
        return grant && !noGrant.contains(accountId);
    }

    bool accessToken(const QString &accountId, QString *token) const override
    {
        if (token) {
            *token = tokens.value(accountId, QStringLiteral("fake"));
        }
        return true;
    }
};
} // namespace

class TestGmailPush : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase() { qputenv("KHAT_TEST_IN_MEMORY", "1"); }

    void configIsOptionalAndRequiresDedicatedResources();
    void coalescesBatchAndAcknowledges();
    void crossAccountBatchIsRejectedWithoutAck();
    void malformedBatchIsRejectedWithoutAck();
    void healthFollowsLifecycle();
    void invalidConfigurationNeverStarts();
    void failureBacksOff_data();
    void failureBacksOff();
    void eventSyncUsesDurableCursor();
    void eventsAreAccountScoped();
    void fallbackPollingResumesWithoutGrantOfflineAndSuspend();
    void listenerFailureAndRecoveryToggleFallbackPolling();
    void isolationFailureUsesFallbackPollingWithoutAck();
    void iam403ShowsClearFallbackReason();
    void independentPollingAndPubSubToggles();
    void perAccountBackoffDoesNotSuppressOtherAccountsPush();
    void relayPushStreamsHintsAndNeverLeaksGmailToken();
    void relayRejectsMissingWatchTopic();
};

void TestGmailPush::configIsOptionalAndRequiresDedicatedResources()
{
    AppConfig config = defaultAppConfig();
    config.accounts = {{"a", email, {}, true}};
    const auto plainAccount = appConfigToJson(config)["accounts"].toArray()[0].toObject();
    QVERIFY(!plainAccount.contains("pubsub_topic"));
    QVERIFY(!plainAccount.contains("pubsub_subscription"));
    QVERIFY(resolvedPubSubSubscription(config.accounts.first()).isEmpty());

    config.accounts[0].pubsubTopic = topic;
    QCOMPARE(defaultPubSubSubscription(topic), defaultSubscription);
    QCOMPARE(resolvedPubSubSubscription(config.accounts.first()), defaultSubscription);
    QVERIFY(validateAppConfig(config).isEmpty());

    config.accounts[0].pubsubSubscription = detailSubscription;
    QCOMPARE(resolvedPubSubSubscription(config.accounts.first()), detailSubscription);
    const auto configuredAccount = appConfigToJson(config)["accounts"].toArray()[0].toObject();
    QCOMPARE(configuredAccount["pubsub_topic"].toString(), topic);
    QCOMPARE(configuredAccount["pubsub_subscription"].toString(), detailSubscription);

    AppConfig read;
    QVERIFY(appConfigFromJson(appConfigToJson(config), &read, nullptr));
    QCOMPARE(read.accounts.first().pubsubTopic, topic);
    QCOMPARE(read.accounts.first().pubsubSubscription, detailSubscription);
    QVERIFY(validateAppConfig(read).isEmpty());

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("config.json"));
    ConfigStore store(path);
    QString error;
    QVERIFY2(store.save(config, &error), qPrintable(error));
    ConfigStore reloaded(path);
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.config().accounts.first().pubsubTopic, topic);
    QCOMPARE(reloaded.config().accounts.first().pubsubSubscription, detailSubscription);

    AppConfig subscriptionOnly = defaultAppConfig();
    AccountConfig orphan;
    orphan.id = QStringLiteral("a");
    orphan.email = email;
    orphan.pubsubSubscription = detailSubscription;
    subscriptionOnly.accounts = {orphan};
    QVERIFY(!validateAppConfig(subscriptionOnly).isEmpty());

    AppConfig multi = defaultAppConfig();
    AccountConfig first;
    first.id = QStringLiteral("a");
    first.email = email;
    first.pubsubTopic = topic;
    AccountConfig second;
    second.id = QStringLiteral("b");
    second.email = QStringLiteral("other@example.org");
    second.pubsubTopic = QStringLiteral("projects/notify-test/topics/other");
    multi.accounts = {first, second};
    QVERIFY(validateAppConfig(multi).isEmpty());

    // A shared default subscription, explicit subscription, or topic lets
    // events from one mailbox reach another listener.
    multi.accounts[1].pubsubSubscription = defaultSubscription;
    QVERIFY(!validateAppConfig(multi).isEmpty());
    multi.accounts[1].pubsubSubscription =
        QStringLiteral("projects/other-project/subscriptions/other-sub");
    QVERIFY(!validateAppConfig(multi).isEmpty());
    multi.accounts[1].pubsubSubscription =
        QStringLiteral("projects/notify-test/subscriptions/bad?name");
    QVERIFY(!validateAppConfig(multi).isEmpty());
    multi.accounts[1].pubsubSubscription = detailSubscription;
    QVERIFY(validateAppConfig(multi).isEmpty());

    multi.accounts[1].pubsubSubscription.clear();
    multi.accounts[1].pubsubTopic = topic;
    QVERIFY(!validateAppConfig(multi).isEmpty());
    multi.accounts[1].pubsubTopic = QStringLiteral("projects/notify-test/topics/INBOX");
    QVERIFY(!validateAppConfig(multi).isEmpty());

    config.accounts[0].pubsubSubscription.clear();
    for (const auto &bad : {"https://bad.invalid", "projects/notify-test/topics/../../x",
                            "projects/notify-test/topics/name?token", "projects/test/topics/x"}) {
        config.accounts[0].pubsubTopic = bad;
        QVERIFY(!validateAppConfig(config).isEmpty());
    }
}

void TestGmailPush::coalescesBatchAndAcknowledges()
{
    FakeGmailServer server;
    FixtureNetwork network(server);
    server.handler = [](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
        if (url.path().endsWith("/watch"))
            return {200, watch()};
        if (url.path().endsWith(":pull"))
            return {200, json({{"receivedMessages", QJsonArray{
                pushEvent("a", email, "507"), pushEvent("b", email.toUpper(), "505")}}})};
        return {200, "{}"};
    };
    GmailPush listener(&network, email, topic, detailSubscription);
    QSignalSpy changed(&listener, &GmailPush::mailboxChanged);
    listener.setToken("fake");
    QVERIFY(server.requests.isEmpty());
    listener.setOnline(true);
    QTRY_COMPARE(listener.status(), QString("Listening"));
    QVERIFY(listener.isHealthy());
    QCOMPARE(changed.count(), 1);
    QCOMPARE(changed.first().first().toLongLong(), 507);
    QCOMPARE(server.requests.size(), 3);
    for (const auto &request : std::as_const(server.requests)) {
        QCOMPARE(request.authorization, QByteArray("Bearer fake"));
        QCOMPARE(request.method, QByteArray("POST"));
    }
    QCOMPARE(server.requests[0].url.toString(),
             QString("https://gmail.googleapis.com/gmail/v1/users/me/watch"));
    const auto body = QJsonDocument::fromJson(server.requests[0].body).object();
    QCOMPARE(body["topicName"].toString(), topic);
    QCOMPARE(body["labelIds"].toArray(), QJsonArray{"INBOX"});
    QCOMPARE(body["labelFilterBehavior"].toString(), QString("include"));
    QCOMPARE(server.requests[1].url.toString(),
             subscriptionUrl(detailSubscription) + ":pull");
    QVERIFY(!QJsonDocument::fromJson(server.requests[1].body).object().contains("returnImmediately"));
    QCOMPARE(server.requests[2].url.toString(),
             subscriptionUrl(detailSubscription) + ":acknowledge");
    const auto ackIds =
        QJsonDocument::fromJson(server.requests[2].body).object()["ackIds"].toArray();
    QCOMPARE(ackIds.size(), 2);
    QVERIFY(ackIds.contains(QJsonValue("a")));
    QVERIFY(ackIds.contains(QJsonValue("b")));
    listener.setOnline(false);
    QVERIFY(!listener.isHealthy());
    listener.setToken("new");
    listener.setOnline(true);
    QCOMPARE(server.requests.last().url.toString(),
             subscriptionUrl(detailSubscription) + ":pull");
    QCOMPARE(server.requests.last().authorization, QByteArray("Bearer new"));
    listener.setOnline(false);
    QTest::qWait(270);
    QCOMPARE(server.requests.size(), 4);
    QCOMPARE(changed.count(), 1);
}

void TestGmailPush::crossAccountBatchIsRejectedWithoutAck()
{
    FakeGmailServer server;
    FixtureNetwork network(server);
    server.handler = [](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
        if (url.path().endsWith("/watch"))
            return {200, watch()};
        if (url.path().endsWith(":pull")) {
            return {200, json({{"receivedMessages", QJsonArray{
                pushEvent("ack-own", email, "507"),
                pushEvent("ack-foreign", QStringLiteral("other@example.org"), "999")}}})};
        }
        return {200, "{}"};
    };
    GmailPush listener(&network, email, topic);
    QSignalSpy changed(&listener, &GmailPush::mailboxChanged);
    listener.setToken("fake");
    listener.setOnline(true);
    QTRY_VERIFY(listener.status().startsWith("Isolation error"));
    QVERIFY(!listener.isHealthy());
    QCOMPARE(changed.count(), 0);
    QCOMPARE(server.requests.size(), 2);
    for (const auto &request : std::as_const(server.requests)) {
        QVERIFY(!request.url.path().endsWith(":acknowledge"));
    }
    listener.setOnline(false);
}

void TestGmailPush::malformedBatchIsRejectedWithoutAck()
{
    const QList<QJsonValue> entries = {
        QJsonObject{{"ackId", "x"}},
        QJsonObject{{"ackId", "x"}, {"message", QJsonValue("not-an-object")}},
        QJsonObject{{"ackId", "x"}, {"message", QJsonObject{{"data", 5}}}},
        QJsonObject{{"ackId", "x"}, {"message", QJsonObject{{"data", "%%"}}}},
        pushRawEvent("x", "not-json"),
        pushRawEvent("x", "[]"),
        pushPayloadEvent("x", {{"historyId", "501"}}),
        pushPayloadEvent("x", {{"emailAddress", email}, {"historyId", "0"}}),
        pushPayloadEvent("x", {{"emailAddress", email}, {"historyId", "0501"}}),
        pushPayloadEvent("x", {{"emailAddress", email}, {"historyId", "abc"}}),
        pushPayloadEvent("x", {{"emailAddress", email}, {"historyId", QJsonValue(501.5)}}),
        QJsonValue(7),
    };

    for (const auto &entry : entries) {
        FakeGmailServer server;
        FixtureNetwork network(server);
        server.handler = [entry](const QUrl &url,
                                 const QByteArray &) -> FakeGmailServer::Response {
            if (url.path().endsWith("/watch"))
                return {200, watch()};
            if (url.path().endsWith(":pull"))
                return {200, json({{"receivedMessages", QJsonArray{entry}}})};
            return {200, "{}"};
        };
        GmailPush listener(&network, email, topic);
        QSignalSpy changed(&listener, &GmailPush::mailboxChanged);
        listener.setToken("fake");
        listener.setOnline(true);
        QTRY_VERIFY2(listener.status().startsWith("Isolation error"),
                     qPrintable(listener.status()));
        QVERIFY(!listener.isHealthy());
        QCOMPARE(changed.count(), 0);
        QCOMPARE(server.requests.size(), 2);
        for (const auto &request : std::as_const(server.requests)) {
            QVERIFY(!request.url.path().endsWith(":acknowledge"));
        }
        listener.setOnline(false);
    }
}

void TestGmailPush::healthFollowsLifecycle()
{
    FakeGmailServer server;
    FixtureNetwork network(server);
    int pulls = 0;
    server.handler = [&](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
        if (url.path().endsWith("/watch"))
            return {200, watch()};
        if (url.path().endsWith(":pull")) {
            ++pulls;
            if (pulls == 1) {
                return {200, json({{"receivedMessages",
                                    QJsonArray{pushEvent("a", email, "501")}}})};
            }
            return {200, json({{"receivedMessages", QJsonArray{}}})};
        }
        return {200, "{}"};
    };
    GmailPush listener(&network, email, topic);
    QSignalSpy health(&listener, &GmailPush::healthChanged);
    listener.setToken("fake");
    listener.setOnline(true);
    QTRY_COMPARE(listener.status(), QString("Listening"));
    QVERIFY(listener.isHealthy());
    QCOMPARE(health.count(), 1);
    QCOMPARE(health.first().first().toBool(), true);

    listener.setOnline(false);
    QCOMPARE(listener.status(), QString("Paused"));
    QVERIFY(!listener.isHealthy());
    QCOMPARE(health.count(), 2);
    QCOMPARE(health.last().first().toBool(), false);

    listener.setOnline(true);
    QTRY_VERIFY(listener.isHealthy());
    listener.setToken(QString());
    QCOMPARE(listener.status(), QString("Paused"));
    QVERIFY(!listener.isHealthy());
    QVERIFY(!health.last().first().toBool());
    const int requestCount = server.requests.size();
    QTest::qWait(250);
    QCOMPARE(server.requests.size(), requestCount);
}

void TestGmailPush::invalidConfigurationNeverStarts()
{
    FakeGmailServer server;
    FixtureNetwork network(server);
    GmailPush badTopic(&network, email, QStringLiteral("https://bad.invalid"));
    badTopic.setToken("fake");
    badTopic.setOnline(true);
    QCOMPARE(badTopic.status(), QString("Invalid Pub/Sub configuration"));
    QVERIFY(!badTopic.isHealthy());

    GmailPush badSubscription(&network, email, topic,
                              QStringLiteral("projects/notify-test/subscriptions/bad?name"));
    badSubscription.setToken("fake");
    badSubscription.setOnline(true);
    QCOMPARE(badSubscription.status(), QString("Invalid Pub/Sub configuration"));
    QVERIFY(!badSubscription.isHealthy());
    QTest::qWait(50);
    QVERIFY(server.requests.isEmpty());
}

void TestGmailPush::failureBacksOff_data()
{
    QTest::addColumn<int>("code");
    QTest::addColumn<QByteArray>("body");
    QTest::newRow("denied") << 403 << QByteArray("{}");
    QTest::newRow("quota") << 429 << QByteArray("{}");
    QTest::newRow("bad-json") << 200 << QByteArray("{");
    QTest::newRow("expired") << 200 << QByteArray(R"({"expiration":"123","historyId":"3"})");
    QTest::newRow("oversize") << 200 << QByteArray(300000, 'a');
}

void TestGmailPush::failureBacksOff()
{
    QFETCH(int, code);
    QFETCH(QByteArray, body);
    FakeGmailServer server;
    FixtureNetwork network(server);
    server.handler = [&](const auto &, const auto &) {
        return FakeGmailServer::Response{code, body};
    };
    GmailPush listener(&network, email, topic);
    listener.setToken("fake");
    listener.setOnline(true);
    QTRY_VERIFY(listener.status().startsWith("Retrying"));
    QVERIFY(!listener.isHealthy());
    listener.setOnline(true);
    listener.setToken("fake");
    QTest::qWait(250);
    QCOMPARE(server.requests.size(), 1);
}

void TestGmailPush::eventSyncUsesDurableCursor()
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
    config.notifications.pollIntervalMinutes = 5;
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
            return {200, json({{"receivedMessages",
                                QJsonArray{pushEvent("one", email, "501")}}})};
        }
        if (path.endsWith(":acknowledge"))
            return {200, "{}"};
        if (path.endsWith("/history")) {
            ++checks;
            cursors << QUrlQuery(url).queryItemValue("startHistoryId");
            if (checks == 1)
                return {200, R"({"historyId":"500"})"};
            return {200,
                    R"({"historyId":"502","history":[{"messagesAdded":[{"message":{"id":"abc","labelIds":["INBOX"]}}]}]})"};
        }
        if (path.endsWith("/messages/abc")) {
            ++metadata;
            return {200,
                    R"({"id":"abc","threadId":"def","snippet":"example","internalDate":"1700000000000","labelIds":["INBOX"],"payload":{"headers":[{"name":"Subject","value":"Test"}]}})"};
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
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    const qint64 initialNow = QDateTime::currentSecsSinceEpoch();
    const qint64 initialNext = app.scheduler()->nextCheckEpoch();
    QVERIFY(qAbs(initialNext - (initialNow + 5 * 60)) <= 5);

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
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 2500);
    const qint64 pushNow = QDateTime::currentSecsSinceEpoch();
    QVERIFY(app.scheduler()->nextCheckEpoch() > pushNow + 23 * 60 * 60);

    app.suspend();
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Paused"));
    QVERIFY(!app.scheduler()->isRunning());
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    QCOMPARE(app.scheduler()->nextCheckEpoch(), 0);
    app.resume();
    QVERIFY(app.scheduler()->isRunning());
    QTRY_COMPARE(pulls, 4);
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Offline);
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Paused"));
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    QCOMPARE(app.scheduler()->nextCheckEpoch(), 0);
    app.shutdown();
    QVERIFY(!app.scheduler()->isRunning());
}

void TestGmailPush::eventsAreAccountScoped()
{
    QTemporaryDir dir;
    AppControllerOptions options;
    options.paths = AppPaths::fromConfigDir(dir.path());
    options.paths.stateFile = dir.filePath("state.db");
    options.subscribeToSleep = false;
    FakeGmailServer server;
    auto tokens = std::make_shared<Tokens>();
    tokens->tokens.insert("a", QStringLiteral("token-a"));
    tokens->tokens.insert("b", QStringLiteral("token-b"));
    options.syncNetwork = std::make_shared<FixtureNetwork>(server);

    AppConfig config = defaultAppConfig();
    config.notifications.pollIntervalMinutes = 5;
    AccountConfig first;
    first.id = QStringLiteral("a");
    first.email = emailA;
    first.pubsubTopic = topicA;
    AccountConfig second;
    second.id = QStringLiteral("b");
    second.email = emailB;
    second.pubsubTopic = topicB;
    config.accounts = {first, second};
    ConfigStore store(options.paths.configFile);
    QVERIFY(store.save(config));
    {
        StateDatabase db(options.paths.stateFile);
        QVERIFY(db.open());
        QVERIFY(db.ensureAccount("a", emailA));
        QVERIFY(db.ensureAccount("b", emailB));
        QVERIFY(db.commitStagedBaseline("a", 1, 499, nullptr));
        QVERIFY(db.commitStagedBaseline("b", 1, 499, nullptr));
    }

    int checksA = 0, checksB = 0, pullsA = 0, ackRequests = 0;
    QStringList cursorsA, cursorsB, watchTopics, pullUrls, acknowledged;
    const QString subscriptionAUrl = subscriptionUrl(subscriptionA);
    const QString subscriptionBUrl = subscriptionUrl(subscriptionB);
    server.bodyHandler = [&](const QUrl &url, const QByteArray &authorization,
                             const QByteArray &body) -> FakeGmailServer::Response {
        const QString path = url.path();
        if (path.endsWith("/watch")) {
            const auto topicName =
                QJsonDocument::fromJson(body).object().value("topicName").toString();
            watchTopics.append(topicName);
            return {200, watch()};
        }
        if (path.endsWith(":pull")) {
            const QString fullUrl = url.toString();
            pullUrls.append(fullUrl);
            if (fullUrl == subscriptionAUrl + ":pull") {
                ++pullsA;
                if (pullsA == 1) {
                    return {200, json({{"receivedMessages",
                                        QJsonArray{pushEvent("ack-a", emailA, "501")}}})};
                }
                return {200, json({{"receivedMessages", QJsonArray{}}})};
            }
            if (fullUrl == subscriptionBUrl + ":pull") {
                return {200, json({{"receivedMessages", QJsonArray{}}})};
            }
            return {404, "{}"};
        }
        if (path.endsWith(":acknowledge")) {
            ++ackRequests;
            const auto ids =
                QJsonDocument::fromJson(body).object().value("ackIds").toArray();
            for (const auto &id : ids) {
                acknowledged.append(id.toString());
            }
            return {200, "{}"};
        }
        if (path.endsWith("/history")) {
            QStringList *cursors = nullptr;
            if (authorization == "Bearer token-a") {
                ++checksA;
                cursors = &cursorsA;
            } else if (authorization == "Bearer token-b") {
                ++checksB;
                cursors = &cursorsB;
            } else {
                return {401, "{}"};
            }
            const QString start = QUrlQuery(url).queryItemValue("startHistoryId");
            cursors->append(start);
            return {200, json({{"historyId", QString::number(start.toLongLong() + 1)}})};
        }
        return {404, "{}"};
    };

    AppController app(options, tokens);
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Online);
    QVERIFY(app.initialize());
    QTRY_VERIFY_WITH_TIMEOUT(checksA == 2 && checksB == 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("b"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(acknowledged == QStringList{"ack-a"}, 3000);
    QCOMPARE(ackRequests, 1);
    QCOMPARE(cursorsA, QStringList({"499", "500"}));
    QCOMPARE(cursorsB, QStringList({"499"}));
    QVERIFY(watchTopics.contains(topicA));
    QVERIFY(watchTopics.contains(topicB));
    QVERIFY(pullUrls.contains(subscriptionAUrl + ":pull"));
    QVERIFY(pullUrls.contains(subscriptionBUrl + ":pull"));
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QVERIFY(app.scheduler()->nextCheckEpoch() > now + 23 * 60 * 60);
    QTest::qWait(250);
    QCOMPARE(checksA, 2);
    QCOMPARE(checksB, 1);
    app.shutdown();
}

void TestGmailPush::fallbackPollingResumesWithoutGrantOfflineAndSuspend()
{
    QTemporaryDir dir;
    AppControllerOptions options;
    options.paths = AppPaths::fromConfigDir(dir.path());
    options.paths.stateFile = dir.filePath("state.db");
    options.subscribeToSleep = false;
    FakeGmailServer server;
    auto tokens = std::make_shared<Tokens>();
    options.syncNetwork = std::make_shared<FixtureNetwork>(server);

    AppConfig config = defaultAppConfig();
    config.notifications.pollIntervalMinutes = 5;
    config.accounts = {{"a", email, {}, true, topic}};
    ConfigStore store(options.paths.configFile);
    QVERIFY(store.save(config));
    {
        StateDatabase db(options.paths.stateFile);
        QVERIFY(db.open());
        QVERIFY(db.ensureAccount("a", email));
        QVERIFY(db.commitStagedBaseline("a", 1, 499, nullptr));
    }

    int checks = 0;
    server.handler = [&](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
        const QString path = url.path();
        if (path.endsWith("/watch"))
            return {200, watch()};
        if (path.endsWith(":pull"))
            return {200, json({{"receivedMessages", QJsonArray{}}})};
        if (path.endsWith(":acknowledge"))
            return {200, "{}"};
        if (path.endsWith("/history")) {
            ++checks;
            const QString start = QUrlQuery(url).queryItemValue("startHistoryId");
            return {200, json({{"historyId", QString::number(start.toLongLong() + 1)}})};
        }
        return {404, "{}"};
    };

    AppController app(options, tokens);
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Online);
    QVERIFY(app.initialize());
    QTRY_VERIFY_WITH_TIMEOUT(checks == 1 && app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(app.scheduler()->nextCheckEpoch() > now + 23 * 60 * 60);
    }

    // Losing the Pub/Sub grant restores normal interval polling immediately.
    tokens->grant = false;
    app.reloadAccounts();
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Reauthorize for Pub/Sub"));
    QTRY_COMPARE_WITH_TIMEOUT(checks, 2, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(qAbs(app.scheduler()->nextCheckEpoch() - (now + 5 * 60)) <= 5);
    }

    // Grant restored: a healthy listener pauses interval polling again.
    tokens->grant = true;
    app.reloadAccounts();
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(app.scheduler()->nextCheckEpoch() > now + 23 * 60 * 60);
    }

    // Offline pauses the listener and defers checks; reconnect polls and
    // re-registers Pub/Sub before returning to the safety cadence.
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Offline);
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Paused"));
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    QCOMPARE(app.scheduler()->nextCheckEpoch(), 0);
    const int checksBeforeReconnect = checks;
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Online);
    QTRY_COMPARE_WITH_TIMEOUT(checks, checksBeforeReconnect + 1, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(app.scheduler()->nextCheckEpoch() > now + 23 * 60 * 60);
    }

    // Suspend pauses and drops push health; resume performs a normal check
    // and returns to fallback-only mode once the listener is healthy again.
    const int checksBeforeSuspend = checks;
    app.suspend();
    QVERIFY(!app.scheduler()->isRunning());
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Paused"));
    QCOMPARE(app.scheduler()->nextCheckEpoch(), 0);
    app.resume();
    QVERIFY(app.scheduler()->isRunning());
    QTRY_COMPARE_WITH_TIMEOUT(checks, checksBeforeSuspend + 1, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(app.scheduler()->nextCheckEpoch() > now + 23 * 60 * 60);
    }
    app.shutdown();
    QVERIFY(!app.scheduler()->isRunning());
}

void TestGmailPush::listenerFailureAndRecoveryToggleFallbackPolling()
{
    QTemporaryDir dir;
    AppControllerOptions options;
    options.paths = AppPaths::fromConfigDir(dir.path());
    options.paths.stateFile = dir.filePath("state.db");
    options.subscribeToSleep = false;
    FakeGmailServer server;
    auto tokens = std::make_shared<Tokens>();
    options.syncNetwork = std::make_shared<FixtureNetwork>(server);

    AppConfig config = defaultAppConfig();
    config.notifications.pollIntervalMinutes = 5;
    config.accounts = {{"a", email, {}, true, topic}};
    ConfigStore store(options.paths.configFile);
    QVERIFY(store.save(config));
    {
        StateDatabase db(options.paths.stateFile);
        QVERIFY(db.open());
        QVERIFY(db.ensureAccount("a", email));
        QVERIFY(db.commitStagedBaseline("a", 1, 499, nullptr));
    }

    int checks = 0, pulls = 0;
    bool failPulls = false;
    QStringList acknowledged;
    server.bodyHandler = [&](const QUrl &url, const QByteArray &,
                             const QByteArray &body) -> FakeGmailServer::Response {
        const QString path = url.path();
        if (path.endsWith("/watch"))
            return {200, watch()};
        if (path.endsWith(":pull")) {
            ++pulls;
            if (failPulls)
                return {503, "{}"};
            if (pulls == 1) {
                return {200, json({{"receivedMessages",
                                    QJsonArray{pushEvent("own-1", email, "501")}}})};
            }
            return {200, json({{"receivedMessages", QJsonArray{}}})};
        }
        if (path.endsWith(":acknowledge")) {
            const auto ids =
                QJsonDocument::fromJson(body).object().value("ackIds").toArray();
            for (const auto &id : ids)
                acknowledged.append(id.toString());
            return {200, "{}"};
        }
        if (path.endsWith("/history")) {
            ++checks;
            const QString start = QUrlQuery(url).queryItemValue("startHistoryId");
            return {200, json({{"historyId", QString::number(start.toLongLong() + 1)}})};
        }
        return {404, "{}"};
    };

    AppController app(options, tokens);
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Online);
    QVERIFY(app.initialize());
    QTRY_COMPARE_WITH_TIMEOUT(checks, 2, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(acknowledged, QStringList{"own-1"}, 3000);
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(app.scheduler()->nextCheckEpoch() > now + 23 * 60 * 60);
    }

    // A listener request failure restores normal polling and immediately
    // checks the affected account.
    failPulls = true;
    QTRY_COMPARE_WITH_TIMEOUT(pulls, 2, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(checks, 3, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Retrying, polling active"));
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(qAbs(app.scheduler()->nextCheckEpoch() - (now + 5 * 60)) <= 5);
    }

    // Rotating the token restarts the listener immediately; a successful
    // long-poll returns the account to fallback-only mode.
    failPulls = false;
    tokens->tokens.insert("a", QStringLiteral("token-2"));
    app.reloadAccounts();
    QTRY_COMPARE_WITH_TIMEOUT(pulls, 3, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QString("Listening"));
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(app.scheduler()->nextCheckEpoch() > now + 23 * 60 * 60);
    }
    QCOMPARE(acknowledged, QStringList{"own-1"});
    app.shutdown();
}

void TestGmailPush::isolationFailureUsesFallbackPollingWithoutAck()
{
    QTemporaryDir dir;
    AppControllerOptions options;
    options.paths = AppPaths::fromConfigDir(dir.path());
    options.paths.stateFile = dir.filePath("state.db");
    options.subscribeToSleep = false;
    FakeGmailServer server;
    auto tokens = std::make_shared<Tokens>();
    options.syncNetwork = std::make_shared<FixtureNetwork>(server);

    AppConfig config = defaultAppConfig();
    config.notifications.pollIntervalMinutes = 5;
    config.accounts = {{"a", email, {}, true, topic}};
    ConfigStore store(options.paths.configFile);
    QVERIFY(store.save(config));
    {
        StateDatabase db(options.paths.stateFile);
        QVERIFY(db.open());
        QVERIFY(db.ensureAccount("a", email));
        QVERIFY(db.commitStagedBaseline("a", 1, 499, nullptr));
    }

    int checks = 0, pulls = 0, ackRequests = 0;
    QStringList acknowledged;
    server.bodyHandler = [&](const QUrl &url, const QByteArray &,
                             const QByteArray &body) -> FakeGmailServer::Response {
        const QString path = url.path();
        if (path.endsWith("/watch"))
            return {200, watch()};
        if (path.endsWith(":pull")) {
            ++pulls;
            if (pulls == 1) {
                return {200, json({{"receivedMessages",
                                    QJsonArray{pushEvent("own-1", email, "501")}}})};
            }
            return {200, json({{"receivedMessages",
                                QJsonArray{pushEvent("foreign", "other@example.org", "900")}}})};
        }
        if (path.endsWith(":acknowledge")) {
            ++ackRequests;
            const auto ids =
                QJsonDocument::fromJson(body).object().value("ackIds").toArray();
            for (const auto &id : ids)
                acknowledged.append(id.toString());
            return {200, "{}"};
        }
        if (path.endsWith("/history")) {
            ++checks;
            const QString start = QUrlQuery(url).queryItemValue("startHistoryId");
            return {200, json({{"historyId", QString::number(start.toLongLong() + 1)}})};
        }
        return {404, "{}"};
    };

    AppController app(options, tokens);
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Online);
    QVERIFY(app.initialize());
    QTRY_COMPARE_WITH_TIMEOUT(checks, 2, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_COMPARE_WITH_TIMEOUT(acknowledged, QStringList{"own-1"}, 3000);
    QCOMPARE(ackRequests, 1);

    // The next batch contains another mailbox's event: nothing in that batch
    // is acknowledged, the account stops using push and falls back to polling.
    QTRY_COMPARE_WITH_TIMEOUT(pulls, 2, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(checks, 3, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);
    QCOMPARE(app.settingsSnapshot()["push"].toString(),
             QString("Isolation error, polling active"));
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    QCOMPARE(ackRequests, 1);
    QCOMPARE(acknowledged, QStringList{"own-1"});
    {
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        QVERIFY(qAbs(app.scheduler()->nextCheckEpoch() - (now + 5 * 60)) <= 5);
    }
    QTest::qWait(150);
    QCOMPARE(ackRequests, 1);
    app.shutdown();
}

void TestGmailPush::iam403ShowsClearFallbackReason()
{
    FakeGmailServer server;
    FixtureNetwork network(server);
    server.handler = [](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
        if (url.path().endsWith("/watch"))
            return {200, watch()};
        return {403, "{}"};
    };
    GmailPush listener(&network, email, topic);
    listener.setToken("fake");
    listener.setOnline(true);
    QTRY_VERIFY(listener.status().contains(QStringLiteral("IAM 403")));
    QVERIFY(listener.status().startsWith(QStringLiteral("Retrying")));
    QVERIFY(!listener.isHealthy());
}

void TestGmailPush::independentPollingAndPubSubToggles()
{
    QTemporaryDir dir;
    AppControllerOptions options;
    options.paths = AppPaths::fromConfigDir(dir.path());
    options.paths.stateFile = dir.filePath("state.db");
    options.subscribeToSleep = false;
    FakeGmailServer server;
    auto tokens = std::make_shared<Tokens>();
    options.syncNetwork = std::make_shared<FixtureNetwork>(server);

    AppConfig config = defaultAppConfig();
    config.notifications.pollIntervalMinutes = 5;
    config.accounts = {{"a", email, {}, true, topic}};
    ConfigStore store(options.paths.configFile);
    QVERIFY(store.save(config));
    {
        StateDatabase db(options.paths.stateFile);
        QVERIFY(db.open());
        QVERIFY(db.ensureAccount("a", email));
        QVERIFY(db.commitStagedBaseline("a", 1, 499, nullptr));
    }

    int checks = 0;
    bool deliverEvent = false;
    server.handler = [&](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
        const QString path = url.path();
        if (path.endsWith("/watch"))
            return {200, watch()};
        if (path.endsWith(":pull")) {
            if (deliverEvent) {
                deliverEvent = false;
                return {200, json({{"receivedMessages",
                                    QJsonArray{pushEvent("evt-1", email, "510")}}})};
            }
            return {200, json({{"receivedMessages", QJsonArray{}}})};
        }
        if (path.endsWith(":acknowledge"))
            return {200, "{}"};
        if (path.endsWith("/history")) {
            ++checks;
            return {200, json({{"historyId", QString::number(500 + checks)}})};
        }
        return {404, "{}"};
    };

    AppController app(options, tokens);
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Online);
    QVERIFY(app.initialize());
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("a"), 3000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);

    // 1) Pause scheduled polling while Pub/Sub stays enabled: nextCheck is 0,
    //    yet Pub/Sub push still wakes up sync immediately!
    QString msg;
    QVERIFY(app.setPollingPaused(true, &msg));
    QVERIFY(app.isPollingPaused());
    QVERIFY(!app.isPubSubPaused());
    QCOMPARE(app.scheduler()->nextCheckEpoch(), 0);
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QStringLiteral("Listening"));
    const int beforePush = checks;
    deliverEvent = true;
    QTRY_VERIFY_WITH_TIMEOUT(checks > beforePush, 4000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);

    // 2) Resume polling, then pause Pub/Sub: Pub/Sub becomes Paused and
    //    scheduled interval polling takes over immediately!
    QVERIFY(app.setPollingPaused(false, &msg));
    QVERIFY(app.setPubSubPaused(true, &msg));
    QVERIFY(!app.isPollingPaused());
    QVERIFY(app.isPubSubPaused());
    QCOMPARE(app.settingsSnapshot()["push"].toString(), QStringLiteral("Paused"));
    QVERIFY(!app.scheduler()->isAccountPushHealthy("a"));
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->nextCheckEpoch() > 0, 3000);
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    QVERIFY(qAbs(app.scheduler()->nextCheckEpoch() - (now + 5 * 60)) <= 10);

    // 3) Pause both: scheduler stops cleanly.
    QVERIFY(app.setPollingPaused(true, &msg));
    QVERIFY(!app.scheduler()->isRunning());
    QVERIFY(app.configStore()->config().notifications.pollingEnabled == false);
    QVERIFY(app.configStore()->config().pubsub.enabled == false);
    app.shutdown();
}

void TestGmailPush::perAccountBackoffDoesNotSuppressOtherAccountsPush()
{
    QTemporaryDir dir;
    AppControllerOptions options;
    options.paths = AppPaths::fromConfigDir(dir.path());
    options.paths.stateFile = dir.filePath("state.db");
    options.subscribeToSleep = false;
    FakeGmailServer server;
    auto tokens = std::make_shared<Tokens>();
    tokens->tokens.insert("a", QStringLiteral("token-a"));
    tokens->tokens.insert("b", QStringLiteral("token-b"));
    options.syncNetwork = std::make_shared<FixtureNetwork>(server);

    AppConfig config = defaultAppConfig();
    config.notifications.pollIntervalMinutes = 5;
    config.accounts = {
        {"a", emailA, {}, true, topicA},
        {"b", emailB, {}, true, topicB},
    };
    ConfigStore store(options.paths.configFile);
    QVERIFY(store.save(config));
    {
        StateDatabase db(options.paths.stateFile);
        QVERIFY(db.open());
        QVERIFY(db.ensureAccount("a", emailA));
        QVERIFY(db.ensureAccount("b", emailB));
        QVERIFY(db.commitStagedBaseline("a", 1, 499, nullptr));
        QVERIFY(db.commitStagedBaseline("b", 1, 499, nullptr));
    }

    int checksB = 0;
    bool emitEventB = false;
    server.bodyHandler = [&](const QUrl &url, const QByteArray &authorization,
                             const QByteArray &) -> FakeGmailServer::Response {
        const QString path = url.path();
        if (path.endsWith("/watch"))
            return {200, watch()};
        if (path.endsWith(":pull")) {
            if (url.toString().contains("inbox-b-sub") && emitEventB) {
                emitEventB = false;
                return {200, json({{"receivedMessages",
                                    QJsonArray{pushEvent("ack-b", emailB, "600")}}})};
            }
            return {200, json({{"receivedMessages", QJsonArray{}}})};
        }
        if (path.endsWith(":acknowledge"))
            return {200, "{}"};
        if (path.endsWith("/history")) {
            if (authorization == "Bearer token-a") {
                return {500, "{}"};
            }
            ++checksB;
            return {200, json({{"historyId", QString::number(500 + checksB)}})};
        }
        return {404, "{}"};
    };

    AppController app(options, tokens);
    app.connectivityMonitor()->setSimulatedState(ConnectivityMonitor::State::Online);
    QVERIFY(app.initialize());
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->accountBackoffFailureCount("a") == 1, 4000);
    QCOMPARE(app.scheduler()->accountBackoffFailureCount("b"), 0);
    QTRY_VERIFY_WITH_TIMEOUT(app.scheduler()->isAccountPushHealthy("b"), 4000);
    QTRY_VERIFY_WITH_TIMEOUT(!app.scheduler()->isCheckRunning(), 3000);

    const int beforeB = checksB;
    emitEventB = true;
    QTRY_VERIFY_WITH_TIMEOUT(checksB > beforeB, 4000);
    app.shutdown();
}

void TestGmailPush::relayRejectsMissingWatchTopic()
{
    FakeGmailServer relay;
    QVERIFY(relay.listen(QHostAddress::LocalHost, 0));
    relay.handler = [](const QUrl &, const QByteArray &) -> FakeGmailServer::Response {
        return {200, R"({"sessionToken":"fake","expiresIn":3600})"};
    };
    QNetworkAccessManager network;
    const QString base = QStringLiteral("http://127.0.0.1:%1").arg(relay.serverPort());
    RelayPush listener(&network, email, base, {}, QUrl(base));
    QSignalSpy health(&listener, &PushListener::healthChanged);
    listener.setToken(QStringLiteral("fake-access"));
    listener.setIdentityToken(QStringLiteral("fake-identity"));
    listener.setOnline(true);
    QTRY_VERIFY_WITH_TIMEOUT(listener.status().startsWith("Retrying relay"), 3000);
    QCOMPARE(relay.requests.size(), 1);
    QCOMPARE(health.count(), 0);
    QVERIFY(!listener.isHealthy());
}

void TestGmailPush::relayPushStreamsHintsAndNeverLeaksGmailToken()
{
    QTcpServer relay;
    QVERIFY(relay.listen(QHostAddress::LocalHost, 0));
    QByteArray sessionBody;
    QByteArray streamAuth;
    QTcpSocket *streamClient = nullptr;
    QObject::connect(&relay, &QTcpServer::newConnection, &relay, [&] {
        while (auto *sock = relay.nextPendingConnection()) {
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [&, sock] {
                const QByteArray raw = sock->readAll();
                if (raw.startsWith("POST /v1/session")) {
                    const int sep = raw.indexOf("\r\n\r\n");
                    sessionBody = sep >= 0 ? raw.mid(sep + 4) : QByteArray();
                    const QByteArray resp = R"({"sessionToken":"relay-sess-1","expiresIn":3600,"watchTopic":"projects/khat-prod/topics/gmail-events"})";
                    sock->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                                + QByteArray::number(resp.size()) + "\r\nConnection: close\r\n\r\n"
                                + resp);
                    sock->flush();
                    sock->disconnectFromHost();
                } else if (raw.startsWith("GET /v1/stream")) {
                    const int idx = raw.toLower().indexOf("authorization:");
                    if (idx >= 0) {
                        const int end = raw.indexOf("\r\n", idx);
                        streamAuth = raw.mid(idx, end - idx).trimmed();
                    }
                    streamClient = sock;
                    sock->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                                "Cache-Control: no-cache\r\nConnection: keep-alive\r\n\r\n"
                                "event: ready\ndata: {}\n\n");
                    sock->flush();
                }
            });
        }
    });

    FakeGmailServer gmail;
    QVERIFY(gmail.listen(QHostAddress::LocalHost, 0));
    int watchCount = 0;
    gmail.handler = [&](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
        if (url.path().endsWith("/watch")) {
            ++watchCount;
            return {200, watch()};
        }
        return {404, "{}"};
    };

    QNetworkAccessManager network;
    const QString relayBase = QStringLiteral("http://127.0.0.1:%1").arg(relay.serverPort());
    const QUrl gmailBase(QStringLiteral("http://127.0.0.1:%1/gmail/v1").arg(gmail.serverPort()));
    RelayPush listener(&network, email, relayBase, QString(), gmailBase);
    QSignalSpy changed(&listener, &PushListener::mailboxChanged);
    listener.setToken(QStringLiteral("secret-gmail-access-token"));
    listener.setIdentityToken(QStringLiteral("oidc-id-token-only"));
    listener.setOnline(true);

    QTRY_COMPARE_WITH_TIMEOUT(listener.status(), QStringLiteral("Listening"), 4000);
    QVERIFY(listener.isHealthy());
    QCOMPARE(watchCount, 1);
    QVERIFY(!sessionBody.contains("secret-gmail-access-token"));
    QVERIFY(sessionBody.contains("oidc-id-token-only"));
    QVERIFY(streamAuth.contains("relay-sess-1"));
    QVERIFY(!streamAuth.contains("secret-gmail-access-token"));
    QVERIFY(streamClient != nullptr);

    // Foreign mailbox hint is ignored; matching mailbox hint triggers signal.
    streamClient->write("event: mailbox\ndata: {\"emailAddress\":\"other@example.org\",\"historyId\":\"900\"}\n\n");
    streamClient->write("event: mailbox\ndata: {\"emailAddress\":\"user@example.org\",\"historyId\":\"901\"}\n\n");
    streamClient->flush();
    QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, 3000);
    QCOMPARE(changed.first().first().toLongLong(), 901);

    // Losing the identity must retire the old stream, even if it is still open.
    listener.setIdentityToken({});
    QVERIFY(!listener.isHealthy());
    streamClient = nullptr;
    listener.setIdentityToken(QStringLiteral("new-identity"));
    QTRY_VERIFY_WITH_TIMEOUT(listener.isHealthy() && streamClient, 4000);
    QVERIFY(sessionBody.contains("new-identity"));
    QCOMPARE(watchCount, 1);

    // Dropping the relay stream marks listener unhealthy for polling fallback.
    streamClient->disconnectFromHost();
    QTRY_VERIFY_WITH_TIMEOUT(!listener.isHealthy(), 3000);
    QVERIFY(listener.status().startsWith(QStringLiteral("Retrying relay")));
    listener.setOnline(false);
}

QTEST_GUILESS_MAIN(TestGmailPush)
#include "test_gmail_push.moc"
