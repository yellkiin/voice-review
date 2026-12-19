#pragma once

#include <QPixmap>
#include <QStyledItemDelegate>

QPixmap reviewMark(int size);

class NoteStyle final : public QStyledItemDelegate {
  public:
    using QStyledItemDelegate::QStyledItemDelegate;
    enum Role { Time = Qt::UserRole + 10, Title, Detail, State };
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override;
    void paint(QPainter*, const QStyleOptionViewItem&, const QModelIndex&) const override;
};
