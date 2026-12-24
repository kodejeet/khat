#include "ui/SettingsStyle.h"

#include <QPainter>
#include <QPainterPath>

namespace SettingsStyle {
QPalette darkPalette()
{
    QPalette colors{QColor(panel)};
    colors.setColor(QPalette::Window, background);
    colors.setColor(QPalette::WindowText, text);
    colors.setColor(QPalette::Base, background);
    colors.setColor(QPalette::AlternateBase, panel);
    colors.setColor(QPalette::Text, text);
    colors.setColor(QPalette::Button, panel);
    colors.setColor(QPalette::ButtonText, text);
    colors.setColor(QPalette::ToolTipBase, panel);
    colors.setColor(QPalette::ToolTipText, text);
    colors.setColor(QPalette::Highlight, accent);
    colors.setColor(QPalette::HighlightedText, background);
    colors.setColor(QPalette::Link, accent);
    colors.setColor(QPalette::LinkVisited, accent);
    colors.setColor(QPalette::PlaceholderText, muted);
    for (auto role : {QPalette::ButtonText, QPalette::Text, QPalette::WindowText})
        colors.setColor(QPalette::Disabled, role, QColor(0x85898f));
    return colors;
}

QString styleSheet()
{
    return QStringLiteral(R"(
        #sidebar { background: #191a1d; border-right: 1px solid #2b2d31; }
        #group { background: #1d1f22; border: 1px solid #303237; border-radius: 14px; }
        #divider { background: #323438; }
        QLabel[secondary="true"] { color: #a6aab1; }
        #settingsError { color: #ff9292; }
        QTreeWidget, QScrollArea { border: none; background: transparent; }
        QScrollBar:vertical { background: transparent; width: 8px; }
        QScrollBar::handle:vertical { background: #4d5057; border-radius: 4px; min-height: 30px; }
        QScrollBar::handle:vertical:hover { background: #6b7078; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }

        QMessageBox QLabel { min-width: 280px; }
        QPushButton {
            outline: none;
            background: #242629; color: #e8e9eb; border: 1px solid #383b40;
            border-radius: 9px; padding: 8px 14px; font-weight: 600;
        }
        QPushButton:hover { background: #303338; }
        QPushButton:pressed { background: #1c1e21; }
        QPushButton[primary="true"] { color: #152006; background: #b1e858; border-color: #b1e858; }
        QPushButton[primary="true"]:hover { background: #c3f477; border-color: #c3f477; }
        QPushButton[primary="true"]:pressed { background: #98cf40; }
        QPushButton[destructive="true"] { color: #ff9292; background: transparent; border-color: transparent; }
        QPushButton[destructive="true"]:hover { background: #352327; }
        QPushButton:disabled { color: #92959c; background: #212326; border-color: #2e3034; }
        QPushButton[nav="true"] {
            background: transparent; border: 1px solid transparent; color: #b6bac1;
            text-align: left; padding: 11px 12px; font-weight: 500;
        }
        QPushButton[nav="true"]:hover { background: #25272b; }
        QPushButton[nav="true"]:checked { background: #2b3521; color: #b1e858; font-weight: 600; }
        QPushButton:focus, QSpinBox:focus { border-color: #b1e858; }
        QPushButton[nav="true"]:checked:focus { border-color: #76974b; }
        QPushButton[primary="true"]:focus { border: 2px solid white; padding: 7px 13px; }
        QSpinBox { background: #151618; border: 1px solid #404348; padding: 6px 3px; }
        #decreaseInterval, #increaseInterval { padding: 8px 0; border-radius: 0; }
        #decreaseInterval { border-top-left-radius: 8px; border-bottom-left-radius: 8px; }
        #increaseInterval { border-top-right-radius: 8px; border-bottom-right-radius: 8px; }
        #decreaseInterval:focus, #increaseInterval:focus { border-color: #b1e858; }
        QToolTip { color: #f3f4f5; background: #242629; border: 1px solid #404348; padding: 5px; }
    )");
}

// Draw the same small set of line icons on desktops with or without an SVG plugin.
static void drawSymbol(QPainter &p, Symbol symbol)
{
    switch (symbol) {
    case Symbol::Account:
        p.drawEllipse(QPointF(12, 7), 4, 4);
        p.drawArc(QRectF(4, 14, 16, 13), 0, 180 * 16);
        break;
    case Symbol::Bell: {
        QPainterPath bell;
        bell.moveTo(3, 17);
        bell.cubicTo(8, 13, 2, 3, 12, 3);
        bell.cubicTo(22, 3, 16, 13, 21, 17);
        bell.closeSubpath();
        p.drawPath(bell);
        p.drawArc(QRectF(9.5, 16, 5, 5), 210 * 16, 120 * 16);
        break;
    }
    case Symbol::Activity:
        p.drawPolyline(QPolygonF{{2, 12}, {7, 12}, {10, 3}, {14, 21}, {17, 12}, {22, 12}});
        break;
    case Symbol::Add:
        p.drawLine(4, 12, 20, 12);
        p.drawLine(12, 4, 12, 20);
        break;
    case Symbol::Refresh:
        p.drawArc(QRectF(3, 3, 18, 18), 22 * 16, 142 * 16);
        p.drawArc(QRectF(3, 3, 18, 18), 202 * 16, 142 * 16);
        p.drawPolyline(QPolygonF{{21, 3}, {21, 9}, {15, 9}});
        p.drawPolyline(QPolygonF{{3, 21}, {3, 15}, {9, 15}});
        break;
    case Symbol::Trash:
        p.drawLine(3, 6, 21, 6);
        p.drawPolyline(QPolygonF{{9, 6}, {9, 3}, {15, 3}, {15, 6}});
        p.drawPolyline(QPolygonF{{5, 6}, {6, 21}, {18, 21}, {19, 6}});
        p.drawLine(10, 10, 10, 17);
        p.drawLine(14, 10, 14, 17);
        break;
    case Symbol::Lock:
        p.drawRoundedRect(QRectF(5, 10, 14, 11), 2, 2);
        p.drawArc(QRectF(8, 3, 8, 12), 0, 180 * 16);
        p.drawLine(12, 15, 12, 17);
        break;
    case Symbol::Mail:
        p.drawRoundedRect(QRectF(2, 5, 20, 14), 2, 2);
        p.drawPolyline(QPolygonF{{3, 7}, {12, 13}, {21, 7}});
        break;
    case Symbol::Clock:
        p.drawEllipse(QPointF(12, 12), 9, 9);
        p.drawPolyline(QPolygonF{{12, 7}, {12, 12}, {16, 14}});
        break;
    case Symbol::Check:
        p.drawEllipse(QPointF(12, 12), 9, 9);
        p.drawPolyline(QPolygonF{{8, 12}, {11, 15}, {16, 9}});
        break;
    case Symbol::Alert:
        p.drawEllipse(QPointF(12, 12), 9, 9);
        p.drawLine(12, 7, 12, 12);
        p.drawPoint(12, 16);
        break;
    }
}

QIcon icon(Symbol symbol, QRgb color)
{
    QIcon result;
    for (auto state : {QIcon::Off, QIcon::On}) {
        QPixmap image(72, 72);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        painter.scale(3, 3);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor(state == QIcon::On ? accent : color), 1.9,
                            Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        drawSymbol(painter, symbol);
        painter.end();
        result.addPixmap(image, QIcon::Normal, state);
    }
    return result;
}

Switch::Switch(const QString &label, QWidget *parent) : QCheckBox(parent)
{
    setAccessibleName(label);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

QSize Switch::sizeHint() const
{
    return {48, 30};
}

bool Switch::hitButton(const QPoint &point) const
{
    return rect().contains(point);
}

void Switch::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    if (hasFocus()) {
        painter.setPen(QPen(QColor(accent), 1.5));
        painter.drawRoundedRect(QRectF(1, 1, 46, 28), 14, 14);
    }
    painter.setPen(Qt::NoPen);
    const QColor track(isChecked() ? accent : 0x565a62);
    painter.setBrush(underMouse() ? track.lighter(112) : track);
    painter.drawRoundedRect(QRectF(4, 4, 40, 22), 11, 11);
    painter.setBrush(QColor(isChecked() ? background : SettingsStyle::text));
    painter.drawEllipse(QPointF(isChecked() ? 33 : 15, 15), 8, 8);
}
} // namespace SettingsStyle
