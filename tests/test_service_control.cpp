#include "ipc/ServiceControl.h"

#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

class TestServiceControl : public QObject
{
    Q_OBJECT

private slots:
    void missingSystemctlReportsUnavailable();
    void parsesStatusAndTogglesViaFakeSystemctl();
    void verifiesUnitExecutableOwnership();
    void statusAsyncAndSetEnabledAsyncDoNotBlock();
};

void TestServiceControl::missingSystemctlReportsUnavailable()
{
    ServiceControl control(QStringLiteral("/nonexistent/systemctl"));
    QVERIFY(!control.isAvailable());
    const ServiceStatus st = control.status();
    QVERIFY(!st.systemdAvailable);
    QVERIFY(!st.error.isEmpty());
    QString err;
    QVERIFY(!control.enable(&err));
    QVERIFY(!err.isEmpty());
}

void TestServiceControl::parsesStatusAndTogglesViaFakeSystemctl()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString logFile = dir.filePath(QStringLiteral("calls.log"));
    const QString stateFile = dir.filePath(QStringLiteral("enabled"));
    const QString fake = dir.filePath(QStringLiteral("systemctl"));
    QFile script(fake);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write(QStringLiteral(
                     "#!/bin/sh\n"
                     "printf '%s\\n' \"$*\" >> '%1'\n"
                     "case \"$2\" in\n"
                     "  show)\n"
                     "    enabled=disabled\n"
                     "    [ -f '%2' ] && enabled=enabled\n"
                     "    printf 'LoadState=loaded\\nActiveState=active\\nUnitFileState=%s\\n"
                     "FragmentPath=/tmp/khat.service\\nExecStart={ path=/opt/khat/libexec/khat/khatd ; }\\n' \"$enabled\"\n"
                     "    ;;\n"
                     "  enable) touch '%2' ;;\n"
                     "  disable) rm -f '%2' ;;\n"
                     "  daemon-reload|start|stop|restart|try-restart) ;;\n"
                     "  *) exit 1 ;;\n"
                     "esac\n")
                     .arg(logFile, stateFile)
                     .toUtf8());
    script.close();
    QVERIFY(QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    ServiceControl control(fake);
    QVERIFY(control.isAvailable());
    ServiceStatus st = control.status();
    QVERIFY(st.systemdAvailable);
    QVERIFY(st.unitInstalled);
    QVERIFY(st.active);
    QVERIFY(!st.enabled);

    QString err;
    QVERIFY2(control.enable(&err), qPrintable(err));
    st = control.status();
    QVERIFY(st.enabled);
    QVERIFY(control.unitMatchesExecutable(st, QStringLiteral("/opt/khat/libexec/khat/khatd")));
    QVERIFY(!control.unitMatchesExecutable(st, QStringLiteral("/other/libexec/khat/khatd")));

    QVERIFY2(control.disable(&err), qPrintable(err));
    QVERIFY(!control.status().enabled);
}

void TestServiceControl::verifiesUnitExecutableOwnership()
{
    ServiceStatus st;
    st.unitInstalled = true;
    st.fragmentPath = QStringLiteral("/home/test/.local/share/systemd/user/khat.service");
    st.execStart = QStringLiteral(
        "{ path=/home/test/.local/libexec/khat/khatd ; argv[]=/home/test/.local/libexec/khat/khatd --foreground ; }");
    ServiceControl control(QStringLiteral("/nonexistent/systemctl"));
    QVERIFY(control.unitMatchesExecutable(st, QStringLiteral("/home/test/.local/libexec/khat/khatd")));
    QVERIFY(!control.unitMatchesExecutable(st, QStringLiteral("/tmp/other/libexec/khat/khatd")));
    // Reject substring spoof paths.
    QVERIFY(!control.unitMatchesExecutable(st, QStringLiteral("/home/test/.local/libexec/khat/khatd-other")));
    QVERIFY(!control.unitMatchesExecutable(st, QStringLiteral("/home/test/.local/libexec/khat/khat")));
    const QString daemon = QStringLiteral("/home/test/.local/libexec/khat/khatd");
    const QString legacy = QStringLiteral("/home/test/.local/bin/khat");
    QVERIFY(control.ownsUnit(st, daemon, legacy));
    // A drop-in leaves the correct fragment in place but runs a different binary.
    st.execStart = QStringLiteral("{ path=/other/libexec/khat/khatd ; argv[]=/other/libexec/khat/khatd ; }");
    QVERIFY(!control.ownsUnit(st, daemon, legacy));
    st.execStart.clear();
    QVERIFY(!control.ownsUnit(st, daemon, legacy));
    st.execStart = legacy + QStringLiteral(" --background-other");
    QVERIFY(!control.ownsUnit(st, daemon, legacy));
    st.execStart = legacy + QStringLiteral(" --background --foreground");
    QVERIFY(control.ownsUnit(st, daemon, legacy));

    // Quoted paths with spaces, escapes, %%, and $$.
    ServiceStatus spaced;
    spaced.unitInstalled = true;
    spaced.execStart = QStringLiteral(
        "\"/opt/my khat/a%%b$$c/libexec/khat/khatd\" --foreground");
    QCOMPARE(ServiceControl::parseExecStartExecutable(spaced.execStart),
             QStringLiteral("/opt/my khat/a%b$c/libexec/khat/khatd"));
    QVERIFY(control.unitMatchesExecutable(
        spaced, QStringLiteral("/opt/my khat/a%b$c/libexec/khat/khatd")));
    spaced.execStart = QStringLiteral(
        "{ path=/opt/my\\skhat/a%%b$$c/libexec/khat/khatd ; argv[]=/opt/my\\skhat/khatd --foreground ; }");
    QVERIFY(control.unitMatchesExecutable(
        spaced, QStringLiteral("/opt/my khat/a%b$c/libexec/khat/khatd")));
}

void TestServiceControl::statusAsyncAndSetEnabledAsyncDoNotBlock()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString stateFile = dir.filePath(QStringLiteral("enabled"));
    const QString fake = dir.filePath(QStringLiteral("systemctl"));
    QFile script(fake);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write(QStringLiteral(
                     "#!/bin/sh\n"
                     "case \"$2\" in\n"
                     "  show)\n"
                     "    sleep 0.25\n"
                     "    enabled=disabled\n"
                     "    [ -f '%1' ] && enabled=enabled\n"
                     "    printf 'LoadState=loaded\\nActiveState=active\\nUnitFileState=%s\\n"
                     "FragmentPath=/opt/khat/share/systemd/user/khat.service\\n"
                     "ExecStart={ path=/opt/khat/libexec/khat/khatd ; }\\n' \"$enabled\"\n"
                     "    ;;\n"
                     "  enable) touch '%1' ;;\n"
                     "  disable) rm -f '%1' ;;\n"
                     "  daemon-reload) ;;\n"
                     "  *) exit 1 ;;\n"
                     "esac\n")
                     .arg(stateFile)
                     .toUtf8());
    script.close();
    QVERIFY(QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

    ServiceControl control(fake);
    bool tickFiredBeforeDone = false;
    bool statusDone = false;
    ServiceStatus got;
    control.statusAsync(this, [&](ServiceStatus st) {
        got = st;
        statusDone = true;
    });
    QTimer::singleShot(30, this, [&] {
        if (!statusDone) {
            tickFiredBeforeDone = true;
        }
    });
    QTRY_VERIFY_WITH_TIMEOUT(statusDone, 2000);
    QVERIFY(tickFiredBeforeDone);
    QVERIFY(got.systemdAvailable);
    QVERIFY(got.unitInstalled);
    QVERIFY(!got.enabled);

    bool enableDone = false;
    bool enableOk = false;
    control.setEnabledAsync(true, this, [&](bool ok, const QString &) {
        enableOk = ok;
        enableDone = true;
    });
    QTRY_VERIFY_WITH_TIMEOUT(enableDone, 2000);
    QVERIFY(enableOk);
    QVERIFY(control.status().enabled);
}

QTEST_GUILESS_MAIN(TestServiceControl)
#include "test_service_control.moc"
