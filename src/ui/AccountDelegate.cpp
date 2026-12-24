#include "ui/AccountDelegate.h"
#include "ui/SettingsStyle.h"

#include <QPainter>
#include <QTextBoundaryFinder>

using namespace SettingsStyle;

namespace {
QString initial(const QString &name)
{
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, name);
    return name.left(finder.toNextBoundary()).toUpper();
}

void drawAvatar(QPainter &p, const QRect &rect, const QString &name)
{
    const QStringList parts = name.split(' ', Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return;
    QString initials = initial(parts.first());
    if (parts.size() > 1)
        initials += initial(parts.last());

    constexpr QRgb colors[] = {accent, 0xc6b6df, 0x9ec4d2, 0xe5bc96};
    const QColor ink(colors[name.front().unicode() % 4]);
    QColor fill = ink;
    fill.setAlpha(38);
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawEllipse(rect);
    p.setPen(ink);
    p.drawText(rect, Qt::AlignCenter, initials);
}
} // namespace

QSize AccountDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const
{
    return {0, qMax(80, 2 * option.fontMetrics.height() + 40)};
}

void AccountDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                            const QModelIndex &index) const
{
    const bool account = index.column() == 0;
    const bool selected = option.state & QStyle::State_Selected;
    const bool hover = option.state & QStyle::State_MouseOver;
    const bool focus = selected && option.widget && option.widget->hasFocus();
    const QRect row = option.rect.adjusted(0, 0, 0, -8);
    painter->save();
    painter->setClipRect(row);
    painter->setRenderHint(QPainter::Antialiasing);

    // Extend the inner corners beyond the clip so both columns share a single outline.
    const QRectF outline = QRectF(row).adjusted(account ? 1 : -14, 1, account ? 14 : -1, -1);
    const QColor edge(selected ? 0x707d53 : line);
    QLinearGradient rim(outline.topLeft(), outline.bottomLeft());
    rim.setColorAt(0, edge.lighter(120));
    rim.setColorAt(0.3, edge);
    rim.setColorAt(1, edge.darker(selected ? 135 : 210));
    painter->setBrush(QColor(selected ? 0x2b2e23 : hover ? 0x2c2a26 : panel));
    painter->setPen(focus ? QPen(QColor(accent), 2) : QPen(rim, 1));
    painter->drawRoundedRect(outline, 12, 12);

    const auto title = index.data(Title).toString();
    const auto detail = index.data(Detail).toString();
    const int center = row.center().y();
    const int height = option.fontMetrics.height() + 3;
    const int align = (account ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter;
    QRect first = row.adjusted(account ? 68 : 4, 0, account ? -6 : -18, 0);
    first.setHeight(height);
    first.moveTop(center - (detail.isEmpty() ? height / 2 : height));

    QFont font = option.font;
    font.setWeight(QFont::DemiBold);
    painter->setFont(font);
    if (account)
        drawAvatar(*painter, QRect(row.left() + 16, center - 20, 40, 40), title);

    const auto color = account ? QColor(text) : index.data(Qt::ForegroundRole).value<QBrush>().color();
    painter->setPen(color);
    const auto primary = painter->fontMetrics().elidedText(
        title, Qt::ElideRight, first.width() - (account ? 0 : 14));
    if (!account) {
        painter->setBrush(color);
        painter->drawEllipse(QPointF(first.right() - painter->fontMetrics().horizontalAdvance(primary) - 9,
                                    first.center().y() + 1), 2.8, 2.8);
    }
    painter->drawText(first, align, primary);
    if (!detail.isEmpty()) {
        font.setWeight(QFont::Normal);
        if (font.pointSizeF() > 0)
            font.setPointSizeF(qMax(9., font.pointSizeF() - 1));
        painter->setFont(font);
        painter->setPen(QColor(muted));
        painter->drawText(first.translated(0, height), align,
                          painter->fontMetrics().elidedText(detail, Qt::ElideRight, first.width()));
    }
    painter->restore();
}
