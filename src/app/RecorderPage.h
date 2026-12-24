#pragma once

#include "Controller.h"
#include "Overlays.h"
#include "Widgets.h"

#include <QProgressBar>
#include <QSlider>
#include <QSpinBox>

class RecorderPage : public QWidget {
    Q_OBJECT
public:
    explicit RecorderPage(Controller& controller, QWidget* parent = nullptr);
    void showMessage(Banner::Level level, const QString& text, const QString& action = {}, std::function<void()> onAction = {});

    void setShortcuts(const Shortcuts& s);

Q_SIGNALS:
    // The main window hides itself while the user picks a region.
    void selectingRegion(bool active);

protected:
    void showEvent(QShowEvent*) override;

private:
    QWidget* buildSourceBar();
    QWidget* buildTransport();
    QWidget* buildStats();
    QWidget* buildPanel();
    QWidget* buildVideoGroup();
    QWidget* buildAudioGroup();
    QWidget* buildOverlayGroup();
    QWidget* buildAdvancedGroup();

    void loadSettings();       // settings -> controls
    void changed(bool preview); // control edited: save, refresh dependent texts
    void fillSources();
    void fillAudioDevices();
    void fillWebcams();
    void updateState();
    void updateSummary();
    void updateStats();
    QSlider* gainSlider(pc::AudioKind kind);

    Controller& controller_;
    pc::RecordingConfig& config_;
    bool loading_ = false;

    Banner* banner_;
    PreviewWidget* preview_;
    QPushButton* kind_[3];
    CalmComboBox* source_;
    QPushButton* selectRegion_;
    QToolButton* refreshSources_;

    RecordButton* record_;
    QToolButton *pause_, *screenshot_, *mute_[2];
    QLabel *clock_, *summary_, *keysHint_;
    QLabel* notRecorded_[2];
    Shortcuts keys_;
    LevelMeter* meter_[2];
    QProgressBar* progress_;
    QWidget* stats_;
    QLabel* stat_[10];
    QTimer statsTimer_;

    QWidget* panelContent_;
    CalmComboBox *preset_, *size_, *fps_, *quality_;
    QLabel* presetHint_;
    QWidget* customSize_;
    QSpinBox *customWidth_, *customHeight_, *customFps_;
    QWidget* customFpsRow_;
    Switch *systemOn_, *micOn_, *noise_, *cursor_, *highlight_, *clicks_, *webcamOn_;
    CalmComboBox *systemDevice_, *micDevice_, *webcam_, *webcamCorner_;
    QSlider *systemGain_, *micGain_, *webcamSize_;
    QWidget *systemRows_, *micRows_, *webcamRows_;
    CalmComboBox *codec_, *encoder_, *chroma_, *container_, *method_, *audioCodec_, *tracks_, *rate_, *bitrate_;
    QLabel* conflict_;
    RegionSelector selector_;
};
