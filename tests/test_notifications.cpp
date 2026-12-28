#include "notify/NotificationBackend.h"
#include "notify/NotificationContent.h"
#include "notify/NotificationDispatcher.h"
#include "notify/NotificationService.h"
#include "state/StateDatabase.h"
#include "sync/SyncService.h"

#include "support/FakeGmailServer.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>

namespace {
class FakeNotificationBackend : public NotificationBackend
{
public:
    bool async = false;
    bool asynchronous() const override { return async; }
    bool notify(const NotificationContent &content, QString *error) override
    {
        if (fail) {
            if (error) {
                *error = QStringLiteral("simulated notification failure");
            }
            return false;
        }
        sent.append(content);
        return true;
    }

    QList<NotificationContent> sent;
    bool fail = false;
};

MessageSummary makeMessage(const QString &id, const QString &sender,
                           const QString &subject, const QString &snippet)
{
    MessageSummary message;
    message.id = id;
    message.threadId = id + QStringLiteral("-thread");
    message.sender = sender;
    message.subject = subject;
    message.snippet = snippet;
    message.internalDate = 1700000000000;
    message.labelIds = {QStringLiteral("INBOX")};
    return message;
}

bool openState(StateDatabase &db, const QString &path)
{
    QString error;
    return db.open(&error);
}

void seedBaseline(StateDatabase &db, const QString &id, const QString &email)
{
    QString error;
    QVERIFY2(db.ensureAccount(id, email, &error), qPrintable(error));
    QVERIFY2(db.applyBaseline(id, {}, 1000, &error), qPrintable(error));
}

void record(StateDatabase &db, const QString &accountId, const MessageSummary &message)
{
    QString error;
    QVERIFY2(db.recordMessages(accountId, {message}, 2000, nullptr, &error),
             qPrintable(error));
}

QByteArray listBody(const QStringList &ids)
{
    QJsonArray messages;
    for (const QString &id : ids) {
        QJsonObject object;
        object.insert(QStringLiteral("id"), id);
        object.insert(QStringLiteral("threadId"), id + QStringLiteral("-thread"));
        messages.append(object);
    }
    QJsonObject root;
    root.insert(QStringLiteral("messages"), messages);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

QByteArray metadataBody(const QString &id)
{
    QJsonObject from;
    from.insert(QStringLiteral("name"), QStringLiteral("From"));
    from.insert(QStringLiteral("value"), QStringLiteral("Sender <sender@example.com>"));
    QJsonObject subject;
    subject.insert(QStringLiteral("name"), QStringLiteral("Subject"));
    subject.insert(QStringLiteral("value"), QStringLiteral("Subject for %1").arg(id));

    QJsonArray headers;
    headers.append(from);
    headers.append(subject);
    QJsonObject payload;
    payload.insert(QStringLiteral("headers"), headers);

    QJsonObject root;
    root.insert(QStringLiteral("id"), id);
    root.insert(QStringLiteral("threadId"), id + QStringLiteral("-thread"));
    root.insert(QStringLiteral("internalDate"), QStringLiteral("1700000000000"));
    root.insert(QStringLiteral("labelIds"),
                QJsonArray{QStringLiteral("INBOX")});
    root.insert(QStringLiteral("snippet"), QStringLiteral("Preview for %1").arg(id));
    root.insert(QStringLiteral("payload"), payload);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}
} // namespace

class TestNotifications : public QObject
{
    Q_OBJECT

private slots:
    void contentFormatting();
    void snippetHtmlEntityDecoding();
    void sentenceTruncation();
    void senderDisplay();
    void serviceActivationAndUrlValidation();
    void dispatcherDeduplicatesAndHonorsConfig();
    void dispatcherWithSyncService();
    void asynchronousReceipt();
    void pausingCancelsQueuedRetryTimers();
};

void TestNotifications::contentFormatting()
{
    const MessageSummary message = makeMessage(
        QStringLiteral("abc-123_XYZ"), QStringLiteral("Alice Example <alice@example.com>"),
        QStringLiteral("Quarterly <update> & more"),
        QStringLiteral("  Line one\nLine two\twith   spaces  "));

    const NotificationContent content = buildNotificationContent(
        message, QStringLiteral("user+tag@example.com"), true, true);
    QCOMPARE(content.messageId, QStringLiteral("abc-123_XYZ"));
    QCOMPARE(content.summary, QStringLiteral("Alice Example"));
    QCOMPARE(content.body,
             QStringLiteral("Quarterly &lt;update&gt; &amp; more\n"
                            "Line one Line two with spaces\n"
                            "Account: user+tag@example.com"));
    QCOMPARE(content.url,
             QStringLiteral("https://mail.google.com/mail/?authuser=user%2Btag%40example.com"
                            "#inbox/abc-123_XYZ"));
    QCOMPARE(content.actionLabel, QStringLiteral("Open in Gmail"));
    QCOMPARE(content.urgency, 1);
    QVERIFY(!content.autoCloseCritical);
    QVERIFY(content.desktopEntry.isEmpty());
    QVERIFY(content.soundName.isEmpty());

    const NotificationContent priority = buildNotificationContent(
        message, QStringLiteral("user+tag@example.com"), true, true, true);
    QCOMPARE(priority.urgency, 2);
    QCOMPARE(priority.appName, QStringLiteral("khat (Priority)"));
    QCOMPARE(priority.desktopEntry, QStringLiteral("khat-priority"));
    QCOMPARE(priority.soundName, QStringLiteral("message-new-email"));
    QVERIFY(priority.autoCloseCritical);

    const NotificationContent noPreview = buildNotificationContent(
        message, QStringLiteral("user@example.com"), false, false);
    QCOMPARE(noPreview.body, QStringLiteral("Quarterly &lt;update&gt; &amp; more"));

    MessageSummary empty;
    empty.id = QStringLiteral("empty");
    const NotificationContent fallback =
        buildNotificationContent(empty, QStringLiteral("user@example.com"), true, false);
    QCOMPARE(fallback.summary, QStringLiteral("New Gmail message"));
    QCOMPARE(fallback.body, QStringLiteral("(No subject)"));

    MessageSummary longMessage;
    longMessage.id = QStringLiteral("long");
    longMessage.subject = QStringLiteral("S");
    longMessage.snippet = QString(300, QLatin1Char('a'));
    const NotificationContent truncated =
        buildNotificationContent(longMessage, QStringLiteral("user@example.com"), true, false);
    QCOMPARE(truncated.body,
             QStringLiteral("S\n") + QString(kNotificationPreviewLength, QLatin1Char('a'))
                 + QChar(0x2026));

    QCOMPARE(notificationTruncate(QStringLiteral("abcd"), 3),
             QStringLiteral("abc") + QChar(0x2026));
    const QString emoji = QString::fromUtf8("\xF0\x9F\x98\x80");
    QCOMPARE(notificationTruncate(emoji, 1), QString(QChar(0x2026)));
}

void TestNotifications::snippetHtmlEntityDecoding()
{
    QCOMPARE(notificationDecodeHtmlEntities(
                 QStringLiteral("R-&gt;D: It&#39;s &quot;A &amp; B&quot; &lt;ok&gt;&nbsp;now")),
             QStringLiteral("R->D: It's \"A & B\" <ok> now"));
    QCOMPARE(notificationDecodeHtmlEntities(QStringLiteral("&apos;&#x27;&#x1F600;")),
             QStringLiteral("''") + QString::fromUtf8("\xF0\x9F\x98\x80"));
    // Single-pass only: double-encoded entities decode one layer.
    QCOMPARE(notificationDecodeHtmlEntities(QStringLiteral("&amp;lt;tag&amp;gt;")),
             QStringLiteral("&lt;tag&gt;"));
    // Invalid or unterminated entities pass through untouched.
    QCOMPARE(notificationDecodeHtmlEntities(
                 QStringLiteral("&unknown; &#xZZ; &#99999999; &#0; &#xD800; a & b &")),
             QStringLiteral("&unknown; &#xZZ; &#99999999; &#0; &#xD800; a & b &"));

    const MessageSummary message = makeMessage(
        QStringLiteral("ent-1"), QStringLiteral("Sender &gt; Team <s@example.com>"),
        QStringLiteral("Subject &gt; raw"),
        QStringLiteral("R-&gt;D It&#39;s &lt;b&gt;plain&lt;/b&gt; &amp; &amp;lt;lit&amp;gt;"));
    const NotificationContent content = buildNotificationContent(
        message, QStringLiteral("user@example.com"), true, false);
    // Subject and sender are raw headers (not HTML-decoded); snippet is decoded
    // once and then Pango-escaped once.
    QCOMPARE(content.summary, QStringLiteral("Sender &gt; Team"));
    QCOMPARE(content.body,
             QStringLiteral("Subject &amp;gt; raw\n"
                            "R-&gt;D It's &lt;b&gt;plain&lt;/b&gt; &amp; &amp;lt;lit&amp;gt;"));

    // Decoded length governs truncation so entities are not split or counted raw.
    MessageSummary boundary;
    boundary.id = QStringLiteral("ent-2");
    boundary.subject = QStringLiteral("S");
    boundary.snippet = QString(kNotificationPreviewLength - 1, QLatin1Char('x'))
        + QStringLiteral("&#39;");
    const NotificationContent exact = buildNotificationContent(
        boundary, QStringLiteral("user@example.com"), true, false);
    QCOMPARE(exact.body,
             QStringLiteral("S\n") + QString(kNotificationPreviewLength - 1, QLatin1Char('x'))
                 + QLatin1Char('\''));
}

void TestNotifications::sentenceTruncation()
{
    const QString ellipsis = QStringLiteral("…");

    // A full message passes through unchanged; the banner then never grows
    // larger than the text behind it.
    QCOMPARE(notificationTruncateSentences(QStringLiteral("First sentence."), 160),
             QStringLiteral("First sentence."));

    // Oversized bodies keep whole sentences up to the limit.
    QCOMPARE(notificationTruncateSentences(
                 QStringLiteral("First sentence here. Second sentence continues."), 25),
             QStringLiteral("First sentence here.") + ellipsis);
    QCOMPARE(notificationTruncateSentences(
                 QStringLiteral("Wow! Then more words follow here."), 9),
             QStringLiteral("Wow!") + ellipsis);
    QCOMPARE(notificationTruncateSentences(
                 QStringLiteral("Really? Yes, later words."), 9),
             QStringLiteral("Really?") + ellipsis);

    // No sentence boundary inside the limit: fall back to a hard cut.
    QCOMPARE(notificationTruncateSentences(QStringLiteral("abcdef"), 4),
             QStringLiteral("abcd") + ellipsis);

    // Abbreviation dots that run into the next word without whitespace are
    // not sentence breaks.
    QCOMPARE(notificationTruncateSentences(
                 QStringLiteral("Release v1.2.3 shipped today without more words"), 14),
             QStringLiteral("Release v1.2.3") + ellipsis);

    // Sentence-terminating ellipsis characters also end a sentence without
    // stacking another ellipsis.
    QCOMPARE(notificationTruncateSentences(
                 QStringLiteral("To be continued… and then truncated words follow"), 30),
             QStringLiteral("To be continued…"));

    // Empty slabs and tiny limits behave like notificationTruncate.
    QCOMPARE(notificationTruncateSentences(QString(), 10), QString());
    QCOMPARE(notificationTruncateSentences(QStringLiteral("word"), 0), QString());

    // The selection ignores whitespace padding after a terminator.
    QCOMPARE(notificationTruncateSentences(
                 QStringLiteral("One. Two. Three more words slide past here"), 12),
             QStringLiteral("One. Two.") + ellipsis);

    // When a long first sentence runs past the limit with no terminator, the
    // hard cut applies at the limit itself.
    const QString longSentence = QStringLiteral("A very long unfinished sentence ");
    QCOMPARE(notificationTruncateSentences(longSentence + longSentence, 40),
             notificationTruncate(longSentence + longSentence, 40));
}

void TestNotifications::senderDisplay()
{
    QCOMPARE(notificationSenderDisplay(
                 QStringLiteral("Alice Example <alice@example.com>")),
             QStringLiteral("Alice Example"));
    QCOMPARE(notificationSenderDisplay(
                 QStringLiteral("\"Alice, Example\" <alice@example.com>")),
             QStringLiteral("Alice, Example"));
    QCOMPARE(notificationSenderDisplay(QStringLiteral("<alice@example.com>")),
             QStringLiteral("alice@example.com"));
    QCOMPARE(notificationSenderDisplay(QStringLiteral("alice@example.com")),
             QStringLiteral("alice@example.com"));
    QCOMPARE(notificationSenderDisplay(QStringLiteral("  Alice\n Example  ")),
             QStringLiteral("Alice Example"));
    QCOMPARE(notificationSenderDisplay(QString()), QString());
}

void TestNotifications::serviceActivationAndUrlValidation()
{
    FakeNotificationBackend backend;
    NotificationService service(&backend);

    QUrl opened;
    service.setUrlOpener([&opened](const QUrl &url) {
        opened = url;
        return true;
    });

    NotificationContent content;
    content.messageId = QStringLiteral("abc");
    content.summary = QStringLiteral("Subject");
    content.url = QStringLiteral(
        "https://mail.google.com/mail/?authuser=user%40example.com#inbox/abc");

    QVERIFY(service.notify(content));
    QVERIFY(!opened.isValid()); // Merely delivering must not open a browser.
    emit backend.activated(content.url);
    QCOMPARE(opened, QUrl(content.url));

    opened = QUrl();
    QSignalSpy openFailures(&service, &NotificationService::urlOpenFailed);
    emit backend.activated(QStringLiteral("https://example.com/phishing"));
    QCOMPARE(openFailures.count(), 1);
    QVERIFY(!opened.isValid());
    QCOMPARE(openFailures.first().at(0).toUrl(), QUrl(QStringLiteral("https://example.com/phishing")));

    content.url = QStringLiteral("https://example.com/not-gmail");
    QString error;
    QVERIFY(!service.notify(content, &error));
    QCOMPARE(error, QStringLiteral("Refusing a non-Gmail notification URL."));

    content.url = QStringLiteral("https://mail.google.com/mail/#inbox/abc");
    backend.fail = true;
    QVERIFY(!service.notify(content, &error));
    QCOMPARE(error, QStringLiteral("simulated notification failure"));
}

void TestNotifications::dispatcherDeduplicatesAndHonorsConfig()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    StateDatabase db(dir.filePath(QStringLiteral("state.db")));
    QVERIFY2(openState(db, db.path()), "cannot open state database");
    seedBaseline(db, QStringLiteral("acct"), QStringLiteral("user@example.com"));

    FakeNotificationBackend backend;
    NotificationService service(&backend);
    QNetworkAccessManager network;
    SyncService sync(&db, &network);
    NotificationDispatcher dispatcher(&sync, &service, &db);

    NotificationConfig config = defaultAppConfig().notifications;
    config.enabled = true;
    config.showPreview = false;
    dispatcher.setConfig(config);

    QSignalSpy delivered(&dispatcher, &NotificationDispatcher::notificationDelivered);
    QSignalSpy failed(&dispatcher, &NotificationDispatcher::notificationFailed);

    const MessageSummary first = makeMessage(
        QStringLiteral("m1"), QStringLiteral("Alice <alice@example.com>"),
        QStringLiteral("First"), QStringLiteral("hidden preview"));
    record(db, QStringLiteral("acct"), first);

    dispatcher.processMessages(QStringLiteral("acct"), {first});
    QCOMPARE(backend.sent.size(), 1);
    QCOMPARE(backend.sent.first().messageId, QStringLiteral("m1"));
    QVERIFY(!backend.sent.first().body.contains(QStringLiteral("hidden preview")));
    QCOMPARE(delivered.count(), 1);
    QCOMPARE(failed.count(), 0);

    bool notified = false;
    QVERIFY(db.messageWasNotified(QStringLiteral("acct"), QStringLiteral("m1"), &notified));
    QVERIFY(notified);

    dispatcher.processMessages(QStringLiteral("acct"), {first});
    QCOMPARE(backend.sent.size(), 1);
    QCOMPARE(delivered.count(), 1);

    config.enabled = false;
    dispatcher.setConfig(config);
    const MessageSummary second = makeMessage(
        QStringLiteral("m2"), QStringLiteral("Bob <bob@example.com>"),
        QStringLiteral("Second"), QStringLiteral("second preview"));
    record(db, QStringLiteral("acct"), second);
    dispatcher.processMessages(QStringLiteral("acct"), {second});
    QCOMPARE(backend.sent.size(), 1);
    QVERIFY(db.messageWasNotified(QStringLiteral("acct"), QStringLiteral("m2"), &notified));
    QVERIFY(!notified);

    QString error;
    QVERIFY2(db.ensureAccount(QStringLiteral("acct2"), QStringLiteral("other@example.com"),
                              &error),
             qPrintable(error));
    config.enabled = true;
    config.showPreview = true;
    config.priorityAlerts = true;
    dispatcher.setConfig(config);
    const MessageSummary third = makeMessage(
        QStringLiteral("m3"), QStringLiteral("Carol <carol@example.com>"),
        QStringLiteral("Third"), QStringLiteral("visible preview"));
    record(db, QStringLiteral("acct"), third);
    dispatcher.processMessages(QStringLiteral("acct"), {third});
    QCOMPARE(backend.sent.size(), 2);
    QCOMPARE(backend.sent.last().urgency, 2);
    QCOMPARE(backend.sent.last().desktopEntry, QStringLiteral("khat-priority"));
    QCOMPARE(backend.sent.last().soundName, QStringLiteral("message-new-email"));
    QVERIFY(backend.sent.last().autoCloseCritical);
    QVERIFY(backend.sent.last().body.contains(QStringLiteral("visible preview")));
    QVERIFY(backend.sent.last().body.contains(QStringLiteral("Account: user@example.com")));

    backend.fail = true;
    const MessageSummary fourth = makeMessage(
        QStringLiteral("m4"), QStringLiteral("Dave <dave@example.com>"),
        QStringLiteral("Fourth"), QStringLiteral("failure preview"));
    record(db, QStringLiteral("acct"), fourth);
    dispatcher.processMessages(QStringLiteral("acct"), {fourth});
    QCOMPARE(backend.sent.size(), 2);
    QCOMPARE(failed.count(), 1);
    QVERIFY(db.messageWasNotified(QStringLiteral("acct"), QStringLiteral("m4"), &notified));
    QVERIFY(!notified);
}

void TestNotifications::asynchronousReceipt()
{
    QTemporaryDir dir;
    StateDatabase db(dir.filePath("state.db"));
    QVERIFY(db.open());
    seedBaseline(db, "a", "a@example.com");
    const auto message = makeMessage("m", "sender", "subject", "snippet");
    record(db, "a", message);
    FakeNotificationBackend backend;
    backend.async = true;
    NotificationService service(&backend);
    NotificationDispatcher dispatcher(nullptr, &service, &db);
    QSignalSpy delivered(&dispatcher, &NotificationDispatcher::notificationDelivered);
    dispatcher.processMessages("a", {message, message});
    QCOMPARE(backend.sent.size(), 1);
    bool notified = true;
    QVERIFY(db.messageWasNotified("a", "m", &notified));
    QVERIFY(!notified);
    emit backend.resolved(backend.sent.first().receipt, false, true);
    QTRY_COMPARE_WITH_TIMEOUT(backend.sent.size(), 2, 4000);
    QCOMPARE(delivered.size(), 0);
    emit backend.resolved(backend.sent.last().receipt, true, false);
    QCOMPARE(delivered.size(), 1);
    QVERIFY(db.messageWasNotified("a", "m", &notified));
    QVERIFY(notified);
}

void TestNotifications::pausingCancelsQueuedRetryTimers()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    StateDatabase db(dir.filePath("state.db"));
    QVERIFY(db.open());
    seedBaseline(db, "a", "a@example.com");
    const auto message = makeMessage("m-pause", "sender", "subject", "secret preview");
    record(db, "a", message);

    FakeNotificationBackend backend;
    backend.async = true;
    NotificationService service(&backend);
    NotificationDispatcher dispatcher(nullptr, &service, &db);
    dispatcher.processMessages("a", {message});
    QCOMPARE(backend.sent.size(), 1);

    // Queue retry timer (2000 ms), then immediately pause monitoring.
    emit backend.resolved(backend.sent.first().receipt, false, true);
    dispatcher.setPaused(true);
    QVERIFY(dispatcher.isPaused());

    // Any messages arriving while paused must not be displayed.
    const auto second = makeMessage("m-pause-2", "sender", "subject2", "secret2");
    record(db, "a", second);
    dispatcher.processMessages("a", {second});

    QTest::qWait(2300);
    QCOMPARE(backend.sent.size(), 1);

    // Resuming does not replay the cancelled retry; new messages work normally.
    dispatcher.setPaused(false);
    QTest::qWait(100);
    QCOMPARE(backend.sent.size(), 1);
    dispatcher.processMessages("a", {second});
    QCOMPARE(backend.sent.size(), 2);
}

void TestNotifications::dispatcherWithSyncService()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    StateDatabase db(dir.filePath(QStringLiteral("state.db")));
    QVERIFY2(openState(db, db.path()), "cannot open state database");
    seedBaseline(db, QStringLiteral("acct"), QStringLiteral("user@example.com"));

    FakeGmailServer server;
    QVERIFY(server.start());
    server.handler = [](const QUrl &url, const QByteArray &) {
        if (url.path().endsWith(QStringLiteral("/users/me/messages"))) {
            return FakeGmailServer::Response{200,
                                             listBody({QStringLiteral("new-1")})};
        }
        if (url.path().endsWith(QStringLiteral("/new-1"))) {
            return FakeGmailServer::Response{200, metadataBody(QStringLiteral("new-1"))};
        }
        return FakeGmailServer::Response{404, QByteArrayLiteral("{}")};
    };

    FixtureNetwork network(server);
    SyncService sync(&db, &network);
    sync.setApiBaseUrl(server.apiBaseUrl());

    FakeNotificationBackend backend;
    NotificationService service(&backend);
    NotificationDispatcher dispatcher(&sync, &service, &db);
    QSignalSpy delivered(&dispatcher, &NotificationDispatcher::notificationDelivered);

    SyncAccountRequest request;
    request.accountId = QStringLiteral("acct");
    request.email = QStringLiteral("user@example.com");
    request.accessToken = QStringLiteral("token");
    request.includeUpdates = true;

    QSignalSpy finished(&sync, &SyncService::syncFinished);
    QString error;
    QVERIFY2(sync.syncAccount(request, &error), qPrintable(error));
    QVERIFY2(finished.wait(5000), "sync timed out");
    QCOMPARE(finished.count(), 1);
    QVERIFY(finished.first().at(0).value<SyncResult>().success);

    QCOMPARE(backend.sent.size(), 1);
    QCOMPARE(delivered.count(), 1);
    QCOMPARE(backend.sent.first().messageId, QStringLiteral("new-1"));
    QCOMPARE(backend.sent.first().summary, QStringLiteral("Sender"));
    QVERIFY(backend.sent.first().body.contains(QStringLiteral("Subject for new-1")));
    QVERIFY(backend.sent.first().body.contains(QStringLiteral("Preview for new-1")));
    QCOMPARE(backend.sent.first().url,
             QStringLiteral("https://mail.google.com/mail/?authuser=user%40example.com"
                            "#inbox/new-1"));

    bool notified = false;
    QVERIFY(db.messageWasNotified(QStringLiteral("acct"), QStringLiteral("new-1"), &notified));
    QVERIFY(notified);

    finished.clear();
    QVERIFY2(sync.syncAccount(request, &error), qPrintable(error));
    QVERIFY2(finished.wait(5000), "second sync timed out");
    QCOMPARE(finished.count(), 1);
    QCOMPARE(backend.sent.size(), 1);
    QCOMPARE(delivered.count(), 1);
}

QTEST_GUILESS_MAIN(TestNotifications)
#include "test_notifications.moc"
