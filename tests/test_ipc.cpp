#include "app/SingleInstance.h"
#include "ipc/IpcClient.h"
#include "ipc/IpcProtocol.h"

#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <memory>
#include <vector>

class TestIpc : public QObject
{
    Q_OBJECT

private slots:
    void protocolValidationAndRoundTrip();
    void jsonRequestReplyAndErrors();
    void streamingHandoffAndBackpressure();
    void rejectsOversizedAndMalformedRequests();
    void idleClientTimesOut();
    void legacyAndJsonCoexist();
    void streamingClientLimitAndExactRelease();
    void oversizedStatusAllowedButMutationBounded();
    void clientSelfDeleteInSignalIsSafe();
};

void TestIpc::protocolValidationAndRoundTrip()
{
    Ipc::IpcRequest req;
    req.id = 42;
    req.cmd = QStringLiteral("config.set");
    req.args = QJsonObject{{QStringLiteral("patch"), QJsonObject{{QStringLiteral("run_in_background"), false}}}};
    const QByteArray wire = Ipc::encodeIpcRequest(req);
    QVERIFY(wire.endsWith('\n'));

    Ipc::IpcRequest decoded;
    QString error;
    QVERIFY2(Ipc::decodeIpcRequest(wire.trimmed(), &decoded, &error), qPrintable(error));
    QCOMPARE(decoded.id, 42);
    QCOMPARE(decoded.cmd, QStringLiteral("config.set"));
    QCOMPARE(decoded.args.value(QStringLiteral("patch")).toObject().value(QStringLiteral("run_in_background")).toBool(true), false);

    QVERIFY(!Ipc::decodeIpcRequest("{\"v\":99,\"id\":1,\"cmd\":\"status.get\"}", &decoded, &error));
    QVERIFY(!Ipc::decodeIpcRequest("{\"v\":2,\"id\":-1,\"cmd\":\"status.get\"}", &decoded, &error));
    QVERIFY(!Ipc::decodeIpcRequest("{\"v\":2,\"id\":1,\"cmd\":\"\"}", &decoded, &error));
    QVERIFY(!Ipc::decodeIpcRequest("{\"v\":2,\"id\":1,\"cmd\":\"status.get\",\"args\":[]}", &decoded, &error));
    QVERIFY(!Ipc::decodeIpcRequest("{bad json", &decoded, &error));

    const QByteArray eventWire = Ipc::encodeIpcEvent(7, QStringLiteral("progress"), {{QStringLiteral("step"), QStringLiteral("waiting")}});
    Ipc::IpcMessage ev;
    QVERIFY2(Ipc::decodeIpcMessage(eventWire.trimmed(), &ev, &error), qPrintable(error));
    QVERIFY(ev.isEvent);
    QCOMPARE(ev.id, 7);
    QCOMPARE(ev.event, QStringLiteral("progress"));

    const QByteArray replyWire = Ipc::encodeIpcReply(7, false, static_cast<int>(Ipc::ExitCode::Busy), {}, {}, QStringLiteral("busy"));
    Ipc::IpcMessage rep;
    QVERIFY2(Ipc::decodeIpcMessage(replyWire.trimmed(), &rep, &error), qPrintable(error));
    QVERIFY(!rep.isEvent);
    QVERIFY(!rep.ok);
    QCOMPARE(rep.code, static_cast<int>(Ipc::ExitCode::Busy));
    QCOMPARE(rep.error, QStringLiteral("busy"));
}

void TestIpc::jsonRequestReplyAndErrors()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SingleInstance server(dir.filePath(QStringLiteral("run")));
    QString error;
    QVERIFY2(server.acquire(&error), qPrintable(error));

    server.setJsonHandler([](const Ipc::IpcRequest &req, QJsonObject *data,
                             QString *message, QString *err, int *code) {
        if (req.cmd == QStringLiteral("status.get")) {
            *data = QJsonObject{{QStringLiteral("running"), true}};
            *message = QStringLiteral("ok");
            return true;
        }
        if (req.cmd == QStringLiteral("sync.check")) {
            *code = static_cast<int>(Ipc::ExitCode::Offline);
            *err = QStringLiteral("Offline.");
            return false;
        }
        *code = static_cast<int>(Ipc::ExitCode::Usage);
        *err = QStringLiteral("Unknown command.");
        return false;
    });

    Ipc::IpcClient client(server.socketPath());
    Ipc::IpcMessage reply;
    QVERIFY2(client.sendRequest({Ipc::kProtocolVersion, 1, QStringLiteral("status.get"), {}}, &reply, &error), qPrintable(error));
    QVERIFY(reply.ok);
    QCOMPARE(reply.id, 1);
    QCOMPARE(reply.data.value(QStringLiteral("running")).toBool(), true);

    QVERIFY2(client.sendRequest({Ipc::kProtocolVersion, 2, QStringLiteral("sync.check"), {}}, &reply, &error), qPrintable(error));
    QVERIFY(!reply.ok);
    QCOMPARE(reply.code, static_cast<int>(Ipc::ExitCode::Offline));
    QCOMPARE(reply.error, QStringLiteral("Offline."));
}

void TestIpc::streamingHandoffAndBackpressure()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SingleInstance server(dir.filePath(QStringLiteral("run")));
    QString error;
    QVERIFY2(server.acquire(&error), qPrintable(error));

    QLocalSocket *serverStream = nullptr;
    server.setStreamHandler([&](QLocalSocket *socket, const Ipc::IpcRequest &req, QString *) {
        if (req.cmd != QStringLiteral("stream.test")) {
            return false;
        }
        serverStream = socket;
        QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        socket->write(Ipc::encodeIpcEvent(req.id, QStringLiteral("hello"), {{QStringLiteral("n"), 1}}));
        socket->write(Ipc::encodeIpcReply(req.id, true, 0, {}, QStringLiteral("done")));
        socket->flush();
        return true;
    });

    Ipc::IpcClient client(server.socketPath());
    QSignalSpy events(&client, &Ipc::IpcClient::eventReceived);
    QSignalSpy replies(&client, &Ipc::IpcClient::replyReceived);
    QVERIFY2(client.connectAndSend({Ipc::kProtocolVersion, 9, QStringLiteral("stream.test"), {}}, 2000, &error), qPrintable(error));
    QTRY_COMPARE(events.count(), 1);
    QTRY_COMPARE(replies.count(), 1);
    QCOMPARE(events.first().first().value<Ipc::IpcMessage>().event, QStringLiteral("hello"));
    QCOMPARE(replies.first().first().value<Ipc::IpcMessage>().message, QStringLiteral("done"));
    QVERIFY(serverStream != nullptr);
    client.closeGracefully();
    QTest::qWait(50);
}

void TestIpc::rejectsOversizedAndMalformedRequests()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SingleInstance server(dir.filePath(QStringLiteral("run")));
    QString error;
    QVERIFY2(server.acquire(&error), qPrintable(error));

    {
        QLocalSocket raw;
        raw.connectToServer(server.socketPath());
        QTRY_COMPARE(raw.state(), QLocalSocket::ConnectedState);
        raw.write("{not valid json}\n");
        raw.flush();
        QTRY_VERIFY(raw.bytesAvailable() > 0);
        const QByteArray resp = raw.readAll().trimmed();
        Ipc::IpcMessage msg;
        QVERIFY(Ipc::decodeIpcMessage(resp, &msg, &error));
        QVERIFY(!msg.ok);
        QCOMPARE(msg.code, static_cast<int>(Ipc::ExitCode::Usage));
    }

    {
        QLocalSocket raw;
        raw.connectToServer(server.socketPath());
        QTRY_COMPARE(raw.state(), QLocalSocket::ConnectedState);
        raw.write(QByteArray("{") + QByteArray(Ipc::kMaxCliRequestBytes + 128, 'a') + QByteArray("}\n"));
        raw.flush();
        QTRY_VERIFY(raw.bytesAvailable() > 0);
        const QByteArray resp = raw.readAll().trimmed();
        Ipc::IpcMessage msg;
        QVERIFY(Ipc::decodeIpcMessage(resp, &msg, &error));
        QVERIFY(!msg.ok);
    }
}

void TestIpc::idleClientTimesOut()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SingleInstance server(dir.filePath(QStringLiteral("run")));
    QString error;
    QVERIFY2(server.acquire(&error), qPrintable(error));

    QLocalSocket silent;
    silent.connectToServer(server.socketPath());
    QTRY_COMPARE(silent.state(), QLocalSocket::ConnectedState);
    // Server enforces kClientIdleTimeoutMs (5000 ms).
    QTRY_COMPARE_WITH_TIMEOUT(silent.state(), QLocalSocket::UnconnectedState, 6500);
}

void TestIpc::legacyAndJsonCoexist()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SingleInstance server(dir.filePath(QStringLiteral("run")));
    QString error;
    QVERIFY2(server.acquire(&error), qPrintable(error));
    server.setCommandHandler([](const QString &cmd, QString *msg) {
        if (cmd == QStringLiteral("ping")) {
            *msg = QStringLiteral("pong");
            return true;
        }
        return false;
    });
    server.setJsonHandler([](const Ipc::IpcRequest &req, QJsonObject *data, QString *, QString *, int *) {
        *data = QJsonObject{{QStringLiteral("cmd"), req.cmd}};
        return true;
    });

    QString legacyResp;
    QVERIFY2(server.sendCommand(QStringLiteral("ping"), &legacyResp, &error), qPrintable(error));
    QCOMPARE(legacyResp, QStringLiteral("pong"));

    Ipc::IpcClient client(server.socketPath());
    Ipc::IpcMessage reply;
    QVERIFY2(client.sendRequest({Ipc::kProtocolVersion, 3, QStringLiteral("status.get"), {}}, &reply, &error), qPrintable(error));
    QVERIFY(reply.ok);
    QCOMPARE(reply.data.value(QStringLiteral("cmd")).toString(), QStringLiteral("status.get"));
}

void TestIpc::streamingClientLimitAndExactRelease()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SingleInstance server(dir.filePath(QStringLiteral("run")));
    QString error;
    QVERIFY2(server.acquire(&error), qPrintable(error));

    QList<QLocalSocket *> openStreams;
    server.setStreamHandler([&](QLocalSocket *socket, const Ipc::IpcRequest &req, QString *) {
        if (req.cmd != QStringLiteral("hold")) {
            return false;
        }
        openStreams.append(socket);
        QObject::connect(socket, &QLocalSocket::disconnected, socket, [&openStreams, socket] {
            openStreams.removeAll(socket);
            socket->deleteLater();
        });
        socket->write(Ipc::encodeIpcEvent(req.id, QStringLiteral("ready")));
        socket->flush();
        return true;
    });

    std::vector<std::unique_ptr<Ipc::IpcClient>> clients;
    for (int i = 0; i < Ipc::kMaxConcurrentClients; ++i) {
        auto c = std::make_unique<Ipc::IpcClient>(server.socketPath());
        QSignalSpy events(c.get(), &Ipc::IpcClient::eventReceived);
        QVERIFY2(c->connectAndSend({Ipc::kProtocolVersion, i + 1, QStringLiteral("hold"), {}},
                                   2000, &error),
                 qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(events.count(), 1, 2000);
        clients.push_back(std::move(c));
    }
    QCOMPARE(openStreams.size(), Ipc::kMaxConcurrentClients);

    // 33rd client must be rejected while all 32 streaming connections are active.
    {
        QLocalSocket extra;
        extra.connectToServer(server.socketPath());
        QTRY_VERIFY_WITH_TIMEOUT(
            extra.state() == QLocalSocket::UnconnectedState, 2000);
        QCOMPARE(openStreams.size(), Ipc::kMaxConcurrentClients);
    }

    // Closing one stream frees exactly one slot.
    clients.front()->closeGracefully();
    clients.erase(clients.begin());
    QTRY_COMPARE_WITH_TIMEOUT(openStreams.size(), Ipc::kMaxConcurrentClients - 1, 2000);

    auto replacement = std::make_unique<Ipc::IpcClient>(server.socketPath());
    QSignalSpy repEvents(replacement.get(), &Ipc::IpcClient::eventReceived);
    QVERIFY2(replacement->connectAndSend({Ipc::kProtocolVersion, 100, QStringLiteral("hold"), {}},
                                         2000, &error),
             qPrintable(error));
    QTRY_COMPARE_WITH_TIMEOUT(repEvents.count(), 1, 2000);
    QCOMPARE(openStreams.size(), Ipc::kMaxConcurrentClients);
    clients.push_back(std::move(replacement));

    // Close all 32 and verify a fresh batch of 32 works (no underflow/double-decrement).
    for (auto &c : clients) {
        c->closeGracefully();
    }
    clients.clear();
    QTRY_COMPARE_WITH_TIMEOUT(openStreams.size(), 0, 2000);

    for (int i = 0; i < Ipc::kMaxConcurrentClients; ++i) {
        auto c = std::make_unique<Ipc::IpcClient>(server.socketPath());
        QSignalSpy events(c.get(), &Ipc::IpcClient::eventReceived);
        QVERIFY2(c->connectAndSend({Ipc::kProtocolVersion, 200 + i, QStringLiteral("hold"), {}},
                                   2000, &error),
                 qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(events.count(), 1, 2000);
        clients.push_back(std::move(c));
    }
    for (auto &c : clients) {
        c->closeGracefully();
    }
    QTRY_COMPARE_WITH_TIMEOUT(openStreams.size(), 0, 2000);
}

void TestIpc::oversizedStatusAllowedButMutationBounded()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SingleInstance server(dir.filePath(QStringLiteral("run")));
    QString error;
    QVERIFY2(server.acquire(&error), qPrintable(error));

    const QString big(90 * 1024, QLatin1Char('x'));
    server.setJsonHandler([&](const Ipc::IpcRequest &, QJsonObject *data,
                              QString *, QString *, int *) {
        *data = {{QStringLiteral("blob"), big}};
        return true;
    });

    Ipc::IpcClient statusClient(server.socketPath());
    statusClient.setMaxLineBytes(Ipc::kMaxCliStatusResponseBytes);
    Ipc::IpcMessage reply;
    QVERIFY2(statusClient.sendRequest(
                 {Ipc::kProtocolVersion, 1, QStringLiteral("status.get"), {}}, &reply, &error),
             qPrintable(error));
    QVERIFY(reply.ok);
    QCOMPARE(reply.data.value(QStringLiteral("blob")).toString().size(), big.size());

    Ipc::IpcClient mutClient(server.socketPath());
    QVERIFY2(mutClient.sendRequest(
                 {Ipc::kProtocolVersion, 2, QStringLiteral("config.set"), {}}, &reply, &error),
             qPrintable(error));
    QVERIFY(!reply.ok);
    QVERIFY(reply.error.contains(QStringLiteral("size limit")));
}

void TestIpc::clientSelfDeleteInSignalIsSafe()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SingleInstance server(dir.filePath(QStringLiteral("run")));
    QString error;
    QVERIFY2(server.acquire(&error), qPrintable(error));

    server.setStreamHandler([](QLocalSocket *socket, const Ipc::IpcRequest &req, QString *) {
        QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        if (req.cmd == QStringLiteral("reply")) {
            socket->write(Ipc::encodeIpcReply(req.id, true, 0, {}, QStringLiteral("ok")));
            socket->flush();
            socket->disconnectFromServer();
            return true;
        }
        if (req.cmd == QStringLiteral("bad")) {
            socket->write("{not-json}\n");
            socket->flush();
            socket->disconnectFromServer();
            return true;
        }
        socket->abort();
        return true;
    });

    for (const QString &cmd : {QStringLiteral("reply"), QStringLiteral("bad"),
                               QStringLiteral("drop")}) {
        auto *client = new Ipc::IpcClient(server.socketPath());
        bool done = false;
        auto finish = [&] {
            if (done) {
                return;
            }
            done = true;
            // Synchronous delete inside signal handler (previously UAF in handleReadyRead/disconnected).
            delete client;
        };
        QObject::connect(client, &Ipc::IpcClient::replyReceived, this, finish);
        QObject::connect(client, &Ipc::IpcClient::protocolError, this, finish);
        QObject::connect(client, &Ipc::IpcClient::disconnected, this, finish);
        QVERIFY2(client->connectAndSend({Ipc::kProtocolVersion, 1, cmd, {}}, 2000, &error),
                 qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(done, 2000);
    }
    // Let deferred socket cleanup timers run before exiting the test.
    QTest::qWait(30);
}

QTEST_GUILESS_MAIN(TestIpc)
#include "test_ipc.moc"
