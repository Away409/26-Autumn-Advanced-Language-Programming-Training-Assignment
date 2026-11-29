#pragma once


#include <QByteArray>
#include <array>

class SoundEngine {
public:
    enum class Cue { Jump, Land, Stitch, Reset, Finish, Button };

    SoundEngine();
    ~SoundEngine();
    void play(Cue cue) const;

private:
    std::array<QByteArray, 6> m_clips;
};
