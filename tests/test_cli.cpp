#include "config/ConfigStore.h"
#include "ipc/IpcProtocol.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <memory>
#include <vector>

class TestCli : public QObject
{
    Q_OBJECT

private:
    static QProcessEnvironment isolatedEnv(const QTemporaryDir &dir)
    {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("HOME"), dir.path());
        env.insert(QStringLiteral("XDG_CONFIG_HOME"), dir.filePath(QStringLiteral("config")));
        env.insert(QStringLiteral("XDG_DATA_HOME"), dir.filePath(QStringLiteral("data")));
        env.insert(QStringLiteral("XDG_CACHE_HOME"), dir.filePath(QStringLiteral("cache")));
        const QString runDir = dir.filePath(QStringLiteral("run"));
        QDir().mkpath(runDir);
        QFile::setPermissions(runDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        env.insert(QStringLiteral("XDG_RUNTIME_DIR"), runDir);
        env.insert(QStringLiteral("DBUS_SYSTEM_BUS_ADDRESS"),
                   QStringLiteral("unix:path=%1").arg(dir.filePath(QStringLiteral("no-sysbus"))));
        env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
        return env;
    }

    static QByteArray runCli(const QProcessEnvironment &env, const QStringList &args,
                             int *exitCode, QByteArray *stderrOut = nullptr)
    {
        QProcess proc;
        proc.setProcessEnvironment(env);
        const QString bin = QCoreApplication::applicationDirPath() + QStringLiteral("/../khat");
        proc.start(bin, args);
        if (!proc.waitForFinished(8000)) {
            proc.kill();
            *exitCode = -1;
            return {};
        }
        *exitCode = proc.exitCode();
        if (stderrOut) {
            *stderrOut = proc.readAllStandardError();
        }
        return proc.readAllStandardOutput();
    }

private slots:
    void readOnlyCommandsDoNotStartDaemon()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto env = isolatedEnv(dir);
        const QString sock = Ipc::instanceSocketPath(dir.filePath(QStringLiteral("run/khat")));

        int rc = -1;
        QByteArray out = runCli(env, {QStringLiteral("version"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        const auto ver = QJsonDocument::fromJson(out).object();
        QCOMPARE(ver.value(QStringLiteral("protocolVersion")).toInt(), Ipc::kProtocolVersion);

        out = runCli(env, {QStringLiteral("status"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        QCOMPARE(QJsonDocument::fromJson(out).object().value(QStringLiteral("daemonRunning")).toBool(),
                 false);
        QVERIFY(!QFileInfo::exists(sock));

        out = runCli(env, {QStringLiteral("account"), QStringLiteral("list"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(!QFileInfo::exists(sock));

        out = runCli(env, {QStringLiteral("privacy"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(QJsonDocument::fromJson(out).object().value(QStringLiteral("privacyUrl"))
                    .toString().contains(QStringLiteral("privacy.html")));

        out = runCli(env, {QStringLiteral("config"), QStringLiteral("validate"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(QJsonDocument::fromJson(out).object().value(QStringLiteral("valid")).toBool());
        QVERIFY(!QFileInfo::exists(sock));
    }

    void offlineConfigAndAccountMutations()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto env = isolatedEnv(dir);
        const QString cfgPath = dir.filePath(QStringLiteral("config/khat/config.json"));
        ConfigStore store(cfgPath);
        AppConfig cfg = defaultAppConfig();
        cfg.accounts.append(AccountConfig{
            QStringLiteral("acc-1"), QStringLiteral("user@example.com"),
            QStringLiteral("User"), true, QString(), QString()});
        QString err;
        QVERIFY2(store.save(cfg, &err), qPrintable(err));

        int rc = -1;
        runCli(env, {QStringLiteral("notify"), QStringLiteral("interval"), QStringLiteral("45")}, &rc);
        QCOMPARE(rc, 0);
        runCli(env, {QStringLiteral("notify"), QStringLiteral("preview"), QStringLiteral("off")}, &rc);
        QCOMPARE(rc, 0);
        const QByteArray defaultPriority = runCli(
            env, {QStringLiteral("config"), QStringLiteral("get"),
                  QStringLiteral("notifications.priority_alerts")}, &rc);
        QCOMPARE(rc, 0);
        QCOMPARE(defaultPriority.trimmed(), QByteArrayLiteral("false"));
        runCli(env, {QStringLiteral("notify"), QStringLiteral("priority"), QStringLiteral("on")}, &rc);
        QCOMPARE(rc, 0);
        runCli(env, {QStringLiteral("config"), QStringLiteral("set"),
                     QStringLiteral("run_in_background"), QStringLiteral("false")}, &rc);
        QCOMPARE(rc, 0);
        runCli(env, {QStringLiteral("account"), QStringLiteral("disable"),
                     QStringLiteral("user@example.com")}, &rc);
        QCOMPARE(rc, 0);
        runCli(env, {QStringLiteral("account"), QStringLiteral("rename"),
                     QStringLiteral("acc-1"), QStringLiteral("Primary")}, &rc);
        QCOMPARE(rc, 0);
        runCli(env, {QStringLiteral("account"), QStringLiteral("pubsub"), QStringLiteral("set"),
                     QStringLiteral("acc-1"), QStringLiteral("--topic"),
                     QStringLiteral("projects/my-khat-proj/topics/inbox-a")}, &rc);
        QCOMPARE(rc, 0);

        // Reload and verify none of the partial updates clobbered each other.
        ConfigStore reloaded(cfgPath);
        QVERIFY2(reloaded.load(&err), qPrintable(err));
        QCOMPARE(reloaded.config().notifications.pollIntervalMinutes, 45);
        QCOMPARE(reloaded.config().notifications.showPreview, false);
        QCOMPARE(reloaded.config().notifications.priorityAlerts, true);
        QCOMPARE(reloaded.config().runInBackground, false);
        QCOMPARE(reloaded.config().accounts.first().enabled, false);
        QCOMPARE(reloaded.config().accounts.first().displayName, QStringLiteral("Primary"));
        QCOMPARE(reloaded.config().accounts.first().pubsubTopic,
                 QStringLiteral("projects/my-khat-proj/topics/inbox-a"));

        // Clear pubsub and verify.
        runCli(env, {QStringLiteral("account"), QStringLiteral("pubsub"), QStringLiteral("clear"),
                     QStringLiteral("acc-1")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY2(reloaded.load(&err), qPrintable(err));
        QVERIFY(reloaded.config().accounts.first().pubsubTopic.isEmpty());

        // Non-interactive account remove without --yes exits 2 (Usage).
        QByteArray errOut;
        runCli(env, {QStringLiteral("account"), QStringLiteral("remove"), QStringLiteral("acc-1")},
               &rc, &errOut);
        QCOMPARE(rc, static_cast<int>(Ipc::ExitCode::Usage));

        // Invalid interval exits 2.
        runCli(env, {QStringLiteral("notify"), QStringLiteral("interval"), QStringLiteral("1")}, &rc);
        QCOMPARE(rc, static_cast<int>(Ipc::ExitCode::Usage));

        // Mutually exclusive legacy flags exit 2.
        runCli(env, {QStringLiteral("--settings"), QStringLiteral("--exit")}, &rc);
        QCOMPARE(rc, static_cast<int>(Ipc::ExitCode::Usage));
    }

    void liveDaemonRoundTrip()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto env = isolatedEnv(dir);
        const QString daemonBin = QCoreApplication::applicationDirPath() + QStringLiteral("/../khatd");
        QVERIFY(QFileInfo::exists(daemonBin));

        QProcess daemon;
        daemon.setProcessEnvironment(env);
        daemon.start(daemonBin, {QStringLiteral("--foreground")});
        QVERIFY(daemon.waitForStarted());
        const QString sock = Ipc::instanceSocketPath(dir.filePath(QStringLiteral("run/khat")));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(sock), 4000);

        int rc = -1;
        QByteArray out = runCli(env, {QStringLiteral("status"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        const QJsonObject st = QJsonDocument::fromJson(out).object();
        QCOMPARE(st.value(QStringLiteral("daemonRunning")).toBool(), true);
        QCOMPARE(st.value(QStringLiteral("paused")).toBool(), false);

        runCli(env, {QStringLiteral("service"), QStringLiteral("pause"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        out = runCli(env, {QStringLiteral("check"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, static_cast<int>(Ipc::ExitCode::Busy));

        runCli(env, {QStringLiteral("service"), QStringLiteral("resume"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        out = runCli(env, {QStringLiteral("oauth"), QStringLiteral("status"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(QJsonDocument::fromJson(out).object().value(QStringLiteral("client"))
                    .toObject().value(QStringLiteral("valid")).toBool());

        runCli(env, {QStringLiteral("notify"), QStringLiteral("interval"), QStringLiteral("30"),
                     QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        out = runCli(env, {QStringLiteral("config"), QStringLiteral("get"),
                           QStringLiteral("notifications.poll_interval_minutes")}, &rc);
        QCOMPARE(rc, 0);
        QCOMPARE(out.trimmed(), QByteArray("30"));

        runCli(env, {QStringLiteral("--exit")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(daemon.waitForFinished(5000));
    }

    void guiUnavailableReturnsExit8()
    {
#if KHAT_HAS_GUI == 0
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto env = isolatedEnv(dir);
        int rc = -1;
        QByteArray out = runCli(env, {}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(out.contains("CLI-only"));
        runCli(env, {QStringLiteral("--settings")}, &rc);
        QCOMPARE(rc, static_cast<int>(Ipc::ExitCode::NotInstalled));
        runCli(env, {QStringLiteral("settings"), QStringLiteral("open")}, &rc);
        QCOMPARE(rc, static_cast<int>(Ipc::ExitCode::NotInstalled));
#else
        QSKIP("GUI is enabled in this build.");
#endif
    }

    void concurrentOfflineMutationsPreserveAllUpdates()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto env = isolatedEnv(dir);
        const QString cfgPath = dir.filePath(QStringLiteral("config/khat/config.json"));
        ConfigStore store(cfgPath);
        AppConfig cfg = defaultAppConfig();
        cfg.accounts.append(AccountConfig{
            QStringLiteral("acc-1"), QStringLiteral("user@example.com"),
            QStringLiteral("Initial"), true, QString(), QString()});
        QString err;
        QVERIFY2(store.save(cfg, &err), qPrintable(err));

        const QString bin = QCoreApplication::applicationDirPath() + QStringLiteral("/../khat");
        const QList<QStringList> commands{
            {QStringLiteral("notify"), QStringLiteral("interval"), QStringLiteral("37")},
            {QStringLiteral("notify"), QStringLiteral("preview"), QStringLiteral("off")},
            {QStringLiteral("notify"), QStringLiteral("updates"), QStringLiteral("off")},
            {QStringLiteral("notify"), QStringLiteral("priority"), QStringLiteral("on")},
            {QStringLiteral("notify"), QStringLiteral("disable")},
            {QStringLiteral("config"), QStringLiteral("set"),
             QStringLiteral("run_in_background"), QStringLiteral("false")},
            {QStringLiteral("account"), QStringLiteral("disable"), QStringLiteral("acc-1")},
            {QStringLiteral("account"), QStringLiteral("rename"),
             QStringLiteral("acc-1"), QStringLiteral("Renamed Concurrent")},
            {QStringLiteral("account"), QStringLiteral("pubsub"), QStringLiteral("set"),
             QStringLiteral("acc-1"), QStringLiteral("--topic"),
             QStringLiteral("projects/my-khat-proj/topics/conc")},
        };

        std::vector<std::unique_ptr<QProcess>> procs;
        for (const auto &cmd : commands) {
            auto p = std::make_unique<QProcess>();
            p->setProcessEnvironment(env);
            p->start(bin, cmd);
            procs.push_back(std::move(p));
        }
        for (auto &p : procs) {
            QVERIFY(p->waitForFinished(10000));
            QCOMPARE(p->exitCode(), 0);
        }

        ConfigStore reloaded(cfgPath);
        QVERIFY2(reloaded.load(&err), qPrintable(err));
        QCOMPARE(reloaded.config().notifications.pollIntervalMinutes, 37);
        QCOMPARE(reloaded.config().notifications.showPreview, false);
        QCOMPARE(reloaded.config().notifications.includeUpdates, false);
        QCOMPARE(reloaded.config().notifications.priorityAlerts, true);
        QCOMPARE(reloaded.config().notifications.enabled, false);
        QCOMPARE(reloaded.config().runInBackground, false);
        QCOMPARE(reloaded.config().accounts.first().enabled, false);
        QCOMPARE(reloaded.config().accounts.first().displayName,
                 QStringLiteral("Renamed Concurrent"));
        QCOMPARE(reloaded.config().accounts.first().pubsubTopic,
                 QStringLiteral("projects/my-khat-proj/topics/conc"));
    }

    void noOpenJsonEmitsUrlEventImmediately()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto env = isolatedEnv(dir);
        const QString khatRun = dir.filePath(QStringLiteral("run/khat"));
        QDir().mkpath(khatRun);
        QFile::setPermissions(khatRun, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString sock = Ipc::instanceSocketPath(khatRun);

        QLocalServer server;
        QVERIFY(server.listen(sock));
        bool sawRequest = false;
        QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
            while (auto *s = server.nextPendingConnection()) {
                QObject::connect(s, &QLocalSocket::readyRead, s, [s, &sawRequest] {
                    const QByteArray data = s->readAll();
                    if (!data.contains("account.add")) {
                        return;
                    }
                    sawRequest = true;
                    s->write(Ipc::encodeIpcEvent(
                        1, QStringLiteral("url"),
                        {{QStringLiteral("url"),
                          QStringLiteral("https://accounts.google.com/o/oauth2/auth?test=1")}}));
                    s->flush();
                    QTimer::singleShot(150, s, [s] {
                        s->write(Ipc::encodeIpcReply(
                            1, false, static_cast<int>(Ipc::ExitCode::AuthRequired), {}, {},
                            QStringLiteral("simulated failure")));
                        s->flush();
                        s->disconnectFromServer();
                    });
                });
            }
        });

        QProcess proc;
        proc.setProcessEnvironment(env);
        const QString bin = QCoreApplication::applicationDirPath() + QStringLiteral("/../khat");
        proc.start(bin, {QStringLiteral("account"), QStringLiteral("add"),
                         QStringLiteral("--no-open"), QStringLiteral("--json")});
        QVERIFY(proc.waitForStarted());
        QByteArray out;
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 5000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            out.append(proc.readAllStandardOutput());
            if (out.contains('\n')) {
                break;
            }
            if (proc.state() == QProcess::NotRunning) {
                break;
            }
        }
        QVERIFY(sawRequest);
        const QByteArray firstLine = out.split('\n').first();
        const QJsonObject evt = QJsonDocument::fromJson(firstLine).object();
        QCOMPARE(evt.value(QStringLiteral("event")).toString(), QStringLiteral("url"));
        QVERIFY(evt.value(QStringLiteral("url")).toString().contains(QStringLiteral("accounts.google.com")));
        QTRY_VERIFY_WITH_TIMEOUT(proc.state() == QProcess::NotRunning, 5000);
        QCOMPARE(proc.exitCode(), static_cast<int>(Ipc::ExitCode::AuthRequired));
    }

    void streamingAccountRemoveWaitsAndPrintsWarning()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto env = isolatedEnv(dir);
        const QString khatRun = dir.filePath(QStringLiteral("run/khat"));
        QDir().mkpath(khatRun);
        QFile::setPermissions(khatRun, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString sock = Ipc::instanceSocketPath(khatRun);

        QLocalServer server;
        QVERIFY(server.listen(sock));
        bool sawWaitTrue = false;
        QObject::connect(&server, &QLocalServer::newConnection, &server, [&] {
            while (auto *s = server.nextPendingConnection()) {
                QObject::connect(s, &QLocalSocket::readyRead, s, [s, &sawWaitTrue] {
                    const QByteArray data = s->readAll();
                    if (!data.contains("account.remove")) {
                        return;
                    }
                    sawWaitTrue = data.contains("\"wait\":true");
                    QTimer::singleShot(150, s, [s] {
                        s->write(Ipc::encodeIpcReply(
                            1, true, 0,
                            {{QStringLiteral("warning"), QStringLiteral("revocation offline")}},
                            QStringLiteral("Account removed with warning: revocation offline")));
                        s->flush();
                        s->disconnectFromServer();
                    });
                });
            }
        });

        QProcess proc;
        proc.setProcessEnvironment(env);
        const QString bin = QCoreApplication::applicationDirPath() + QStringLiteral("/../khat");
        QElapsedTimer elapsed;
        elapsed.start();
        proc.start(bin, {QStringLiteral("account"), QStringLiteral("remove"),
                         QStringLiteral("acc-1"), QStringLiteral("--yes"),
                         QStringLiteral("--json")});
        QVERIFY(proc.waitForStarted());
        QTRY_VERIFY_WITH_TIMEOUT(proc.state() == QProcess::NotRunning, 5000);
        QVERIFY(sawWaitTrue);
        QVERIFY(elapsed.elapsed() >= 120);
        QCOMPARE(proc.exitCode(), 0);
        const QJsonObject rep = QJsonDocument::fromJson(proc.readAllStandardOutput()).object();
        QCOMPARE(rep.value(QStringLiteral("warning")).toString(),
                 QStringLiteral("revocation offline"));
    }

    void oversizedConfigUpdateAndStatusSucceed()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto env = isolatedEnv(dir);
        const QString cfgPath = dir.filePath(QStringLiteral("config/khat/config.json"));
        ConfigStore store(cfgPath);
        AppConfig cfg = defaultAppConfig();
        for (int i = 0; i < 300; ++i) {
            cfg.accounts.append(AccountConfig{
                QStringLiteral("acc-%1").arg(i, 4, 10, QLatin1Char('0')),
                QStringLiteral("user%1@example.com").arg(i),
                QString(180, QLatin1Char('D')),
                true,
                QStringLiteral("projects/my-khat-proj/topics/topic-%1").arg(i),
                QStringLiteral("projects/my-khat-proj/subscriptions/sub-%1").arg(i)});
        }
        QString err;
        QVERIFY2(store.save(cfg, &err), qPrintable(err));
        QVERIFY(QFileInfo(cfgPath).size() > 70 * 1024);

        const QString daemonBin = QCoreApplication::applicationDirPath() + QStringLiteral("/../khatd");
        QProcess daemon;
        daemon.setProcessEnvironment(env);
        daemon.start(daemonBin, {QStringLiteral("--foreground")});
        QVERIFY(daemon.waitForStarted());
        const QString sock = Ipc::instanceSocketPath(dir.filePath(QStringLiteral("run/khat")));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(sock), 4000);

        int rc = -1;
        QByteArray out = runCli(env, {QStringLiteral("notify"), QStringLiteral("interval"),
                                      QStringLiteral("25"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(QJsonDocument::fromJson(out).object().value(QStringLiteral("ok")).toBool());

        out = runCli(env, {QStringLiteral("account"), QStringLiteral("rename"),
                           QStringLiteral("acc-0000"), QStringLiteral("Updated"),
                           QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(QJsonDocument::fromJson(out).object().value(QStringLiteral("ok")).toBool());

        out = runCli(env, {QStringLiteral("status"), QStringLiteral("--json")}, &rc);
        QCOMPARE(rc, 0);
        QVERIFY(out.size() > 64 * 1024);
        QCOMPARE(QJsonDocument::fromJson(out).object().value(QStringLiteral("config"))
                     .toObject().value(QStringLiteral("notifications"))
                     .toObject().value(QStringLiteral("poll_interval_minutes")).toInt(),
                 25);

        runCli(env, {QStringLiteral("--exit")}, &rc);
        QVERIFY(daemon.waitForFinished(5000));
    }

    void stopOnlyAffectsCurrentRuntime()
    {
        QTemporaryDir first;
        QTemporaryDir second;
        QVERIFY(first.isValid() && second.isValid());
        const auto envA = isolatedEnv(first);
        const auto envB = isolatedEnv(second);
        const QString bin = QCoreApplication::applicationDirPath() + QStringLiteral("/../khatd");
        QProcess a, b;
        a.setProcessEnvironment(envA);
        b.setProcessEnvironment(envB);
        a.start(bin, {QStringLiteral("--foreground")});
        b.start(bin, {QStringLiteral("--foreground")});
        QVERIFY(a.waitForStarted() && b.waitForStarted());
        const QString sockA = Ipc::instanceSocketPath(first.filePath("run/khat"));
        const QString sockB = Ipc::instanceSocketPath(second.filePath("run/khat"));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(sockA) && QFileInfo::exists(sockB), 5000);
        int rc = -1;
        runCli(envA, {"--exit"}, &rc);
        QCOMPARE(rc, 0);
        QTRY_COMPARE(a.state(), QProcess::NotRunning);
        QVERIFY(QFileInfo::exists(sockB));
        const auto status = QJsonDocument::fromJson(runCli(envB, {"status", "--json"}, &rc));
        QCOMPARE(rc, 0);
        QVERIFY(status.object().value("daemonRunning").toBool());
        runCli(envB, {"--exit"}, &rc);
        QCOMPARE(rc, 0);
        QTRY_COMPARE(b.state(), QProcess::NotRunning);
    }

    void foreignServiceRefusesStopRestartAndAutostart()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto env = isolatedEnv(dir);
        const auto fake = dir.filePath("systemctl");
        QFile f(fake);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("#!/bin/sh\n"
                "if [ \"$2\" != show ]; then touch \"$HOME/changed\"; exit 1; fi\n"
                "echo LoadState=loaded\necho ActiveState=active\n"
                "echo \"FragmentPath=$UNIT\"\n"
                "echo 'ExecStart={ path=/other/khatd ; argv[]=/other/khatd ; }'\n");
        f.close();
        QVERIFY(QFile::setPermissions(fake, QFile::ReadOwner | QFile::ExeOwner));
        env.insert("PATH", dir.path() + ":/usr/bin:/bin");
        env.insert("UNIT", QDir::cleanPath(QCoreApplication::applicationDirPath()
                                           + "/../../../share/systemd/user/khat.service"));
        int rc = -1;
        for (const auto &args : {QStringList{"service", "stop"},
                                 QStringList{"service", "restart"},
                                 QStringList{"service", "autostart", "disable"}}) {
            runCli(env, args, &rc);
            QCOMPARE(rc, static_cast<int>(Ipc::ExitCode::Busy));
        }
        QVERIFY(!QFileInfo::exists(dir.filePath("changed")));
    }

    void statusDoesNotBlockOnSlowSystemctl()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        auto env = isolatedEnv(dir);
        const QString binDir = dir.filePath(QStringLiteral("fakebin"));
        QDir().mkpath(binDir);
        const QString fakeCtl = binDir + QStringLiteral("/systemctl");
        QFile f(fakeCtl);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("#!/bin/sh\nsleep 2\n"
                "printf 'LoadState=loaded\\nActiveState=active\\nUnitFileState=disabled\\n"
                "FragmentPath=/tmp/other.service\\nExecStart={ path=/tmp/other ; }\\n'\n");
        f.close();
        QVERIFY(QFile::setPermissions(fakeCtl, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        env.insert(QStringLiteral("PATH"), binDir + QStringLiteral(":/usr/bin:/bin"));

        const QString daemonBin = QCoreApplication::applicationDirPath() + QStringLiteral("/../khatd");
        QProcess daemon;
        daemon.setProcessEnvironment(env);
        daemon.start(daemonBin, {QStringLiteral("--foreground")});
        QVERIFY(daemon.waitForStarted());
        const QString sock = Ipc::instanceSocketPath(dir.filePath(QStringLiteral("run/khat")));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(sock), 4000);

        QElapsedTimer elapsed;
        elapsed.start();
        int rc = -1;
        QByteArray out = runCli(env, {QStringLiteral("status"), QStringLiteral("--json")}, &rc);
        const qint64 ms = elapsed.elapsed();
        QCOMPARE(rc, 0);
        QVERIFY(QJsonDocument::fromJson(out).object().value(QStringLiteral("daemonRunning")).toBool());
        QVERIFY2(ms < 750, qPrintable(QStringLiteral("status blocked %1 ms").arg(ms)));

        runCli(env, {QStringLiteral("--exit")}, &rc);
        QVERIFY(daemon.waitForFinished(5000));
    }
};

QTEST_GUILESS_MAIN(TestCli)
#include "test_cli.moc"
