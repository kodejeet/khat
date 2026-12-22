#include "app/AppController.h"
#include "app/SettingsProcess.h"
#include "auth/AccessTokenProvider.h"

#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

class TestSettingsProcess : public QObject
{
    Q_OBJECT
private slots:
    void lifecycle()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppPaths paths = AppPaths::fromConfigDir(dir.path());
        paths.stateFile = dir.filePath("state.db");
        AppController controller({paths, QUrl("http://127.0.0.1:1"), false},
                                 std::make_shared<EmptyAccessTokenProvider>());
        SettingsProcess settings(&controller);
        QVERIFY(!settings.open());
        QString error;
        QVERIFY2(controller.initialize(&error), qPrintable(error));
        QVERIFY(!settings.running());
        QVERIFY(settings.open());
        QVERIFY(settings.open());
        QTest::qWait(250);
        QVERIFY(settings.running());
        const auto snapshot = QJsonDocument(controller.settingsSnapshot()).toJson();
        QVERIFY(!snapshot.contains("access_token"));
        QVERIFY(!snapshot.contains("refresh_token"));
        const auto before = controller.configStore()->config().notifications.pollIntervalMinutes;
        controller.handleSettingsCommand({{"action", "notifications"},
            {"notifications", QJsonObject{{"poll_interval_minutes", -1}}}});
        QCOMPARE(controller.configStore()->config().notifications.pollIntervalMinutes, before);
        controller.shutdown();
        QTRY_VERIFY_WITH_TIMEOUT(!settings.running(), 3000);
    }

    void helperChecksProtocol()
    {
        QProcess child;
        child.start(QCoreApplication::applicationDirPath() + "/khat-settings", {"--pipe"});
        QVERIFY(child.waitForStarted());
        child.write("{\"version\":42}\n");
        QVERIFY(child.waitForFinished(5000));
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), 2);
    }

    void fragmentedSnapshotAndParentExit()
    {
        QProcess child;
        child.start(QCoreApplication::applicationDirPath() + "/khat-settings", {"--pipe"});
        QVERIFY(child.waitForStarted());
        child.write("{\"version\":1,\"activate\":true,");
        QVERIFY(child.waitForBytesWritten(1000));
        child.write("\"config\":{}}\n");
        child.closeWriteChannel();
        QVERIFY(child.waitForFinished(5000));
        QCOMPARE(child.exitStatus(), QProcess::NormalExit);
        QCOMPARE(child.exitCode(), 0);
    }
};

QTEST_GUILESS_MAIN(TestSettingsProcess)
#include "test_settings_process.moc"
