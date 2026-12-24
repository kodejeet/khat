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
        colors.setColor(QPalette::Disabled, role, QColor(0x918d85));
    return colors;
}

QString styleSheet()
{
    return QStringLiteral(R"(
        #sidebar { background: #1e1d1b; border-right: 1px solid #32302c; }
        #group {
            background: %1; border: 1px solid %2; border-radius: 14px;
            border-top-color: #48453f; border-bottom-color: #100f0e;
        }
        #divider { background: %2; }
        QLabel[secondary="true"] { color: %3; }
        #settingsError { color: %4; }
        QTreeWidget, QScrollArea { border: none; background: transparent; }
        QScrollBar:vertical { background: transparent; width: 8px; }
        QScrollBar::handle:vertical { background: #54514b; border-radius: 4px; min-height: 30px; }
        QScrollBar::handle:vertical:hover { background: #726e65; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }

        QMessageBox QLabel { min-width: 280px; }
        QPushButton {
            outline: none;
            background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 #302f2b, stop:1 #292825);
            color: #edeae3; border: 1px solid #43413c;
            border-top-color: #55524b; border-bottom-color: #0f0e0d;
            border-radius: 9px; padding: 8px 14px; font-weight: 600;
        }
        QPushButton:hover { background: #383630; }
        QPushButton:pressed { background: #211f1d; border-top-color: #100f0e; border-bottom-color: #46433d; }
        QPushButton[primary="true"] {
            color: #1e2514; border-color: #a3b973;
            background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 %5, stop:1 #abc477);
            border-top-color: #cee1a5; border-bottom-color: #7d905b;
        }
        QPushButton[primary="true"]:hover { background: #bfd78e; }
        QPushButton[primary="true"]:pressed {
            background: #a3ba73; border-top-color: #7d905b; border-bottom-color: #bad289;
        }
        QPushButton[destructive="true"] { color: %4; background: transparent; border-color: transparent; }
        QPushButton[destructive="true"]:hover { background: #392725; }
        QPushButton:disabled { color: #a09b91; background: #272522; border-color: #36332f; }
        QPushButton[nav="true"] {
            background: transparent; border: 1px solid transparent; color: #c2beb5;
            text-align: left; padding: 11px 12px; font-weight: 500;
        }
        QPushButton[nav="true"]:hover { background: #2b2926; }
        QPushButton[nav="true"]:checked {
            background: #303528; color: %5; font-weight: 600;
            border-top-color: #444b36; border-bottom-color: #151611;
        }
        QSpinBox {
            background: #1a1917; border: 1px solid #413f39; padding: 6px 3px;
            border-top-color: #11100f; border-bottom-color: #504c44;
        }
        QPushButton:focus, QSpinBox:focus { border-color: %5; }
        QPushButton[nav="true"]:checked:focus { border-color: #83925f; }
        QPushButton[primary="true"]:focus { border: 2px solid #edf2d9; padding: 7px 13px; }
        #decreaseInterval, #increaseInterval { padding: 8px 0; border-radius: 0; }
        #decreaseInterval { border-top-left-radius: 8px; border-bottom-left-radius: 8px; }
        #increaseInterval { border-top-right-radius: 8px; border-bottom-right-radius: 8px; }
        QToolTip { color: #f3f0e9; background: #2b2926; border: 1px solid #46433d; padding: 5px; }
    )").arg(QColor(panel).name(), QColor(line).name(), QColor(muted).name(),
            QColor(danger).name(), QColor(accent).name());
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
    const QColor track(isChecked() ? accent : 0x625f58);
    const QRectF bounds(4, 4, 40, 22);
    painter.setBrush(QColor(0, 0, 0, 65));
    painter.drawRoundedRect(bounds.translated(0, 1), 11, 11);
    QLinearGradient shading(bounds.topLeft(), bounds.bottomLeft());
    shading.setColorAt(0, track.lighter(underMouse() ? 109 : 103));
    shading.setColorAt(1, underMouse() ? track : track.darker(105));
    painter.setBrush(shading);
    painter.drawRoundedRect(bounds, 11, 11);
    painter.setBrush(QColor(isChecked() ? background : SettingsStyle::text));
    painter.drawEllipse(QPointF(isChecked() ? 33 : 15, 15), 8, 8);
}
} // namespace SettingsStyle
