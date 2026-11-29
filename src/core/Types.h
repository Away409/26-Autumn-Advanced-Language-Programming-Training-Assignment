#pragma once

#include <QPointF>
#include <QRectF>
#include <array>

enum class Sheet { West, East, Lens };
inline constexpr std::array sheets{Sheet::West, Sheet::East, Sheet::Lens};
inline constexpr std::array playableSheets{Sheet::West, Sheet::East};
constexpr int sheetIndex(Sheet sheet) { return static_cast<int>(sheet); }
constexpr bool isLens(Sheet sheet) { return sheet == Sheet::Lens; }

constexpr qreal stepSeconds = 1.0 / 60.0;
constexpr qreal playerSize = 28;
constexpr qreal crateSize = 32;
constexpr qreal runSpeed = 220;
constexpr qreal pushSpeed = 135;
constexpr qreal gravity = 1380;
constexpr qreal jumpSpeed = 515;
constexpr int resizeHotspot = 10;
constexpr qreal seamGap = 2;
constexpr qreal magnetRange = 18;
constexpr qreal seamOverlap = 48;

struct PaperState {
    QPointF worldOrigin;
    QRectF cropRect;

    QRectF worldRect() const { return cropRect.translated(worldOrigin); }
};

using LevelLayout = std::array<PaperState, sheets.size()>;

struct OpenSeam {
    Sheet left = Sheet::West;
    Sheet right = Sheet::East;
    qreal x;
    qreal top;
    qreal bottom;

    bool fits(const QRectF &body) const { return body.top() >= top && body.bottom() <= bottom; }
    bool straddles(const QRectF &body) const { return body.left() < x && body.right() > x; }
    Sheet other(Sheet sheet) const { return sheet == left ? right : left; }
};

struct MoveInput {
    int horizontal = 0;
    bool jump = false;
};

inline QRectF visibleSpike(const QRectF &spikeWorld, const QRectF &windowWorldRect)
{
    const QRectF clipped = spikeWorld.intersected(windowWorldRect);
    return clipped.width() >= 4.0 && clipped.height() >= 4.0 ? clipped : QRectF();
}
