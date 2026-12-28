#pragma once

#include "config/AppConfig.h"

#include <QDialog>
#include <QJsonObject>

class QLabel;
class QLineEdit;
class QPushButton;
class QWidget;

namespace AccountDialogs {

// Displays a dark frameless confirmation dialog styled identically to SettingsWindow.
bool confirmAction(QWidget *parent,
                   const QString &title,
                   const QString &heading,
                   const QString &details,
                   const QString &confirmLabel,
                   bool destructive = true);

// Modal dark dialog for editing an account's display name and optional Pub/Sub settings.
// Emits only the changed keys via changedPatch() (using JSON null to clear Pub/Sub).
class AccountEditDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit AccountEditDialog(const AccountConfig &account, QWidget *parent = nullptr);
    AccountEditDialog(const AccountConfig &account,
                      const QString &defaultModeSummary,
                      const QString &defaultTopic,
                      const QString &defaultSubscription,
                      QWidget *parent = nullptr);

    QJsonObject changedPatch() const { return m_patch; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private slots:
    void clearPubSub();
    void tryAccept();

private:
    AccountConfig m_original;
    QLineEdit *m_displayName = nullptr;
    QLineEdit *m_topic = nullptr;
    QLineEdit *m_subscription = nullptr;
    QPushButton *m_toggleAdvanced = nullptr;
    QWidget *m_advancedPanel = nullptr;
    QLabel *m_error = nullptr;
    QJsonObject m_patch;
};

} // namespace AccountDialogs
