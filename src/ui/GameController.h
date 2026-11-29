#pragma once

#include "audio/SoundEngine.h"
#include "core/LevelLoader.h"
#include "physics/WorldSimulation.h"

#include <QElapsedTimer>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <memory>

class QDialog;
class QImage;
class PaperWindow;
class TitleWindow;
enum class CornerAction;

enum class AppScreen { TitleHome, TitleChapters, Playing };

class GameController final : public QObject {
public:
    explicit GameController(Levels levels, QRect workArea = {});
    ~GameController() override;
    void start(bool animate = true);
    void showHome();
    void showChapters();
    void playFromTitle();
    void titleEscape();
    void keyChanged(int key, bool pressed, bool autoRepeat);
    void selectStage(int stage);
    void cornerActivated(CornerAction action);
    void requestQuit();
    void requestPaper(Sheet sheet, PaperState target, bool translation);
    StepEvents fixedStep();

    PaperWindow &window(Sheet sheet);
    TitleWindow &titleWindow() { return *m_title; }
    AppScreen screen() const { return m_screen; }
    bool physicsRunning() const { return m_timer.isActive(); }
    const WorldSimulation &world() const { return m_world; }
    const PaperState &requestedPaper(Sheet sheet) const { return m_requested[sheetIndex(sheet)]; }
    QPoint workOrigin() const { return m_workArea.topLeft(); }
    QImage journalPreview(const QSize &size) const;

private:
    void applyLayout(const LevelLayout &layout);
    void showPlaying();
    void showTitle(AppScreen screen);
    void advance();
    void showJournal();

    Levels m_levels;
    QRect m_workArea;
    std::array<std::unique_ptr<PaperWindow>, sheets.size()> m_windows;
    std::unique_ptr<TitleWindow> m_title;
    WorldSimulation m_world;
    LevelLayout m_requested;
    SoundEngine m_sound;
    QSet<int> m_keys;
    QSet<int> m_finishedStages;
    std::unique_ptr<QDialog> m_journal;
    QTimer m_timer;
    QElapsedTimer m_clock;
    qreal m_accumulator = 0;
    bool m_jump = false;
    bool m_animate = true;
    bool m_hasPausedSession = false;
    AppScreen m_screen = AppScreen::TitleHome;
    int m_stage = 0;
    int m_turnPage = 0;
};
