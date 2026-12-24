#pragma once

#include "AppSettings.h"
#include "AudioSource.h"
#include "RecordingSession.h"

#include "Widgets.h"

#include <QObject>
#include <QPointer>
#include <QTimer>

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

// Runs tasks one after another on a background thread. Opening and closing graphics devices,
// encoders and files all happens here, never on the interface thread.
class SerialWorker {
public:
    SerialWorker();
    ~SerialWorker();
    void post(std::function<void()> task);

private:
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::function<void()>> tasks_;
    bool quit_ = false;
    std::thread thread_;
};

// Connects the interface with the recording engine.
class Controller : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Countdown, Starting, Recording, Paused, Finishing };
    Q_ENUM(State)

    explicit Controller(AppSettings& settings, QObject* parent = nullptr);
    ~Controller() override;

    AppSettings& settings() const { return settings_; }
    State state() const { return state_; }
    bool isActive() const { return state_ == State::Recording || state_ == State::Paused; }
    int countdownRemaining() const { return countdown_; }

    void setPreviewWidget(PreviewWidget* w);
    // The preview and the idle level meters only run while someone can see them.
    void setInterfaceVisible(bool visible);
    void restartPreview();
    // Opens the chosen window when it is minimised, behind this program and without the focus.
    void openTargetWindow();
    void applyLiveOptions();

    void toggleRecording();
    void start();
    void stop();
    void togglePause();
    void takeScreenshot();
    void setCameraOn(bool on);
    bool cameraOn() const { return feed_ != nullptr; }
    // Whether a browser or another program is showing the virtual camera.
    bool cameraInUse() const { return feed_ && feed_->inUse(); }
    void toggleMute(pc::AudioKind kind);
    // 1 is the original volume. Applies at once, also to a running recording.
    void setGain(pc::AudioKind kind, float gain);
    float gain(pc::AudioKind kind) const;
    bool muted(pc::AudioKind kind) const;

    const std::vector<pc::EncoderInfo>& encoders() const { return encoders_; }
    bool encodersKnown() const { return encodersKnown_; }
    // Tests the encoders in a helper process. Results are cached per driver version.
    void probeEncoders(bool force);
    // What a recording started now would use, e.g. "H.264 (AMD AMF) · 4:2:0 · CQP 19".
    QString plannedEncoder() const;

    pc::RecordingStats stats() const;
    double seconds() const;
    QString activeEncoder() const { return activeEncoder_; }
    QSize recordedSize() const { return recordedSize_; }

    // Offers recovery for recordings a crash or power loss interrupted.
    void checkInterrupted();
    void recover(const std::vector<pc::JournalEntry>& entries);
    void remuxFile(const QString& path, pc::Container container);
    void verifyFile(const QString& path);

    // For application shutdown: finishes a running recording, then calls `done`.
    void shutdown(std::function<void()> done);

Q_SIGNALS:
    void stateChanged();
    void countdownTick(int remaining);
    void levels(float system, float microphone);
    void gainChanged();
    void cameraChanged();
    void encodersChanged();
    void previewChanged(bool running, const QString& problem);
    void conversionProgress(double fraction);
    // level: 0 info, 1 warning, 2 error
    void message(int level, const QString& text);
    void recordingFinished(const QString& path, const pc::MediaInfo& info, const QString& summary, const QString& notice);
    void screenshotSaved(const QString& path);
    void interruptedFound(const std::vector<pc::JournalEntry>& entries);
    void fileCreated(const QString& path);

private:
    void setState(State s);
    void beginSession();
    void onSessionEvent(pc::RecordingSession::Event event, const QString& text);
    void updateMonitors();
    void pollLevels();
    void stopPreview();
    template <class F> void onUi(F&& f) { QMetaObject::invokeMethod(this, std::forward<F>(f), Qt::QueuedConnection); }

    AppSettings& settings_;
    QPointer<PreviewWidget> previewWidget_;
    State state_ = State::Idle;
    bool interfaceVisible_ = false;

    std::vector<pc::EncoderInfo> encoders_;
    bool encodersKnown_ = false;
    bool probing_ = false;

    std::unique_ptr<pc::CapturePipeline> preview_;  // worker thread only
    std::atomic<int> previewGeneration_ = 0;
    QString previewProblem_;
    bool previewDraws_ = false;  // the idle pipeline draws into the preview widget
    std::shared_ptr<pc::CameraFeed> feed_;
    QTimer previewDelay_;

    std::shared_ptr<pc::RecordingSession> session_;
    QString activeEncoder_;
    QSize recordedSize_;
    bool muted_[2] = {};

    std::unique_ptr<pc::AudioSource> monitors_[2];
    std::wstring monitorDevice_[2];
    QTimer levelTimer_;

    QTimer countdownTimer_;
    int countdown_ = 0;
    std::function<void()> afterFinish_;
    SerialWorker worker_;
};
