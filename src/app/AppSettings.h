#pragma once

#include "Types.h"

#include <QPoint>
#include <QRect>
#include <QKeySequence>
#include <QObject>
#include <QString>

// All user settings, stored as an INI file in %LOCALAPPDATA%\PixelCapture.
class AppSettings : public QObject {
    Q_OBJECT
public:
    explicit AppSettings(QObject* parent = nullptr);

    // Source and recording options. The engine configuration is the single source of truth.
    pc::RecordingConfig recording;

    // Screens and the webcam have a frame rate each, because cameras deliver 30 pictures per second.
    void setSourceKind(pc::SourceKind kind);
    bool updatedDefaults = false;  // load() replaced the video settings of an older version
    int countdownSeconds = 3;
    int limitMinutes = 0;
    bool minimizeOnRecord = true;
    bool showToolbar = true;
    bool excludeOwnWindows = true;
    bool livePreview = true;
    bool closeToTray = true;
    bool showWhenFinished = true;
    QPoint toolbarPosition{-1, -1};

    QKeySequence hotkeyRecord, hotkeyPause, hotkeyScreenshot, hotkeyMute;

    void load();
    void save();

    // Writes to disk soon and tells listeners that recording options changed.
    void touch();

    static QString dataDir();
    static QString defaultOutputDir();

Q_SIGNALS:
    void changed();

private:
    int otherFps_ = 30;  // of the webcam while a screen is chosen, and the other way round
    bool saveScheduled_ = false;
};

// One-click combinations for the common jobs.
struct Preset {
    const char* name;
    const char* description;
    int fps;
    pc::Quality quality;
    pc::ChromaMode chroma;
    pc::VideoCodec codec;
};
// Frame rate of a preset for the chosen source.
int presetFps(const pc::RecordingConfig& config, const Preset& preset);
const std::vector<Preset>& presets();
// Index of the preset the configuration matches, or -1.
void applyPreset(pc::RecordingConfig& config, const Preset& preset);
int matchingPreset(const pc::RecordingConfig& c);
