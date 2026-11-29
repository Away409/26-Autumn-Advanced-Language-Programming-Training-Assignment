#pragma once

#include "core/Types.h"

#include <QBrush>
#include <QImage>
#include <QPainter>

namespace Pencil {
inline const QColor graphite("#29241F");
inline const QColor red("#D94B43");
inline const QColor mint("#2F9E8F");
inline const QColor amber("#E8A838");

QBrush paper(Sheet sheet);
void stroke(QPainter &painter, const QPolygonF &points, qreal time, quint32 seed,
            const QColor &color = graphite, bool extensions = true);
void platform(QPainter &painter, const QRectF &rect, qreal time, quint32 seed,
              const QColor &color = graphite);
void spikes(QPainter &painter, const QRectF &rect, qreal time, bool ceiling);
void flag(QPainter &painter, const QPointF &base, qreal time);
}
