#include "ui/AccountDialogs.h"

#include "ui/SettingsStyle.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QVBoxLayout>
#include <QWindow>

using SettingsStyle::ActionButton;
using SettingsStyle::applyCleanFont;
using SettingsStyle::deviceScale;
using SettingsStyle::paintButton;
using SettingsStyle::paintWindowShell;

namespace AccountDialogs {

namespace {
class MessageChromeFilter final : public QObject
{
public:
    explicit MessageChromeFilter(QMessageBox *dialog) : QObject(dialog), m_dialog(dialog) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (watched == m_dialog) {
            if (event->type() == QEvent::Paint) {
                QPainter painter(m_dialog);
                paintWindowShell(painter, QRectF(m_dialog->rect()), 12.0, 0.0,
                                 m_dialog->isActiveWindow());
                return true;
            }
            if (event->type() == QEvent::MouseButtonPress) {
                auto *me = static_cast<QMouseEvent *>(event);
                if (me->button() == Qt::LeftButton && m_dialog->windowHandle()) {
                    m_dialog->windowHandle()->startSystemMove();
                    return true;
                }
            }
            return false;
        }
        if (auto *btn = qobject_cast<QPushButton *>(watched)) {
            if (event->type() == QEvent::Enter) {
                btn->setProperty("_khatHover", true);
                btn->update();
            } else if (event->type() == QEvent::Leave) {
                btn->setProperty("_khatHover", false);
                btn->update();
            } else if (event->type() == QEvent::Paint) {
                QPainter painter(btn);
                const bool destructive = btn->property("destructive").toBool();
                const bool enabled = btn->isEnabled();
                QFont f = btn->font();
                f.setWeight(QFont::DemiBold);
                applyCleanFont(f);
                paintButton(painter, btn->rect(), deviceScale(btn),
                            destructive ? SettingsStyle::ButtonRole::Destructive
                                        : SettingsStyle::ButtonRole::Secondary,
                            btn->text(), QIcon(), QSize(), f, enabled,
                            btn->property("_khatHover").toBool() && enabled,
                            btn->isDown() && enabled, btn->hasFocus() && enabled);
                return true;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QMessageBox *m_dialog;
};

QLabel *fieldLabel(const QString &text, QWidget *parent, bool secondary = false)
{
    auto *lbl = new QLabel(text, parent);
    lbl->setTextFormat(Qt::PlainText);
    lbl->setProperty("secondary", secondary);
    lbl->setWordWrap(true);
    QFont f = lbl->font();
    applyCleanFont(f);
    if (secondary && f.pointSizeF() > 0) {
        f.setPointSizeF(f.pointSizeF() * 0.88);
    } else if (!secondary) {
        f.setWeight(QFont::DemiBold);
        if (f.pointSizeF() > 0) {
            f.setPointSizeF(f.pointSizeF() * 0.92);
        }
    }
    lbl->setFont(f);
    return lbl;
}
} // namespace

bool confirmAction(QWidget *parent,
                   const QString &title,
                   const QString &heading,
                   const QString &details,
                   const QString &confirmLabel,
                   bool destructive)
{
    QMessageBox dialog(parent);
    dialog.setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    dialog.setAttribute(Qt::WA_TranslucentBackground);
    dialog.setAttribute(Qt::WA_NoSystemBackground);
    if (parent) {
        dialog.setPalette(parent->palette());
        dialog.setStyleSheet(parent->styleSheet());
    } else {
        dialog.setPalette(SettingsStyle::darkPalette());
        dialog.setStyleSheet(SettingsStyle::styleSheet());
    }
    dialog.setWindowTitle(title);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setText(heading);
    if (!details.isEmpty()) {
        dialog.setInformativeText(details);
    }
    auto *chrome = new MessageChromeFilter(&dialog);
    dialog.installEventFilter(chrome);
    auto *confirm = new QPushButton(confirmLabel);
    confirm->setProperty("destructive", destructive);
    confirm->setMinimumSize(92, 32);
    confirm->setCursor(Qt::PointingHandCursor);
    dialog.addButton(confirm, destructive ? QMessageBox::DestructiveRole : QMessageBox::AcceptRole);
    auto *cancel = dialog.addButton(QMessageBox::Cancel);
    cancel->setIcon(QIcon());
    cancel->setMinimumSize(84, 32);
    cancel->setCursor(Qt::PointingHandCursor);
    confirm->installEventFilter(chrome);
    cancel->installEventFilter(chrome);
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.setContentsMargins(10, 10, 14, 12);
    dialog.exec();
    return dialog.clickedButton() == confirm;
}

AccountEditDialog::AccountEditDialog(const AccountConfig &account, QWidget *parent)
    : AccountEditDialog(account, QString(), QString(), QString(), parent)
{
}

AccountEditDialog::AccountEditDialog(const AccountConfig &account,
                                     const QString &defaultModeSummary,
                                     const QString &defaultTopic,
                                     const QString &defaultSubscription,
                                     QWidget *parent)
    : QDialog(parent)
    , m_original(account)
{
    setWindowTitle(QStringLiteral("Edit account"));
    setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_NoSystemBackground);
    setPalette(SettingsStyle::darkPalette());
    setStyleSheet(SettingsStyle::styleSheet());
    setMinimumWidth(450);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(24, 22, 24, 20);
    root->setSpacing(10);

    auto *title = new QLabel(QStringLiteral("Edit %1").arg(account.email), this);
    title->setTextFormat(Qt::PlainText);
    QFont tf = title->font();
    tf.setWeight(QFont::DemiBold);
    if (tf.pointSizeF() > 0) {
        tf.setPointSizeF(tf.pointSizeF() * 1.15);
    }
    applyCleanFont(tf);
    title->setFont(tf);
    root->addWidget(title);

    root->addSpacing(4);
    root->addWidget(fieldLabel(QStringLiteral("Display name"), this));
    m_displayName = new QLineEdit(account.displayName, this);
    m_displayName->setObjectName(QStringLiteral("editDisplayName"));
    m_displayName->setPlaceholderText(account.email);
    root->addWidget(m_displayName);

    const QString summary = !defaultModeSummary.isEmpty()
        ? defaultModeSummary
        : (!defaultTopic.isEmpty()
               ? QStringLiteral("Pub/Sub default: %1").arg(defaultTopic)
               : QStringLiteral("Instant push uses your default relay or BYOK project when "
                                "configured, falling back to polling automatically."));
    auto *modeSummary = fieldLabel(summary, this, true);
    modeSummary->setObjectName(QStringLiteral("editPubSubSummary"));
    root->addWidget(modeSummary);

    const bool startExpanded = !account.pubsubTopic.isEmpty()
        || !account.pubsubSubscription.isEmpty()
        || (defaultModeSummary.isEmpty() && defaultTopic.isEmpty());
    m_toggleAdvanced = new ActionButton(
        ActionButton::Role::Secondary,
        startExpanded ? QStringLiteral("Hide advanced Pub/Sub overrides")
                      : QStringLiteral("Advanced / Custom BYOK Pub/Sub"),
        this);
    m_toggleAdvanced->setObjectName(QStringLiteral("toggleAdvancedPubSubButton"));
    root->addWidget(m_toggleAdvanced, 0, Qt::AlignLeft);

    m_advancedPanel = new QWidget(this);
    auto *advLayout = new QVBoxLayout(m_advancedPanel);
    advLayout->setContentsMargins(0, 4, 0, 0);
    advLayout->setSpacing(8);
    advLayout->addWidget(fieldLabel(QStringLiteral("Pub/Sub topic override (BYOK)"), m_advancedPanel));
    m_topic = new QLineEdit(account.pubsubTopic, m_advancedPanel);
    m_topic->setObjectName(QStringLiteral("editPubSubTopic"));
    m_topic->setPlaceholderText(defaultTopic.isEmpty()
                                    ? QStringLiteral("Auto-derived when default project is set")
                                    : defaultTopic);
    advLayout->addWidget(m_topic);

    advLayout->addWidget(fieldLabel(QStringLiteral("Pub/Sub subscription override (BYOK)"), m_advancedPanel));
    m_subscription = new QLineEdit(account.pubsubSubscription, m_advancedPanel);
    m_subscription->setObjectName(QStringLiteral("editPubSubSubscription"));
    m_subscription->setPlaceholderText(defaultSubscription.isEmpty()
                                           ? QStringLiteral("Defaults to <topic>-sub")
                                           : defaultSubscription);
    advLayout->addWidget(m_subscription);

    advLayout->addWidget(fieldLabel(
        QStringLiteral("Leave empty to use default automatic push (or auto-derived BYOK "
                       "resources). Explicit BYOK overrides require a dedicated topic and "
                       "pull subscription in the same Google Cloud project."),
        m_advancedPanel, true));
    m_advancedPanel->setVisible(startExpanded);
    root->addWidget(m_advancedPanel);

    connect(m_toggleAdvanced, &QPushButton::clicked, this, [this] {
        const bool next = !m_advancedPanel->isVisible();
        m_advancedPanel->setVisible(next);
        m_toggleAdvanced->setText(next ? QStringLiteral("Hide advanced Pub/Sub overrides")
                                       : QStringLiteral("Advanced / Custom BYOK Pub/Sub"));
        adjustSize();
    });

    m_error = new QLabel(this);
    m_error->setObjectName(QStringLiteral("editAccountError"));
    m_error->setTextFormat(Qt::PlainText);
    m_error->setWordWrap(true);
    auto ep = m_error->palette();
    ep.setColor(QPalette::WindowText, SettingsStyle::danger);
    m_error->setPalette(ep);
    m_error->hide();
    root->addWidget(m_error);

    root->addSpacing(8);
    auto *buttons = new QHBoxLayout;
    buttons->setSpacing(8);
    auto *clearBtn = new ActionButton(ActionButton::Role::Secondary,
                                      QStringLiteral("Clear Pub/Sub"), this);
    clearBtn->setObjectName(QStringLiteral("clearPubSubButton"));
    auto *cancelBtn = new ActionButton(ActionButton::Role::Secondary,
                                       QStringLiteral("Cancel"), this);
    cancelBtn->setObjectName(QStringLiteral("cancelEditButton"));
    auto *saveBtn = new ActionButton(ActionButton::Role::Primary,
                                     QStringLiteral("Save"), this);
    saveBtn->setObjectName(QStringLiteral("saveEditButton"));
    saveBtn->setDefault(true);

    buttons->addWidget(clearBtn);
    buttons->addStretch();
    buttons->addWidget(cancelBtn);
    buttons->addWidget(saveBtn);
    root->addLayout(buttons);

    connect(clearBtn, &QPushButton::clicked, this, &AccountEditDialog::clearPubSub);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, this, &AccountEditDialog::tryAccept);
}

void AccountEditDialog::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    paintWindowShell(painter, QRectF(rect()), 12.0, 0.0, isActiveWindow());
}

void AccountEditDialog::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && windowHandle()) {
        windowHandle()->startSystemMove();
        event->accept();
        return;
    }
    QDialog::mousePressEvent(event);
}

void AccountEditDialog::clearPubSub()
{
    m_topic->clear();
    m_subscription->clear();
    m_error->hide();
}

void AccountEditDialog::tryAccept()
{
    const QString name = m_displayName->text().trimmed();
    const QString topic = m_topic->text().trimmed();
    const QString sub = m_subscription->text().trimmed();

    AppConfig testCfg = defaultAppConfig();
    AccountConfig candidate = m_original;
    candidate.displayName = name;
    candidate.pubsubTopic = topic;
    candidate.pubsubSubscription = sub;
    testCfg.accounts.append(candidate);

    const QStringList errs = validateAppConfig(testCfg);
    if (!errs.isEmpty()) {
        m_error->setText(errs.join(QStringLiteral(" ")));
        m_error->show();
        return;
    }

    QJsonObject patch;
    if (name != m_original.displayName) {
        patch.insert(QStringLiteral("display_name"), name);
    }
    if (topic != m_original.pubsubTopic) {
        patch.insert(QStringLiteral("pubsub_topic"),
                     topic.isEmpty() ? QJsonValue::Null : QJsonValue(topic));
    }
    if (sub != m_original.pubsubSubscription) {
        patch.insert(QStringLiteral("pubsub_subscription"),
                     sub.isEmpty() ? QJsonValue::Null : QJsonValue(sub));
    }
    m_patch = patch;
    accept();
}

} // namespace AccountDialogs
