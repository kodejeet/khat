#pragma once

#include <QCheckBox>
#include <QFrame>
#include <QIcon>
#include <QPalette>
#include <QPushButton>

class QPainterPath;

namespace SettingsStyle {
// Warm, understated dark charcoal palette with muted sage reserved for primary
// actions, active icons, and live status indicators.
inline constexpr QRgb background = 0x161514;
inline constexpr QRgb sidebar = 0x1b1a18;
inline constexpr QRgb panel = 0x21201d;
inline constexpr QRgb panelBottom = 0x1e1d1a;
inline constexpr QRgb elevated = 0x292724;
inline constexpr QRgb line = 0x33312d;
inline constexpr QRgb text = 0xf0ede6;
inline constexpr QRgb secondaryText = 0xc5c0b7;
inline constexpr QRgb muted = 0x97928a;
inline constexpr QRgb subtle = 0x79756e;
inline constexpr QRgb accent = 0x94ad6b;
inline constexpr QRgb accentPressed = 0x7f9659;
inline constexpr QRgb accentInk = 0x151a0d;
inline constexpr QRgb danger = 0xe19182;

struct SurfaceSpec {
    QColor top;
    QColor bottom;
    QColor outerBorder = Qt::transparent;
    int topHighlightAlpha = 20;
    int bottomShadeAlpha = 36;
    int shadowAlpha = 0;
    bool recessed = false;
    bool focusRing = false;
    QColor focusColor = QColor(232, 228, 219, 112);
    qreal focusWidthPx = 1.0; // physical device pixels
};

qreal deviceScale(const QPaintDevice *device);
qreal snapPx(qreal value, qreal dpr);
QRectF snapRect(const QRectF &rect, qreal dpr);
// Continuous rounded-corner path (macOS-style smoothed corners for cards/buttons;
// falls back cleanly to true circular arcs for pills and circles).
QPainterPath continuousRoundedRect(const QRectF &rect, qreal radius);

// Shared device-pixel-aligned surface painter backed by a cached linear-light
// analytic SDF rounded-superellipse rasterizer with 4x4 RGSS boundary sampling:
// smooth Gaussian-like shadow, vertical gradient, exact 1-device-pixel inner
// highlight and bottom shade, and a single crisp non-conflated outer rim.
void paintSurface(QPainter &painter, const QRectF &bounds, qreal radius, const SurfaceSpec &spec);

// Single-pass linear-light analytic circle SDF painter (avatars, status dots).
void paintCircleSdf(QPainter &painter, const QRectF &bounds, const QColor &top,
                    const QColor &bottom, const QColor &border = Qt::transparent,
                    int topHighlightAlpha = 0, int shadowAlpha = 0);

// Shared window-frame painter (used by both the main window and modal dialogs).
void paintWindowShell(QPainter &painter, const QRectF &rect, qreal radius,
                      qreal sidebarWidth, bool active);

// Shared button surface painter (used by ActionButton and QMessageBox buttons).
enum class ButtonRole { Secondary, Primary, Destructive, StepLeft, StepRight };
void paintButton(QPainter &painter, const QRectF &rect, qreal dpr, ButtonRole role,
                 const QString &text, const QIcon &icon, const QSize &iconSize,
                 const QFont &font, bool enabled, bool hovered, bool down, bool focused);

QPalette darkPalette();
QString styleSheet();
void applyCleanFont(QFont &font);

enum class Symbol { Account, Bell, Activity, Add, Refresh, Trash, Lock, Mail, Clock, Check, Alert, Sliders, Edit, Pause, Play, Power };
QIcon icon(Symbol symbol, QRgb color = muted);

class SidebarFrame final : public QFrame
{
public:
    using QFrame::QFrame;

protected:
    void paintEvent(QPaintEvent *event) override;
};

class CardFrame final : public QFrame
{
public:
    using QFrame::QFrame;

protected:
    void paintEvent(QPaintEvent *event) override;
};

class StepperFrame final : public QFrame
{
public:
    explicit StepperFrame(QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *event) override;
};

class StatusDot final : public QWidget
{
    Q_OBJECT

public:
    explicit StatusDot(QWidget *parent = nullptr);
    void setColor(QRgb color);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QColor m_color = QColor(muted);
};

class ActionButton final : public QPushButton
{
public:
    using Role = ButtonRole;

    explicit ActionButton(Role role, const QString &text, QWidget *parent = nullptr);
    ActionButton(Role role, const QIcon &icon, const QString &text, QWidget *parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    Role m_role = Role::Secondary;
    bool m_hovered = false;
};

class NavButton final : public QPushButton
{
public:
    NavButton(Symbol symbol, const QString &text, QWidget *parent = nullptr);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    QIcon m_inactiveIcon;
    QIcon m_activeIcon;
    bool m_hovered = false;
};

class Switch final : public QCheckBox
{
public:
    explicit Switch(const QString &label, QWidget *parent);
    QSize sizeHint() const override;

protected:
    bool hitButton(const QPoint &point) const override;
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    bool m_hovered = false;
};

class WindowControlButton final : public QPushButton
{
public:
    enum class Kind { Minimize, Maximize, Close };

    WindowControlButton(Kind kind, QWidget *parent = nullptr);
    void setMaximized(bool maximized);
    void setWindowActive(bool active);
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    Kind m_kind;
    bool m_maximized = false;
    bool m_windowActive = true;
    bool m_hovered = false;
};
} // namespace SettingsStyle
