#include "app/AppController.h"
#include "auth/AccessTokenProvider.h"
#include "ui/AccountDialogs.h"
#include "ui/SettingsWindow.h"
#include "ui/SettingsStyle.h"

#include <QDateTime>
#include <QDir>
#include <QLocale>

#include <QAction>
#include <QButtonGroup>
#include <QCheckBox>
#include <QJsonArray>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeWidget>
#include <QtTest>

class TestSettingsWindow : public QObject
{
    Q_OBJECT

private slots:
    void renderSettings();
    void switchThumbHasNoBlackRing();
    void darkNavigationAndControls();
    void repeatedSnapshotsAndRejectedEdits();
    void accountListTransitions();
    void removalDialogCancelsByDefault();
    void notificationsPersist();
    void accountSignalsAndRemoval();
    void authorizationBusyAndMessages();
    void statusReflectsSchedulerAndConnectivity();
    void closeKeepsMailCheckerRunning();
    void partialPatchesAndSystemControls();
    void accountEditDialogValidatesAndBuildsSparsePatch();
    void concurrentSnapshotUpdateDuringModalDialogs();
};

static AppControllerOptions options(const QTemporaryDir &dir)
{
    auto paths = AppPaths::fromConfigDir(dir.path());
    paths.stateFile = dir.filePath("state.db");
    return {paths, QUrl("http://127.0.0.1:1"), false};
}

static void bindWindow(SettingsWindow &window, AppController &controller)
{
    QObject::connect(&window, &SettingsWindow::commandRequested,
                     &controller, &AppController::handleSettingsCommand);
    QObject::connect(&controller, &AppController::settingsChanged, &window, [&] {
        QVERIFY(window.applySnapshot(controller.settingsSnapshot()));
    });
}

void TestSettingsWindow::switchThumbHasNoBlackRing()
{
    SettingsStyle::Switch toggle(QStringLiteral("Test switch"), nullptr);
    toggle.resize(toggle.sizeHint());
    for (bool checked : {false, true}) {
        toggle.setChecked(checked);
        const QImage image = toggle.grab().toImage();
        const qreal scale = image.devicePixelRatio();
        const int y = qRound(14 * scale);
        const int inset = qRound(2 * scale);
        const int diameter = qRound(20 * scale) - 2 * inset;
        const int left = checked ? qRound(42 * scale) - inset - diameter
                                 : qRound(4 * scale) + inset;
        const int center = left + diameter / 2;
        const QColor fill = image.pixelColor(center, y);
        QVERIFY(fill.lightness() > (checked ? 220 : 125));
        // Check the entire diameter, including the first and last pixels.
        for (int x = left; x < left + diameter; ++x) {
            const auto pixel = image.pixelColor(x, y);
            QVERIFY2(pixel.lightness() >= fill.lightness() - 65,
                     qPrintable(QStringLiteral("Unexpected dark rim at %1, %2: %3")
                                    .arg(x).arg(y).arg(pixel.name())));
        }
    }
}

void TestSettingsWindow::darkNavigationAndControls()
{
    SettingsWindow window;
    window.resize(window.minimumSize());
    auto config = defaultAppConfig();
    config.notifications.pollIntervalMinutes = kMinPollIntervalMinutes;
    QJsonObject snapshot{{"version", 1}, {"config", appConfigToJson(config)},
                         {"connection", "Online"}, {"running", true}};
    QVERIFY(window.applySnapshot(snapshot));
    auto *pages = window.findChild<QStackedWidget *>();
    auto *nav = window.findChild<QButtonGroup *>();
    auto *toggle = window.findChild<QCheckBox *>("notificationsEnabledCheck");
    auto *interval = window.findChild<QSpinBox *>("pollIntervalSpin");
    auto *decrease = window.findChild<QPushButton *>("decreaseInterval");
    auto *increase = window.findChild<QPushButton *>("increaseInterval");
    auto *check = window.findChild<QPushButton *>("checkNowButton");
    QVERIFY(pages && nav && toggle && interval && decrease && increase && check);
    QSignalSpy commands(&window, &SettingsWindow::commandRequested);
    window.show();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    QCOMPARE(pages->count(), 4);
    QCOMPARE(pages->currentIndex(), 0);
    for (int i = 0; i < pages->count(); ++i) {
        QTest::mouseClick(nav->button(i), Qt::LeftButton);
        QCOMPARE(pages->currentIndex(), i);
        const QImage image = window.grab().toImage();
        QVERIFY(image.pixelColor(2, 2).lightness() < 64);
        QVERIFY(image.pixelColor(image.width() - 3, 2).lightness() < 64);
    }
    QTest::keyClick(&window, Qt::Key_Tab, Qt::ControlModifier);
    QCOMPARE(pages->currentIndex(), 0);
    QTest::keyClick(&window, Qt::Key_Tab, Qt::ControlModifier);
    QCOMPARE(pages->currentIndex(), 1);
    QCOMPARE(window.focusWidget(), nav->button(1));
    QVERIFY(toggle->isVisible());
    QVERIFY(!toggle->accessibleName().isEmpty());
    QVERIFY(!decrease->isEnabled());
    QVERIFY(increase->isEnabled());
    QCOMPARE(commands.count(), 0);
    QTest::mouseClick(toggle, Qt::LeftButton);
    QVERIFY(!toggle->isChecked());
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "config_patch");
    QCOMPARE(commands.last().first().toJsonObject().value("patch").toObject()
                 .value("notifications").toObject().keys(),
             QStringList{QStringLiteral("enabled")});
    QTest::keyClick(toggle, Qt::Key_Space);
    QVERIFY(toggle->isChecked());
    QTest::mouseClick(increase, Qt::LeftButton);
    QCOMPARE(interval->value(), kMinPollIntervalMinutes + 1);
    QCOMPARE(commands.last().first().toJsonObject().value("patch").toObject()
                 .value("notifications").toObject().keys(),
             QStringList{QStringLiteral("poll_interval_minutes")});
    QTest::mouseClick(decrease, Qt::LeftButton);
    QCOMPARE(interval->value(), kMinPollIntervalMinutes);
    QCOMPARE(commands.count(), 4);
    config.notifications.pollIntervalMinutes = kMaxPollIntervalMinutes;
    snapshot["config"] = appConfigToJson(config);
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(!increase->isEnabled());
    QVERIFY(decrease->isEnabled());
    QCOMPARE(commands.count(), 4);

    QTest::keyClick(&window, Qt::Key_Tab, Qt::ControlModifier);
    QVERIFY(check->isVisible());
    QTest::mouseClick(check, Qt::LeftButton);
    QCOMPARE(commands.count(), 5);
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "check");
    snapshot["checking"] = true;
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(!check->isEnabled());
    QTest::keyClick(&window, Qt::Key_Backtab, Qt::ControlModifier | Qt::ShiftModifier);
    QCOMPARE(pages->currentIndex(), 1);
}

void TestSettingsWindow::repeatedSnapshotsAndRejectedEdits()
{
    SettingsWindow window;
    auto config = defaultAppConfig();
    config.accounts = {AccountConfig{"a", "a@example.com", "Alex"},
                       AccountConfig{"b", "b@example.com", "Sam"}};
    QJsonObject snapshot{{"version", 1}, {"config", appConfigToJson(config)},
                         {"running", true}, {"online", true}, {"connection", "Online"},
                         {"push", "Listening"}};
    QVERIFY(window.applySnapshot(snapshot));
    auto *card = window.findChild<QWidget *>("accountStatusCard");
    auto *check = window.findChild<QPushButton *>("accountCheckButton");
    auto *toggle = window.findChild<QCheckBox *>("runInBackgroundSwitch");
    auto *alerts = window.findChild<QCheckBox *>("notificationsEnabledCheck");
    auto *error = window.findChild<QLabel *>("settingsError");
    auto *connection = window.findChild<QLabel *>("connectionValue");
    auto *nav = window.findChild<QButtonGroup *>();
    QVERIFY(card && check && toggle && alerts && error && connection && nav);
    QCOMPARE(connection->text(), "Online");
    const int children = card->findChildren<QWidget *>().size();
    QVERIFY(children > 0);
    for (int i = 1; i <= 100; ++i) {
        snapshot["states"] = QJsonArray{QJsonObject{{"id", "a"}, {"nextDue", 1700000000 + i}}};
        QVERIFY(window.applySnapshot(snapshot));
        QCOMPARE(card->findChildren<QWidget *>().size(), children);
    }
    for (const auto &key : {"paused", "suspended", "online"}) {
        const bool available = QByteArray(key) == "online";
        snapshot[key] = !available;
        QVERIFY(window.applySnapshot(snapshot));
        QVERIFY(!check->isEnabled());
        snapshot[key] = available;
        QVERIFY(window.applySnapshot(snapshot));
        QVERIFY(check->isEnabled());
    }
    window.show();
    nav->button(3)->click();
    toggle->setChecked(false);
    alerts->setChecked(false);
    QSignalSpy commands(&window, &SettingsWindow::commandRequested);
    window.showCommandError("Write failed");
    QVERIFY(error->isVisible());
    QVERIFY(toggle->isChecked() && alerts->isChecked());
    QCOMPARE(commands.count(), 0);
    snapshot["config"] = appConfigToJson(defaultAppConfig());
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(card->findChildren<QWidget *>().isEmpty());
}

void TestSettingsWindow::accountListTransitions()
{
    SettingsWindow window;
    auto config = defaultAppConfig();
    QJsonObject snapshot{{"version", 1}, {"config", appConfigToJson(config)}};
    QVERIFY(window.applySnapshot(snapshot));
    window.show();
    auto *empty = window.findChild<QWidget *>("emptyAccounts");
    auto *tree = window.findChild<QTreeWidget *>("accountsTree");
    auto *remove = window.findChild<QPushButton *>("removeAccountButton");
    QVERIFY(empty && tree && remove);
    QVERIFY(empty->isVisible());
    QVERIFY(!tree->isVisible());
    QVERIFY(!remove->isVisible());

    config.accounts = {AccountConfig{"a", "a@example.com", "Alex", false},
                       AccountConfig{"b", "b@example.com", "Sam", true}};
    snapshot["config"] = appConfigToJson(config);
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(tree->isVisible());
    QVERIFY(!empty->isVisible());
    QVERIFY(remove->isVisible());
    QCOMPARE(tree->topLevelItem(0)->text(1), "Disabled");
    tree->setCurrentItem(tree->topLevelItem(1));
    snapshot["states"] = QJsonArray{QJsonObject{{"id", "b"}, {"error", "<b>failed</b>"}}};
    QVERIFY(window.applySnapshot(snapshot));
    QCOMPARE(tree->currentItem()->data(0, Qt::UserRole).toString(), "b");
    QVERIFY(tree->currentItem()->toolTip(1).contains("&lt;b&gt;failed&lt;/b&gt;"));

    snapshot["config"] = appConfigToJson(defaultAppConfig());
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(empty->isVisible());
    QVERIFY(!tree->isVisible());
    QVERIFY(!remove->isVisible());
}

void TestSettingsWindow::removalDialogCancelsByDefault()
{
    SettingsWindow window;
    auto config = defaultAppConfig();
    config.accounts = {AccountConfig{"a", "a@example.com", "Alex", true}};
    QVERIFY(window.applySnapshot({{"version", 1}, {"config", appConfigToJson(config)}}));
    window.show();
    QSignalSpy commands(&window, &SettingsWindow::commandRequested);
    auto *remove = window.findChild<QPushButton *>("removeAccountButton");
    QVERIFY(remove);
    bool safeDefault = false;
    QTimer::singleShot(0, &window, [&] {
        auto *box = window.findChild<QMessageBox *>();
        if (box) {
            safeDefault = box->defaultButton() == box->button(QMessageBox::Cancel)
                && box->palette().color(QPalette::Window).lightness() < 64
                && box->textFormat() == Qt::PlainText;
            box->reject();
        }
    });
    remove->click();
    QVERIFY(safeDefault);
    QCOMPARE(commands.count(), 0);
}

void TestSettingsWindow::notificationsPersist()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppController controller(options(dir), std::make_shared<EmptyAccessTokenProvider>());
    QString error;
    QVERIFY2(controller.initialize(&error), qPrintable(error));
    auto &store = *controller.configStore();
    SettingsWindow window;
    bindWindow(window, controller);
    QVERIFY(window.applySnapshot({{"version", 1}, {"config", appConfigToJson(store.config())}}));
    QCOMPARE(window.windowTitle(), QStringLiteral("khat Settings"));
    auto *enabled = window.findChild<QCheckBox *>(QStringLiteral("notificationsEnabledCheck"));
    auto *interval = window.findChild<QSpinBox *>(QStringLiteral("pollIntervalSpin"));
    auto *updates = window.findChild<QCheckBox *>(QStringLiteral("includeUpdatesCheck"));
    auto *preview = window.findChild<QCheckBox *>(QStringLiteral("showPreviewCheck"));
    auto *priority = window.findChild<QCheckBox *>(QStringLiteral("priorityAlertsCheck"));
    auto *hint = window.findChild<QLabel *>(QStringLiteral("intervalHint"));
    auto *errorLabel = window.findChild<QLabel *>(QStringLiteral("settingsError"));
    auto *nextCheck = window.findChild<QLabel *>(QStringLiteral("nextCheckValue"));
    auto *connection = window.findChild<QLabel *>(QStringLiteral("connectionValue"));
    auto *checkNow = window.findChild<QPushButton *>(QStringLiteral("checkNowButton"));
    QVERIFY(enabled);
    QVERIFY(interval);
    QVERIFY(updates);
    QVERIFY(preview);
    QVERIFY(priority);
    QVERIFY(hint);
    QVERIFY(errorLabel);
    QVERIFY(nextCheck);
    QVERIFY(connection);
    QVERIFY(checkNow);

    QCOMPARE(enabled->isChecked(), true);
    QCOMPARE(interval->value(), 10);
    QCOMPARE(interval->minimum(), 5);
    QCOMPARE(interval->maximum(), 1440);
    QCOMPARE(updates->isChecked(), true);
    QCOMPARE(preview->isChecked(), true);
    QCOMPARE(priority->isChecked(), false);
    QVERIFY(!errorLabel->isVisible());
    QCOMPARE(nextCheck->text(), QStringLiteral("Not running"));
    QCOMPARE(connection->text(), QStringLiteral("Unknown"));
    QVERIFY(!checkNow->isEnabled());

    QSignalSpy changes(&window, &SettingsWindow::commandRequested);
    controller.handleSettingsCommand({{"action", "notifications"}});
    QVERIFY(!errorLabel->isHidden());
    QCOMPARE(changes.count(), 0);
    enabled->setChecked(false);
    interval->setValue(60);
    updates->setChecked(false);
    preview->setChecked(false);
    priority->setChecked(true);

    QCOMPARE(changes.count(), 5);
    QVERIFY(errorLabel->isHidden());
    QCOMPARE(store.config().notifications.enabled, false);
    QCOMPARE(store.config().notifications.pollIntervalMinutes, 60);
    QCOMPARE(store.config().notifications.includeUpdates, false);
    QCOMPARE(store.config().notifications.showPreview, false);
    QCOMPARE(store.config().notifications.priorityAlerts, true);
    QVERIFY(hint->text().contains(QStringLiteral("1 hour")));

    ConfigStore reloaded(store.path());
    QVERIFY2(reloaded.load(&error), qPrintable(error));
    QCOMPARE(reloaded.config().notifications.enabled, false);
    QCOMPARE(reloaded.config().notifications.pollIntervalMinutes, 60);
    QCOMPARE(reloaded.config().notifications.includeUpdates, false);
    QCOMPARE(reloaded.config().notifications.showPreview, false);
    QCOMPARE(reloaded.config().notifications.priorityAlerts, true);
}

void TestSettingsWindow::accountSignalsAndRemoval()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppController controller(options(dir), std::make_shared<EmptyAccessTokenProvider>());
    QString error;
    QVERIFY2(controller.initialize(&error), qPrintable(error));
    auto &store = *controller.configStore();
    AppConfig config = defaultAppConfig();
    config.accounts = {
        AccountConfig{QStringLiteral("acct-one"), QStringLiteral("user@example.com"),
                      QStringLiteral("User One"), true},
        AccountConfig{QStringLiteral("acct-two"), QStringLiteral("other@example.com"),
                      QString(), true},
    };
    QVERIFY2(store.save(config, &error), qPrintable(error));

    auto &db = *controller.stateDatabase();
    QVERIFY2(db.ensureAccount(QStringLiteral("acct-one"), QStringLiteral("user@example.com"),
                              &error),
             qPrintable(error));
    QVERIFY2(db.applyBaseline(QStringLiteral("acct-one"), {}, 1000, &error), qPrintable(error));
    QVERIFY2(db.markSyncSuccess(QStringLiteral("acct-one"), 1700000000, &error),
             qPrintable(error));
    QVERIFY2(db.ensureAccount(QStringLiteral("acct-two"), QStringLiteral("other@example.com"),
                              &error),
             qPrintable(error));

    SettingsWindow window;
    bindWindow(window, controller);
    QVERIFY(window.applySnapshot(controller.settingsSnapshot()));
    auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("accountsTree"));
    auto *add = window.findChild<QPushButton *>(QStringLiteral("addAccountButton"));
    auto *reauth = window.findChild<QPushButton *>(QStringLiteral("reauthorizeButton"));
    auto *remove = window.findChild<QPushButton *>(QStringLiteral("removeAccountButton"));
    auto *privacy = window.findChild<QLabel *>(QStringLiteral("privacyNotice"));
    QVERIFY(tree);
    QVERIFY(add);
    QVERIFY(reauth);
    QVERIFY(remove);
    QVERIFY(privacy);
    QVERIFY(privacy->text().contains(
        QStringLiteral("https://kodejeet.github.io/khat/privacy.html")));
    QVERIFY(privacy->text().contains(QStringLiteral("read-only")));
    QCOMPARE(privacy->openExternalLinks(), false);

    QCOMPARE(tree->topLevelItemCount(), 2);
    QCOMPARE(tree->topLevelItem(0)->data(0, Qt::UserRole).toString(),
             QStringLiteral("acct-one"));
    QVERIFY(tree->topLevelItem(0)->text(1).startsWith(QStringLiteral("Synced")));
    QCOMPARE(tree->topLevelItem(1)->data(0, Qt::UserRole).toString(),
             QStringLiteral("acct-two"));
    QCOMPARE(tree->topLevelItem(1)->text(1), QStringLiteral("Not synced yet"));
    QVERIFY(reauth->isEnabled());
    QVERIFY(remove->isEnabled());

    QSignalSpy addSpy(&controller, &AppController::addAccountRequested);
    QSignalSpy reauthSpy(&controller, &AppController::reauthorizeAccountRequested);
    QSignalSpy removedSpy(&controller, &AppController::accountRemoved);
    const QPersistentModelIndex firstRow(tree->currentIndex());
    auto status = controller.settingsSnapshot();
    status.insert("checking", true);
    QVERIFY(window.applySnapshot(status));
    QVERIFY(firstRow.isValid());

    QVERIFY(add->isEnabled());
    add->click();
    QCOMPARE(addSpy.count(), 1);

    tree->setCurrentItem(tree->topLevelItem(1));
    reauth->click();
    QCOMPARE(reauthSpy.count(), 1);
    QCOMPARE(reauthSpy.first().at(0).toString(), QStringLiteral("acct-two"));

    QString confirmationEmail;
    window.setRemovalConfirmation([&confirmationEmail](const QString &email) {
        confirmationEmail = email;
        return false;
    });
    tree->setCurrentItem(tree->topLevelItem(0));
    remove->click();
    QCOMPARE(confirmationEmail, QStringLiteral("user@example.com"));
    QCOMPARE(store.config().accounts.size(), 2);
    QCOMPARE(removedSpy.count(), 0);

    window.setRemovalConfirmation([&confirmationEmail](const QString &email) {
        confirmationEmail = email;
        return true;
    });
    remove->click();
    QCOMPARE(confirmationEmail, QStringLiteral("user@example.com"));
    QCOMPARE(store.config().accounts.size(), 1);
    QCOMPARE(store.config().accounts.first().id, QStringLiteral("acct-two"));
    QCOMPARE(removedSpy.count(), 1);
    QCOMPARE(removedSpy.first().at(0).toString(), QStringLiteral("acct-one"));
    QVERIFY(!firstRow.isValid());
    const QList<AccountState> states = db.accountStates();
    QCOMPARE(states.size(), 1);
    QCOMPARE(states.first().accountId, QStringLiteral("acct-two"));
    QCOMPARE(tree->topLevelItemCount(), 1);
}

void TestSettingsWindow::authorizationBusyAndMessages()
{
    AppConfig config = defaultAppConfig();
    config.accounts = {
        AccountConfig{QStringLiteral("acct-one"), QStringLiteral("user@example.com"),
                      QString(), true},
    };
    SettingsWindow window;
    QJsonObject snapshot{{"version", 1}, {"config", appConfigToJson(config)}};
    QVERIFY(window.applySnapshot(snapshot));
    auto *add = window.findChild<QPushButton *>(QStringLiteral("addAccountButton"));
    auto *reauth = window.findChild<QPushButton *>(QStringLiteral("reauthorizeButton"));
    auto *remove = window.findChild<QPushButton *>(QStringLiteral("removeAccountButton"));
    auto *message = window.findChild<QLabel *>(QStringLiteral("accountMessage"));
    QVERIFY(add);
    QVERIFY(reauth);
    QVERIFY(remove);
    QVERIFY(message);

    QVERIFY(add->isEnabled());
    QVERIFY(reauth->isEnabled());
    QVERIFY(remove->isEnabled());
    QVERIFY(message->isHidden());

    snapshot.insert("busy", true);
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(!add->isEnabled());
    QCOMPARE(add->text(), QStringLiteral("Authorizing…"));
    QVERIFY(!reauth->isEnabled());
    QVERIFY(!remove->isEnabled());

    snapshot.insert("message", "Waiting for Google authorization.");
    QVERIFY(window.applySnapshot(snapshot));
    QCOMPARE(message->text(), QStringLiteral("Waiting for Google authorization."));
    QVERIFY(!message->isHidden());
    QVERIFY(!message->font().bold());

    snapshot.insert("busy", false);
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(add->isEnabled());
    QCOMPARE(add->text(), QStringLiteral("Add Account"));
    auto *editBtn = window.findChild<QPushButton *>(QStringLiteral("accountEditButton"));
    QVERIFY(editBtn);
    QCOMPARE(editBtn->text(), QStringLiteral("Edit"));
    QCOMPARE(reauth->text(), QStringLiteral("Reauthorize"));
    QCOMPARE(remove->text(), QStringLiteral("Remove"));
    QVERIFY(reauth->isEnabled());
    QVERIFY(remove->isEnabled());

    snapshot.insert("message", "Authorization failed.");
    snapshot.insert("error", true);
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(message->font().bold());
}

void TestSettingsWindow::statusReflectsSchedulerAndConnectivity()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppController controller(options(dir), std::make_shared<EmptyAccessTokenProvider>());
    QString error;
    QVERIFY2(controller.initialize(&error), qPrintable(error));
    auto &scheduler = *controller.scheduler();
    auto &monitor = *controller.connectivityMonitor();
    scheduler.stop();
    monitor.setSimulatedState(ConnectivityMonitor::State::Online);
    SettingsWindow window;
    QVERIFY(window.applySnapshot(controller.settingsSnapshot()));

    auto *lastSync = window.findChild<QLabel *>(QStringLiteral("lastSyncValue"));
    auto *nextCheck = window.findChild<QLabel *>(QStringLiteral("nextCheckValue"));
    auto *connection = window.findChild<QLabel *>(QStringLiteral("connectionValue"));
    auto *lastError = window.findChild<QLabel *>(QStringLiteral("lastErrorValue"));
    auto *checkNow = window.findChild<QPushButton *>(QStringLiteral("checkNowButton"));
    QVERIFY(lastSync);
    QVERIFY(nextCheck);
    QVERIFY(connection);
    QVERIFY(lastError);
    QVERIFY(checkNow);

    QCOMPARE(connection->text(), QStringLiteral("Online"));
    QCOMPARE(lastSync->text(), QStringLiteral("Never"));
    QCOMPARE(lastError->text(), QStringLiteral("None"));

    QVERIFY(scheduler.start());
    QVERIFY(window.applySnapshot(controller.settingsSnapshot()));
    QVERIFY(scheduler.lastSuccessEpoch() > 0);
    QVERIFY(nextCheck->text() != QStringLiteral("Not scheduled"));
    QVERIFY(nextCheck->text() != QStringLiteral("Deferred until online"));
    QVERIFY(lastSync->text() != QStringLiteral("Never"));
    QVERIFY(checkNow->isEnabled());

    monitor.setSimulatedState(ConnectivityMonitor::State::Offline);
    QVERIFY(window.applySnapshot(controller.settingsSnapshot()));
    QCOMPARE(connection->text(), QStringLiteral("Offline"));
    QCOMPARE(nextCheck->text(), QStringLiteral("Deferred until online"));
    QVERIFY(!checkNow->isEnabled());

    monitor.setSimulatedState(ConnectivityMonitor::State::Online);
    QVERIFY(window.applySnapshot(controller.settingsSnapshot()));
    QTRY_VERIFY(nextCheck->text() != QStringLiteral("Deferred until online"));
    QVERIFY(checkNow->isEnabled());
    QCOMPARE(connection->text(), QStringLiteral("Online"));

    scheduler.stop();
    QVERIFY(window.applySnapshot(controller.settingsSnapshot()));
    QCOMPARE(nextCheck->text(), QStringLiteral("Not running"));
    QVERIFY(!checkNow->isEnabled());
}

void TestSettingsWindow::closeKeepsMailCheckerRunning()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    AppController controller(options(dir), std::make_shared<EmptyAccessTokenProvider>());
    QString error;
    QVERIFY2(controller.initialize(&error), qPrintable(error));
    SettingsWindow window;
    bindWindow(window, controller);
    auto *action = window.findChild<QAction *>(QStringLiteral("closeSettingsAction"));
    QVERIFY(action);
    QVERIFY(action->shortcuts().contains(QKeySequence(QKeySequence::Quit)));
    QVERIFY(action->shortcuts().contains(QKeySequence(QKeySequence::Close)));

    QSignalSpy commands(&window, &SettingsWindow::commandRequested);
    QSignalSpy closes(&window, &SettingsWindow::closed);
    window.show();
    QVERIFY(window.close());
    QCOMPARE(closes.count(), 1);
    window.show();
    action->trigger();
    QCOMPARE(closes.count(), 2);
    QVERIFY(!window.isVisible());
    QCOMPARE(commands.count(), 0);
    // Even an old helper cannot shut down the notifier via the settings pipe.
    controller.handleSettingsCommand({{"action", "quit"}});
    QVERIFY(controller.isInitialized());
}

void TestSettingsWindow::partialPatchesAndSystemControls()
{
    SettingsWindow window;
    AppConfig config = defaultAppConfig();
    config.accounts = {AccountConfig{"a", "a@example.com", "Alex", true}};
    config.runInBackground = true;
    QJsonObject snapshot{
        {"version", 1},
        {"config", appConfigToJson(config)},
        {"connection", "Online"},
        {"running", true},
        {"paused", false},
        {"pendingOperation", false},
        {"hasCli", true},
        {"hasGui", true},
        {"versionName", "0.1.32"},
        {"autostart", QJsonObject{{"available", true}, {"installed", true}, {"enabled", false}}},
        {"oauthClient", QJsonObject{{"source", "built-in"}, {"valid", true}}},
        {"authUrl", "https://accounts.google.com/o/oauth2/auth?test=1"},
        {"lastNotificationError", "DBus timeout"},
    };
    QVERIFY(window.applySnapshot(snapshot));
    QSignalSpy commands(&window, &SettingsWindow::commandRequested);

    auto *authBanner = window.findChild<QWidget *>("authUrlBanner");
    auto *cancelBtn = window.findChild<QPushButton *>("cancelAuthButton");
    auto *deliveryErr = window.findChild<QLabel *>("notificationDeliveryError");
    auto *bgSwitch = window.findChild<QCheckBox *>("runInBackgroundSwitch");
    auto *loginSwitch = window.findChild<QCheckBox *>("startAtLoginSwitch");
    auto *pauseBtn = window.findChild<QPushButton *>("pauseResumeButton");
    auto *quitBtn = window.findChild<QPushButton *>("quitKhatButton");
    auto *testBtn = window.findChild<QPushButton *>("testNotificationButton");
    auto *toggleAcc = window.findChild<QPushButton *>("accountToggleButton");
    auto *checkAcc = window.findChild<QPushButton *>("accountCheckButton");
    QVERIFY(authBanner && cancelBtn && deliveryErr && bgSwitch && loginSwitch
            && pauseBtn && quitBtn && testBtn && toggleAcc && checkAcc);

    QVERIFY(!authBanner->isHidden());
    QVERIFY(!deliveryErr->isHidden());
    QVERIFY(bgSwitch->isChecked());
    QVERIFY(!loginSwitch->isChecked());
    QVERIFY(loginSwitch->isEnabled());

    // Changing Run in background emits only run_in_background patch.
    bgSwitch->setChecked(false);
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "config_patch");
    QCOMPARE(commands.last().first().toJsonObject().value("patch").toObject().keys(),
             QStringList{QStringLiteral("run_in_background")});

    // Start at login is independent.
    loginSwitch->setChecked(true);
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "autostart");
    QCOMPARE(commands.last().first().toJsonObject().value("value").toString(), "enable");

    // Pause / Resume polling and Pub/Sub toggle independently.
    auto *pubsubPauseBtn = window.findChild<QPushButton *>(QStringLiteral("pauseResumePubSubButton"));
    QVERIFY(pubsubPauseBtn);
    pauseBtn->click();
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "pause");
    snapshot["paused"] = true;
    snapshot["pollingPaused"] = true;
    QVERIFY(window.applySnapshot(snapshot));
    QCOMPARE(pauseBtn->text(), QStringLiteral("Resume polling"));
    QCOMPARE(pubsubPauseBtn->text(), QStringLiteral("Pause Pub/Sub"));
    // A live push listener keeps manual checks available with polling paused.
    snapshot["running"] = true;
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(checkAcc->isEnabled());
    pubsubPauseBtn->click();
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "pubsub_pause");
    snapshot["pubsubPaused"] = true;
    QVERIFY(window.applySnapshot(snapshot));
    QCOMPARE(pubsubPauseBtn->text(), QStringLiteral("Resume Pub/Sub"));
    QVERIFY(!checkAcc->isEnabled());
    snapshot["running"] = false;
    pubsubPauseBtn->click();
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "pubsub_resume");
    snapshot["pubsubPaused"] = false;
    QVERIFY(window.applySnapshot(snapshot));
    QCOMPARE(pubsubPauseBtn->text(), QStringLiteral("Pause Pub/Sub"));
    pauseBtn->click();
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "resume");

    // Resume only takes effect once the daemon confirms the change.
    QVERIFY(!checkAcc->isEnabled());
    snapshot["paused"] = false;
    snapshot["pollingPaused"] = false;
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(checkAcc->isEnabled());

    // Test notification, per-account toggle & check.
    testBtn->click();
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "test_notification");
    toggleAcc->click();
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "account_update");
    QCOMPARE(commands.last().first().toJsonObject().value("patch").toObject()
                 .value("enabled").toBool(), false);
    checkAcc->click();
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "check");
    QCOMPARE(commands.last().first().toJsonObject().value("id").toString(), "a");

    // Cancel authorization button appears while busy.
    snapshot["busy"] = true;
    snapshot["pendingOperation"] = true;
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(!cancelBtn->isHidden());
    cancelBtn->click();
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "cancel");

    // Quit prompts when pendingOperation=true; cancelling suppresses quit.
    int promptCount = 0;
    window.setQuitConfirmation([&promptCount] { ++promptCount; return false; });
    const int beforeQuit = commands.count();
    quitBtn->click();
    QCOMPARE(promptCount, 1);
    QCOMPARE(commands.count(), beforeQuit);

    // Removing credentials cannot be cancelled with the sign-in prompt.
    snapshot["busy"] = false;
    snapshot["removing"] = true;
    QVERIFY(window.applySnapshot(snapshot));
    QVERIFY(!quitBtn->isEnabled());
    quitBtn->click();
    QCOMPARE(commands.count(), beforeQuit);

    // Quit proceeds immediately when idle (no prompt).
    snapshot["removing"] = false;
    snapshot["pendingOperation"] = false;
    QVERIFY(window.applySnapshot(snapshot));
    quitBtn->click();
    QCOMPARE(promptCount, 1);
    QCOMPARE(commands.last().first().toJsonObject().value("action").toString(), "quit");
}

void TestSettingsWindow::accountEditDialogValidatesAndBuildsSparsePatch()
{
    AccountConfig account{"a", "a@example.com", "Alex", true,
                          "projects/my-khat-proj/topics/inbox-a",
                          "projects/my-khat-proj/subscriptions/inbox-a-sub"};
    AccountDialogs::AccountEditDialog dialog(account);
    auto *name = dialog.findChild<QLineEdit *>("editDisplayName");
    auto *topic = dialog.findChild<QLineEdit *>("editPubSubTopic");
    auto *clearBtn = dialog.findChild<QPushButton *>("clearPubSubButton");
    auto *saveBtn = dialog.findChild<QPushButton *>("saveEditButton");
    auto *err = dialog.findChild<QLabel *>("editAccountError");
    QVERIFY(name && topic && clearBtn && saveBtn && err);

    // Invalid topic keeps dialog open and shows error.
    topic->setText(QStringLiteral("bad-topic"));
    saveBtn->click();
    QVERIFY(!err->isHidden());
    QCOMPARE(dialog.result(), QDialog::Rejected);

    // Clearing Pub/Sub and renaming yields a sparse patch with null clears.
    clearBtn->click();
    name->setText(QStringLiteral("Work Mail"));
    saveBtn->click();
    QCOMPARE(dialog.result(), QDialog::Accepted);
    const QJsonObject patch = dialog.changedPatch();
    QCOMPARE(patch.value("display_name").toString(), QStringLiteral("Work Mail"));
    QVERIFY(patch.value("pubsub_topic").isNull());
    QVERIFY(patch.value("pubsub_subscription").isNull());
    QVERIFY(!patch.contains("enabled"));
}

void TestSettingsWindow::concurrentSnapshotUpdateDuringModalDialogs()
{
    SettingsWindow window;
    AppConfig config = defaultAppConfig();
    config.accounts = {AccountConfig{"victim", "victim@example.com", "Victim", true}};
    QVERIFY(window.applySnapshot({{"version", 1}, {"config", appConfigToJson(config)}}));
    window.show();

    auto *tree = window.findChild<QTreeWidget *>("accountsTree");
    auto *editBtn = window.findChild<QPushButton *>("accountEditButton");
    auto *removeBtn = window.findChild<QPushButton *>("removeAccountButton");
    auto *errorLabel = window.findChild<QLabel *>("settingsError");
    QVERIFY(tree && editBtn && removeBtn && errorLabel);
    tree->setCurrentItem(tree->topLevelItem(0));
    QSignalSpy commands(&window, &SettingsWindow::commandRequested);

    // 1) While AccountEditDialog::exec() is open, replace m_remoteConfig.accounts
    //    with 50 new accounts (forcing vector reallocation and removing "victim").
    QTimer::singleShot(0, &window, [&] {
        AppConfig replaced = defaultAppConfig();
        for (int i = 0; i < 50; ++i) {
            replaced.accounts.append(AccountConfig{
                QStringLiteral("new-%1").arg(i),
                QStringLiteral("new%1@example.com").arg(i),
                QStringLiteral("New %1").arg(i), true});
        }
        QVERIFY(window.applySnapshot({{"version", 1}, {"config", appConfigToJson(replaced)}}));
        auto *dialog = window.findChild<AccountDialogs::AccountEditDialog *>();
        QVERIFY(dialog != nullptr);
        auto *name = dialog->findChild<QLineEdit *>("editDisplayName");
        auto *save = dialog->findChild<QPushButton *>("saveEditButton");
        QVERIFY(name && save);
        name->setText(QStringLiteral("Renamed"));
        save->click();
    });
    editBtn->click();
    QCOMPARE(commands.count(), 0);
    QVERIFY(!errorLabel->isHidden());
    QVERIFY(errorLabel->text().contains(QStringLiteral("removed while editing")));

    // 2) Same concurrent removal & reallocation while remove confirmation is open.
    tree->setCurrentItem(tree->topLevelItem(0));
    const QString removedId = tree->currentItem()->data(0, Qt::UserRole).toString();
    window.setRemovalConfirmation([&](const QString &) {
        AppConfig replaced = defaultAppConfig();
        for (int i = 0; i < 50; ++i) {
            replaced.accounts.append(AccountConfig{
                QStringLiteral("other-%1").arg(i),
                QStringLiteral("other%1@example.com").arg(i),
                QStringLiteral("Other %1").arg(i), true});
        }
        const bool applied =
            window.applySnapshot({{"version", 1}, {"config", appConfigToJson(replaced)}});
        return applied && !removedId.isEmpty();
    });
    removeBtn->click();
    QCOMPARE(commands.count(), 0);
    QVERIFY(errorLabel->text().contains(QStringLiteral("already removed")));
}

// Exercise the real widgets without starting a daemon or opening a user profile.
// Set KHAT_SCREENSHOT_DIR to keep the PNGs for the manual and website.
void TestSettingsWindow::renderSettings()
{
    const auto output = qEnvironmentVariable("KHAT_SCREENSHOT_DIR");
    if (!output.isEmpty()) {
        QVERIFY(QDir().mkpath(output));
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QApplication::setStyle("Fusion");
        QApplication::setPalette(SettingsStyle::darkPalette());
        auto font = QApplication::font();
        font.setPointSizeF(10.5);
        SettingsStyle::applyCleanFont(font);
        QApplication::setFont(font);
    }
    const auto capture = [&](QWidget &widget, const QString &name) {
        QCoreApplication::processEvents();
        const auto pixmap = widget.grab();
        QVERIFY(!pixmap.isNull());
        if (!output.isEmpty())
            QVERIFY(pixmap.save(QDir(output).filePath("khat-settings-" + name + ".png")));
    };

    auto config = defaultAppConfig();
    config.accounts = {AccountConfig{"work", "studio@example.com", "Design Studio", true,
                                     "projects/khat-demo/topics/studio",
                                     "projects/khat-demo/subscriptions/studio-sub"},
                       AccountConfig{"home", "alex@example.com", "Alex Morgan", true},
                       AccountConfig{"notes", "notes@example.com", "Reading List", false}};
    config.notifications.pollIntervalMinutes = 30;
    const qint64 last = QDateTime(QDate(2026, 12, 12), QTime(9, 15)).toSecsSinceEpoch();
    const QJsonArray states{
        QJsonObject{{"id", "work"}, {"last", last}, {"push", "Listening"},
                    {"authorized", true}},
        QJsonObject{{"id", "home"}, {"last", last - 240}, {"nextDue", last + 1560}},
    };
    const QJsonObject snapshot{
        {"version", 1}, {"config", appConfigToJson(config)}, {"states", states},
        {"running", true}, {"connection", "Online"}, {"online", true},
        {"next", last + 1560}, {"push", "Listening"}, {"hasCli", true}, {"hasGui", true},
        {"autostart", QJsonObject{{"available", true}, {"installed", true}, {"enabled", true}}},
        {"oauthClient", QJsonObject{{"source", "built-in"}, {"valid", true}}}};

    const auto oldIcon = QApplication::windowIcon();
    QApplication::setWindowIcon(QIcon(QStringLiteral(KHAT_SOURCE_DIR "/assets/icons/khat-256.png")));
    SettingsWindow window;
    QApplication::setWindowIcon(oldIcon);
    QVERIFY(window.applySnapshot(snapshot));
    window.show();
    auto *editButton = window.findChild<QPushButton *>("accountEditButton");
    auto *removeButton = window.findChild<QPushButton *>("removeAccountButton");
    auto *tree = window.findChild<QTreeWidget *>("accountsTree");
    QVERIFY(editButton && removeButton && tree);
    QVERIFY(tree->topLevelItem(0)->toolTip(1).contains("Listening"));
    window.resize(window.minimumSize());
    QCoreApplication::processEvents();
    QVERIFY(removeButton->y() > editButton->y());
    window.resize(940, 660);
    QCoreApplication::processEvents();
    QCOMPARE(removeButton->y(), editButton->y());
    auto *nav = window.findChild<QButtonGroup *>();
    auto *pages = window.findChild<QStackedWidget *>();
    QVERIFY(nav && pages);
    int index = 0;
    for (const auto &name : {"accounts", "notifications", "status", "system"}) {
        QVERIFY(nav->button(index));
        nav->button(index)->setFocus(Qt::TabFocusReason);
        nav->button(index)->click();
        QCOMPARE(pages->currentIndex(), index);
        capture(window, name);
        ++index;
    }
    AccountDialogs::AccountEditDialog edit(config.accounts.first(), &window);
    edit.resize(520, edit.sizeHint().height());
    edit.show();
    capture(edit, "edit");
}

QTEST_MAIN(TestSettingsWindow)
#include "test_settings_window.moc"
