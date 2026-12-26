#include "ui/AccountDelegate.h"
#include "ui/SettingsStyle.h"

#include <QApplication>
#include <QPainter>
#include <QPainterPath>
#include <QTextBoundaryFinder>

using namespace SettingsStyle;

namespace {
QString initial(const QString &name)
{
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme, name);
    return name.left(finder.toNextBoundary()).toUpper();
}

void drawAvatar(QPainter &p, const QRectF &rawRect, const QString &name)
{
    const QStringList parts = name.split(' ', Qt::SkipEmptyParts);
    if (parts.isEmpty())
        return;
    QString initials = initial(parts.first());
    if (parts.size() > 1)
        initials += initial(parts.last());

    const qreal dpr = deviceScale(p.device());
    const qreal px = 1.0 / dpr;
    const QRectF rect = snapRect(rawRect, dpr);

    // Restrained, warm desaturated avatar tints matching the charcoal palette.
    constexpr QRgb inks[] = {0xb0c292, 0xbab0c8, 0x9cb4be, 0xcab299};
    constexpr QRgb fills[] = {0x31362a, 0x33303a, 0x2c3438, 0x39322b};
    const int slot = name.front().unicode() % 4;
    const QColor ink(inks[slot]);
    const QColor base(fills[slot]);

    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 56));
    p.drawEllipse(rect.translated(0.0, px * 0.9));

    QPainterPath circle;
    circle.addEllipse(rect);
    QLinearGradient fill(rect.topLeft(), rect.bottomLeft());
    fill.setColorAt(0.0, base.lighter(112));
    fill.setColorAt(1.0, base.darker(108));
    p.fillPath(circle, fill);

    // Subtracted 1-device-pixel top sheen inside avatar rim (no double stroke).
    p.save();
    p.setClipPath(circle, Qt::IntersectClip);
    p.fillPath(circle.subtracted(circle.translated(0.0, px)), QColor(255, 251, 244, 34));
    p.restore();

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(0, 0, 0, 96), px));
    p.drawEllipse(rect.adjusted(px * 0.5, px * 0.5, -px * 0.5, -px * 0.5));

    QFont font = p.font();
    font.setWeight(QFont::DemiBold);
    if (font.pointSizeF() > 0)
        font.setPointSizeF(qMax(8.8, font.pointSizeF() * 0.89));
    applyCleanFont(font);
    p.setFont(font);
    p.setPen(ink);
    p.drawText(rect.translated(0.0, 0.2), Qt::AlignCenter, initials);
    p.restore();
}
} // namespace

QSize AccountDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const
{
    return {0, qMax(74, 2 * option.fontMetrics.height() + 38)};
}

void AccountDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                            const QModelIndex &index) const
{
    const bool account = index.column() == 0;
    const bool selected = option.state & QStyle::State_Selected;
    const bool hover = option.state & QStyle::State_MouseOver;
    const bool pressed = hover && (QApplication::mouseButtons() & Qt::LeftButton);
    const bool focus = selected && option.widget && option.widget->hasFocus();
    const qreal dpr = deviceScale(painter->device());
    const qreal px = 1.0 / dpr;
    const QRect row = option.rect.adjusted(0, 1, 0, -9);

    painter->save();
    painter->setClipRect(option.rect, Qt::IntersectClip);
    painter->setRenderHint(QPainter::Antialiasing, true);

    // Extend inner corners past the column clip so both columns share one continuous card surface.
    const QRectF card = QRectF(row).adjusted(account ? px * 2.0 : -18.0, 0.0,
                                             account ? 18.0 : -px * 2.0, -px * 3.5);
    SurfaceSpec spec;
    if (pressed) {
        spec.top = QColor(selected ? 0x24221f : 0x1e1d1b);
        spec.bottom = QColor(selected ? 0x262421 : 0x201f1c);
        spec.outerBorder = QColor(8, 8, 7, 150);
        spec.topHighlightAlpha = 10;
        spec.bottomShadeAlpha = 46;
        spec.shadowAlpha = 0;
        spec.recessed = true;
    } else if (selected) {
        spec.top = QColor(hover ? 0x302e2a : 0x2c2a27);
        spec.bottom = QColor(hover ? 0x282623 : 0x242220);
        spec.outerBorder = QColor(8, 8, 7, 146);
        spec.topHighlightAlpha = hover ? 30 : 24;
        spec.bottomShadeAlpha = 46;
        spec.shadowAlpha = 48;
    } else if (hover) {
        spec.top = QColor(0x272522);
        spec.bottom = QColor(0x22211e);
        spec.outerBorder = QColor(8, 8, 7, 140);
        spec.topHighlightAlpha = 20;
        spec.bottomShadeAlpha = 42;
        spec.shadowAlpha = 36;
    } else {
        spec.top = QColor(0x22211e);
        spec.bottom = QColor(0x1e1d1a);
        spec.outerBorder = QColor(8, 8, 7, 134);
        spec.topHighlightAlpha = 16;
        spec.bottomShadeAlpha = 38;
        spec.shadowAlpha = 26;
    }
    spec.focusRing = focus;
    spec.focusColor = QColor(232, 228, 219, 92);
    paintSurface(*painter, card, 10.5, spec);

    const auto title = index.data(Title).toString();
    const auto detail = index.data(Detail).toString();
    const qreal yShift = pressed ? px : 0.0;
    const qreal center = card.center().y() + yShift;
    const int lineHeight = option.fontMetrics.height() + 2;
    const int align = (account ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter;
    // The card extends beyond the cell to join its two halves. Text must
    // elide inside the actual clip, especially on narrow and fractional displays.
    QRectF first = card.intersected(QRectF(option.rect)).adjusted(
        account ? 66.0 : 4.0, 0.0, account ? -6.0 : -18.0, 0.0);
    first.setHeight(lineHeight);
    first.moveTop(snapPx(center - (detail.isEmpty() ? lineHeight / 2.0 : lineHeight), dpr));

    QFont font = option.font;
    font.setWeight(QFont::DemiBold);
    if (font.pointSizeF() > 0)
        font.setPointSizeF(qMax(9.4, font.pointSizeF() * 0.95));
    applyCleanFont(font);
    painter->setFont(font);
    if (account)
        drawAvatar(*painter, QRectF(card.left() + 16.0, center - 18.0, 36.0, 36.0), title);

    const QColor semanticColor = index.data(Qt::ForegroundRole).value<QBrush>().color();
    const bool isError = semanticColor.rgb() == danger;
    const bool isMuted = semanticColor.rgb() == muted;
    const bool isDisabled = !account && title == QStringLiteral("Disabled");
    const QColor labelColor = account ? QColor(selected ? text : 0xe3dfd6)
                                      : (isError ? semanticColor
                                         : ((isDisabled || (isMuted && !selected)) ? QColor(muted)
                                            : QColor(selected ? text : secondaryText)));
    const auto primary = painter->fontMetrics().elidedText(
        title, Qt::ElideRight, qRound(first.width() - (account ? 0.0 : 15.0)));
    if (!account) {
        const qreal dotX = snapPx(first.right() - painter->fontMetrics().horizontalAdvance(primary) - 10.0, dpr);
        const qreal dotY = snapPx(first.center().y() + 0.4, dpr);
        const QRectF dotRect(dotX - 3.0, dotY - 3.0, 6.0, 6.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(0, 0, 0, 64));
        painter->drawEllipse(dotRect.translated(0.0, px * 0.7));
        painter->setBrush(isDisabled ? QColor(subtle) : semanticColor);
        painter->drawEllipse(dotRect);
    }
    painter->setPen(labelColor);
    painter->drawText(first, align, primary);

    if (!detail.isEmpty()) {
        font.setWeight(QFont::Normal);
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        font.setFeature(QFont::Tag("tnum"), 1);
#endif
        if (font.pointSizeF() > 0)
            font.setPointSizeF(qMax(8.7, option.font.pointSizeF() * 0.85));
        applyCleanFont(font);
        painter->setFont(font);
        painter->setPen(QColor(muted));
        painter->drawText(first.translated(0.0, lineHeight + 1.0), align,
                          painter->fontMetrics().elidedText(detail, Qt::ElideRight, qRound(first.width())));
    }
    painter->restore();
}
