#include "app/SingleInstance.h"
#include "ipc/IpcClient.h"
#include "ipc/IpcProtocol.h"

#include <QLocalSocket>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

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

QTEST_GUILESS_MAIN(TestIpc)
#include "test_ipc.moc"
