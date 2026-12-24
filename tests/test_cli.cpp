#include "config/ConfigStore.h"
#include "ipc/IpcProtocol.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QtTest>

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
};

QTEST_GUILESS_MAIN(TestCli)
#include "test_cli.moc"
