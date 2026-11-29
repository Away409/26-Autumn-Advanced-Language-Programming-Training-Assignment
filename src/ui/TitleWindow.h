#pragma once

#include "core/LevelLoader.h"

#include <QElapsedTimer>
#include <QSet>
#include <QTimer>
#include <QWidget>
#include <optional>

class GameController;

class TitleWindow final : public QWidget {
public:
    TitleWindow(GameController &controller, const Levels &levels);

    void setPage(bool chapters, bool canResume, const QSet<int> &finished);
    // Shared by the paper renderer and mouse hit testing.
    QRectF buttonRect(int index) const;
    QString buttonText(int index) const;
    int buttonCount() const;
    int highlightedButton() const { return m_hover >= 0 ? m_hover : m_selected; }
    bool isChapterPage() const { return m_chapters; }
    bool chapterFinished(int index) const { return m_finished.contains(index); }

protected:
    void paintEvent(QPaintEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void closeEvent(QCloseEvent *event) override;

private:
    void scheduleFrame();
    void activate(int button);
    void hoverAt(const QPointF &position);
    int buttonAt(const QPointF &position) const;

    GameController &m_controller;
    const Levels &m_levels;
    QSet<int> m_finished;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_frame = 0;
    bool m_chapters = false;
    bool m_canResume = false;
    int m_selected = 0;
    int m_hover = -1;
    int m_pressed = -1;
    std::optional<QPoint> m_dragOffset;
};
