#include "app/AppController.h"
#include "app/SingleInstance.h"
#include "app/UiSession.h"
#include "auth/AccessTokenProvider.h"
#include "ipc/IpcClient.h"
#include "ipc/IpcProtocol.h"

#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <csignal>

class TestSettingsProcess : public QObject
{
    Q_OBJECT

private:
    static QByteArray waitForLine(QLocalSocket *socket, int timeoutMs = 5000)
    {
        QByteArray buf;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            buf.append(socket->readAll());
            const int nl = buf.indexOf('\n');
            if (nl >= 0) {
                return buf.left(nl);
            }
            if (!socket->waitForReadyRead(100)
                && socket->state() != QLocalSocket::ConnectedState) {
                break;
            }
        }
        return buf;
    }

    static QLocalSocket *waitForAttachClient(QLocalServer *server, int timeoutMs = 4000)
    {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (!server->hasPendingConnections()) {
                server->waitForNewConnection(50);
                continue;
            }
            QLocalSocket *peer = server->nextPendingConnection();
            if (!peer) {
                continue;
            }
            // Skip IpcClient::isDaemonReachable()'s immediate probe disconnect.
            if (peer->waitForReadyRead(250) && peer->bytesAvailable() > 0) {
                peer->readAll();
                return peer;
            }
            peer->deleteLater();
        }
        return nullptr;
    }

private slots:
    void lifecycle()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath(QStringLiteral("state.db"));
        paths.runtimeDir = dir.filePath(QStringLiteral("run"));
        AppController controller({paths, QUrl(QStringLiteral("http://127.0.0.1:1")), false},
                                 std::make_shared<EmptyAccessTokenProvider>());
        QString error;
        QVERIFY2(controller.initialize(&error), qPrintable(error));

        SingleInstance instance(paths.runtimeDir);
        QVERIFY2(instance.acquire(&error, dir.path()), qPrintable(error));

        UiSession uiSession(instance.socketPath(), [&controller] {
            return controller.settingsSnapshot();
        });
        uiSession.setSettingsExecutable(QCoreApplication::applicationDirPath()
                                        + QStringLiteral("/khat-settings"));
        uiSession.setCommandHandler(
            [&controller](const Ipc::IpcRequest &req, QJsonObject *data,
                          QString *msg, QString *err, int *code) {
                Q_UNUSED(data)
                Q_UNUSED(msg)
                if (req.cmd == QStringLiteral("config.set")) {
                    const bool ok = controller.updateConfigPatch(
                        req.args.value(QStringLiteral("patch")).toObject(), err);
                    if (!ok && code) {
                        *code = static_cast<int>(Ipc::ExitCode::ConfigError);
                    }
                    return ok;
                }
                if (err) {
                    *err = QStringLiteral("Unknown command.");
                }
                if (code) {
                    *code = static_cast<int>(Ipc::ExitCode::Usage);
                }
                return false;
            });
        instance.setStreamHandler(
            [&uiSession](QLocalSocket *socket, const Ipc::IpcRequest &req, QString *err) {
                Q_UNUSED(err)
                if (req.cmd == QStringLiteral("ui.attach")) {
                    return uiSession.attach(socket, req);
                }
                return false;
            });

        QVERIFY(!uiSession.isRunning());
        uiSession.close();
        QVERIFY(!uiSession.isRunning());

        QVERIFY2(uiSession.open(&error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(uiSession.isAttached(), 5000);
        const qint64 first = uiSession.childProcessId();
        QVERIFY(first > 0);
        QFile comm(QStringLiteral("/proc/%1/comm").arg(first));
        QVERIFY(comm.open(QIODevice::ReadOnly));
        QCOMPARE(comm.readAll().trimmed(), QByteArray("khat-settings"));

        // Second open() raises the existing window rather than spawning a second child.
        QVERIFY(uiSession.open(&error));
        QTest::qWait(250);
        QCOMPARE(uiSession.childProcessId(), first);

        // Close followed immediately by reopen spawns a fresh child cleanly.
        uiSession.close();
        QVERIFY(uiSession.open(&error));
        QVERIFY(uiSession.open(&error));
        QTRY_VERIFY_WITH_TIMEOUT(
            uiSession.isAttached() && uiSession.childProcessId() > 0
                && uiSession.childProcessId() != first,
            5000);

        // Duplicate attach via socket reports already_open=true and exits cleanly.
        Ipc::IpcClient probe(instance.socketPath());
        Ipc::IpcMessage reply;
        QVERIFY(probe.sendRequest({Ipc::kProtocolVersion, 9, QStringLiteral("ui.attach"), {}},
                                  &reply, &error, 2000));
        QVERIFY(reply.ok);
        QVERIFY(reply.data.value(QStringLiteral("already_open")).toBool());

        // Snapshot never contains tokens.
        const auto snapshot = QJsonDocument(controller.settingsSnapshot()).toJson();
        QVERIFY(!snapshot.contains("access_token"));
        QVERIFY(!snapshot.contains("refresh_token"));

        // Invalid partial patch fails cleanly without changing stored interval.
        const auto before = controller.configStore()->config().notifications.pollIntervalMinutes;
        QString patchErr;
        QVERIFY(!controller.updateConfigPatch(
            {{QStringLiteral("notifications"),
              QJsonObject{{QStringLiteral("poll_interval_minutes"), -1}}}},
            &patchErr));
        QCOMPARE(controller.configStore()->config().notifications.pollIntervalMinutes, before);

        // SIGKILL of the GUI child leaves the daemon/session reusable.
        const qint64 victim = uiSession.childProcessId();
        QVERIFY(victim > 0);
        ::kill(static_cast<pid_t>(victim), SIGKILL);
        QTRY_VERIFY_WITH_TIMEOUT(!uiSession.isRunning(), 5000);
        QVERIFY(controller.isInitialized());

        QVERIFY2(uiSession.open(&error), qPrintable(error));
        QTRY_VERIFY_WITH_TIMEOUT(uiSession.isAttached(), 5000);
        uiSession.notifyDaemonQuitting();
        QTRY_VERIFY_WITH_TIMEOUT(!uiSession.isRunning(), 3000);
        controller.shutdown();
    }

    void helperChecksProtocol_data()
    {
        QTest::addColumn<QByteArray>("input");
        QTest::newRow("unsupported snapshot version")
            << QByteArray(
                   "{\"v\":2,\"id\":1,\"event\":\"snapshot\","
                   "\"data\":{\"version\":42,\"activate\":true,\"config\":{}}}\n");
        QTest::newRow("missing first activate")
            << QByteArray(
                   "{\"v\":2,\"id\":1,\"event\":\"snapshot\","
                   "\"data\":{\"version\":1,\"config\":{}}}\n");
        QTest::newRow("bad config")
            << QByteArray(
                   "{\"v\":2,\"id\":1,\"event\":\"snapshot\","
                   "\"data\":{\"version\":1,\"activate\":true,\"config\":false}}\n");
        QTest::newRow("malformed json")
            << QByteArray("not-json\n");
    }

    void helperChecksProtocol()
    {
        QFETCH(QByteArray, input);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sockPath = dir.filePath(QStringLiteral("fake.sock"));
        QLocalServer server;
        QVERIFY(server.listen(sockPath));

        QProcess child;
        child.start(QCoreApplication::applicationDirPath() + QStringLiteral("/khat-settings"),
                    {QStringLiteral("--socket"), sockPath});
        QVERIFY(child.waitForStarted());
        QLocalSocket *peer = waitForAttachClient(&server);
        QVERIFY(peer != nullptr);
        peer->write(Ipc::encodeIpcReply(
            1, true, 0, {{QStringLiteral("already_open"), false},
                         {QStringLiteral("activation"), 1}}));
        peer->write(input);
        peer->flush();

        QTRY_VERIFY_WITH_TIMEOUT(child.state() == QProcess::NotRunning, 5000);
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), 2);
    }

    void fragmentedSnapshotAndAlreadyOpen()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sockPath = dir.filePath(QStringLiteral("fake.sock"));
        QLocalServer server;
        QVERIFY(server.listen(sockPath));

        // 1) Fragmented snapshot followed by close event exits cleanly with 0.
        {
            QProcess child;
            child.start(QCoreApplication::applicationDirPath() + QStringLiteral("/khat-settings"),
                        {QStringLiteral("--socket"), sockPath});
            QVERIFY(child.waitForStarted());
            QLocalSocket *peer = waitForAttachClient(&server);
            QVERIFY(peer != nullptr);
            peer->write(Ipc::encodeIpcReply(
                1, true, 0, {{QStringLiteral("already_open"), false},
                             {QStringLiteral("activation"), 1}}));
            peer->write("{\"v\":2,\"id\":1,\"event\":\"snapshot\",\"data\":{\"version\":1,");
            peer->flush();
            QTest::qWait(50);
            peer->write("\"activate\":true,\"config\":{}}}\n");
            peer->flush();
            QTest::qWait(100);
            peer->write(Ipc::encodeIpcEvent(1, QStringLiteral("close")));
            peer->flush();
            QTRY_VERIFY_WITH_TIMEOUT(child.state() == QProcess::NotRunning, 5000);
            QCOMPARE(child.exitStatus(), QProcess::NormalExit);
            QCOMPARE(child.exitCode(), 0);
        }

        // 2) already_open=true exits 0 immediately without waiting for snapshot.
        {
            QProcess child;
            child.start(QCoreApplication::applicationDirPath() + QStringLiteral("/khat-settings"),
                        {QStringLiteral("--socket"), sockPath});
            QVERIFY(child.waitForStarted());
            QLocalSocket *peer = waitForAttachClient(&server);
            QVERIFY(peer != nullptr);
            peer->write(Ipc::encodeIpcReply(
                1, true, 0, {{QStringLiteral("already_open"), true}}));
            peer->flush();
            QTRY_VERIFY_WITH_TIMEOUT(child.state() == QProcess::NotRunning, 5000);
            QCOMPARE(child.exitStatus(), QProcess::NormalExit);
            QCOMPARE(child.exitCode(), 0);
        }
    }
};

QTEST_GUILESS_MAIN(TestSettingsProcess)
#include "test_settings_process.moc"
