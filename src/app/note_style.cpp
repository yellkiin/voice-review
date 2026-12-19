#include "note_style.hpp"
#include <QPainter>

QPixmap reviewMark(int size) {
    QPixmap mark(size * 2, size * 2);
    mark.setDevicePixelRatio(2);
    mark.fill(Qt::transparent);
    QPainter p(&mark);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(size / 32., size / 32.);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#17635C"));
    p.drawRoundedRect(QRectF(0, 0, 32, 32), 9, 9);
    constexpr int bars[]{6, 13, 20, 10, 5};
    for (int i = 0; i < 5; ++i) {
        p.setPen(QPen(i == 2 ? QColor("#AAF2CE") : Qt::white, 2.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(7 + 4.5 * i, 16 - bars[i] / 2.), QPointF(7 + 4.5 * i, 16 + bars[i] / 2.));
    }
    return mark;
}

QSize NoteStyle::sizeHint(const QStyleOptionViewItem& opt, const QModelIndex&) const {
    return {120, std::max(45, 2 * opt.fontMetrics.height() + 9)};
}

void NoteStyle::paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& index) const {
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    const bool selected = opt.state & QStyle::State_Selected;
    const bool hover = opt.state & QStyle::State_MouseOver;
    const bool dark = opt.palette.base().color().lightness() < 128;
    const QColor muted(dark ? "#A3B7C0" : "#566B79");
    const QColor accent(dark ? "#8EE2C9" : "#10695F");
    const QRect cell = opt.rect.adjusted(1, 1, -1, -1);
    if (selected || hover) {
        p->setPen(Qt::NoPen);
        p->setBrush(selected ? QColor(dark ? "#214942" : "#DDF3ED")
                             : QColor(dark ? "#283942" : "#F0F5F7"));
        p->drawRoundedRect(cell, 6, 6);
    }
    if (selected && (opt.state & QStyle::State_HasFocus)) {
        p->setPen(QPen(accent, 3, Qt::SolidLine, Qt::RoundCap));
        p->drawLine(cell.left() + 2, cell.top() + 9, cell.left() + 2, cell.bottom() - 9);
    }
    QFont small = opt.font;
    small.setPixelSize(11);
    QFont clock("Consolas");
    clock.setPixelSize(12);
    clock.setWeight(QFont::DemiBold);
    p->setFont(clock);
    const auto time = index.data(Time).toString();
    int x = cell.left() + 10;
    const int timeWidth = std::max(40, p->fontMetrics().horizontalAdvance(time));
    p->setPen(selected ? accent : muted);
    p->drawText(QRect(x, cell.top(), timeWidth, cell.height()), Qt::AlignVCenter, time);
    x += timeWidth + 8;
    const QRect content(x, cell.top() + 3, cell.right() - x - 8, cell.height() - 6);
    const int align = Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine;
    QFont primary = opt.font;
    if (selected)
        primary.setWeight(QFont::DemiBold);
    p->setFont(primary);
    p->setPen(opt.palette.text().color());
    p->drawText(
        content.adjusted(0, 0, 0, -content.height() / 2 + 1), align,
        p->fontMetrics().elidedText(index.data(Title).toString(), Qt::ElideRight, content.width()));
    p->setFont(small);
    const QString state = index.data(State).toString();
    const QRect lower = content.adjusted(0, content.height() / 2 + 1, 0, 0);
    p->setPen(muted);
    p->drawText(
        lower, align,
        p->fontMetrics().elidedText(index.data(Detail).toString(), Qt::ElideRight,
                                    lower.width() - p->fontMetrics().horizontalAdvance(state) - 10));
    if (state == "已修订" || state == "已转写")
        p->setPen(accent);
    else if (state == "录音中" || state == "仅文字")
        p->setPen(QColor(dark ? "#FFADB2" : "#AE3644"));
    p->drawText(lower, Qt::AlignRight | Qt::AlignVCenter, state);
    p->restore();
}
