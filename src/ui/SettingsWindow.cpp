#include "ui/SettingsWindow.h"

#include "app/OpenUrl.h"
#include "config/ConfigStore.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDateTime>
#include <QFont>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QJsonArray>
#include <QKeySequence>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <utility>

namespace {
QString formatEpoch(qint64 seconds)
{
    if (seconds <= 0) {
        return QStringLiteral("Never");
    }
    return QLocale().toString(QDateTime::fromSecsSinceEpoch(seconds), QLocale::ShortFormat);
}

QString intervalDescription(int minutes)
{
    if (minutes % 60 == 0) {
        const int hours = minutes / 60;
        return hours == 1 ? QStringLiteral("1 hour") : QStringLiteral("%1 hours").arg(hours);
    }
    if (minutes > 60) {
        return QStringLiteral("%1 min (%2 h %3 min)")
            .arg(minutes)
            .arg(minutes / 60)
            .arg(minutes % 60);
    }
    return QStringLiteral("%1 minutes").arg(minutes);
}
} // namespace

SettingsWindow::SettingsWindow(QWidget *parent)
    : QWidget(parent)
{
    setWindowTitle(QStringLiteral("khat Settings"));
    setWindowIcon(QApplication::windowIcon());
    setMinimumSize(620, 440);
    resize(700, 500);
    buildUi();
    installCloseShortcut();
    m_accountMessage->setTextFormat(Qt::PlainText);
    m_lastError->setTextFormat(Qt::PlainText);
    connect(this, &SettingsWindow::addAccountRequested, this, [this] {
        emit commandRequested({{"action", "add"}});
    });
    connect(this, &SettingsWindow::reauthorizeAccountRequested, this,
            [this](const QString &id) {
        emit commandRequested({{"action", "reauthorize"}, {"id", id}});
    });
    refreshStatus();
}

void SettingsWindow::installCloseShortcut()
{
    auto *action = new QAction(this);
    action->setObjectName(QStringLiteral("closeSettingsAction"));
    action->setShortcuts({QKeySequence(QKeySequence::Quit), QKeySequence(QKeySequence::Close)});
    action->setToolTip(QStringLiteral("Close Settings and keep checking mail"));
    connect(action, &QAction::triggered, this, &QWidget::close);
    addAction(action);
}

void SettingsWindow::closeEvent(QCloseEvent *event)
{
    QWidget::closeEvent(event);
    if (event->isAccepted())
        emit closed();
}

void SettingsWindow::buildUi()
{
    auto *root = new QVBoxLayout(this);
    auto *tabs = new QTabWidget(this);
    root->addWidget(tabs);

    auto *accountsPage = new QWidget(tabs);
    auto *accountsLayout = new QVBoxLayout(accountsPage);
    auto *accountsHint = new QLabel(
        QStringLiteral("Notifications are checked independently for each connected account."),
        accountsPage);
    accountsHint->setWordWrap(true);
    accountsLayout->addWidget(accountsHint);

    auto *privacyNotice = new QLabel(
        QStringLiteral("khat uses read-only Gmail metadata to show desktop notifications. "
                       "Message bodies are never fetched or stored; tokens stay in GNOME Keyring. "
                       "<a href=\"https://kodejeet.github.io/khat/privacy.html\">Privacy Policy</a>"),
        accountsPage);
    privacyNotice->setObjectName(QStringLiteral("privacyNotice"));
    privacyNotice->setWordWrap(true);
    privacyNotice->setTextFormat(Qt::RichText);
    privacyNotice->setOpenExternalLinks(false);
    accountsLayout->addWidget(privacyNotice);
    connect(privacyNotice, &QLabel::linkActivated, this,
            [](const QString &url) { openDesktopUrl(QUrl(url)); });

    m_accounts = new QTreeWidget(accountsPage);
    m_accounts->setObjectName(QStringLiteral("accountsTree"));
    m_accounts->setColumnCount(2);
    m_accounts->setHeaderLabels(
        {QStringLiteral("Account"), QStringLiteral("Last synchronization")});
    m_accounts->setRootIsDecorated(false);
    m_accounts->setAlternatingRowColors(true);
    m_accounts->setSelectionMode(QAbstractItemView::SingleSelection);
    m_accounts->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_accounts->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_accounts->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    accountsLayout->addWidget(m_accounts, 1);

    auto *accountButtons = new QHBoxLayout;
    m_addAccount = new QPushButton(QStringLiteral("Add Account..."), accountsPage);
    m_addAccount->setObjectName(QStringLiteral("addAccountButton"));
    m_reauthorize = new QPushButton(QStringLiteral("Reauthorize..."), accountsPage);
    m_reauthorize->setObjectName(QStringLiteral("reauthorizeButton"));
    m_removeAccount = new QPushButton(QStringLiteral("Remove..."), accountsPage);
    m_removeAccount->setObjectName(QStringLiteral("removeAccountButton"));
    accountButtons->addWidget(m_addAccount);
    accountButtons->addWidget(m_reauthorize);
    accountButtons->addWidget(m_removeAccount);
    accountButtons->addStretch();
    accountsLayout->addLayout(accountButtons);

    m_accountMessage = new QLabel(accountsPage);
    m_accountMessage->setObjectName(QStringLiteral("accountMessage"));
    m_accountMessage->setWordWrap(true);
    m_accountMessage->hide();
    accountsLayout->addWidget(m_accountMessage);

    connect(m_addAccount, &QPushButton::clicked, this,
            &SettingsWindow::addAccountRequested);
    connect(m_reauthorize, &QPushButton::clicked, this, [this] {
        const QString id = selectedAccountId();
        if (!id.isEmpty()) {
            emit reauthorizeAccountRequested(id);
        }
    });
    connect(m_removeAccount, &QPushButton::clicked, this,
            &SettingsWindow::removeSelectedAccount);
    connect(m_accounts, &QTreeWidget::itemSelectionChanged, this,
            &SettingsWindow::updateAccountButtons);

    tabs->addTab(accountsPage, QStringLiteral("Accounts"));

    auto *notificationsPage = new QWidget(tabs);
    auto *notificationsLayout = new QVBoxLayout(notificationsPage);
    auto *notificationsForm = new QFormLayout;

    m_notificationsEnabled =
        new QCheckBox(QStringLiteral("Show desktop notifications"), notificationsPage);
    m_notificationsEnabled->setObjectName(QStringLiteral("notificationsEnabledCheck"));
    notificationsForm->addRow(QStringLiteral("Notifications"), m_notificationsEnabled);

    m_pollInterval = new QSpinBox(notificationsPage);
    m_pollInterval->setObjectName(QStringLiteral("pollIntervalSpin"));
    m_pollInterval->setRange(kMinPollIntervalMinutes, kMaxPollIntervalMinutes);
    m_pollInterval->setSuffix(QStringLiteral(" min"));
    m_pollInterval->setKeyboardTracking(false);
    m_intervalHint = new QLabel(notificationsPage);
    m_intervalHint->setObjectName(QStringLiteral("intervalHint"));
    auto *intervalRow = new QHBoxLayout;
    intervalRow->addWidget(m_pollInterval);
    intervalRow->addWidget(m_intervalHint);
    intervalRow->addStretch();
    notificationsForm->addRow(QStringLiteral("Check every"), intervalRow);

    m_includeUpdates = new QCheckBox(
        QStringLiteral("Include the Updates category"), notificationsPage);
    m_includeUpdates->setObjectName(QStringLiteral("includeUpdatesCheck"));
    notificationsForm->addRow(QStringLiteral("Categories"), m_includeUpdates);

    m_showPreview = new QCheckBox(
        QStringLiteral("Show a short message preview"), notificationsPage);
    m_showPreview->setObjectName(QStringLiteral("showPreviewCheck"));
    notificationsForm->addRow(QStringLiteral("Preview"), m_showPreview);

    notificationsLayout->addLayout(notificationsForm);
    auto *notificationsHint = new QLabel(
        QStringLiteral("Changes are saved automatically."), notificationsPage);
    notificationsHint->setWordWrap(true);
    notificationsLayout->addWidget(notificationsHint);
    notificationsLayout->addStretch();

    m_settingsError = new QLabel(notificationsPage);
    m_settingsError->setObjectName(QStringLiteral("settingsError"));
    m_settingsError->setTextFormat(Qt::PlainText);
    m_settingsError->setWordWrap(true);
    m_settingsError->hide();
    notificationsLayout->addWidget(m_settingsError);

    connect(m_notificationsEnabled, &QCheckBox::toggled, this,
            &SettingsWindow::saveNotificationSettings);
    connect(m_pollInterval, &QSpinBox::valueChanged, this,
            &SettingsWindow::saveNotificationSettings);
    connect(m_includeUpdates, &QCheckBox::toggled, this,
            &SettingsWindow::saveNotificationSettings);
    connect(m_showPreview, &QCheckBox::toggled, this,
            &SettingsWindow::saveNotificationSettings);
    connect(m_pollInterval, &QSpinBox::valueChanged, this,
            &SettingsWindow::updateIntervalHint);

    tabs->addTab(notificationsPage, QStringLiteral("Notifications"));

    auto *statusPage = new QWidget(tabs);
    auto *statusLayout = new QVBoxLayout(statusPage);
    auto *statusForm = new QFormLayout;

    m_lastSync = new QLabel(statusPage);
    m_lastSync->setObjectName(QStringLiteral("lastSyncValue"));
    statusForm->addRow(QStringLiteral("Last successful sync:"), m_lastSync);

    m_nextCheck = new QLabel(statusPage);
    m_nextCheck->setObjectName(QStringLiteral("nextCheckValue"));
    statusForm->addRow(QStringLiteral("Next scheduled check:"), m_nextCheck);

    m_connection = new QLabel(statusPage);
    m_connection->setObjectName(QStringLiteral("connectionValue"));
    statusForm->addRow(QStringLiteral("Connection:"), m_connection);

    m_lastError = new QLabel(statusPage);
    m_lastError->setObjectName(QStringLiteral("lastErrorValue"));
    m_lastError->setWordWrap(true);
    m_lastError->setTextInteractionFlags(Qt::TextSelectableByMouse);
    statusForm->addRow(QStringLiteral("Last error:"), m_lastError);

    statusLayout->addLayout(statusForm);
    auto *statusButtons = new QHBoxLayout;
    m_checkNow = new QPushButton(QStringLiteral("Check now"), statusPage);
    m_checkNow->setObjectName(QStringLiteral("checkNowButton"));
    statusButtons->addWidget(m_checkNow);
    statusButtons->addStretch();
    statusLayout->addLayout(statusButtons);

    statusLayout->addStretch();

    connect(m_checkNow, &QPushButton::clicked, this, &SettingsWindow::checkNow);
    tabs->addTab(statusPage, QStringLiteral("Status"));

    updateIntervalHint();
    updateAccountButtons();
}

void SettingsWindow::setRemovalConfirmation(
    std::function<bool(const QString &accountEmail)> handler)
{
    m_confirmRemoval = std::move(handler);
}

void SettingsWindow::setAuthorizationBusy(bool busy)
{
    if (m_authorizationBusy == busy) {
        return;
    }
    m_authorizationBusy = busy;
    if (m_addAccount) {
        m_addAccount->setText(busy ? QStringLiteral("Authorizing...")
                                   : QStringLiteral("Add Account..."));
    }
    updateAccountButtons();
}

void SettingsWindow::setAccountMessage(const QString &message, bool error)
{
    if (!m_accountMessage) {
        return;
    }
    m_accountMessage->setText(message);
    QFont font = m_accountMessage->font();
    font.setBold(error);
    m_accountMessage->setFont(font);
    m_accountMessage->setVisible(!message.isEmpty());
}

bool SettingsWindow::applySnapshot(const QJsonObject &snapshot)
{
    const auto config = snapshot.value("config");
    if (snapshot.value("version").toInt() != 1 || !config.isObject())
        return false;
    const auto previous = m_snapshot.value("config");
    if (previous != config && !appConfigFromJson(config.toObject(), &m_remoteConfig, nullptr))
        return false;

    // Schedule and connectivity updates should not reset the tree or an edit.
    const auto changed = [&](const char *key) {
        return previous.isUndefined()
            || previous.toObject().value(key) != config.toObject().value(key);
    };
    const bool accountsChanged = changed("accounts")
        || m_snapshot.value("states") != snapshot.value("states");
    const bool preferencesChanged = changed("notifications");
    const auto saveError = snapshot.value("notificationError").toString();
    m_snapshot = snapshot;
    setAuthorizationBusy(snapshot.value("busy").toBool());
    setAccountMessage(snapshot.value("message").toString(), snapshot.value("error").toBool());
    m_settingsError->setText(saveError);
    m_settingsError->setVisible(!saveError.isEmpty());
    if (preferencesChanged || !saveError.isEmpty())
        populateNotifications();
    if (accountsChanged)
        populateAccounts();
    refreshStatus();
    return true;
}

void SettingsWindow::populateNotifications()
{
    const auto &notifications = m_remoteConfig.notifications;
    const QSignalBlocker enabledBlocker(m_notificationsEnabled);
    const QSignalBlocker intervalBlocker(m_pollInterval);
    const QSignalBlocker updatesBlocker(m_includeUpdates);
    const QSignalBlocker previewBlocker(m_showPreview);

    m_notificationsEnabled->setChecked(notifications.enabled);
    m_pollInterval->setValue(notifications.pollIntervalMinutes);
    m_includeUpdates->setChecked(notifications.includeUpdates);
    m_showPreview->setChecked(notifications.showPreview);
    updateIntervalHint();
}

void SettingsWindow::populateAccounts()
{
    if (!m_accounts) {
        return;
    }

    const QString previousId = selectedAccountId();
    const QSignalBlocker blocker(m_accounts);
    m_accounts->clear();

    QHash<QString, QJsonObject> states;
    for (const auto &entry : m_snapshot.value("states").toArray()) {
        const auto state = entry.toObject();
        states.insert(state.value("id").toString(), state);
    }

    QTreeWidgetItem *selectedItem = nullptr;
    for (const AccountConfig &account : m_remoteConfig.accounts) {
        QString label = account.displayName.isEmpty() ? account.email
                                                     : account.displayName;
        if (!account.displayName.isEmpty() && account.displayName != account.email) {
            label += QStringLiteral(" <%1>").arg(account.email);
        }
        if (!account.enabled) {
            label.prepend(QStringLiteral("[disabled] "));
        }

        auto *item = new QTreeWidgetItem(m_accounts);
        item->setText(0, label);
        item->setData(0, Qt::UserRole, account.id);
        item->setToolTip(0, account.email);

        QString status = QStringLiteral("Not synced yet");
        if (!account.enabled) {
            status = QStringLiteral("Disabled");
        } else if (states.contains(account.id)) {
            const auto state = states.value(account.id);
            const auto error = state.value("error").toString();
            const auto last = state.value("last").toInteger();
            if (!error.isEmpty()) {
                status = QStringLiteral("Error: %1").arg(error.simplified().left(80));
                item->setToolTip(1, error);
            } else if (last > 0) {
                status = QStringLiteral("Synced %1").arg(formatEpoch(last));
            } else if (state.value("baseline").toBool()) {
                status = QStringLiteral("Baseline ready");
            }
        }
        item->setText(1, status);
        if (account.id == previousId) {
            selectedItem = item;
        }
    }

    if (!selectedItem && m_accounts->topLevelItemCount() > 0) {
        selectedItem = m_accounts->topLevelItem(0);
    }
    if (selectedItem) {
        m_accounts->setCurrentItem(selectedItem);
    }
    updateAccountButtons();
}

void SettingsWindow::refreshStatus()
{
    if (!m_lastSync || !m_nextCheck || !m_connection || !m_lastError || !m_checkNow) {
        return;
    }

    qint64 lastSuccess = m_snapshot.value("success").toInteger();
    QString lastError = m_snapshot.value("lastError").toString();
    for (const auto &entry : m_snapshot.value("states").toArray()) {
        const auto state = entry.toObject();
        lastSuccess = qMax(lastSuccess, state.value("last").toInteger());
        if (lastError.isEmpty())
            lastError = state.value("error").toString();
    }

    m_lastSync->setText(lastSuccess > 0 ? formatEpoch(lastSuccess)
                                        : QStringLiteral("Never"));
    auto connection = m_snapshot.value("connection").toString(QStringLiteral("Unknown"));
    const auto push = m_snapshot.value("push").toString();
    if (!push.isEmpty())
        connection += QStringLiteral(" · Pub/Sub · ") + push;
    m_connection->setText(connection);
    const bool running = m_snapshot.value("running").toBool();
    const bool checking = m_snapshot.value("checking").toBool();
    const bool online = m_snapshot.value("online").toBool(true);
    const qint64 next = m_snapshot.value("next").toInteger();
    if (!running)
        m_nextCheck->setText(QStringLiteral("Not running"));
    else if (next > 0)
        m_nextCheck->setText(formatEpoch(next));
    else if (running && !online)
        m_nextCheck->setText(QStringLiteral("Deferred until online"));
    else
        m_nextCheck->setText(QStringLiteral("Not scheduled"));
    m_checkNow->setEnabled(running && !checking && online);

    m_lastError->setText(lastError.isEmpty() ? QStringLiteral("None") : lastError.left(500));
}

void SettingsWindow::updateAccountButtons()
{
    const bool hasSelection = !selectedAccountId().isEmpty();
    if (m_addAccount) {
        m_addAccount->setEnabled(!m_authorizationBusy);
    }
    if (m_reauthorize) {
        m_reauthorize->setEnabled(hasSelection && !m_authorizationBusy);
    }
    if (m_removeAccount) {
        m_removeAccount->setEnabled(hasSelection && !m_authorizationBusy);
    }
}

void SettingsWindow::saveNotificationSettings()
{
    if (m_snapshot.isEmpty())
        return;
    AppConfig config;
    config.notifications.enabled = m_notificationsEnabled->isChecked();
    config.notifications.pollIntervalMinutes = m_pollInterval->value();
    config.notifications.includeUpdates = m_includeUpdates->isChecked();
    config.notifications.showPreview = m_showPreview->isChecked();
    emit commandRequested({{"action", "notifications"},
                           {"notifications", appConfigToJson(config).value("notifications")}});
}

void SettingsWindow::updateIntervalHint()
{
    if (m_intervalHint && m_pollInterval) {
        m_intervalHint->setText(
            QStringLiteral("(%1)").arg(intervalDescription(m_pollInterval->value())));
    }
}

void SettingsWindow::checkNow()
{
    if (!m_snapshot.isEmpty())
        emit commandRequested({{"action", "check"}});
}

QString SettingsWindow::selectedAccountId() const
{
    if (!m_accounts) {
        return QString();
    }
    const QTreeWidgetItem *item = m_accounts->currentItem();
    if (!item) {
        return QString();
    }
    return item->data(0, Qt::UserRole).toString();
}

void SettingsWindow::removeSelectedAccount()
{
    if (m_snapshot.isEmpty()) {
        return;
    }
    const QString accountId = selectedAccountId();
    if (accountId.isEmpty()) {
        return;
    }

    QString email;
    for (const AccountConfig &account : m_remoteConfig.accounts) {
        if (account.id == accountId) {
            email = account.email;
            break;
        }
    }
    const QString label = email.isEmpty() ? accountId : email;

    bool confirmed = false;
    if (m_confirmRemoval) {
        confirmed = m_confirmRemoval(label);
    } else {
        confirmed = QMessageBox::question(
                       this, QStringLiteral("Remove account"),
                       QStringLiteral("Remove %1? Its local synchronization history will "
                                      "also be deleted.")
                           .arg(label),
                       QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
            == QMessageBox::Yes;
    }
    if (!confirmed)
        return;
    emit commandRequested({{"action", "remove"}, {"id", accountId}});
}
