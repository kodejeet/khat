#include "ui/SettingsWindow.h"

#include "app/OpenUrl.h"
#include "config/ConfigStore.h"
#include "ui/AccountDelegate.h"
#include "ui/SettingsStyle.h"

#include <QAction>
#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QDateTime>
#include <QHash>
#include <QHeaderView>
#include <QKeySequence>
#include <QJsonArray>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <utility>

using SettingsStyle::Symbol;
using SettingsStyle::icon;

namespace {
QLabel *label(const QString &text, QWidget *parent, bool secondary = false)
{
    auto *result = new QLabel(text, parent);
    result->setTextFormat(Qt::PlainText);
    result->setProperty("secondary", secondary);
    result->setWordWrap(true);
    return result;
}

void emphasize(QWidget *widget, qreal scale = 1)
{
    QFont font = widget->font();
    font.setWeight(scale > 1 ? QFont::Bold : QFont::DemiBold);
    if (font.pointSizeF() > 0)
        font.setPointSizeF(font.pointSizeF() * scale);
    else
        font.setPixelSize(qRound(font.pixelSize() * scale));
    widget->setFont(font);
}

void setTextColor(QLabel *label, QRgb color)
{
    auto palette = label->palette();
    palette.setColor(QPalette::WindowText, color);
    label->setPalette(palette);
}

QLabel *symbolLabel(Symbol symbol, QWidget *parent, int size = 19, QRgb color = SettingsStyle::muted)
{
    auto *result = new QLabel(parent);
    result->setFixedSize(size, size);
    result->setScaledContents(true);
    result->setPixmap(icon(symbol, color).pixmap(72, 72));
    return result;
}

QPushButton *actionButton(const QString &name, const QString &text, Symbol symbol, QWidget *parent)
{
    auto *button = new QPushButton(icon(symbol, SettingsStyle::background), text, parent);
    button->setObjectName(name);
    button->setProperty("primary", true);
    button->setCursor(Qt::PointingHandCursor);
    return button;
}

QVBoxLayout *pageLayout(QWidget *page, const QString &title, const QString &subtitle,
                        QWidget *action = nullptr)
{
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(30, 30, 30, 24);
    layout->setSpacing(10);
    auto *header = new QHBoxLayout;
    auto *heading = new QLabel(title, page);
    emphasize(heading, 1.8);
    header->addWidget(heading, 1);
    heading->setMinimumHeight(38);
    if (action)
        header->addWidget(action);
    layout->addLayout(header);
    layout->addWidget(label(subtitle, page, true));
    layout->addSpacing(6);
    return layout;
}

QVBoxLayout *groupLayout(QVBoxLayout *page)
{
    auto *group = new QFrame;
    group->setObjectName(QStringLiteral("group"));
    auto *layout = new QVBoxLayout(group);
    layout->setContentsMargins(18, 2, 18, 2);
    layout->setSpacing(0);
    page->addWidget(group);
    return layout;
}

QHBoxLayout *groupRow(QVBoxLayout *group, Symbol symbol)
{
    if (group->count()) {
        auto *line = new QFrame;
        line->setObjectName(QStringLiteral("divider"));
        line->setFixedHeight(1);
        group->addWidget(line);
    }
    auto *row = new QHBoxLayout;
    row->setContentsMargins(0, 15, 0, 15);
    row->setSpacing(14);
    row->addWidget(symbolLabel(symbol, group->parentWidget()));
    group->addLayout(row);
    return row;
}

QScrollArea *scrollable(QWidget *page)
{
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    page->setPalette(SettingsStyle::darkPalette());
    scroll->setWidget(page);
    return scroll;
}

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
    resize(760, 480);
    setPalette(SettingsStyle::darkPalette());
    setStyleSheet(SettingsStyle::styleSheet());
    buildUi();
    installCloseShortcut();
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
    auto *root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *sidebar = new QFrame(this);
    sidebar->setObjectName(QStringLiteral("sidebar"));
    sidebar->setMinimumWidth(176);
    auto *navigation = new QVBoxLayout(sidebar);
    navigation->setContentsMargins(12, 26, 12, 24);
    navigation->setSpacing(5);
    auto *brand = new QHBoxLayout;
    brand->setContentsMargins(12, 0, 0, 0);
    brand->setSpacing(10);
    auto *logo = new QLabel(sidebar);
    auto mark = windowIcon().pixmap(QSize(36, 36), devicePixelRatioF());
    if (!mark.isNull()) {
        // Mute the sidebar mark without changing the desktop icon.
        QPainter tint(&mark);
        tint.setCompositionMode(QPainter::CompositionMode_SourceAtop);
        tint.fillRect(mark.rect(), QColor(170, 159, 136, 68));
    }
    logo->setPixmap(mark);
    brand->addWidget(logo);
    auto *name = new QLabel(QStringLiteral("khat"), sidebar);
    emphasize(name, 1.55);
    brand->addWidget(name, 1);
    navigation->addLayout(brand);
    navigation->addSpacing(27);

    auto *pages = new QStackedWidget(this);
    auto *buttons = new QButtonGroup(sidebar);
    auto addSection = [&](const QString &title, Symbol symbol) {
        auto *button = new QPushButton(icon(symbol), title, sidebar);
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setIconSize({19, 19});
        button->setProperty("nav", true);
        buttons->addButton(button, buttons->buttons().size());
        navigation->addWidget(button);
    };
    addSection(QStringLiteral("Accounts"), Symbol::Account);
    addSection(QStringLiteral("Notifications"), Symbol::Bell);
    addSection(QStringLiteral("Status"), Symbol::Activity);
    buttons->button(0)->setChecked(true);
    navigation->addStretch();
    m_networkState = label({}, sidebar);
    m_networkState->setObjectName(QStringLiteral("networkState"));
    m_networkState->setContentsMargins(15, 0, 0, 0);
    navigation->addWidget(m_networkState);

    pages->addWidget(scrollable(buildAccountsPage()));
    pages->addWidget(scrollable(buildNotificationsPage()));
    pages->addWidget(scrollable(buildStatusPage()));
    root->addWidget(sidebar);
    root->addWidget(pages, 1);
    connect(buttons, &QButtonGroup::idToggled, pages, [pages](int index, bool checked) {
        if (checked)
            pages->setCurrentIndex(index);
    });

    for (int direction : {-1, 1}) {
        auto *cycle = new QAction(this);
        cycle->setShortcuts(direction == 1 ? QKeySequence::NextChild : QKeySequence::PreviousChild);
        connect(cycle, &QAction::triggered, this, [buttons, pages, direction] {
            const int count = pages->count();
            auto *button = buttons->button((pages->currentIndex() + count + direction) % count);
            button->setFocus(Qt::ShortcutFocusReason);
            button->click();
        });
        addAction(cycle);
    }
    updateIntervalHint();
    updateAccountButtons();
}

QWidget *SettingsWindow::buildAccountsPage()
{
    auto *page = new QWidget;
    m_addAccount = actionButton(QStringLiteral("addAccountButton"), QStringLiteral("Add Account..."),
                                Symbol::Add, page);
    auto *layout = pageLayout(page, QStringLiteral("Accounts"),
                              QStringLiteral("Each Gmail account syncs independently."), m_addAccount);
    m_accountMessage = label({}, page);
    m_accountMessage->setObjectName(QStringLiteral("accountMessage"));
    m_accountMessage->hide();
    layout->addWidget(m_accountMessage);

    m_emptyAccounts = new QWidget(page);
    m_emptyAccounts->setObjectName(QStringLiteral("emptyAccounts"));
    auto *empty = new QVBoxLayout(m_emptyAccounts);
    empty->setSpacing(8);
    empty->addStretch();
    empty->addWidget(symbolLabel(Symbol::Mail, page, 48, SettingsStyle::accent), 0, Qt::AlignHCenter);
    auto *title = label(QStringLiteral("No accounts yet"), page);
    emphasize(title, 1.2);
    empty->addWidget(title, 0, Qt::AlignHCenter);
    auto *hint = label(QStringLiteral("Add a Gmail account to get desktop notifications."), page, true);
    hint->setAlignment(Qt::AlignCenter);
    empty->addWidget(hint);
    empty->addStretch();
    layout->addWidget(m_emptyAccounts, 1);

    m_accounts = new QTreeWidget(page);
    m_accounts->setObjectName(QStringLiteral("accountsTree"));
    m_accounts->setAccessibleName(QStringLiteral("Gmail accounts"));
    m_accounts->setHeaderLabels({QStringLiteral("Account"), QStringLiteral("Last synchronization")});
    m_accounts->setHeaderHidden(true);
    m_accounts->setRootIsDecorated(false);
    m_accounts->setUniformRowHeights(true);
    m_accounts->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
    m_accounts->setMouseTracking(true);
    m_accounts->setSelectionMode(QAbstractItemView::SingleSelection);
    m_accounts->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_accounts->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_accounts->header()->setStretchLastSection(false);
    m_accounts->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    m_accounts->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    m_accounts->setColumnWidth(1, 174);
    m_accounts->setItemDelegate(new AccountDelegate(m_accounts));
    m_accounts->hide();
    layout->addWidget(m_accounts, 1);

    auto *actions = new QHBoxLayout;
    actions->setSpacing(6);
    m_reauthorize = new QPushButton(icon(Symbol::Refresh, SettingsStyle::text),
                                    QStringLiteral("Reauthorize..."), page);
    m_reauthorize->setObjectName(QStringLiteral("reauthorizeButton"));
    m_removeAccount = new QPushButton(icon(Symbol::Trash, SettingsStyle::danger),
                                      QStringLiteral("Remove..."), page);
    m_removeAccount->setObjectName(QStringLiteral("removeAccountButton"));
    m_removeAccount->setProperty("destructive", true);
    for (auto *button : {m_reauthorize, m_removeAccount}) {
        button->setCursor(Qt::PointingHandCursor);
        button->hide();
        actions->addWidget(button);
    }
    actions->addStretch();
    layout->addLayout(actions);
    layout->addStretch();

    auto *privacyRow = new QHBoxLayout;
    privacyRow->setSpacing(7);
    privacyRow->addWidget(symbolLabel(Symbol::Lock, page, 16));
    auto *privacy = label(
        QStringLiteral("Gmail access is read-only. &nbsp; "
                       "<a href=\"https://kodejeet.github.io/khat/privacy.html\">Privacy Policy</a>"),
        page, true);
    privacy->setObjectName(QStringLiteral("privacyNotice"));
    privacy->setTextFormat(Qt::RichText);
    privacy->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    privacy->setOpenExternalLinks(false);
    privacyRow->addWidget(privacy, 1);
    layout->addLayout(privacyRow);
    connect(privacy, &QLabel::linkActivated, this,
            [](const QString &url) { openDesktopUrl(QUrl(url)); });

    connect(m_addAccount, &QPushButton::clicked, this, &SettingsWindow::addAccountRequested);
    connect(m_reauthorize, &QPushButton::clicked, this, [this] {
        const QString id = selectedAccountId();
        if (!id.isEmpty())
            emit reauthorizeAccountRequested(id);
    });
    connect(m_removeAccount, &QPushButton::clicked, this, &SettingsWindow::removeSelectedAccount);
    connect(m_accounts, &QTreeWidget::itemSelectionChanged, this, &SettingsWindow::updateAccountButtons);
    return page;
}

QWidget *SettingsWindow::buildNotificationsPage()
{
    auto *page = new QWidget;
    auto *layout = pageLayout(page, QStringLiteral("Notifications"),
                              QStringLiteral("Changes are saved automatically."));
    auto *group = groupLayout(layout);

    auto addSwitch = [&](const QString &name, Symbol symbol, const QString &title,
                         const QString &description) {
        auto *row = groupRow(group, symbol);
        auto *copy = new QVBoxLayout;
        copy->setSpacing(3);
        auto *heading = label(title, page);
        emphasize(heading);
        copy->addWidget(heading);
        copy->addWidget(label(description, page, true));
        row->addLayout(copy, 1);
        auto *control = new SettingsStyle::Switch(title, page);
        control->setObjectName(name);
        control->setAccessibleDescription(description);
        heading->setBuddy(control);
        row->addWidget(control);
        connect(control, &QCheckBox::toggled, this, &SettingsWindow::saveNotificationSettings);
        return control;
    };
    m_notificationsEnabled = addSwitch(
        QStringLiteral("notificationsEnabledCheck"), Symbol::Bell,
        QStringLiteral("Desktop notifications"), QStringLiteral("Show alerts for new mail."));
    m_showPreview = addSwitch(
        QStringLiteral("showPreviewCheck"), Symbol::Mail,
        QStringLiteral("Message preview"), QStringLiteral("Show a snippet of each message."));
    m_includeUpdates = addSwitch(
        QStringLiteral("includeUpdatesCheck"), Symbol::Activity,
        QStringLiteral("Updates category"), QStringLiteral("Include Gmail’s Updates tab."));

    auto *intervalRow = groupRow(group, Symbol::Clock);
    auto *copy = new QVBoxLayout;
    copy->setSpacing(3);
    auto *intervalTitle = label(QStringLiteral("Check interval"), page);
    emphasize(intervalTitle);
    copy->addWidget(intervalTitle);
    m_intervalHint = label({}, page, true);
    m_intervalHint->setObjectName(QStringLiteral("intervalHint"));
    copy->addWidget(m_intervalHint);
    intervalRow->addLayout(copy, 1);
    m_pollInterval = new QSpinBox(page);
    m_pollInterval->setObjectName(QStringLiteral("pollIntervalSpin"));
    m_pollInterval->setAccessibleName(intervalTitle->text());
    m_pollInterval->setRange(kMinPollIntervalMinutes, kMaxPollIntervalMinutes);
    m_pollInterval->setSuffix(QStringLiteral(" min"));
    m_pollInterval->setKeyboardTracking(false);
    m_pollInterval->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_pollInterval->setAlignment(Qt::AlignCenter);
    m_pollInterval->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
    intervalTitle->setBuddy(m_pollInterval);
    auto *stepper = new QHBoxLayout;
    stepper->setSpacing(0);
    auto stepButton = [&](const QString &symbol, const QString &description) {
        auto *button = new QPushButton(symbol, page);
        button->setAccessibleName(description);
        button->setAutoRepeat(true);
        button->setCursor(Qt::PointingHandCursor);
        button->setFixedWidth(34);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Minimum);
        return button;
    };
    m_decrease = stepButton(QStringLiteral("−"), QStringLiteral("Decrease interval"));
    m_decrease->setObjectName(QStringLiteral("decreaseInterval"));
    m_increase = stepButton(QStringLiteral("+"), QStringLiteral("Increase interval"));
    m_increase->setObjectName(QStringLiteral("increaseInterval"));
    connect(m_decrease, &QPushButton::clicked, m_pollInterval, &QSpinBox::stepDown);
    connect(m_increase, &QPushButton::clicked, m_pollInterval, &QSpinBox::stepUp);
    stepper->addWidget(m_decrease);
    stepper->addWidget(m_pollInterval);
    stepper->addWidget(m_increase);
    QWidget::setTabOrder(m_decrease, m_pollInterval);
    QWidget::setTabOrder(m_pollInterval, m_increase);
    intervalRow->addLayout(stepper);

    m_settingsError = label({}, page);
    m_settingsError->setObjectName(QStringLiteral("settingsError"));
    m_settingsError->hide();
    layout->addWidget(m_settingsError);
    layout->addStretch();
    connect(m_pollInterval, &QSpinBox::valueChanged, this, &SettingsWindow::saveNotificationSettings);
    connect(m_pollInterval, &QSpinBox::valueChanged, this, &SettingsWindow::updateIntervalHint);
    return page;
}

QWidget *SettingsWindow::buildStatusPage()
{
    auto *page = new QWidget;
    m_checkNow = actionButton(QStringLiteral("checkNowButton"), QStringLiteral("Check now"),
                              Symbol::Refresh, page);
    auto *layout = pageLayout(page, QStringLiteral("Status"),
                              QStringLiteral("Connection and sync activity across all accounts."), m_checkNow);
    auto *group = groupLayout(layout);
    auto addValue = [&](const QString &name, Symbol symbol, const QString &title) {
        auto *row = groupRow(group, symbol);
        auto *key = label(title, page, true);
        key->setMinimumHeight(30);
        auto *value = label({}, page);
        value->setObjectName(name);
        value->setAccessibleName(title);
        value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        row->addWidget(key, 2);
        row->addWidget(value, 3);
        return value;
    };
    m_connection = addValue(QStringLiteral("connectionValue"), Symbol::Activity,
                             QStringLiteral("Connection"));
    m_lastSync = addValue(QStringLiteral("lastSyncValue"), Symbol::Check,
                           QStringLiteral("Last successful sync"));
    m_nextCheck = addValue(QStringLiteral("nextCheckValue"), Symbol::Clock,
                            QStringLiteral("Next scheduled check"));
    m_lastError = addValue(QStringLiteral("lastErrorValue"), Symbol::Alert,
                            QStringLiteral("Last error"));
    layout->addStretch();
    connect(m_checkNow, &QPushButton::clicked, this, &SettingsWindow::checkNow);
    return page;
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
    if (!message.isEmpty()) {
        QFont font = m_accountMessage->font();
        font.setBold(error);
        m_accountMessage->setFont(font);
        setTextColor(m_accountMessage, error ? SettingsStyle::danger : SettingsStyle::accent);
    }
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
        const QString name = account.displayName.simplified();
        const bool hasName = !name.isEmpty() && name != account.email;
        auto *item = new QTreeWidgetItem(m_accounts);
        const QString label = hasName ? QStringLiteral("%1 <%2>").arg(name, account.email)
                                      : account.email;
        item->setText(0, label);
        item->setData(0, Qt::UserRole, account.id);
        item->setData(0, AccountDelegate::Title, hasName ? name : account.email);
        item->setData(0, AccountDelegate::Detail, hasName ? account.email : QString());
        item->setToolTip(0, QStringLiteral("<qt>%1</qt>").arg(label.toHtmlEscaped()));

        const auto state = states.value(account.id);
        const auto error = state.value("error").toString();
        const auto last = state.value("last").toInteger();
        QString status = QStringLiteral("Not synced yet");
        QString detail;
        QRgb color = SettingsStyle::muted;
        if (!account.enabled) {
            status = QStringLiteral("Disabled");
        } else if (!error.isEmpty()) {
            status = QStringLiteral("Error");
            detail = error.simplified();
            color = SettingsStyle::danger;
        } else if (last > 0) {
            status = QStringLiteral("Synced");
            detail = formatEpoch(last);
            color = SettingsStyle::accent;
        } else if (state.value("baseline").toBool()) {
            status = QStringLiteral("Baseline ready");
        }
        item->setText(1, detail.isEmpty() ? status : status + ' ' + detail);
        item->setData(1, AccountDelegate::Title, status);
        item->setData(1, AccountDelegate::Detail, detail);
        item->setForeground(1, QColor(color));
        item->setToolTip(1, QStringLiteral("<qt>%1</qt>").arg(item->text(1).toHtmlEscaped()));
        if (account.id == previousId) {
            selectedItem = item;
        }
    }

    const int count = m_accounts->topLevelItemCount();
    m_emptyAccounts->setVisible(count == 0);
    m_accounts->setVisible(count > 0);
    m_reauthorize->setVisible(count > 0);
    m_removeAccount->setVisible(count > 0);
    if (count > 0) {
        const int height = m_accounts->sizeHintForRow(0);
        m_accounts->setMinimumHeight(height);
        m_accounts->setMaximumHeight(height * count);
    }
    if (!selectedItem && count > 0) {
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
    const QRgb connectionColor = connection == "Online" ? SettingsStyle::accent
                               : connection == "Offline" ? SettingsStyle::danger
                                                         : SettingsStyle::muted;
    m_networkState->setText(QStringLiteral("●  ") + connection);
    setTextColor(m_networkState, connectionColor);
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
    m_checkNow->setText(checking ? QStringLiteral("Checking…") : QStringLiteral("Check now"));
    m_checkNow->setEnabled(running && !checking && online);

    setTextColor(m_lastError, lastError.isEmpty() ? SettingsStyle::text : SettingsStyle::danger);
    m_lastError->setText(lastError.isEmpty() ? QStringLiteral("None") : lastError.left(500));
    m_lastError->setToolTip(lastError.isEmpty() ? QString() :
                            QStringLiteral("<qt>%1</qt>").arg(m_lastError->text().toHtmlEscaped()));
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
        m_decrease->setEnabled(m_pollInterval->value() > kMinPollIntervalMinutes);
        m_increase->setEnabled(m_pollInterval->value() < kMaxPollIntervalMinutes);
        m_intervalHint->setText(
            QStringLiteral("Every %1").arg(intervalDescription(m_pollInterval->value())));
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
        QMessageBox dialog(this);
        dialog.setPalette(palette());
        dialog.setWindowTitle(QStringLiteral("Remove account"));
        dialog.setTextFormat(Qt::PlainText);
        dialog.setText(QStringLiteral("Remove %1?").arg(label));
        dialog.setInformativeText(QStringLiteral("This also deletes its local sync history."));
        auto *remove = new QPushButton(QStringLiteral("Remove"));
        remove->setProperty("destructive", true);
        dialog.addButton(remove, QMessageBox::DestructiveRole);
        dialog.addButton(QMessageBox::Cancel)->setIcon(QIcon());
        dialog.setDefaultButton(QMessageBox::Cancel);
        dialog.exec();
        confirmed = dialog.clickedButton() == remove;
    }
    if (!confirmed)
        return;
    emit commandRequested({{"action", "remove"}, {"id", accountId}});
}
