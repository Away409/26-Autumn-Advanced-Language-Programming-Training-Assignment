#include "core/LevelLoader.h"
#include "physics/WorldSimulation.h"
#include "render/SketchPainter.h"
#include "ui/GameController.h"
#include "ui/PaperWindow.h"
#include "ui/TitleWindow.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDebug>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPaintEngine>
#include <QScreen>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>
#include <QtMath>
#include <stdexcept>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace {
const QSize workSize(853, 440);
const QSize captureSize(1280, 720);
constexpr std::array shotNames{"01_crop.png", "02_lift.png", "03_fold.png", "04_suspend.png", "05_windows.png"};
constexpr std::array newShotNames{
    "00_title.png", "00_chapters.png", "00_glyph_sheet.png", "05_journal.png"
};

void require(bool condition, const QString &message)
{
    if (!condition)
        throw std::runtime_error(message.toStdString());
}

class TextAudit final : public QPaintDevice {
public:
    explicit TextAudit(const QSize &size) : m_size(size) {}

    QPaintEngine *paintEngine() const override { return &m_engine; }
    int systemTextCalls() const { return m_engine.textCalls; }

protected:
    int metric(PaintDeviceMetric kind) const override
    {
        switch (kind) {
        case PdmWidth: return m_size.width();
        case PdmHeight: return m_size.height();
        case PdmDepth: return 32;
        case PdmNumColors: return 0;
        case PdmDevicePixelRatio: return 1;
        case PdmDevicePixelRatioScaled: return int(devicePixelRatioFScale());
        default: return 96;
        }
    }

private:
    class Engine final : public QPaintEngine {
    public:
        Engine() : QPaintEngine(AllFeatures) {}
        Type type() const override { return User; }
        bool begin(QPaintDevice *) override { return true; }
        bool end() override { return true; }
        void updateState(const QPaintEngineState &) override {}
        void drawPixmap(const QRectF &, const QPixmap &, const QRectF &) override {}
        void drawPath(const QPainterPath &) override {}
        void drawPolygon(const QPointF *, int, PolygonDrawMode) override {}
        void drawTextItem(const QPointF &, const QTextItem &) override { ++textCalls; }
        int textCalls = 0;
    };

    QSize m_size;
    mutable Engine m_engine;
};

void assertPainted(const TextAudit &device, const Handwriting::Audit &ink,
                   const QStringList &expected, const QString &scene)
{
    require(device.systemTextCalls() == 0, scene + " painted system text");
    QStringList actual;
    for (const auto &record : ink.records()) {
        require(record.strokeCount > 0 && record.inkBounds.isValid(), scene + " has missing ink for " + record.text);
        actual.append(record.text);
    }
    require(actual == expected,
            QStringLiteral("%1 painted [%2] instead of [%3]").arg(scene, actual.join(" | "), expected.join(" | ")));
}

void assertJournal(QDialog &journal, const Levels &levels, const QSet<int> &finished)
{
    require(journal.windowTitle() == QStringLiteral("The World in Windows")
            && journal.windowFlags().testFlag(Qt::FramelessWindowHint) && journal.isModal()
            && QApplication::activeModalWidget() == &journal && journal.size() == SketchPainter::journalSize(),
            "journal title, frameless geometry or active modality is wrong");
    TextAudit device(journal.size());
    QPainter painter(&device);
    Handwriting::Audit ink;
    journal.render(&painter);
    painter.end();
    QStringList expected{QStringLiteral("The World in Windows")};
    for (qsizetype i = 0; i < levels.stages.size(); ++i) {
        expected.append(finished.contains(i) ? QStringLiteral("✓") : QStringLiteral("○"));
        expected.append(levels.stages[i].title);
    }
    expected << QStringLiteral("返回主页") << QStringLiteral("再玩一次");
    assertPainted(device, ink, expected, "journal");
    const auto &records = ink.records();
    QRectF previous;
    for (qsizetype i = 1; i < 11; i += 2) {
        const auto &mark = records[i].inkBounds;
        const auto &name = records[i + 1].inkBounds;
        require(mark.right() < name.left() && (previous.isEmpty() || previous.bottom() < mark.top())
                && QRectF(journal.rect()).contains(mark.united(name)), "journal marks and chapter names overlap or clip");
        previous = mark.united(name);
    }
}

bool closeTo(qreal a, qreal b)
{
    return qAbs(a - b) < 0.001;
}

void key(QWidget &window, int code, bool down)
{
    QKeyEvent event(down ? QEvent::KeyPress : QEvent::KeyRelease, code, Qt::NoModifier);
    QApplication::sendEvent(&window, &event);
}

void tap(QWidget &window, int code)
{
    key(window, code, true);
    key(window, code, false);
}

QPoint physicalPoint(QWidget &window, const QPoint &local)
{
#ifdef Q_OS_WIN
    RECT geometry{};
    require(GetWindowRect(reinterpret_cast<HWND>(window.winId()), &geometry), "GetWindowRect failed");
    return {geometry.left + qFloor((local.x() + 0.5) * (geometry.right - geometry.left) / window.width()),
            geometry.top + qFloor((local.y() + 0.5) * (geometry.bottom - geometry.top) / window.height())};
#else
    return window.mapToGlobal(local);
#endif
}

void assertHit(QWidget &window, const QPoint &local)
{
    const QPoint point = physicalPoint(window, local);
#ifdef Q_OS_WIN
    const auto hit = WindowFromPoint(POINT{point.x(), point.y()});
    require(hit == reinterpret_cast<HWND>(window.winId()),
            QStringLiteral("Win32 hit missed %1 at local %2,%3 (physical %4,%5, DPR %6)")
                .arg(window.windowTitle()).arg(local.x()).arg(local.y()).arg(point.x()).arg(point.y())
                .arg(window.devicePixelRatioF()));
#else
    require(QApplication::widgetAt(point) == &window, "native hit missed the paper");
#endif
}

void mouse(QWidget &window, QEvent::Type type, const QPoint &global)
{
    const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    const auto buttons = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, window.mapFromGlobal(global), global, button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&window, &event);
}

template <typename Condition>
bool waitFor(const Condition &condition, qint64 timeout = 1500)
{
    QElapsedTimer clock;
    clock.start();
    do {
        QApplication::processEvents();
        if (condition())
            return true;
        QThread::msleep(2);
    } while (clock.elapsed() < timeout);
    return false;
}

template <typename Condition>
void await(const Condition &condition, const QString &message)
{
    require(waitFor(condition), message);
}

void assertFocus(QWidget &window)
{
    QString observed;
    const auto address = [](const void *pointer) { return QString::number(quintptr(pointer), 16); };
    const bool focused = waitFor([&] {
        const auto *focus = QApplication::focusWidget();
        const bool qtFocused = QApplication::activeWindow() == &window && focus && focus->window() == &window;
        observed = QStringLiteral("Qt active %1 expected %2 focus %3")
            .arg(address(QApplication::activeWindow()), address(&window), address(focus));
#ifdef Q_OS_WIN
        const auto native = reinterpret_cast<HWND>(window.winId());
        observed += QStringLiteral("; native active %1 expected %2 focus %3")
            .arg(address(GetActiveWindow()), address(native), address(GetFocus()));
        return qtFocused && GetActiveWindow() == native && GetAncestor(GetFocus(), GA_ROOT) == native;
#else
        return qtFocused;
#endif
    }, 700);
    require(focused, QStringLiteral("Qt or native focus did not reach %1 (%2) - %3")
           .arg(window.windowTitle(), QString::fromLatin1(typeid(window).name()), observed));
}

void click(QWidget &window, const QPoint &local)
{
    assertHit(window, local);
    const QPoint global = window.mapToGlobal(local);
    mouse(window, QEvent::MouseButtonPress, global);
    mouse(window, QEvent::MouseButtonRelease, global);
}

void assertTitle(GameController &game, AppScreen screen)
{
    require(game.screen() == screen && game.titleWindow().isVisible() && !game.physicsRunning(),
            "title screen, visibility or paused timer is wrong");
    for (const auto sheet : sheets)
        require(!game.window(sheet).isVisible(), "paper is still visible behind the title");
    assertFocus(game.titleWindow());
}

class Run {
public:
    explicit Run(const Levels &levels)
        : game(levels, QRect(QApplication::primaryScreen()->availableGeometry().topLeft(), workSize))
    {
        game.start(false);
        QApplication::processEvents();
    }

    GameController game;
    const WorldSimulation &world() const { return game.world(); }
    PaperWindow &paper(Sheet sheet = Sheet::West) { return game.window(sheet); }
    QPointF origin(Sheet sheet = Sheet::West) const { return world().paper(sheet).worldOrigin; }
    QRectF player() const { return world().player().body.translated(-origin(world().player().owner)); }
    QRectF crate() const { return world().crate(0).body.translated(-origin(world().crate(0).owner)); }

    QString state() const
    {
        return QStringLiteral(" player %1,%2 [%3], crate %4,%5 [%6], button %7")
            .arg(player().x()).arg(player().bottom()).arg(sheetIndex(world().player().owner))
            .arg(crate().x()).arg(crate().bottom()).arg(sheetIndex(world().crate(0).owner))
            .arg(world().pressed("A"));
    }

    void check(bool condition, const QString &message) const { require(condition, message + state()); }

    void stage(int number)
    {
        tap(paper(), Qt::Key_0 + number);
        QApplication::processEvents();
        check(world().level().number == number, "stage key failed");
    }

    StepEvents step(bool allowReset = false)
    {
        const auto events = game.fixedStep();
        check(allowReset || events.reset == ResetReason::None,
              QStringLiteral("unexpected reset %1").arg(static_cast<int>(events.reset)));
        return events;
    }

    ResetReason ticks(int count, int direction = 0, bool jump = false, bool allowReset = false)
    {
        auto &west = paper();
        const int code = direction > 0 ? Qt::Key_Right : Qt::Key_Left;
        if (direction)
            key(west, code, true);
        if (jump)
            tap(west, Qt::Key_Space);
        ResetReason reason = ResetReason::None;
        for (int i = 0; i < count; ++i) {
            reason = step(allowReset).reset;
            if (reason != ResetReason::None || world().completed())
                break;
        }
        if (direction)
            key(west, code, false);
        return reason;
    }

    template <typename Condition>
    void walk(int direction, const Condition &done, const QString &message)
    {
        const int code = direction > 0 ? Qt::Key_Right : Qt::Key_Left;
        key(paper(), code, true);
        for (int tick = 0; tick < 380 && !done() && !world().completed(); ++tick)
            step();
        key(paper(), code, false);
        check(done(), message);
    }

    StepEvents drag(Sheet sheet, const QPoint &local, QPoint delta, bool allowReset = false)
    {
        auto &window = paper(sheet);
        QApplication::processEvents();
        assertHit(window, local);
        const QPoint global = window.mapToGlobal(local);
        mouse(window, QEvent::MouseButtonPress, global);
        mouse(window, QEvent::MouseMove, global + delta);
        mouse(window, QEvent::MouseButtonRelease, global + delta);
        const auto events = step(allowReset);
        QApplication::processEvents();
        return events;
    }

    StepEvents bottom(int y, bool allowReset = false)
    {
        return drag(Sheet::West, {55, paper().height() - 3},
                    {0, y - qRound(world().paper(Sheet::West).cropRect.bottom())}, allowReset);
    }

    void movePaper(Sheet sheet, QPointF target, QPoint grab = {44, 88})
    {
        drag(sheet, grab, (target - world().window(sheet).topLeft()).toPoint());
    }

    void fold(int dy)
    {
        const QRectF west = world().window(Sheet::West);
        movePaper(Sheet::East, {west.right() + 16, origin().y() + dy});
        check(world().seam().has_value() && closeTo(world().window(Sheet::East).left(), west.right())
              && closeTo(origin(Sheet::East).y() - origin().y(), dy), "fold did not magnetically align");
    }

    void lensWidth(int width)
    {
        auto &lens = paper(Sheet::Lens);
        drag(Sheet::Lens, {lens.width() - 3, 70}, {width - lens.width(), 0});
        check(lens.width() == width, "lens resize failed");
    }

    void finish()
    {
        walk(1, [&] { return world().completed(); }, "exit flag did not complete the stage");
    }
};

void saveCapture(const QDir &directory, const char *filename, const QImage &capture)
{
    const auto path = directory.filePath(QLatin1String(filename));
    require(capture.save(path, "PNG"), "could not save " + path);
    const QImage image(path, "PNG");
    require(!image.isNull() && image.size() == captureSize, "could not read back a 1280x720 PNG at " + path);
}

void shot(const QDir &directory, const Run &run)
{
    saveCapture(directory, shotNames[run.world().level().number - 1],
                SketchPainter::desktop(captureSize, run.world()));
}

void verifySpikeBounds()
{
    const QRectF spike(20, 20, 20, 20);
    require(visibleSpike(spike, QRectF(0, 0, 24, 24)) == QRectF(20, 20, 4, 4),
            "4x4 spike intersection disappeared");
    require(visibleSpike(spike, QRectF(0, 0, 23.99, 24)).isEmpty(), "sub-4 width is still visible");
    require(visibleSpike(spike, QRectF(0, 0, 24, 23.99)).isEmpty(), "sub-4 height is still visible");

}

void verifyCrop(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(1);
    const auto &mezzanine = run.world().level().page(Sheet::West);
    const QRectF wall(446, 0, 18, 124);
    const QRectF floorBoard(446, 124, 194, 16);
    const auto &button = mezzanine.buttons.front().rect;
    run.check(mezzanine.platforms.contains(wall) && mezzanine.platforms.contains(floorBoard)
              && button.left() >= wall.right() && closeTo(button.bottom(), floorBoard.top()),
              "mezzanine wall, floor and button no longer align");
    for (const auto action : PaperWindow::cornerActions) {
        run.check(!PaperWindow::cornerButton(run.paper().size(), action).intersects(wall),
                  "mezzanine wall overlaps a corner control");
    }
    run.bottom(170);
    run.walk(1, [&] { return run.player().right() >= 438; }, "could not approach mezzanine wall");
    run.ticks(19, 0, true);
    run.ticks(10, 1);
    run.check(closeTo(run.player().right(), wall.left()) && run.player().bottom() < floorBoard.top(),
              "player crossed the mezzanine wall");
    run.ticks(55, 1);
    tap(run.paper(), Qt::Key_Space);
    run.step();
    run.check(run.player().left() > wall.right() && closeTo(run.player().top(), floorBoard.bottom())
              && !run.world().pressed("A"), "player entered mezzanine from below");

    run.stage(1);
    run.walk(1, [&] { return run.player().left() >= 107; }, "cliff approach");
    const qreal floor = run.player().bottom();
    qreal apex = floor;
    key(run.paper(), Qt::Key_Right, true);
    tap(run.paper(), Qt::Key_Space);
    for (int i = 0; i < 52; ++i) {
        run.step();
        apex = qMin(apex, run.player().bottom());
    }
    key(run.paper(), Qt::Key_Right, false);
    run.check(closeTo(floor - apex, 91.85) && run.player().right() <= 136 && closeTo(run.player().bottom(), 380),
              "unassisted jump or underpass bypassed the solid cliff");

    run.bottom(224);
    run.check(closeTo(run.player().bottom(), 224), "window bottom did not lift player");
    run.walk(1, [&] { return run.player().left() >= 294; }, "could not cross the cliff");
    run.bottom(329);
    run.ticks(55);
    run.check(closeTo(run.player().bottom(), 329), "3px spike should be harmless");
    run.check(run.bottom(330, true).reset == ResetReason::Spikes, "exactly 4px spike should be lethal during the sweep");

    run.bottom(224);
    run.walk(1, [&] { return run.player().left() >= 294; }, "could not reach cut-spike bridge");
    run.bottom(322);
    run.ticks(50);
    run.check(closeTo(run.player().bottom(), 322), "extending the bottom did not release support");
    run.walk(1, [&] { return run.player().left() >= 474; }, "failed to cross the cropped pit");
    run.bottom(380);
    run.ticks(34);
    run.check(closeTo(run.player().bottom(), 360), "did not drop through the 58px opening");
    run.ticks(36, 1);
    run.check(run.player().right() <= 518 && !run.world().pressed("A") && !run.world().completed(),
              "closed gate allowed entry");
    const QPointF origin = run.origin();
    run.drag(Sheet::West, {637, 185}, {-86, 0});
    run.check(run.origin() == origin && closeTo(run.crate().right(), 554) && run.world().pressed("A"),
              "right edge did not sweep the separated crate onto A");
    const auto croppedBand = PaperWindow::cornerButton(run.paper().size(), CornerAction::Home)
        .united(PaperWindow::cornerButton(run.paper().size(), CornerAction::Quit));
    run.check(croppedBand.intersects(wall), "cropped band no longer crosses the wall in the intended route");
    for (const auto action : PaperWindow::cornerActions) {
        const QPoint center = PaperWindow::cornerButton(run.paper().size(), action).center().toPoint();
        assertHit(run.paper(), center);
        mouse(run.paper(), QEvent::MouseMove, run.paper().mapToGlobal(center));
        run.check(run.paper().cursor().shape() == Qt::PointingHandCursor, "cropped corner control did not get a hit");
        run.check(!PaperWindow::resizeEdges(run.paper().size(), center, Qt::LeftEdge | Qt::RightEdge
                                             | Qt::TopEdge | Qt::BottomEdge),
                  "cropped corner control center hits a resize edge");
    }
    run.drag(Sheet::West, {551, 185}, {86, 0});
    run.finish();
    shot(directory, run);
    out << "PASS Stage 1  clear controls, sealed mezzanine, jump rise " << floor - apex
        << " px, solid cliff, live 3/4 px cutoff, bridge, drop and edge-pushed crate" << Qt::endl;
}

void liftCrate(Run &run)
{
    run.ticks(30, 1);
    run.check(closeTo(run.player().bottom(), 400) && run.player().right() <= 160, "shaft floor approach failed");
    run.ticks(44, 1, true);
    run.check(closeTo(run.player().bottom(), 368), "could not jump out of the first-floor shaft");
    run.walk(1, [&] { return run.player().right() >= run.crate().left() - 0.5; }, "could not reach first-floor crate");
    run.ticks(32, 1, true);
    run.ticks(20);
    run.check(run.player().left() > run.crate().right(), "could not jump to far side of first-floor crate");
    run.walk(-1, [&] { return run.crate().left() <= 88; }, "could not push crate into shaft");
    run.ticks(25);
    run.check(closeTo(run.player().bottom(), 400) && closeTo(run.crate().bottom(), 400), "both bodies must be in shaft");
    run.bottom(248);
    run.check(closeTo(run.player().bottom(), 248) && closeTo(run.crate().bottom(), 248), "elevator did not carry both bodies");
    run.ticks(29, -1, true);
    run.ticks(24);
    run.check(run.player().right() < run.crate().left() && closeTo(run.player().bottom(), 248), "could not get behind lifted crate");
    run.walk(1, [&] { return run.crate().left() >= 476; }, "could not place crate on second-floor button");
    run.check(run.world().pressed("A"), "second-floor crate did not open gate");
}

void verifyLift(Run &run, const QDir &directory, QTextStream &out)
{
    run.stage(2);
    run.ticks(30, 1);
    run.ticks(44, 1, true);
    run.check(closeTo(run.player().bottom(), 368), "direct jump failed to reach first floor");
    run.walk(1, [&] { return run.player().right() >= run.crate().left() - 0.1; }, "first-floor crate approach");
    run.ticks(42, 0, true);
    run.check(closeTo(run.crate().bottom(), 368) && !run.world().pressed("A"), "crate bypassed the lift");

    run.stage(2);
    liftCrate(run);
    run.bottom(238);
    run.check(!run.world().pressed("A") && closeTo(run.crate().bottom(), 238), "over-lift did not dislodge crate and reclose gate");
    const auto overLift = run.bottom(215, true);
    run.check(overLift.reset == ResetReason::Crush && !run.world().pressed("A")
              && closeTo(run.crate().left(), 420) && closeTo(run.crate().bottom(), 368),
              "less than 32px under the third floor did not safely reset the dislodged crate");

    run.stage(2);
    liftCrate(run);
    run.walk(-1, [&] { return run.player().left() <= 132; }, "failed to return to lift shaft");
    run.check(run.world().pressed("A") && closeTo(run.player().bottom(), 248), "crate did not hold the gate while returning");
    run.ticks(19, 0, true);
    run.check(run.player().bottom() < 164, "84px reach is above the jump apex");
    run.ticks(30, 1);
    run.check(closeTo(run.player().bottom(), 164) && run.world().pressed("A")
              && closeTo(run.world().paper(Sheet::West).cropRect.bottom(), 248), "third-floor jump disturbed the crate");
    run.finish();
    shot(directory, run);
    out << "PASS Stage 2  first-floor crate needs lift, over-lift recloses A and y=215 safely resets, y=248 permits 84px jump and flag" << Qt::endl;
}

void verifyReverse(Run &run, int stage)
{
    run.stage(stage);
    // Move East away first, leaving a clear grab near West's right edge.
    run.movePaper(Sheet::East, {0, run.origin().y()});
    run.movePaper(Sheet::West, {300, run.origin().y()}, {278, 87});
    run.check(closeTo(run.world().window(Sheet::East).right(), run.world().window(Sheet::West).left())
              && !run.world().seam(), "reverse windows opened a seam");
    run.ticks(55, -1);
    run.check(run.world().player().owner == Sheet::West && closeTo(run.player().left(), 0)
              && !run.world().completed(), "reverse seam bypassed the gate");
}

void verifyFold(Run &run, const QDir &directory, QTextStream &out)
{
    verifyReverse(run, 3);
    run.stage(3);
    run.fold(120);
    run.walk(1, [&] {
        return run.world().seam()->straddles(run.world().player().body);
    }, "player did not enter the straddling position");
    run.check(run.world().player().owner == Sheet::West, "partially crossed player switched owner");
    const auto east = run.world().window(Sheet::East);
    const auto recovery = run.drag(Sheet::East, {44, 88}, {42, 0});
    run.check(recovery.seamRecovered && !run.world().seam()
              && run.world().window(Sheet::West).contains(run.world().player().body), "broken seam did not recover player to West");
    run.movePaper(Sheet::East, east.topLeft());
    run.walk(1, [&] { return run.world().player().owner == Sheet::East && run.player().right() >= 143; },
             "could not cross into East upper floor");
    run.ticks(29, 1, true);
    run.ticks(24);
    run.check(run.player().left() > run.crate().right(), "could not get to right side of crate");
    run.walk(-1, [&] { return run.world().seam()->straddles(run.world().crate(0).body); },
             "crate did not start crossing");
    run.check(run.world().crate(0).owner == Sheet::East, "partially crossed crate switched owner");
    run.check(run.drag(Sheet::East, {44, 88}, {42, 0}).seamRecovered
              && run.world().window(Sheet::East).contains(run.world().crate(0).body), "broken seam did not recover crate to East");
    run.stage(3);
    run.fold(120);
    run.walk(1, [&] { return run.world().player().owner == Sheet::East && run.player().right() >= 143; },
             "could not cross into East upper floor on the solution route");
    run.ticks(29, 1, true);
    run.ticks(24);
    run.walk(-1, [&] {
        return run.world().crate(0).owner == Sheet::West && run.crate().left() <= 148;
    }, "did not push crate through seam onto West button");
    run.check(run.world().pressed("A"), "transported crate did not press A");
    run.check(run.world().crate(0).owner == Sheet::West && run.world().player().owner == Sheet::West,
              "both bodies must return to West before refolding");
    run.fold(0);
    run.finish();
    shot(directory, run);
    out << "PASS Stage 3  reverse wall, interrupted player and crate seams, +120 px transport, refold and flag" << Qt::endl;
}

void suspendPosition(Run &run)
{
    run.stage(4);
    run.walk(1, [&] { return run.crate().left() >= 221; }, "could not push crate beneath ceiling slot");
    run.walk(-1, [&] { return run.player().left() <= 162; }, "could not back out of lens column");
}

void verifyWideLens(Run &run, QTextStream &out)
{
    suspendPosition(run);
    auto &paper = run.paper(Sheet::Lens);
    run.check(paper.size() == QSize(210, 308), "unexpected initial Lens size in Stage 4");
    run.drag(Sheet::Lens, {45, paper.height() - 3}, {0, -100});
    run.movePaper(Sheet::Lens, run.origin() + QPointF(196, 0));
    const auto &page = run.world().level().page(Sheet::West);
    const auto lens = run.world().window(Sheet::Lens);
    const QRectF rightSpikes = page.spikes[1].rect;
    run.check(paper.size() == QSize(210, 304)
              && lens.contains(page.buttons.front().rect.translated(run.origin()))
              && lens.intersects(rightSpikes.translated(run.origin()))
              && lens.bottom() >= run.world().player().body.center().y(),
              "wide Lens did not span the ceiling button, right spikes and floor-height center");
    run.ticks(62);
    run.check(closeTo(run.crate().top(), 0) && run.world().pressed("A"),
              "crate did not open A before the wide Lens crossing");

    ResetReason reset = ResetReason::None;
    QRectF beforeImpact;
    int gravityBeforeImpact = 1;
    key(run.paper(), Qt::Key_Right, true);
    for (int tick = 0; tick < 100 && reset == ResetReason::None && !run.world().completed(); ++tick) {
        beforeImpact = run.player();
        gravityBeforeImpact = run.world().player().gravityDir;
        reset = run.step(true).reset;
    }
    key(run.paper(), Qt::Key_Right, false);
    run.check(reset == ResetReason::Spikes && !run.world().completed()
              && gravityBeforeImpact == -1
              && beforeImpact.right() > rightSpikes.left() && beforeImpact.left() < rightSpikes.right()
              && beforeImpact.top() >= rightSpikes.bottom() && beforeImpact.top() < rightSpikes.bottom() + 16,
              "player did not hit the right ceiling spikes while running through the 210px Lens");
    out << "PASS Stage 4 wide Lens guard  210x304 Lens opens A with the crate, player hits right ceiling spikes at x="
        << beforeImpact.left() << " and respawns" << Qt::endl;
}

void verifySuspend(Run &run, const QDir &directory, QTextStream &out)
{
    suspendPosition(run);
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, run.origin() + QPointF(196, 0));
    run.ticks(62);
    run.check(closeTo(run.crate().top(), 0) && run.world().pressed("A"), "narrow Lens did not hang crate on A");
    run.walk(1, [&] { return run.player().left() >= 289; }, "could not reach the edge of the left platform");
    run.ticks(57);
    run.check(closeTo(run.player().bottom(), 306) && run.player().left() < 290, "player did not settle at pit lip");
    const auto failedJump = run.ticks(55, 1, true, true);
    run.check(failedJump == ResetReason::Spikes, "jump crossed the 188px uncut spike pit");

    suspendPosition(run);
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, run.origin() + QPointF(196, 0));
    run.ticks(62);
    run.check(run.world().pressed("A"), "narrow lens failed on retry");
    run.walk(1, [&] { return run.player().left() >= 286; }, "could not reach bridge lip");
    run.check(run.player().bottom() < 306 && run.world().player().gravityDir == 1,
              "player did not lift and exit the narrow Lens");
    run.ticks(65);
    run.check(closeTo(run.player().bottom(), 306) && run.world().pressed("A"),
              "player did not land at the bridge lip while the crate held A");
    run.bottom(306);
    run.finish();
    shot(directory, run);
    out << "PASS Stage 4  188px pit defeats jump, 88px Lens opens A, y=306 bridge reaches flag" << Qt::endl;
}

void verifyGateClosure(Run &run, QTextStream &out)
{
    suspendPosition(run);
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, run.origin() + QPointF(196, 0));
    run.ticks(62);
    run.bottom(306);
    run.walk(1, [&] { return run.player().right() > 518; }, "could not enter the open gate");
    run.check(run.world().pressed("A") && run.player().left() < 518, "player did not overlap gate");
    run.movePaper(Sheet::Lens, run.origin() + QPointF(560, 0));
    run.ticks(30);
    run.check(!run.world().pressed("A") && closeTo(run.player().right(), 518),
              "closing gate did not return the player to the same side");
    out << "PASS gate  releasing A safely pushes the player back to the approach side" << Qt::endl;
}

void verifyFinale(Run &run, const Levels &levels, const QDir &directory, QTextStream &out)
{
    verifyReverse(run, 5);
    run.stage(5);
    const QRectF work(QPointF(), workSize);
    for (Sheet sheet : sheets) {
        run.check(work.contains(run.world().window(sheet)), "narrow layout clips a paper");
        assertHit(run.paper(sheet), {45, 85});
        for (Sheet other : sheets) {
            if (other != sheet)
                run.check(!run.world().window(sheet).intersects(run.world().window(other)), "narrow layout overlaps papers");
        }
    }
    run.check(run.world().window(Sheet::West).top() <= 16 && run.world().window(Sheet::West).bottom() + 120 <= 440,
              "narrow initial layout leaves no fold room");
    run.check(run.ticks(100, 1, false, true) == ResetReason::Spikes,
              "uncut West pit allowed the crate through");
    run.bottom(260);
    run.walk(1, [&] { return run.crate().left() >= 245; }, "failed to push crate across the level bridge");
    run.check(closeTo(run.crate().bottom(), 260), "crate did not stay on level bridge");
    run.fold(120);
    run.walk(1, [&] { return run.world().crate(0).owner == Sheet::East && run.crate().left() >= 132; },
             "failed to push crate into East upper floor");
    run.lensWidth(88);
    run.movePaper(Sheet::Lens, {run.origin(Sheet::East).x() + 122, run.origin().y()});
    run.ticks(61);
    run.check(closeTo(run.crate().top(), 0) && run.world().pressed("A"), "East ceiling crate did not open A");
    run.walk(-1, [&] { return run.world().player().owner == Sheet::West; }, "could not return to West");
    const auto lens = run.world().window(Sheet::Lens);
    run.fold(0);
    run.check(run.world().window(Sheet::Lens) == lens && run.world().pressed("A")
              && closeTo(run.crate().top(), 0), "refolding removed continuous lens coverage");
    run.finish();
    shot(directory, run);
    QDialog *journal = nullptr;
    for (auto *widget : QApplication::topLevelWidgets()) {
        auto *dialog = qobject_cast<QDialog *>(widget);
        if (dialog && dialog->isVisible() && dialog->windowTitle() == QStringLiteral("The World in Windows"))
            journal = dialog;
    }
    run.check(journal != nullptr, "Windows journal did not show all five completed stages");
    assertFocus(*journal);
    assertJournal(*journal, levels, {0, 1, 2, 3, 4});
    saveCapture(directory, newShotNames[3], run.game.journalPreview(captureSize));
    tap(*QApplication::focusWidget(), Qt::Key_Escape);
    assertTitle(run.game, AppScreen::TitleHome);
    require(!journal->isVisible() && run.game.titleWindow().buttonText(0) == QStringLiteral("开始游戏"),
            "journal Esc left a dialog or resumed a completed game");
    run.game.start(false);
    out << "PASS Stage 5  853x440 three-window layout, reverse wall, y=260 transport, fixed Lens through refold, flag, five-stage journal and Esc to title" << Qt::endl;
}

void verifyLayout(const Levels &levels)
{
    for (const auto size : {workSize, QSize(1280, 720), QSize(2560, 1440)}) {
        const QRectF area(QPointF(), size);
        for (const auto &level : levels.stages) {
            auto layout = placeLevel(level, size);
            for (Sheet sheet : sheets) {
                if (level.paper(sheet).enabled())
                    require(area.contains(layout[sheetIndex(sheet)].worldRect()), "initial paper outside work area");
            }
            if (level.paper(Sheet::East).enabled()) {
                auto &east = layout[sheetIndex(Sheet::East)];
                const auto &west = layout[sheetIndex(Sheet::West)];
                east.worldOrigin = west.worldOrigin + QPointF(west.cropRect.width() + 2, 120);
                require(area.contains(east.worldRect()) && findSeam(level, layout), "2px join or +120px displacement failed");
                east.worldOrigin.rx() += 0.01;
                require(!findSeam(level, layout), "gap beyond 2px was accepted");
                east.worldOrigin = west.worldOrigin + QPointF(west.cropRect.width(), 252);
                require(findSeam(level, layout).has_value(), "48px overlap was rejected");
                east.worldOrigin.ry() += 0.01;
                require(!findSeam(level, layout), "overlap below 48px was accepted");
            }
        }
    }
}

void verifyControls(Run &run, QTextStream &out)
{
    for (int i = 1; i <= 5; ++i) {
        run.stage(i);
        for (Sheet sheet : sheets) {
            auto &window = run.paper(sheet);
            const auto &size = run.world().level().paper(sheet);
            run.check(window.isVisible() == size.enabled(), "paper visibility does not match layout");
            if (!size.enabled())
                continue;
            constexpr std::array<QStringView, 3> titles{
                u"The World in Windows", u"The World in Windows · East", u"The World in Windows · Lens"
            };
            run.check(window.windowTitle() == titles[sheetIndex(sheet)] && window.frameGeometry() == window.geometry()
                      && window.mask().isEmpty() && window.size() == size.initial, "native paper frame or title is wrong");
            assertHit(window, {44, 78});
            if (isLens(sheet)) {
                run.check(window.windowFlags().testFlag(Qt::WindowStaysOnTopHint)
                          && window.testAttribute(Qt::WA_TranslucentBackground), "Lens is not translucent and topmost");
            }
        }
    }
    const auto corner = [&](CornerAction action) { return PaperWindow::cornerButton(run.paper().size(), action).center().toPoint(); };
    run.drag(Sheet::West, corner(CornerAction::Stage1), {});
    run.check(run.world().level().number == 1, "paper stage button failed");
    const auto before = run.world().paper(Sheet::West);
    const auto initialCrate = run.crate();
    const auto initialPlayer = run.player();
    run.drag(Sheet::West, {64, 83}, {32, 13});
    run.check(run.origin() == before.worldOrigin + QPointF(32, 13)
              && run.world().paper(Sheet::West).cropRect == before.cropRect
              && run.crate() == initialCrate && run.player() == initialPlayer, "whole paper drag was not rigid");
    run.drag(Sheet::West, {3, 3}, {12, 15});
    run.check(run.origin() == before.worldOrigin + QPointF(32, 13)
              && run.world().paper(Sheet::West).cropRect.topLeft() == QPointF(12, 15),
              "top-left drag did not keep the world origin anchored");
    tap(run.paper(), Qt::Key_R);
    run.check(run.origin() == before.worldOrigin && run.world().paper(Sheet::West).cropRect == before.cropRect,
              "keyboard reset did not restore the layout");
    run.bottom(290);
    run.drag(Sheet::West, corner(CornerAction::Reset), {});
    run.check(run.world().paper(Sheet::West).cropRect == before.cropRect, "paper reset button did not restore layout");
    const auto dpr = run.paper().devicePixelRatioF();

    // Exercise the real application exit loop from the title and the paper.
    for (bool keyboard : {true, false}) {
        run.stage(1);
        const QPoint local = corner(CornerAction::Quit);
        if (keyboard) {
            tap(run.paper(), Qt::Key_Escape);
            assertTitle(run.game, AppScreen::TitleHome);
        } else {
            assertHit(run.paper(), local);
        }
        QTimer::singleShot(0, [&] {
            if (keyboard)
                tap(*QApplication::focusWidget(), Qt::Key_Escape);
            else
                click(run.paper(), local);
        });
        QTimer timeout;
        QObject::connect(&timeout, &QTimer::timeout, [] { QApplication::exit(99); });
        timeout.start(1000);
        require(QApplication::exec() == 0 && !run.paper().isVisible() && !run.game.titleWindow().isVisible(),
                "title Esc or paper close did not exit");
        run.game.start(false);
    }
    out << "PASS native  Win32 hit, frameless geometry, drag, crop, corner/keyboard controls, DPR " << dpr << Qt::endl;
}

void verifyCropLabels(Run &run, QTextStream &out)
{
    const std::array cropSizes{QSize(640, 380), QSize(640, 224), QSize(640, 322), QSize(554, 224)};
    for (const auto size : cropSizes) {
        run.stage(1);
        if (size.height() != 380)
            run.bottom(size.height());
        if (size.width() != 640)
            run.drag(Sheet::West, {637, 185}, {size.width() - 640, 0});
        const auto visible = run.world().paper(Sheet::West).cropRect;
        require(visible == QRectF(QPointF(), size), "crop did not reach the specified right and bottom edges");
        TextAudit device(size);
        QPainter painter(&device);
        Handwriting::Audit drawn(&painter);
        SketchPainter::paint(painter, Sheet::West, run.world().window(Sheet::West), run.world());
        painter.end();
        const QString scene = QStringLiteral("stage 1 at %1x%2").arg(size.width()).arg(size.height());
        assertPainted(device, drawn, {"A", QStringLiteral("⌂"), "1", "2", "3", "4", "5", "R",
                      QStringLiteral("×"), QStringLiteral("01  裁切世界")}, scene);
        for (const auto &record : drawn.records())
            require(visible.contains(record.inkBounds), scene + " clipped label " + record.text);
    }
    for (const int width : {640, 600, 554, 300, 220}) {
        const QSizeF size(width, 224);
        int x = width - 14 - 136;
        for (const auto action : PaperWindow::cornerActions) {
            require(PaperWindow::cornerButton(size, action) == QRectF(x, 14, 17, 18),
                    "corner control dimensions or spacing changed");
            x += 17;
        }
        require(SketchPainter::levelHeadingRect(size).right() <= width - 14 - 136,
                "chapter heading overlaps the corner controls");
    }
    out << "PASS crop labels  only the chapter heading, A and corner marks at 640x380, 640x224, 640x322 and 554x224;"
           " label ink stays on the paper and the eight corner controls keep their spacing" << Qt::endl;
}

void verifyTitle(const Levels &levels, const QDir &directory, QTextStream &out)
{
    for (const auto size : {workSize, QSize(1280, 720), QSize(2560, 1440)}) {
        const QRect area(QApplication::primaryScreen()->availableGeometry().topLeft(), size);
        GameController game(levels, area);
        game.start();
        assertTitle(game, AppScreen::TitleHome);
        const auto &title = game.titleWindow();
        require(title.size() == QSize(580, 380) && title.frameGeometry() == title.geometry()
                && area.contains(title.geometry()) && qAbs(area.center().x() - title.geometry().center().x()) <= 1
                && qAbs(area.center().y() - title.geometry().center().y()) <= 1,
                "title is not a centered borderless 580x380 paper");
    }

    GameController game(levels);
    game.start();
    auto &title = game.titleWindow();
    auto &west = game.window(Sheet::West);
    auto &east = game.window(Sheet::East);
    assertTitle(game, AppScreen::TitleHome);
    require(title.buttonText(0) == QStringLiteral("开始游戏"), "fresh title must offer Start");
    saveCapture(directory, newShotNames[0], SketchPainter::titleDesktop(captureSize, title));
    const QRect diorama(310, 78, 214, 224);
    const auto pixels = [&] { return title.grab(diorama).toImage(); };
    const auto first = pixels();
    await([&] { return pixels() != first; }, "live diorama did not animate");
    const auto before = title.pos();
    const auto grab = title.mapToGlobal(QPoint(275, 351));
    const QPoint offset(27, 16);
    assertHit(title, {275, 351});
    mouse(title, QEvent::MouseButtonPress, grab);
    mouse(title, QEvent::MouseMove, grab + offset);
    mouse(title, QEvent::MouseButtonRelease, grab + offset);
    require(title.pos() == before + offset, "title paper could not be dragged");

    const auto titleClick = [&](int index) { click(title, title.buttonRect(index).center().toPoint()); };
    titleClick(1);
    assertTitle(game, AppScreen::TitleChapters);
    saveCapture(directory, newShotNames[1], SketchPainter::titleDesktop(captureSize, title));
    tap(*QApplication::focusWidget(), Qt::Key_Escape);
    assertTitle(game, AppScreen::TitleHome);
    tap(title, Qt::Key_Down);
    tap(title, Qt::Key_Return);
    assertTitle(game, AppScreen::TitleChapters);
    titleClick(title.buttonCount() - 1);
    assertTitle(game, AppScreen::TitleHome);
    tap(title, Qt::Key_Up);
    tap(title, Qt::Key_Up);
    tap(title, Qt::Key_Space);
    assertTitle(game, AppScreen::TitleChapters);
    titleClick(2);
    assertFocus(west);
    require(game.screen() == AppScreen::Playing && game.world().level().number == 3
            && !title.isVisible() && east.isVisible() && game.physicsRunning(), "chapter 3 did not open its two papers");

    const QPointF eastBefore = game.world().paper(Sheet::East).worldOrigin;
    const QPoint eastGrab = east.mapToGlobal(QPoint(44, 88));
    assertHit(east, {44, 88});
    mouse(east, QEvent::MouseButtonPress, eastGrab);
    mouse(east, QEvent::MouseMove, eastGrab + QPoint(0, 40));
    game.fixedStep();
    require(game.world().paper(Sheet::East).worldOrigin.y() == eastBefore.y() + 40 && game.world().seam(),
            "test did not move and snap East");
    mouse(east, QEvent::MouseMove, eastGrab + QPoint(0, 48));
    LevelLayout saved;
    for (const auto sheet : sheets)
        saved[sheetIndex(sheet)] = game.requestedPaper(sheet);
    const auto player = game.world().player();
    const qreal pausedTick = game.world().time();
    require(saved[sheetIndex(Sheet::East)].worldOrigin.y() == eastBefore.y() + 48,
            "test failed to queue the final drag position");
    key(west, Qt::Key_Right, true);
    key(west, Qt::Key_Space, true);
    tap(*QApplication::focusWidget(), Qt::Key_Escape);
    assertTitle(game, AppScreen::TitleHome);
    require(title.buttonText(0) == QStringLiteral("继续游戏"), "paused title must offer Continue");
    require(!game.fixedStep().completed && game.world().time() == pausedTick, "paused physics advanced");
    titleClick(0);
    require(game.world().time() == pausedTick && game.world().player().body == player.body,
            "Continue rebuilt or advanced the world");
    for (const auto sheet : sheets) {
        const auto &expected = saved[sheetIndex(sheet)];
        const auto &actual = game.requestedPaper(sheet);
        require(actual.cropRect == expected.cropRect && actual.worldOrigin == expected.worldOrigin,
                "Continue lost a requested paper layout");
        if (!expected.cropRect.isEmpty())
            require(game.window(sheet).geometry() == expected.worldRect().translated(game.workOrigin()).toRect(),
                    "Continue lost a paper's actual window position");
    }
    mouse(east, QEvent::MouseMove, eastGrab + QPoint(15, 75));
    require(game.requestedPaper(Sheet::East).worldOrigin == saved[sheetIndex(Sheet::East)].worldOrigin,
            "the drag stayed active after returning home");
    await([&] { return game.world().time() > pausedTick; }, "Continue did not restart physics");
    assertFocus(west);
    require(game.world().player().body == player.body && !title.isVisible() && east.isVisible(),
            "Continue retained movement or jump input");
    require(game.world().paper(Sheet::East).worldOrigin == saved[sheetIndex(Sheet::East)].worldOrigin,
            "resumed physics did not apply the final drag position");

    click(west, PaperWindow::cornerButton(west.size(), CornerAction::Home).center().toPoint());
    assertTitle(game, AppScreen::TitleHome);
    titleClick(1);
    assertTitle(game, AppScreen::TitleChapters);
    titleClick(0);
    assertFocus(west);
    require(game.world().level().number == 1 && !east.isVisible() && !title.isVisible(),
            "chapter 1 did not replace the paused session");
    out << "PASS title  focused default launch, 580x380 framing, drag, live animation, mouse and keyboard chapter"
           " navigation, Esc pause, stage 3 state/focus/clock resume, Home control and stage 1" << Qt::endl;
}

void verifyCompletionNavigation(Levels levels, QTextStream &out)
{
    // Flags beside the spawn make the delayed transition and journal repeatable with a live timer.
    levels.stages[0].pages[sheetIndex(Sheet::West)].flag = QPointF(62, 380);
    levels.stages[4].pages[sheetIndex(Sheet::West)].flag = QPointF(45, 260);
    levels.stages[4].pages[sheetIndex(Sheet::East)].flag.reset();
    GameController game(levels);
    game.start();
    auto &title = game.titleWindow();
    auto &west = game.window(Sheet::West);
    assertTitle(game, AppScreen::TitleHome);
    const auto choose = [&](int i) { click(title, title.buttonRect(i).center().toPoint()); };
    choose(0);
    require(game.world().level().number == 1 && game.physicsRunning(), "Start did not begin stage 1");
    game.fixedStep();
    require(game.world().completed(), "stage 1 flag fixture was not reached");
    tap(west, Qt::Key_Escape);
    assertTitle(game, AppScreen::TitleHome);
    for (int i = 0; i < 60; ++i)
        game.fixedStep();
    require(game.world().level().number == 1 && title.buttonText(0) == QStringLiteral("开始游戏"),
            "completion delay changed stages behind the title or exposed Continue");
    choose(1);
    assertTitle(game, AppScreen::TitleChapters);
    require(title.chapterFinished(0) && !title.chapterFinished(1), "paused completion did not mark the correct chapter");
    choose(1);
    require(game.world().level().number == 2, "could not start the next chapter after a completed pause");
    assertFocus(west);
    click(west, PaperWindow::cornerButton(west.size(), CornerAction::Stage5).center().toPoint());

    const auto journalButton = [&](const QString &label, bool keyboard) {
        QDialog *journal = nullptr;
        await([&] {
            journal = qobject_cast<QDialog *>(QApplication::activeWindow());
            return journal && journal->isVisible();
        }, "finale did not activate the journal");
        assertFocus(*journal);
        assertJournal(*journal, levels, {0, 4});
        QAbstractButton *action = nullptr;
        const auto buttons = journal->findChildren<QAbstractButton *>();
        for (auto *button : buttons) {
            if (button->text() == label)
                action = button;
        }
        require(action && buttons.size() == 2, "journal does not offer both navigation actions");
        require(QApplication::focusWidget() == buttons[0]
                && buttons[0]->text() == QStringLiteral("返回主页"), "journal did not initially focus Home");
        const QPoint local = action->rect().center();
        assertHit(*journal, action->mapTo(journal, local));
        if (keyboard) {
            if (QApplication::focusWidget() != action)
                tap(*QApplication::focusWidget(), Qt::Key_Tab);
            require(QApplication::focusWidget() == action, "Tab did not focus Replay");
            tap(*action, Qt::Key_Return);
        } else {
            const QPoint global = action->mapToGlobal(local);
            mouse(*action, QEvent::MouseButtonPress, global);
            mouse(*action, QEvent::MouseButtonRelease, global);
        }
        require(!journal->isVisible(), "journal stayed visible after activating an action");
    };
    for (const bool keyboard : {false, true}) {
        if (keyboard)
            click(west, PaperWindow::cornerButton(west.size(), CornerAction::Stage5).center().toPoint());
        journalButton(QStringLiteral("返回主页"), keyboard);
        assertTitle(game, AppScreen::TitleHome);
        choose(1);
        assertTitle(game, AppScreen::TitleChapters);
        require(title.chapterFinished(4), "stage 5 completion was not recorded");
        choose(4);
        journalButton(QStringLiteral("再玩一次"), keyboard);
        require(game.screen() == AppScreen::Playing && game.world().level().number == 1
                && !title.isVisible() && game.physicsRunning(), "Replay did not restart from stage 1");
        assertFocus(west);
    }
    out << "PASS completion  canceled page turn, persistent chapter checks, journal Home and Replay via mouse and Tab/Return" << Qt::endl;
}

void verifyNotes(const Levels &levels, const QByteArray &json, const QString &applicationDirectory)
{
    const auto fallback = loadLevels(QDir(applicationDirectory).filePath(QStringLiteral("levels/windows_levels.json")));
    const auto stages = QJsonDocument::fromJson(json).object().value(QStringLiteral("stages")).toArray();
    require(fallback.stages.size() == 5 && fallback.source == QStringLiteral(":/levels/windows_levels.json")
            && stages.size() == 5, "embedded fallback did not load all five levels");
    for (int i = 1; i < 5; ++i) {
        const auto note = stages[i].toObject().value(QStringLiteral("note"));
        require(note.isString() && note.toString().isEmpty()
                && levels.stages[i].note.isEmpty() && fallback.stages[i].note.isEmpty(),
                QStringLiteral("chapter %1 has a nonempty hint").arg(i + 1));
    }
}

void verifyPaintedLabels(const Levels &levels, QTextStream &out)
{
    for (auto level : levels.stages) {
        level.note = QStringLiteral("抬底");
        WorldSimulation world;
        world.start(level, placeLevel(level, workSize));
        for (const auto sheet : sheets) {
            const auto content = world.window(sheet);
            if (content.isEmpty())
                continue;
            TextAudit device(content.size().toSize());
            QPainter painter(&device);
            Handwriting::Audit ink(&painter);
            SketchPainter::paint(painter, sheet, content, world);
            painter.end();
            QStringList expected;
            if (!isLens(sheet)) {
                for (const auto &button : level.page(sheet).buttons)
                    expected += button.id;
                if (sheet == Sheet::West) {
                    expected << QStringLiteral("⌂") << "1" << "2" << "3" << "4" << "5" << "R" << QStringLiteral("×")
                             << QStringLiteral("%1  %2").arg(level.number, 2, 10, QLatin1Char('0'))
                                   .arg(level.title.section(QStringLiteral(" · "), 0, 0));
                } else {
                    expected << "02";
                }
            }
            assertPainted(device, ink, expected, QStringLiteral("stage %1 sheet %2")
                          .arg(level.number).arg(sheetIndex(sheet)));
        }
    }

    const auto &level = levels.stages[4];
    WorldSimulation narrow;
    narrow.start(level, placeLevel(level, workSize));
    QRectF content = narrow.window(Sheet::West);
    for (const int width : {220, 259, 271, 272, 300}) {
        content.setWidth(width);
        TextAudit device(content.size().toSize());
        QPainter painter(&device);
        Handwriting::Audit ink(&painter);
        SketchPainter::paint(painter, Sheet::West, content, narrow);
        painter.end();
        QStringList expected{QStringLiteral("⌂"), "1", "2", "3", "4", "5", "R", QStringLiteral("×")};
        expected << (width < 272 ? QStringLiteral("05") : QStringLiteral("05  终幕"));
        assertPainted(device, ink, expected, QStringLiteral("West width %1").arg(width));
        const auto heading = ink.records().last().inkBounds;
        require(SketchPainter::levelHeadingRect(content.size()).adjusted(-0.001, -0.001, 0.001, 0.001)
                    .contains(heading), "heading ink exceeds its area");
        qsizetype button = 0;
        for (const auto action : PaperWindow::cornerActions) {
            const auto hit = PaperWindow::cornerButton(content.size(), action);
            require(heading.right() < hit.left() && hit.contains(ink.records()[button++].inkBounds),
                    "heading or control ink overlaps at narrow West width");
        }
    }
    out << "PASS painter  all five chapters show only headings and control marks, East shows 02,"
           " Lens has zero lettering; West 220–271px uses only 05" << Qt::endl;
}

void verifyPaintedCover(const Levels &levels, QTextStream &out)
{
    GameController game(levels);
    auto &title = game.titleWindow();
    for (const bool canResume : {false, true}) {
        title.setPage(false, canResume, {});
        TextAudit device(title.size());
        QPainter painter(&device);
        Handwriting::Audit ink(&painter);
        SketchPainter::paintTitle(painter, title, 0);
        painter.end();
        assertPainted(device, ink, {"The World in", "Windows",
                      canResume ? QStringLiteral("继续游戏") : QStringLiteral("开始游戏"),
                      QStringLiteral("选择关卡"), QStringLiteral("退出")}, "cover");
        require(ink.records()[0].inkBounds.bottom() < ink.records()[1].inkBounds.top()
                && ink.records()[1].inkBounds.bottom() < title.buttonRect(0).top(),
                "the two cover lines overlap or intersect navigation");
        require(title.buttonCount() == 3, "the cover must offer three buttons");
        for (int i = 0; i < title.buttonCount(); ++i) {
            const auto button = title.buttonRect(i);
            require(QRectF(title.rect()).contains(button) && button.contains(ink.records()[i + 2].inkBounds)
                    && (i == 0 || !button.intersects(title.buttonRect(i - 1))),
                    "cover buttons or lettering overlap or leave the paper");
        }
    }
    title.setPage(true, false, {0, 4});
    TextAudit device(title.size());
    QPainter painter(&device);
    Handwriting::Audit ink(&painter);
    SketchPainter::paintTitle(painter, title, 0);
    painter.end();
    QStringList expected{QStringLiteral("关卡手账")};
    for (qsizetype i = 0; i < levels.stages.size(); ++i) {
        expected << QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0'));
        expected << levels.stages[i].title.split(QStringLiteral(" · "));
        if (i == 0 || i == 4)
            expected << QStringLiteral("✓");
    }
    expected << QStringLiteral("← 返回");
    assertPainted(device, ink, expected, "chapters");
    out << "PASS cover  two hand-lettered lines and three actions in Start and Continue states,"
           " full chapter list and completion marks without a tutorial tag" << Qt::endl;
}

void verifyRepertoire(const QDir &directory, QTextStream &out)
{
    const QString expected = QStringLiteral(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789←→↑↓/·—…[]()×✓○⌂ "
        "开始游戏继续选择关卡退出手账教程返回裁切世界竖井升降机折纸大楼悬顶之重终幕"
        "空格抬底刺放收边拨箱全部通再玩一次主页完结");
    require(SketchPainter::supportsInterface() && Handwriting::repertoire() == expected
            && !Handwriting::isSupported(u"XYZ?") && !Handwriting::isSupported(u"\n"),
            "required characters, UI copy or missing-glyph rejection failed");
    const auto space = Handwriting::layout(u" ", 14);
    require(space.strokes.isEmpty() && space.inkBounds.isEmpty() && closeTo(space.advance, 14 * 0.42),
            "space rendered ink or did not advance 0.42 times the height");
    QSet<QChar> seen;
    for (const QChar glyph : expected) {
        require(!seen.contains(glyph), "duplicate character in glyph sheet");
        seen.insert(glyph);
        if (glyph == u' ')
            continue;
        const QString text(glyph);
        for (const qreal height : {14.0, 31.0}) {
            QImage image(80, 80, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            painter.setRenderHint(QPainter::Antialiasing);
            Handwriting::Audit ink(&painter);
            const QRectF cell(13, 12, 48, 43);
            const auto run = Handwriting::fit(text, height, cell, Qt::AlignCenter);
            Handwriting::draw(painter, run, Qt::black);
            painter.end();
            const auto &records = ink.records();
            require(records.size() == 1 && records[0].strokeCount > 0 && records[0].inkBounds == run.inkBounds
                    && cell.contains(run.inkBounds), "invalid layout or character ink for " + text);
            int painted = 0;
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    if (qAlpha(image.pixel(x, y)) == 0)
                        continue;
                    ++painted;
                    require(run.inkBounds.adjusted(-1, -1, 1, 1).contains(QPointF(x + 0.5, y + 0.5)),
                            "raster pixels exceed the layout bounds for " + text);
                }
            }
            require(painted >= 2, "glyph did not rasterize at the requested height: " + text);
        }
    }
    const auto original = Handwriting::layout(u"抬底 A", 14);
    QTransform pose;
    pose.translate(42, 31);
    pose.rotate(-11);
    const auto mapped = Handwriting::layout(u"抬底 A", 14, pose);
    require(mapped.strokes.size() == original.strokes.size() && mapped.advance == original.advance,
            "layout transform changed advance or dropped paths");
    for (qsizetype i = 0; i < mapped.strokes.size(); ++i)
        require(mapped.strokes[i].ink == pose.map(original.strokes[i].ink), "deterministic transformed ink did not match");
    saveCapture(directory, newShotNames[2], SketchPainter::glyphSheet(captureSize));
    out << "PASS glyphs  " << seen.size() - 1 << " visible glyphs rasterized at 14px and 31px, space and transformed ink checked" << Qt::endl;
}

QStringList glyphWarnings;

void captureGlyphWarning(QtMsgType type, const QMessageLogContext &, const QString &message)
{
    if (type == QtWarningMsg)
        glyphWarnings.append(message);
}

void verifyGlyphFallback(const QDir &directory, QTextStream &out)
{
    QFile embedded(QStringLiteral(":/levels/windows_levels.json"));
    require(embedded.open(QIODevice::ReadOnly), "could not open embedded levels for glyph fallback");
    const auto shipped = QJsonDocument::fromJson(embedded.readAll()).object();
    QTemporaryDir fixture(directory.filePath("glyph-fixture-XXXXXX"));
    require(fixture.isValid() && QDir(fixture.path()).mkdir("levels"), "could not make a missing-glyph fixture");
    const auto external = fixture.filePath(QStringLiteral("levels/windows_levels.json"));
    const auto fixtureLevels = [&](const QJsonObject &data) {
        QFile file(external);
        const auto json = QJsonDocument(data).toJson();
        require(file.open(QIODevice::WriteOnly) && file.write(json) == json.size() && file.flush(),
                "could not write external missing-glyph fixture");
        file.close();
        glyphWarnings.clear();
        const auto handler = qInstallMessageHandler(captureGlyphWarning);
        const auto levels = loadLevels(fixture.path());
        qInstallMessageHandler(handler);
        return levels;
    };
    auto data = shipped;
    auto stages = data.value("stages").toArray();
    auto first = stages[0].toObject();
    first["title"] = QStringLiteral("手账 · Windows");
    stages[0] = first;
    data["stages"] = stages;
    require(fixtureLevels(data).source == external && glyphWarnings.isEmpty(),
            "an external file with supported custom text was rejected");
    first["title"] = QStringLiteral("手账?");
    stages[0] = first;
    data["stages"] = stages;
    auto fallback = fixtureLevels(data);
    require(fallback.source == QStringLiteral(":/levels/windows_levels.json") && fallback.stages.size() == 5
            && glyphWarnings.join(' ').contains("unsupported handwriting in chapter 1 title"),
            "unsupported external title did not warn and fall back");
    out << "  " << glyphWarnings.join(" | ") << Qt::endl;

    data = shipped;
    stages = data.value("stages").toArray();
    first = stages[0].toObject();
    auto pages = first.value("pages").toObject();
    auto west = pages.value("west").toObject();
    auto buttons = west.value("buttons").toArray();
    require(!buttons.isEmpty() && buttons[0].toObject().value("id").toString() == "A",
            "missing the stage 1 pressure-switch fixture");
    auto button = buttons[0].toObject();
    button["id"] = QStringLiteral("按?");
    buttons[0] = button;
    west["buttons"] = buttons;
    pages["west"] = west;
    first["pages"] = pages;
    stages[0] = first;
    data["stages"] = stages;
    fallback = fixtureLevels(data);
    require(fallback.source == QStringLiteral(":/levels/windows_levels.json") && fallback.stages.size() == 5
            && glyphWarnings.join(' ').contains("button ID : 按?"), "unsupported button ID did not warn and fall back");
    out << "  " << glyphWarnings.join(" | ") << Qt::endl;
    out << "PASS fallback  supported external text loaded; unsupported title and button ID warned and loaded five embedded levels" << Qt::endl;
}

int verify(const QString &destination)
{
    const QDir directory(destination);
    QFile log(directory.filePath(QStringLiteral("verify.log")));
    if (!QDir().mkpath(directory.absolutePath()) || !log.open(QIODevice::WriteOnly | QIODevice::Unbuffered))
        return 1;
    QTextStream out(&log);
    const auto levels = loadLevels(QCoreApplication::applicationDirPath());
    if (!SketchPainter::supportsInterface() || levels.stages.size() != 5) {
        out << "VERIFY_FAIL interface glyphs or five level definitions unavailable" << Qt::endl;
        return 1;
    }

    out << "Platform " << QApplication::platformName() << ", DPR " << QApplication::primaryScreen()->devicePixelRatio()
        << ", logical desktop " << QApplication::primaryScreen()->availableGeometry().size().width() << 'x'
        << QApplication::primaryScreen()->availableGeometry().size().height()
        << ", native gameplay area 853x440, level data " << levels.source << Qt::endl;
    bool passed = true;
    const auto test = [&](const char *name, const auto &run) {
        try {
            run();
        } catch (const std::exception &exception) {
            passed = false;
            out << "VERIFY_FAIL " << name << "  " << exception.what() << Qt::endl;
        }
    };
    test("runtime and data", [&] {
        require(QApplication::platformName() == QStringLiteral("windows"), "verification requires the qwindows platform");
        const auto packaged = QDir(QCoreApplication::applicationDirPath()).filePath("levels/windows_levels.json");
        require(QDir::cleanPath(levels.source) == QDir::cleanPath(packaged), "verification did not load shipped data");
        QFile external(packaged);
        QFile embedded(QStringLiteral(":/levels/windows_levels.json"));
        require(external.open(QIODevice::ReadOnly) && embedded.open(QIODevice::ReadOnly),
                "could not open external and embedded level data");
        const QByteArray json = external.readAll();
        require(json == embedded.readAll(), "external and embedded level data differ");
        verifyNotes(levels, json, QCoreApplication::applicationDirPath());
        out << "PASS runtime  qwindows, shipped JSON equals embedded JSON" << Qt::endl;
        out << "PASS notes  empty chapter 2-5 hints in both shipped data and embedded fallback" << Qt::endl;
    });
    test("crop and layout boundaries", [&] {
        verifySpikeBounds();
        verifyLayout(levels);
        out << "PASS geometry  4x4 threshold, 2px gap, 48px overlap, layout 853x440 to 2560x1440" << Qt::endl;
    });
    test("painted labels", [&] { verifyPaintedLabels(levels, out); });
    test("painted cover", [&] { verifyPaintedCover(levels, out); });
    test("glyph repertoire", [&] { verifyRepertoire(directory, out); });
    test("external glyph fallback", [&] { verifyGlyphFallback(directory, out); });

    test("title navigation", [&] { verifyTitle(levels, directory, out); });
    test("completion navigation", [&] { verifyCompletionNavigation(levels, out); });
    {
        Run run(levels);
        test("stage 1 crop labels", [&] { verifyCropLabels(run, out); });
        test("Stage 1", [&] { verifyCrop(run, directory, out); });
        test("Stage 2", [&] { verifyLift(run, directory, out); });
        test("Stage 3", [&] { verifyFold(run, directory, out); });
        test("Stage 4 narrow route", [&] { verifySuspend(run, directory, out); });
        test("gate closure", [&] { verifyGateClosure(run, out); });
        test("Stage 5", [&] { verifyFinale(run, levels, directory, out); });
        test("Stage 4 wide Lens guard", [&] { verifyWideLens(run, out); });
        test("native controls", [&] { verifyControls(run, out); });
    }
    test("capture readback", [&] {
        const auto readBack = [&](const auto &names) {
            for (const auto *filename : names) {
                const QImage capture(directory.filePath(QLatin1String(filename)), "PNG");
                require(capture.size() == captureSize, QStringLiteral("missing or invalid capture ") + QLatin1String(filename));
            }
        };
        readBack(shotNames);
        readBack(newShotNames);
        out << "PASS captures  " << shotNames.size() + newShotNames.size() << " readable 1280x720 PNGs" << Qt::endl;
    });
    out << (passed ? "VERIFY_OK" : "VERIFY_FAIL") << Qt::endl;
    if (out.status() != QTextStream::Ok || !log.flush())
        return 1;
    return passed ? 0 : 1;
}
}

int main(int argc, char *argv[])
{
    const int argumentCount = argc;
    QApplication app(argc, argv);
    app.setApplicationName(PaperCopy::product.toString());
    const QStringList arguments = app.arguments();
    if (arguments.contains(QStringLiteral("--verify"))) {
        if (argumentCount != 3 || arguments.size() != 3 || arguments.at(1) != QStringLiteral("--verify")
            || arguments.at(2) == QStringLiteral("--verify") || arguments.at(2).trimmed().isEmpty())
            return 2;
        return verify(arguments.at(2));
    }
    const auto levels = loadLevels(app.applicationDirPath());
    if (!SketchPainter::supportsInterface() || levels.stages.size() != 5) {
        qCritical() << "Interface glyphs or five level definitions unavailable";
        return 1;
    }
    GameController controller(levels);
    controller.start();
    return app.exec();
}
