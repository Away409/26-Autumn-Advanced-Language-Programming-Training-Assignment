#include "ui/TitleWindow.h"

#include "render/SketchPainter.h"
#include "ui/GameController.h"

#include <QCloseEvent>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScreen>

TitleWindow::TitleWindow(GameController &controller, const Levels &levels)
    : QWidget(nullptr, Qt::Window | Qt::FramelessWindowHint),
      m_controller(controller), m_levels(levels)
{
    setWindowTitle(PaperCopy::product.toString());
    setFixedSize(580, 380);
    setAttribute(Qt::WA_OpaquePaintEvent);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    m_timer.setTimerType(Qt::PreciseTimer);
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &TitleWindow::scheduleFrame);
}

void TitleWindow::setPage(bool chapters, bool canResume, const QSet<int> &finished)
{
    m_chapters = chapters;
    m_canResume = canResume;
    m_finished = finished;
    m_selected = 0;
    m_hover = m_pressed = -1;
    m_dragOffset.reset();
    if (mouseGrabber() == this)
        releaseMouse();
    unsetCursor();
    if (isVisible()) {
        if (m_chapters)
            m_timer.stop();
        else if (!m_timer.isActive())
            scheduleFrame();
    }
    update();
}

QRectF TitleWindow::buttonRect(int index) const
{
    if (!m_chapters)
        return QRectF(38, 186 + index * 44, 208, 36);
    if (index == m_levels.stages.size())
        return QRectF(44, 328, 115, 32);
    return QRectF(46, 100 + index * 44, 488, 36);
}

QString TitleWindow::buttonText(int index) const
{
    if (m_chapters) {
        if (index == m_levels.stages.size())
            return PaperCopy::back.toString();
        return m_levels.stages[index].title;
    }
    if (index == 0)
        return (m_canResume ? PaperCopy::resume : PaperCopy::start).toString();
    return (index == 1 ? PaperCopy::chapters : PaperCopy::quit).toString();
}

int TitleWindow::buttonCount() const
{
    return m_chapters ? m_levels.stages.size() + 1 : 3;
}

void TitleWindow::scheduleFrame()
{
    const qint64 elapsed = m_clock.elapsed();
    m_frame = elapsed * 60 / 1000;
    update();
    const qint64 next = ((m_frame + 1) * 1000 + 59) / 60;
    m_timer.start(int(qMax<qint64>(1, next - elapsed)));
}

void TitleWindow::showEvent(QShowEvent *)
{
    m_clock.start();
    m_frame = 0;
    if (!m_chapters)
        scheduleFrame();
}

void TitleWindow::hideEvent(QHideEvent *)
{
    m_timer.stop();
    m_pressed = -1;
    m_dragOffset.reset();
}

void TitleWindow::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    SketchPainter::paintTitle(painter, *this, m_frame / 60.0);
}

int TitleWindow::buttonAt(const QPointF &position) const
{
    for (int i = 0; i < buttonCount(); ++i) {
        if (buttonRect(i).contains(position))
            return i;
    }
    return -1;
}

void TitleWindow::hoverAt(const QPointF &position)
{
    const int hover = buttonAt(position);
    setCursor(hover >= 0 ? Qt::PointingHandCursor : Qt::OpenHandCursor);
    if (m_hover != hover) {
        m_hover = hover;
        update();
    }
}

void TitleWindow::activate(int button)
{
    if (m_chapters) {
        if (button == m_levels.stages.size())
            m_controller.showHome();
        else
            m_controller.selectStage(button);
    } else if (button == 0) {
        m_controller.playFromTitle();
    } else if (button == 1) {
        m_controller.showChapters();
    } else {
        m_controller.requestQuit();
    }
}

void TitleWindow::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    m_pressed = buttonAt(event->position());
    if (m_pressed < 0) {
        m_dragOffset = event->globalPosition().toPoint() - pos();
        setCursor(Qt::ClosedHandCursor);
    }
}

void TitleWindow::mouseMoveEvent(QMouseEvent *event)
{
    if (m_dragOffset) {
        const QPoint global = event->globalPosition().toPoint();
        const QScreen *target = QGuiApplication::screenAt(global);
        const QRect area = (target ? target : screen())->availableGeometry();
        const QPoint proposed = global - *m_dragOffset;
        move(qBound(area.left(), proposed.x(), qMax(area.left(), area.right() - width() + 1)),
             qBound(area.top(), proposed.y(), qMax(area.top(), area.bottom() - height() + 1)));
    } else {
        hoverAt(event->position());
    }
}

void TitleWindow::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    const int button = m_pressed;
    m_pressed = -1;
    m_dragOffset.reset();
    hoverAt(event->position());
    if (button >= 0 && button == m_hover)
        activate(button);
}

void TitleWindow::leaveEvent(QEvent *)
{
    m_hover = -1;
    update();
}

void TitleWindow::keyPressEvent(QKeyEvent *event)
{
    switch (event->key()) {
    case Qt::Key_Escape:
        if (!event->isAutoRepeat())
            m_controller.titleEscape();
        break;
    case Qt::Key_Up:
    case Qt::Key_Down: {
        const int delta = event->key() == Qt::Key_Up ? -1 : 1;
        m_selected = (m_selected + delta + buttonCount()) % buttonCount();
        m_hover = -1;
        update();
        break;
    }
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        if (!event->isAutoRepeat())
            activate(m_selected);
        break;
    default:
        QWidget::keyPressEvent(event);
        break;
    }
}

void TitleWindow::closeEvent(QCloseEvent *event)
{
    event->ignore();
    m_controller.requestQuit();
}
