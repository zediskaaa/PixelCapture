#pragma once

#include "Controller.h"
#include "Overlays.h"
#include "VolumeControl.h"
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
    void screenshotRequested();
    // The main window hides itself while the user picks a region.
    void selectingRegion(bool active);

protected:
    void showEvent(QShowEvent*) override;

private:
    QWidget* buildSourceBar();
    QWidget* buildTransport();
    QWidget* buildStats();
    QWidget* buildCameraBar();
    void updateCamera();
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
    void showWebcamRows();
    void showFps();
    void updateState();
    void updateSummary();
    void updateStats();

    Controller& controller_;
    pc::RecordingConfig& config_;
    bool loading_ = false;

    Banner* banner_;
    PreviewWidget* preview_;
    QPushButton* kind_[4];
    CalmComboBox* source_;
    QPushButton* selectRegion_;
    QToolButton* refreshSources_;

    RecordButton* record_;
    QToolButton *pause_, *screenshot_, *camera_, *mute_[2];
    QWidget* cameraBar_;
    QLabel *cameraDot_, *cameraText_;
    QTimer cameraTimer_;
    QLabel *clock_, *summary_, *keysHint_;
    QLabel* notRecorded_[2];
    Shortcuts keys_;
    LevelMeter* meter_[2];
    VolumeControl* volume_[2];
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
    QSlider *webcamSize_, *webcamClarity_, *webcamBrightness_;
    QWidget *systemRows_, *micRows_, *pointerRows_, *webcamSwitch_, *webcamRows_, *webcamLook_;
    CollapsibleSection* overlaySection_;
    CalmComboBox *codec_, *encoder_, *chroma_, *container_, *method_, *audioCodec_, *tracks_, *rate_, *bitrate_;
    QLabel *conflict_, *advice_;
    RegionSelector selector_;
};
