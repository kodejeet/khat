#include "ipc/DaemonLauncher.h"
#include "ipc/ProcessMatch.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

class TestDaemonLauncher : public QObject
{
    Q_OBJECT

private slots:
    void missingBinaryFailsCleanly();
    void readinessFailureReportsError();
    void processMatchChecksExecutablePath();
};

void TestDaemonLauncher::missingBinaryFailsCleanly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QString error;
    const auto outcome = DaemonLauncher::launchDetached(
        dir.filePath(QStringLiteral("instance.sock")),
        dir.filePath(QStringLiteral("does-not-exist")),
        nullptr, &error, 1000);
    QCOMPARE(outcome, DaemonLauncher::LaunchOutcome::Failed);
    QVERIFY(!error.isEmpty());
}

void TestDaemonLauncher::readinessFailureReportsError()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString scriptPath = dir.filePath(QStringLiteral("fake-daemon.sh"));
    QFile script(scriptPath);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\nif [ -n \"${KHAT_BACKGROUND_READINESS_FD:-}\" ]; then printf 'E' >&\"$KHAT_BACKGROUND_READINESS_FD\"; fi\nexit 1\n");
    script.close();
    QVERIFY(QFile::setPermissions(scriptPath,
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    QString error;
    const auto outcome = DaemonLauncher::launchDetached(
        dir.filePath(QStringLiteral("instance.sock")), scriptPath, nullptr, &error, 3000);
    QCOMPARE(outcome, DaemonLauncher::LaunchOutcome::Failed);
    QVERIFY(error.contains(QStringLiteral("could not start")));
}

void TestDaemonLauncher::processMatchChecksExecutablePath()
{
    const QString selfExe = ProcessMatch::executableForPid(::getpid(), true);
    QVERIFY(!selfExe.isEmpty());
    QVERIFY(ProcessMatch::pidMatchesExecutables(::getpid(), {selfExe}));
    QVERIFY(!ProcessMatch::pidMatchesExecutables(::getpid(), {QStringLiteral("/nonexistent/khatd")}));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString lockPath = dir.filePath(QStringLiteral("instance.lock"));
    QFile lock(lockPath);
    QVERIFY(lock.open(QIODevice::WriteOnly));
    lock.write(QByteArray::number(::getpid()) + "\nkhatd\nlocalhost\n");
    lock.close();
    QCOMPARE(ProcessMatch::readLockFilePid(lockPath), ::getpid());
}

QTEST_GUILESS_MAIN(TestDaemonLauncher)
#include "test_daemon_launcher.moc"
