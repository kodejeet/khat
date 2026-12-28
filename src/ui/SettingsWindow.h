#pragma once

#include "config/AppConfig.h"

#include <QJsonObject>
#include <QWidget>

#include <functional>

class QBoxLayout;
class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTreeWidget;
class QVBoxLayout;

class SettingsWindow : public QWidget
{
    Q_OBJECT

public:
    explicit SettingsWindow(QWidget *parent = nullptr);

    // Test seams; defaults ask the user with dark modal dialogs.
    void setRemovalConfirmation(std::function<bool(const QString &accountEmail)> handler);
    void setQuitConfirmation(std::function<bool()> handler);

    bool applySnapshot(const QJsonObject &snapshot);
    void showCommandError(const QString &error);
    void showTestNotificationResult(bool ok, const QString &message);

signals:
    void commandRequested(const QJsonObject &command);
    void addAccountRequested();
    void reauthorizeAccountRequested(const QString &accountId);

    void closed();

protected:
    void closeEvent(QCloseEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void refreshStatus();
    void updateAccountButtons();
    void editSelectedAccount();
    void toggleSelectedAccount();
    void checkSelectedAccount();
    void removeSelectedAccount();
    void checkNow();
    void updateIntervalHint();
    void togglePauseMonitoring();
    void togglePausePubSub();
    void requestQuit();

private:
    void emitConfigPatch(const QJsonObject &patch);
    void setAuthorizationBusy(bool busy);
    void setAccountMessage(const QString &message, bool error);
    void buildUi();
    void setupWindowChrome();
    void updateResizeGrips();
    void updateAccountLayout();
    void showWindowMenu(const QPoint &globalPos);
    QWidget *buildAccountsPage();
    QWidget *buildNotificationsPage();
    QWidget *buildStatusPage();
    QWidget *buildSystemPage();
    void installCloseShortcut();
    void populateNotifications();
    void populateAccounts();
    void populateAccountStatusList();
    void populateSystemPage();
    QString selectedAccountId() const;
    const AccountConfig *selectedAccount() const;

    QJsonObject m_snapshot;
    AppConfig m_remoteConfig;
    std::function<bool(const QString &accountEmail)> m_confirmRemoval;
    std::function<bool()> m_confirmQuit;

    QLabel *m_networkState = nullptr;
    QWidget *m_emptyAccounts = nullptr;
    QBoxLayout *m_accountActions = nullptr;
    QTreeWidget *m_accounts = nullptr;
    QPushButton *m_addAccount = nullptr;
    QPushButton *m_cancelAuth = nullptr;
    QPushButton *m_editAccount = nullptr;
    QPushButton *m_toggleAccount = nullptr;
    QPushButton *m_checkAccount = nullptr;
    QPushButton *m_reauthorize = nullptr;
    QPushButton *m_removeAccount = nullptr;
    QLabel *m_accountMessage = nullptr;
    QWidget *m_authUrlBanner = nullptr;
    QLineEdit *m_authUrlField = nullptr;
    bool m_authorizationBusy = false;

    QCheckBox *m_notificationsEnabled = nullptr;
    QSpinBox *m_pollInterval = nullptr;
    QPushButton *m_decrease = nullptr;
    QPushButton *m_increase = nullptr;
    QLabel *m_intervalHint = nullptr;
    QCheckBox *m_includeUpdates = nullptr;
    QCheckBox *m_showPreview = nullptr;
    QCheckBox *m_priorityAlerts = nullptr;
    QPushButton *m_testNotification = nullptr;
    QLabel *m_testNotificationStatus = nullptr;
    QLabel *m_notificationDeliveryError = nullptr;
    QLabel *m_settingsError = nullptr;

    QLabel *m_monitoringState = nullptr;
    QLabel *m_lastSync = nullptr;
    QLabel *m_nextCheck = nullptr;
    QLabel *m_connection = nullptr;
    QLabel *m_pubsubStatus = nullptr;
    QLabel *m_backoffCount = nullptr;
    QWidget *m_backoffRow = nullptr;
    QLabel *m_lastError = nullptr;
    QPushButton *m_checkNow = nullptr;
    QWidget *m_accountStatusCard = nullptr;
    QVBoxLayout *m_accountStatusLayout = nullptr;

    QCheckBox *m_runInBackground = nullptr;
    QCheckBox *m_startAtLogin = nullptr;
    QLabel *m_startAtLoginDesc = nullptr;
    QPushButton *m_pauseResume = nullptr;
    QPushButton *m_pauseResumePubSub = nullptr;
    QPushButton *m_quitKhat = nullptr;
    QLabel *m_oauthClientValue = nullptr;
    QLabel *m_profileValue = nullptr;
    QLabel *m_aboutVersion = nullptr;

    QWidget *m_sidebar = nullptr;
    QWidget *m_titleBar = nullptr;
    QPushButton *m_maxButton = nullptr;
    bool m_frameless = false;
    bool m_windowActive = true;
    QList<QWidget *> m_resizeGrips;
};
