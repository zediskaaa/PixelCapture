#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

class QApplication;
class QPainter;
class QRect;

namespace theme {

inline const QColor kBackground{0x10, 0x0F, 0x14};
inline const QColor kSurface{0x18, 0x17, 0x1E};
inline const QColor kRaised{0x23, 0x21, 0x2B};
inline const QColor kLine{0x2F, 0x2C, 0x39};
inline const QColor kText{0xEC, 0xEA, 0xF3};
inline const QColor kMuted{0xA3, 0x9F, 0xB2};
inline const QColor kAccent{0x92, 0x78, 0xF4};
inline const QColor kRecord{0xF0, 0x48, 0x4F};
inline const QColor kGood{0x4C, 0xC3, 0x8A};
inline const QColor kWarning{0xE8, 0xB0, 0x4A};

// Glyphs of the icon font that ships with Windows 10 and 11.
enum class Glyph : char16_t {
    Play = 0xE768, Pause = 0xE769, Stop = 0xE71A, Camera = 0xE722, Microphone = 0xE720, MicrophoneOff = 0xEC54,
    Speaker = 0xE767, SpeakerOff = 0xE74F, Settings = 0xE713, Recorder = 0xE714, Library = 0xE8B2, Folder = 0xED25,
    Delete = 0xE74D, Rename = 0xE8AC, Refresh = 0xE72C, Down = 0xE70D, Right = 0xE76C, Display = 0xE7F4,
    Window = 0xE737, Region = 0xE7A8, Close = 0xE711, Warning = 0xE7BA, Info = 0xE946, Convert = 0xE8AB, Check = 0xE73E,
    Open = 0xE8A7, Sliders = 0xE9E9, Grip = 0xE784, Webcam = 0xE960,
};

void apply(QApplication& app);
QIcon icon(Glyph glyph, const QColor& color = kText);
void drawGlyph(QPainter& painter, const QRect& rect, Glyph glyph, const QColor& color, int pixelSize);

}  // namespace theme
