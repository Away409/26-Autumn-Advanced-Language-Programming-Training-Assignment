#include "physics/WorldSimulation.h"

#include <QtMath>
#include <algorithm>

namespace {
constexpr qreal tolerance = 0.000001;

bool overlap(qreal a, qreal b, qreal c, qreal d)
{
    return qMin(b, d) - qMax(a, c) > tolerance;
}

bool intersects(const QRectF &a, const QRectF &b)
{
    return overlap(a.left(), a.right(), b.left(), b.right())
        && overlap(a.top(), a.bottom(), b.top(), b.bottom());
}

qreal axisLimit(const QRectF &body, const QRectF &obstacle, qreal movement, bool horizontal)
{
    const bool across = horizontal
        ? overlap(body.top(), body.bottom(), obstacle.top(), obstacle.bottom())
        : overlap(body.left(), body.right(), obstacle.left(), obstacle.right());
    if (!across)
        return movement;
    const qreal near = horizontal ? body.left() : body.top();
    const qreal far = horizontal ? body.right() : body.bottom();
    const qreal start = horizontal ? obstacle.left() : obstacle.top();
    const qreal end = horizontal ? obstacle.right() : obstacle.bottom();
    if (movement > 0 && far <= start + tolerance)
        return qMin(movement, qMax(0.0, start - far));
    if (movement < 0 && near >= end - tolerance)
        return qMax(movement, qMin(0.0, end - near));
    return movement;
}

bool inside(const QRectF &bounds, const QRectF &body)
{
    return bounds.adjusted(-tolerance, -tolerance, tolerance, tolerance).contains(body);
}

bool occupies(const BodyState &body, Sheet sheet, const std::optional<OpenSeam> &seam)
{
    return body.owner == sheet || (seam && seam->fits(body.body) && seam->straddles(body.body));
}

QRectF interpolate(const QRectF &start, const QRectF &end, qreal amount)
{
    return QRectF(start.topLeft() + (end.topLeft() - start.topLeft()) * amount,
                  start.bottomRight() + (end.bottomRight() - start.bottomRight()) * amount);
}
}

std::optional<OpenSeam> findSeam(const LevelData &level, const LevelLayout &layout, qreal maximumGap)
{
    if (!level.paper(Sheet::West).seamEdges.testFlag(Qt::RightEdge)
        || !level.paper(Sheet::East).seamEdges.testFlag(Qt::LeftEdge))
        return {};
    const QRectF west = layout[sheetIndex(Sheet::West)].worldRect();
    const QRectF east = layout[sheetIndex(Sheet::East)].worldRect();
    const qreal top = qMax(west.top(), east.top());
    const qreal bottom = qMin(west.bottom(), east.bottom());
    if (qAbs(east.left() - west.right()) > maximumGap || bottom - top < seamOverlap)
        return {};
    return OpenSeam{Sheet::West, Sheet::East, (west.right() + east.left()) / 2, top, bottom};
}

QRectF resizeCrop(const QRectF &crop, const PaperSize &paper, Qt::Edges edges, QPointF delta)
{
    QRectF result = crop;
    const qreal minW = paper.minimum.width();
    const qreal minH = paper.minimum.height();
    const qreal maxW = paper.maximum.width();
    const qreal maxH = paper.maximum.height();
    edges &= paper.resizeEdges;
    if (edges.testFlag(Qt::LeftEdge))
        result.setLeft(qBound(qMax(0.0, crop.right() - maxW), crop.left() + delta.x(), crop.right() - minW));
    if (edges.testFlag(Qt::RightEdge))
        result.setRight(qBound(crop.left() + minW, crop.right() + delta.x(), maxW));
    if (edges.testFlag(Qt::TopEdge))
        result.setTop(qBound(qMax(0.0, crop.bottom() - maxH), crop.top() + delta.y(), crop.bottom() - minH));
    if (edges.testFlag(Qt::BottomEdge))
        result.setBottom(qBound(crop.top() + minH, crop.bottom() + delta.y(), maxH));
    return result;
}

void WorldSimulation::start(const LevelData &level, const LevelLayout &layout)
{
    m_level = level;
    m_initial = layout;
    m_layout = layout;
    m_seam = findSeam(level, layout);
    m_bodies = {{QRectF(paper(Sheet::West).worldOrigin + level.spawn, QSizeF(playerSize, playerSize)), Sheet::West}};
    for (Sheet sheet : playableSheets) {
        for (const QPointF &spawn : level.page(sheet).crates)
            m_bodies.append({QRectF(paper(sheet).worldOrigin + spawn, QSizeF(crateSize, crateSize)), sheet});
    }
    m_pressed.clear();
    m_completed = false;
    m_facing = 1;
    m_landing = 0;
    m_ticks = 0;
    StepEvents events;
    updateButtons(events);
}

QRectF WorldSimulation::bounds(const BodyState &body) const
{
    QRectF result = window(body.owner);
    if (m_seam && m_seam->fits(body.body)) {
        if (body.owner == Sheet::West)
            result.setRight(window(Sheet::East).right());
        else
            result.setLeft(window(Sheet::West).left());
        if (m_seam->straddles(body.body)) {
            result.setTop(m_seam->top);
            result.setBottom(m_seam->bottom);
        }
    }
    return result;
}

bool WorldSimulation::sharesSheet(const BodyState &a, const BodyState &b) const
{
    return a.owner == b.owner || occupies(a, b.owner, m_seam) || occupies(b, a.owner, m_seam);
}

QList<QRectF> WorldSimulation::obstacles(const BodyState &body, bool hazards) const
{
    QList<QRectF> result;
    for (const Sheet sheet : playableSheets) {
        if (sheet != body.owner && !(m_seam && m_seam->fits(body.body)
                                    && (!hazards || m_seam->straddles(body.body))))
            continue;
        const QPointF origin = paper(sheet).worldOrigin;
        const QRectF crop = window(sheet);
        const auto &page = m_level.page(sheet);
        const auto append = [&](const QRectF &rect) {
            const QRectF clipped = rect.translated(origin).intersected(crop);
            if (!clipped.isEmpty())
                result.append(clipped);
        };
        if (hazards) {
            for (const Spike &spike : page.spikes) {
                const auto clipped = visibleSpike(spike.rect.translated(origin), crop);
                if (!clipped.isEmpty())
                    result.append(clipped);
            }
        } else {
            for (const auto &platform : page.platforms)
                append(platform);
            for (const auto &gate : page.gates) {
                if (!pressed(gate.buttonId))
                    append(gate.rect);
            }
        }
    }
    return result;
}

bool WorldSimulation::canOccupy(qsizetype index, const QRectF &candidate) const
{
    BodyState body = m_bodies[index];
    body.body = candidate;
    for (const bool hazards : {false, true}) {
        for (const auto &rect : obstacles(body, hazards)) {
            if (intersects(candidate, rect))
                return false;
        }
    }
    for (qsizetype other = 0; other < m_bodies.size(); ++other) {
        if (other != index && sharesSheet(body, m_bodies[other]) && intersects(candidate, m_bodies[other].body))
            return false;
    }
    return true;
}

bool WorldSimulation::recoverSeam(qsizetype index)
{
    auto &body = m_bodies[index];
    const QRectF page = window(body.owner);
    QRectF restore = body.body;
    restore.moveLeft(qBound(page.left(), restore.left(), page.right() - restore.width()));
    restore.moveTop(qBound(page.top(), restore.top(), page.bottom() - restore.height()));
    const int insideDirection = body.owner == Sheet::West ? -1 : 1;
    // Prefer the nearest legal point behind the original edge, retaining the same height.
    for (int distance = 0; distance <= qCeil(page.width() + page.height()); ++distance) {
        for (int x = 0; x <= qMin(distance, qCeil(page.width())); ++x) {
            const int y = distance - x;
            for (const int sign : {-1, 1}) {
                const auto candidate = restore.translated(x * insideDirection, y * sign);
                if (inside(page, candidate) && canOccupy(index, candidate)) {
                    body.body = candidate;
                    body.motionX = 0;
                    body.velocityY = 0;
                    return true;
                }
            }
        }
    }
    return false;
}

qreal WorldSimulation::moveAxis(qsizetype index, qreal distance, bool horizontal, int pushes)
{
    auto &body = m_bodies[index];
    const QRectF area = bounds(body);
    if (horizontal) {
        distance = qBound(qMin(0.0, area.left() - body.body.left()), distance,
                          qMax(0.0, area.right() - body.body.right()));
    } else {
        distance = qBound(qMin(0.0, area.top() - body.body.top()), distance,
                          qMax(0.0, area.bottom() - body.body.bottom()));
    }
    for (const auto &solid : obstacles(body))
        distance = axisLimit(body.body, solid, distance, horizontal);

    const qreal direction = distance > 0 ? 1 : -1;
    QList<qsizetype> contacts;
    for (qsizetype other = 0; other < m_bodies.size(); ++other) {
        if (other != index && sharesSheet(body, m_bodies[other])
            && axisLimit(body.body, m_bodies[other].body, distance, horizontal) != distance)
            contacts.append(other);
    }
    std::sort(contacts.begin(), contacts.end(), [&](qsizetype a, qsizetype b) {
        const auto &first = m_bodies[a].body;
        const auto &second = m_bodies[b].body;
        const qreal offset = horizontal ? first.center().x() - second.center().x()
                                        : first.center().y() - second.center().y();
        return offset * direction < 0;
    });
    for (const qsizetype other : contacts) {
        auto &obstacle = m_bodies[other];
        const qreal limit = axisLimit(body.body, obstacle.body, distance, horizontal);
        if (qAbs(distance - limit) <= tolerance)
            continue;
        if (pushes > 0 && (pushes > 1 || other > 0)) {
            const qreal push = pushes == 1 ? direction * qMin(qAbs(distance - limit), pushSpeed * stepSeconds)
                                           : distance - limit;
            const qreal moved = moveAxis(other, push, horizontal, pushes - 1);
            if (horizontal)
                obstacle.motionX = moved / stepSeconds;
        }
        distance = axisLimit(body.body, obstacle.body, distance, horizontal);
    }
    body.body.translate(horizontal ? QPointF(distance, 0) : QPointF(0, distance));
    return distance;
}

bool WorldSimulation::carryEdge(qsizetype index, bool horizontal)
{
    const auto &body = m_bodies[index];
    const QRectF area = bounds(body);
    const qreal minimum = horizontal ? area.left() - body.body.left() : area.top() - body.body.top();
    const qreal maximum = horizontal ? area.right() - body.body.right() : area.bottom() - body.body.bottom();
    const qreal distance = minimum > tolerance ? minimum : maximum < -tolerance ? maximum : 0;
    if (distance == 0)
        return true;
    return qAbs(moveAxis(index, distance, horizontal, m_bodies.size() + 1) - distance) < tolerance;
}

void WorldSimulation::transfer(BodyState &body, StepEvents &events)
{
    if (!m_seam || !m_seam->fits(body.body))
        return;
    const bool crossed = body.owner == Sheet::West ? body.body.left() >= m_seam->x
                                                   : body.body.right() <= m_seam->x;
    if (crossed) {
        body.owner = m_seam->other(body.owner);
        const QRectF area = window(body.owner);
        body.body.moveLeft(qBound(area.left(), body.body.left(), area.right() - body.body.width()));
        events.transferred = true;
    }
}

bool WorldSimulation::updateButtons(StepEvents &events)
{
    QSet<QString> down;
    for (Sheet sheet : playableSheets) {
        for (const Button &button : m_level.page(sheet).buttons) {
            const QRectF pad = button.rect.translated(paper(sheet).worldOrigin).intersected(window(sheet));
            for (const auto &body : m_bodies) {
                if (occupies(body, sheet, m_seam) && intersects(body.body, pad))
                    down.insert(button.id);
            }
        }
    }
    const auto released = m_pressed - down;
    events.buttonChanged |= m_pressed != down;
    m_pressed = down;
    if (released.isEmpty())
        return true;
    for (Sheet sheet : playableSheets) {
        for (const auto &gate : m_level.page(sheet).gates) {
            if (!released.contains(gate.buttonId))
                continue;
            const QRectF rect = gate.rect.translated(paper(sheet).worldOrigin).intersected(window(sheet));
            for (qsizetype index = 0; index < m_bodies.size(); ++index) {
                auto &body = m_bodies[index];
                if (!occupies(body, sheet, m_seam) || !intersects(body.body, rect))
                    continue;
                QRectF safe = body.body;
                const qreal previousX = body.body.center().x() - body.motionX * stepSeconds;
                safe.moveLeft(previousX <= rect.center().x() ? rect.left() - safe.width() : rect.right());
                if (!inside(window(body.owner), safe) || !canOccupy(index, safe))
                    return false;
                body.body = safe;
                body.motionX = 0;
            }
        }
    }
    return true;
}

ResetReason WorldSimulation::sweepWindows(const LevelLayout &target, StepEvents &events)
{
    const LevelLayout start = m_layout;
    qreal travel = 0;
    for (Sheet sheet : sheets) {
        const int index = sheetIndex(sheet);
        const auto &from = start[index];
        const auto &to = target[index];
        const QPointF slide = to.worldOrigin - from.worldOrigin;
        const QPointF leading = to.cropRect.topLeft() - from.cropRect.topLeft();
        const QPointF trailing = to.cropRect.bottomRight() - from.cropRect.bottomRight();
        travel = qMax(travel, qMax(qAbs(slide.x()), qAbs(slide.y()))
            + qMax(qMax(qAbs(leading.x()), qAbs(leading.y())), qMax(qAbs(trailing.x()), qAbs(trailing.y()))));
    }
    const int substeps = qCeil(travel);
    for (int substep = 1; substep <= substeps; ++substep) {
        const qreal fraction = qreal(substep) / substeps;
        const LevelLayout previous = m_layout;
        const auto oldSeam = m_seam;
        for (Sheet sheet : sheets) {
            const int index = sheetIndex(sheet);
            const auto &from = start[index];
            const auto &to = target[index];
            m_layout[index] = {from.worldOrigin + (to.worldOrigin - from.worldOrigin) * fraction,
                               interpolate(from.cropRect, to.cropRect, fraction)};
        }
        m_seam = findSeam(m_level, m_layout);
        for (auto &body : m_bodies) {
            const auto &old = previous[sheetIndex(body.owner)];
            body.body.translate(paper(body.owner).worldOrigin - old.worldOrigin);
        }
        for (qsizetype index = 0; index < m_bodies.size(); ++index) {
            auto &body = m_bodies[index];
            const QPointF movement = paper(body.owner).worldOrigin - previous[sheetIndex(body.owner)].worldOrigin;
            const auto before = body.body.translated(-movement);
            if (oldSeam && oldSeam->fits(before) && oldSeam->straddles(before)) {
                const bool usable = m_seam && m_seam->fits(body.body);
                if (!usable || !canOccupy(index, body.body)) {
                    if (!recoverSeam(index))
                        return ResetReason::BrokenSeam;
                    events.seamRecovered = true;
                }
            }
            if (!carryEdge(index, true) || !carryEdge(index, false))
                return ResetReason::Crush;
            transfer(body, events);
        }
        if (testHazards())
            return ResetReason::Spikes;
        if (!updateButtons(events))
            return ResetReason::ClosingGate;
    }
    return ResetReason::None;
}

bool WorldSimulation::testHazards() const
{
    for (const auto &body : m_bodies) {
        for (const auto &spike : obstacles(body, true)) {
            if (intersects(body.body, spike))
                return true;
        }
    }
    return false;
}

StepEvents WorldSimulation::reset(StepEvents events, ResetReason reason)
{
    start(m_level, m_initial);
    events.reset = reason;
    return events;
}

StepEvents WorldSimulation::step(const LevelLayout &layout, MoveInput input)
{
    StepEvents events;
    if (m_completed)
        return events;

    ++m_ticks;
    for (auto &body : m_bodies)
        body.motionX = 0;
    const auto reason = sweepWindows(layout, events);
    if (reason != ResetReason::None)
        return reset(events, reason);

    // A jump can only use support still present after the window motion.
    const QRectF lens = window(Sheet::Lens);
    for (qsizetype index = 0; index < m_bodies.size(); ++index) {
        auto &body = m_bodies[index];
        const int direction = !lens.isEmpty() && lens.contains(body.body.center()) ? -1 : 1;
        const qreal probe = direction * 0.001;
        const qreal moved = moveAxis(index, probe, false);
        body.body.translate(0, -moved);
        if (direction != body.gravityDir || qAbs(moved) > tolerance)
            body.onGround = false;
        else
            body.onGround = true;
        body.gravityDir = direction;
    }

    auto &player = m_bodies.front();
    const bool wasGrounded = player.onGround;
    if (input.jump && player.onGround) {
        player.velocityY = -jumpSpeed * player.gravityDir;
        events.jumped = true;
    }
    if (input.horizontal != 0) {
        m_facing = input.horizontal;
        player.motionX = moveAxis(0, input.horizontal * runSpeed * stepSeconds, true, 1) / stepSeconds;
    }
    for (auto &body : m_bodies)
        transfer(body, events);
    if (testHazards())
        return reset(events, ResetReason::Spikes);

    // Move crates first so a crate falling away also releases the player standing on it.
    for (qsizetype index = m_bodies.size() - 1; index >= 0; --index) {
        auto &body = m_bodies[index];
        body.gravityDir = !lens.isEmpty() && lens.contains(body.body.center()) ? -1 : 1;
        body.velocityY += body.gravityDir * gravity * stepSeconds;
        const qreal distance = body.velocityY * stepSeconds;
        const bool stopped = qAbs(moveAxis(index, distance, false) - distance) > tolerance;
        body.onGround = stopped && distance * body.gravityDir > 0;
        if (stopped)
            body.velocityY = 0;
    }
    if (testHazards())
        return reset(events, ResetReason::Spikes);
    if (!updateButtons(events))
        return reset(events, ResetReason::ClosingGate);

    events.landed = !wasGrounded && player.onGround;
    m_landing = events.landed ? 0.15 : qMax(0.0, m_landing - stepSeconds);
    if (const auto &flag = m_level.page(player.owner).flag) {
        const QPointF base = *flag + paper(player.owner).worldOrigin;
        const QRectF marker(base - QPointF(5, 26), QSizeF(14, 26));
        if (inside(window(player.owner), marker) && intersects(player.body, marker)) {
            m_completed = true;
            events.completed = true;
        }
    }
    return events;
}
