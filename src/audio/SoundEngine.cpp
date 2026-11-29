#include "audio/SoundEngine.h"

#include <QDataStream>
#include <QIODevice>
#include <QtMath>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <mmsystem.h>
#endif

namespace {
QByteArray makeClip(int milliseconds, qreal start, qreal end, qreal noise, qreal volume)
{
    constexpr int rate = 22050;
    const int count = milliseconds * rate / 1000;
    QByteArray clip;
    QDataStream out(&clip, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(36 + count * 2);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(rate)
        << quint32(rate * 2) << quint16(2) << quint16(16);
    out.writeRawData("data", 4);
    out << quint32(count * 2);
    quint32 random = 17;
    qreal phase = 0;
    for (int i = 0; i < count; ++i) {
        const qreal progress = qreal(i) / count;
        phase += 2 * M_PI * (start + (end - start) * progress) / rate;
        const qreal envelope = qMin(1.0, progress * 50) * qPow(1 - progress, 2);
        random = 1664525 * random + 1013904223;
        const qreal rustle = (static_cast<int>(random >> 16) - 32768) / 32768.0;
        const qreal sample = qSin(phase) + 0.18 * qSin(phase * 2) + noise * rustle;
        out << qint16(sample * envelope * volume);
    }
    return clip;
}
}

SoundEngine::SoundEngine()
    : m_clips{makeClip(95, 310, 510, 0.4, 2400), makeClip(55, 120, 80, 1.8, 1450),
              makeClip(133, 530, 660, 0.8, 1550), makeClip(230, 155, 68, 1.5, 2000),
              makeClip(320, 435, 648, 0.2, 2400),
              makeClip(106, 275, 415, 0.65, 1750)}
{
}

SoundEngine::~SoundEngine()
{
#ifdef Q_OS_WIN
    PlaySoundA(nullptr, nullptr, 0);
#endif
}

void SoundEngine::play(Cue cue) const
{
#ifdef Q_OS_WIN
    PlaySoundA(m_clips.at(static_cast<int>(cue)).constData(), nullptr,
               SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
#else
    Q_UNUSED(cue);
#endif
}
