#pragma once

#include <QCheckBox>
#include <QIcon>
#include <QPalette>

namespace SettingsStyle {
inline constexpr QRgb background = 0x121315;
inline constexpr QRgb panel = 0x1d1f22;
inline constexpr QRgb line = 0x33363a;
inline constexpr QRgb text = 0xf3f4f5;
inline constexpr QRgb muted = 0xa6aab1;
inline constexpr QRgb accent = 0xb1e858;
inline constexpr QRgb danger = 0xff9292;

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
