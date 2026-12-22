#include "app/AppController.h"
#include "auth/AccessTokenProvider.h"
#include "support/FakeGmailServer.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>

// Measure the application and fixture together, under the same conditions on
// each branch. No credentials, external endpoints or live mailbox are needed.
static void sample(const char *phase)
{
    QTextStream out(stdout);
    out << phase;
    for (const auto &path : {"/proc/self/smaps_rollup", "/proc/self/status"}) {
        QFile file(QString::fromLatin1(path));
        if (!file.open(QIODevice::ReadOnly))
            continue;
        for (const auto &line : file.readAll().split('\n')) {
            if (line.startsWith("Pss:") || line.startsWith("Rss:")
                || line.startsWith("Private_Dirty:") || line.startsWith("VmHWM:")
                || line.startsWith("Threads:"))
                out << " " << line.simplified();
        }
    }
    out << Qt::endl;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    FakeGmailServer server;
    if (!dir.isValid() || !server.start())
        return 1;
    AppPaths paths = AppPaths::fromConfigDir(dir.path());
    paths.stateFile = dir.filePath("state.db");
    AppController controller({paths, server.apiBaseUrl(), false},
                             std::make_shared<EmptyAccessTokenProvider>());
    QString error;
    if (!controller.initialize(&error))
        return 2;
    auto *db = controller.stateDatabase();
    const SyncAccountRequest request{"bench", "bench@example.invalid", "fake"};
    if (!db->ensureAccount(request.accountId, request.email)
        || !db->applyBaseline(request.accountId, {}, 1)
        || !db->setAccountHistoryId(request.accountId, 1))
        return 3;
    FixtureNetwork network(server);
    SyncService sync(db, &network);
    sync.setApiBaseUrl(server.apiBaseUrl());
    int page = 0;
    server.handler = [&](const QUrl &url, const QByteArray &) -> FakeGmailServer::Response {
        if (!url.path().endsWith("/history"))
            return {404, "{}"};
        QByteArray body = R"({"historyId":"2","history":[{"messagesAdded":[)";
        for (int i = 0; i < 100; ++i) {
            if (i)
                body += ',';
            body += R"({"message":{"id":"m)" + QByteArray::number(100 * page + i) + R"("}})";
        }
        body += "]}]";
        if (++page % 100)
            body += R"(,"nextPageToken":")" + QByteArray::number(page) + '"';
        return {200, body + '}'};
    };
    QList<MessageSummary> known;
    for (int i = 0; i < 10000; ++i) {
        MessageSummary message;
        message.id = QStringLiteral("m%1").arg(i);
        known.append(message);
    }
    sample("idle");
    if (!db->recordMessages(request.accountId, known, 1))
        return 4;
    known = {};
    QElapsedTimer timer;
    QObject::connect(&sync, &SyncService::syncFinished, &app, [&](const SyncResult &result) {
        QTextStream(stdout) << "elapsed_ms=" << timer.elapsed()
                            << " requests=" << server.requests.size() << Qt::endl;
        sample("after_10000_known");
        app.exit(result.success && result.pagesFetched == 100 && server.requests.size() == 100
                 && result.newMessageCount == 0 ? 0 : 5);
    });
    QTimer::singleShot(0, &app, [&] {
        timer.start();
        if (!sync.syncAccount(request))
            app.exit(6);
    });
    QTimer::singleShot(60000, &app, [&] { app.exit(7); });
    return app.exec();
}
