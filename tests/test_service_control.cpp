#include "ipc/ServiceControl.h"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

class TestServiceControl : public QObject
{
    Q_OBJECT

private slots:
    void missingSystemctlReportsUnavailable();
    void parsesStatusAndTogglesViaFakeSystemctl();
    void verifiesUnitExecutableOwnership();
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
    st.execStart = QStringLiteral("{ path=/home/test/.local/libexec/khat/khatd ; argv[]=/home/test/.local/libexec/khat/khatd --foreground ; }");
    ServiceControl control(QStringLiteral("/nonexistent/systemctl"));
    QVERIFY(control.unitMatchesExecutable(st, QStringLiteral("/home/test/.local/libexec/khat/khatd")));
    QVERIFY(!control.unitMatchesExecutable(st, QStringLiteral("/tmp/other/libexec/khat/khatd")));
}

QTEST_GUILESS_MAIN(TestServiceControl)
#include "test_service_control.moc"
