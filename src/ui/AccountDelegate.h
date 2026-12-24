#pragma once

#include <QStyledItemDelegate>

// The tree retains its account and sync text for accessibility and keyboard navigation.
class AccountDelegate final : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    enum Role { Title = Qt::UserRole + 1, Detail };

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
};
