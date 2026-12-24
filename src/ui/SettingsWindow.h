#pragma once

#include "config/AppConfig.h"

#include <QJsonObject>
#include <QWidget>

#include <functional>

class QCheckBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QTreeWidget;

class SettingsWindow : public QWidget
{
    Q_OBJECT

public:
    explicit SettingsWindow(QWidget *parent = nullptr);

    // Test seam; the default asks the user with QMessageBox.
    void setRemovalConfirmation(std::function<bool(const QString &accountEmail)> handler);

    bool applySnapshot(const QJsonObject &snapshot);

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
    void saveNotificationSettings();
    void refreshStatus();
    void updateAccountButtons();
    void removeSelectedAccount();
    void checkNow();
    void updateIntervalHint();

private:
    void setAuthorizationBusy(bool busy);
    void setAccountMessage(const QString &message, bool error);
    void buildUi();
    void setupWindowChrome();
    void updateResizeGrips();
    void showWindowMenu(const QPoint &globalPos);
    QWidget *buildAccountsPage();
    QWidget *buildNotificationsPage();
    QWidget *buildStatusPage();
    void installCloseShortcut();
    void populateNotifications();
    void populateAccounts();
    QString selectedAccountId() const;

    QJsonObject m_snapshot;
    AppConfig m_remoteConfig;
    std::function<bool(const QString &accountEmail)> m_confirmRemoval;
    QLabel *m_networkState = nullptr;
    QWidget *m_emptyAccounts = nullptr;
    QTreeWidget *m_accounts = nullptr;
    QPushButton *m_addAccount = nullptr;
    QPushButton *m_reauthorize = nullptr;
    QPushButton *m_removeAccount = nullptr;
    QLabel *m_accountMessage = nullptr;
    bool m_authorizationBusy = false;

    QCheckBox *m_notificationsEnabled = nullptr;
    QSpinBox *m_pollInterval = nullptr;
    QPushButton *m_decrease = nullptr;
    QPushButton *m_increase = nullptr;
    QLabel *m_intervalHint = nullptr;
    QCheckBox *m_includeUpdates = nullptr;
    QCheckBox *m_showPreview = nullptr;
    QLabel *m_settingsError = nullptr;

    QLabel *m_lastSync = nullptr;
    QLabel *m_nextCheck = nullptr;
    QLabel *m_connection = nullptr;
    QLabel *m_lastError = nullptr;
    QPushButton *m_checkNow = nullptr;

    QWidget *m_sidebar = nullptr;
    QWidget *m_titleBar = nullptr;
    QPushButton *m_maxButton = nullptr;
    bool m_frameless = false;
    bool m_windowActive = true;
    QList<QWidget *> m_resizeGrips;
};
