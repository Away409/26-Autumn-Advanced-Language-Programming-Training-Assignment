#include "render/PencilAssets.h"

#include <QPainterPath>
#include <QtMath>
#include <cmath>

namespace {
quint32 hash(quint32 value)
{
    value ^= value >> 16;
    value *= 0x7feb352d;
    value ^= value >> 15;
    value *= 0x846ca68b;
    return value ^ (value >> 16);
}

qreal grain(quint32 value)
{
    return (hash(value) & 0xffff) / 65535.0;
}

QImage paperTile(const QColor &base)
{
    constexpr int size = 384;
    QImage tile(size, size, QImage::Format_RGB32);
    for (int y = 0; y < size; ++y) {
        auto *line = reinterpret_cast<QRgb *>(tile.scanLine(y));
        for (int x = 0; x < size; ++x) {
            const qreal shift = (grain(y * size + x + 95) - 0.5) * 12
                + (grain(y * size + ((x + 1) % size) + 95)
                   + grain(((y + 1) % size) * size + x + 95) - 1) * 2;
            const int value = qRound(shift);
            line[x] = qRgb(qBound(0, base.red() + value, 255),
                           qBound(0, base.green() + value, 255),
                           qBound(0, base.blue() + value, 255));
        }
    }

    QPainter p(&tile);
    p.setRenderHint(QPainter::Antialiasing);
    for (quint32 i = 0; i < 5600; ++i) {
        const qreal x = grain(i * 7) * size;
        const qreal y = grain(i * 7 + 1) * size;
        p.setPen(QPen(i % 3 ? QColor(255, 255, 255, 56) : QColor(94, 77, 57, 29), 0.55));
        p.drawLine(QPointF(x, y), QPointF(x + grain(i * 7 + 2) * 4 - 2,
                                         y + grain(i * 7 + 3) * 4 - 2));
    }
    return tile;
}

QPointF unit(const QPointF &p)
{
    const qreal length = std::hypot(p.x(), p.y());
    return length > 0 ? p / length : QPointF();
}

QColor withAlpha(QColor color, int alpha)
{
    color.setAlpha(qMin(color.alpha(), alpha));
    return color;
}
}

namespace Pencil {
QBrush paper(Sheet sheet)
{
    static const QBrush warm(paperTile(QColor("#F6EFE0")));
    static const QBrush cool(paperTile(QColor("#EDF4EC")));
    return sheet == Sheet::East ? cool : warm;
}

void stroke(QPainter &p, const QPolygonF &points, qreal time, quint32 seed,
            const QColor &color, bool extensions)
{
    if (points.size() < 2)
        return;
    const auto frame = static_cast<quint32>(qFloor(time * 6));
    p.setBrush(Qt::NoBrush);
    for (qsizetype i = 1; i < points.size(); ++i) {
        const QPointF a = points.at(i - 1);
        const QPointF b = points.at(i);
        const QPointF along = unit(b - a);
        const QPointF normal(-along.y(), along.x());
        const qreal length = QLineF(a, b).length();
        const int count = qMax(1, qRound(length / (22 + grain(seed + i) * 6)));
        const quint32 edgeSeed = seed + i * 757;
        QPolygonF mainLine;
        for (int j = 0; j <= count; ++j) {
            const quint32 pointSeed = edgeSeed + j * 19;
            const qreal bend = (grain(pointSeed) - 0.5) * 2.2
                + (grain(pointSeed + frame * 1201 + 9) - 0.5) * 0.8;
            mainLine << a + (b - a) * (qreal(j) / count) + normal * bend;
        }

        if (extensions) {
            QPolygonF draft = mainLine;
            draft.prepend(mainLine.first() - along * (5 + 4 * grain(edgeSeed + 2)));
            draft.append(mainLine.last() + along * (5 + 4 * grain(edgeSeed + 3)));
            draft.translate(normal * 0.7);
            p.setPen(QPen(withAlpha(color, 112), 0.65, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPolyline(draft);
        }
        p.setPen(QPen(color, 1.45, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(mainLine);
        for (int j = 1; j < mainLine.size(); ++j) {
            const quint32 mark = edgeSeed + j * 71;
            if (grain(mark + 8) < 0.19)
                continue;
            const QPointF start = mainLine.at(j - 1);
            const QPointF span = mainLine.at(j) - start;
            const QPointF offset = normal * (0.8 + grain(mark) * 1.55);
            p.setPen(QPen(withAlpha(color, 46 + qRound(87 * grain(mark + 1))), 0.52 + 0.5 * grain(mark + 2),
                          Qt::SolidLine, Qt::RoundCap));
            p.drawLine(start + offset + span * (grain(mark + 3) * 0.32),
                       start + offset + span * (0.49 + grain(mark + 4) * 0.46));
        }
    }
}

void platform(QPainter &p, const QRectF &rect, qreal time, quint32 seed, const QColor &color)
{
    if (rect.isEmpty())
        return;
    p.save();
    p.setClipRect(rect, Qt::IntersectClip);
    p.fillRect(rect, withAlpha(color, 21));
    const QRectF visible = rect.intersected(p.clipBoundingRect());
    const qreal height = visible.height();
    qreal x = visible.left() - height * 1.2;
    for (quint32 mark = seed; x < visible.right() + 3; mark += 7) {
        const qreal angle = qDegreesToRadians(42 + grain(mark) * 6);
        p.setPen(QPen(withAlpha(color, 44 + qRound(grain(mark + 1) * 100)),
                      0.48 + grain(mark + 2) * 0.55, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(QPointF(x, visible.bottom() + 1),
                   QPointF(x + (height + 2) / qTan(angle), visible.top() - 1));
        x += 2.25 + grain(mark + 3) * 5.3;
    }
    if (visible.top() <= rect.top() + 0.1) {
        quint32 mark = seed + 371;
        for (qreal edgeX = visible.left() - 10; edgeX < visible.right(); mark += 5) {
            p.setPen(QPen(withAlpha(color, 91 + qRound(grain(mark) * 93)),
                          0.55 + grain(mark + 1) * 0.55, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(edgeX, rect.top() - 1),
                       QPointF(edgeX + 4 + 5 * grain(mark + 2), rect.top() + 3 + 5 * grain(mark + 3)));
            edgeX += 2 + 4 * grain(mark + 4);
        }
    }
    p.restore();
    stroke(p, {rect.topLeft(), rect.topRight(), rect.bottomRight(),
               rect.bottomLeft(), rect.topLeft()}, time, seed, color);
}

void spikes(QPainter &painter, const QRectF &rect, qreal time, bool ceiling)
{
    painter.save();
    painter.setClipRect(rect, Qt::IntersectClip);
    if (ceiling) {
        painter.translate(0, rect.top() + rect.bottom());
        painter.scale(1, -1);
    }
    const int teeth = qMax(1, qRound(rect.width() / 17));
    const qreal width = rect.width() / teeth;
    for (int i = 0; i < teeth; ++i) {
        const qreal x = rect.left() + i * width;
        const QPointF left(x, rect.bottom());
        const QPointF tip(x + width * (0.38 + grain(i + 18) * 0.2), rect.top() + grain(i + 86) * 3);
        const QPointF right(x + width, rect.bottom());
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(217, 75, 67, 33));
        painter.drawPolygon(QPolygonF{left, tip, right});
        stroke(painter, {left, tip, right}, time, 898 + i * 27, red, false);
        painter.setPen(QPen(QColor(217, 75, 67, 125), 0.75));
        painter.drawLine(QPointF(x + width * 0.23, rect.bottom() - 3), tip + QPointF(1, 6));
    }
    painter.restore();
}

void flag(QPainter &painter, const QPointF &base, qreal time)
{
    const QPointF top = base + QPointF(0, -28);
    stroke(painter, {base, top}, time, 414);
    const QPolygonF banner{top, top + QPointF(20, 3), top + QPointF(16, 8),
                          top + QPointF(20, 13), top + QPointF(0, 10), top};
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(217, 75, 67, 72));
    painter.drawPolygon(banner);
    stroke(painter, banner, time, 310, red, false);
    painter.setPen(QPen(red, 0.65));
    for (int i = 4; i < 17; i += 3)
        painter.drawLine(top + QPointF(i, 4), top + QPointF(i - 2, 8));
}
}
