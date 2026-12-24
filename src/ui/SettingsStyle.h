#pragma once

#include <QCheckBox>
#include <QIcon>
#include <QPalette>

namespace SettingsStyle {
inline constexpr QRgb background = 0x171615;
inline constexpr QRgb panel = 0x232220;
inline constexpr QRgb line = 0x3c3a36;
inline constexpr QRgb text = 0xf3f0e9;
inline constexpr QRgb muted = 0xb5b0a7;
inline constexpr QRgb accent = 0xb6cf82;
inline constexpr QRgb danger = 0xf09c8d;

QPalette darkPalette();
QString styleSheet();

enum class Symbol { Account, Bell, Activity, Add, Refresh, Trash, Lock, Mail, Clock, Check, Alert };
QIcon icon(Symbol symbol, QRgb color = muted);

class Switch final : public QCheckBox
{
public:
    explicit Switch(const QString &label, QWidget *parent);
    QSize sizeHint() const override;

protected:
    bool hitButton(const QPoint &point) const override;
    void paintEvent(QPaintEvent *) override;
};
} // namespace SettingsStyle
