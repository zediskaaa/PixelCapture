#include "Controller.h"

#include "Widgets.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QFileInfo>

#include <cmath>

using namespace pc;

namespace {

QString q(const char* s) { return QString::fromLocal8Bit(s); }
QString q(const std::string& s) { return QString::fromStdString(s); }
QString q(const std::filesystem::path& p) { return QString::fromStdWString(p.wstring()); }
std::filesystem::path journalDir() { return (AppSettings::dataDir() + QStringLiteral("/journal")).toStdWString(); }

// Encoder support changes with the graphics driver, so the cache is keyed on adapter and driver.
QString hardwareKey() {
    QString key = QStringLiteral(PIXELCAPTURE_VERSION);
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return key;
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        LARGE_INTEGER version{};
        adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &version);
        key += QStringLiteral("|%1:%2:%3").arg(d.VendorId, 0, 16).arg(d.DeviceId, 0, 16).arg(version.QuadPart, 0, 16);
    }
    return key;
}

}  // namespace

SerialWorker::SerialWorker() {
    thread_ = std::thread([this] {
        nameThread(L"PixelCapture engine");
        ComScope com;
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [this] { return quit_ || !tasks_.empty(); });
                if (tasks_.empty()) return;
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            task();
        }
    });
}

SerialWorker::~SerialWorker() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

void SerialWorker::post(std::function<void()> task) {
    {
        std::lock_guard lock(mutex_);
        tasks_.push_back(std::move(task));
    }
    wake_.notify_one();
}

Controller::Controller(AppSettings& settings, QObject* parent) : QObject(parent), settings_(settings), encoders_(knownEncoders()) {
    levelTimer_.setInterval(50);
    connect(&levelTimer_, &QTimer::timeout, this, &Controller::pollLevels);
    previewDelay_.setSingleShot(true);
    previewDelay_.setInterval(120);
    connect(&previewDelay_, &QTimer::timeout, this, &Controller::restartPreview);
    countdownTimer_.setInterval(1000);
    connect(&countdownTimer_, &QTimer::timeout, this, [this] {
        if (--countdown_ > 0) {
            Q_EMIT countdownTick(countdown_);
            return;
        }
        countdownTimer_.stop();
        Q_EMIT countdownTick(0);
        beginSession();
    });
}

Controller::~Controller() {
    // The worker outlives everything its tasks touch: it is the last member and joins first.
    ++previewGeneration_;
    worker_.post([this] { preview_.reset(); });
}

void Controller::setState(State s) {
    if (state_ == s) return;
    state_ = s;
    updateMonitors();
    Q_EMIT stateChanged();
}

// ---------------------------------------------------------------- preview and meters

void Controller::setPreviewWidget(PreviewWidget* w) { previewWidget_ = w; }

void Controller::setInterfaceVisible(bool visible) {
    if (interfaceVisible_ == visible) return;
    interfaceVisible_ = visible;
    updateMonitors();
    if (state_ != State::Idle) return;
    if (visible) {
        // With the camera on, the pipeline kept running and picks the preview up again by itself.
        if (!feed_ || !previewDraws_) previewDelay_.start();
    } else if (!feed_) {
        stopPreview();
    }
}

void Controller::stopPreview() {
    ++previewGeneration_;
    previewDelay_.stop();
    if (previewWidget_) previewWidget_->setShowing(false);
    worker_.post([this] { preview_.reset(); });
}

void Controller::openTargetWindow() {
    const auto& t = settings_.recording.target;
    if (t.kind != SourceKind::Window) return;
    openMinimisedWindow(t.window, previewWidget_ ? reinterpret_cast<HWND>(previewWidget_->window()->winId()) : nullptr);
}

void Controller::restartPreview() {
    if (!previewWidget_ || state_ != State::Idle) return;
    const int generation = ++previewGeneration_;
    previewDelay_.stop();
    const bool draws = previewDraws_ = interfaceVisible_ && settings_.livePreview;
    if (!draws) previewWidget_->setShowing(false, settings_.livePreview ? QString() : tr("Live preview is turned off in Settings."));
    if (!draws && !feed_) {
        worker_.post([this] { preview_.reset(); });
        return;
    }
    std::shared_ptr<PreviewTarget> target;
    if (draws) {
        previewWidget_->renewSurface();
        target = previewWidget_->target();
        target->maxFps = 30;
    }
    auto config = settings_.recording;
    const bool camera = config.target.kind == SourceKind::Webcam;
    if (camera && previewProblem_.isEmpty()) {
        previewWidget_->setPictureSize({});
        if (draws) previewWidget_->setShowing(false, tr("Starting the webcam"));
    }
    // The preview shows the picture before scaling is chosen, so it never needs a large canvas.
    worker_.post([this, generation, target, config, draws, camera, feed = feed_] {
        if (generation != previewGeneration_) return;
        preview_.reset();
        QString problem;
        try {
            CapturePipeline::Events events;
            events.sourceClosed = [this] {
                onUi([this] {
                    Q_EMIT previewChanged(false, tr("The selected window was closed."));
                    if (feed_) Q_EMIT message(1, tr("The virtual camera has no picture because the selected window was closed. Choose another source."));
                });
            };
            events.failed = [this, generation](const std::string& m) {
                onUi([this, generation, text = q(m)] {
                    if (generation != previewGeneration_) return;
                    if (previewWidget_ && previewDraws_) previewWidget_->setShowing(false, text);
                    previewDelay_.start(2000);  // for example after a driver reset
                });
            };
            events.warning = [this](const std::string& m) { onUi([this, text = q(m)] { Q_EMIT message(1, text); }); };
            events.viewChanged = [this, generation, draws](Size s, bool minimised) {
                onUi([this, generation, draws, s, minimised] {
                    if (generation != previewGeneration_ || !previewWidget_) return;
                    previewProblem_.clear();
                    previewWidget_->setPictureSize({s.width, s.height});
                    if (draws) previewWidget_->setShowing(!minimised, tr("This window is minimised. Open it to see it here."));
                    Q_EMIT previewChanged(true, {});
                });
            };
            preview_ = std::make_unique<CapturePipeline>(config, openCaptureSource(config, 0), target, events);
            preview_->setCamera(feed);
            preview_->start(nullptr, nullptr, {});
        } catch (const std::exception& e) {
            preview_.reset();
            problem = q(e.what());
        }
        if (problem.isEmpty()) return;  // viewChanged shows the picture
        onUi([this, generation, problem, draws, camera] {
            if (generation != previewGeneration_ || !previewWidget_) return;
            if (draws) previewWidget_->setShowing(false, problem);
            Q_EMIT previewChanged(false, problem);
            const bool repeated = std::exchange(previewProblem_, camera ? problem : QString()) == problem;
            if (camera) previewDelay_.start(2000);  // it may be plugged in, or released by another program
            if (feed_ && !repeated) Q_EMIT message(1, tr("The virtual camera has no picture. %1").arg(problem));
        });
    });
}

void Controller::applyLiveOptions() {
    const auto& r = settings_.recording;
    const LiveOptions o{r.captureCursor, r.highlightCursor, r.showClicks, r.webcam.x, r.webcam.y, r.webcam.size, r.webcam.clarity, r.webcam.brightness};
    if (session_) session_->pipeline().setOptions(o);
    else worker_.post([this, o] { if (preview_) preview_->setOptions(o); });
}

void Controller::setCameraOn(bool on) {
    if (on == cameraOn()) return;
    if (state_ == State::Starting || state_ == State::Finishing) return;
    if (on) {
        try {
            // Setup registers the camera. This covers copies that were moved or never installed.
            const auto directory = cameraDirectory();
            if (!cameraInstalled(directory)) installCamera(directory);
            feed_ = std::make_shared<CameraFeed>();
        } catch (const std::exception& e) {
            Q_EMIT message(2, q(e.what()));
            Q_EMIT cameraChanged();
            return;
        }
        logInfo("Virtual camera on");
    } else {
        feed_.reset();
        logInfo("Virtual camera off");
    }
    if (session_) session_->pipeline().setCamera(feed_);
    Q_EMIT cameraChanged();
    restartPreview();
}

void Controller::updateMonitors() {
    const auto& a = settings_.recording.audio;
    const AudioInputConfig* configs[] = {&a.system, &a.microphone};
    const bool idle = state_ == State::Idle || state_ == State::Countdown;
    for (int i = 0; i < 2; ++i) {
        const bool want = idle && interfaceVisible_ && configs[i]->enabled;
        if (want && monitors_[i] && monitorDevice_[i] == configs[i]->deviceId) continue;
        monitors_[i].reset();
        if (!want) continue;
        monitorDevice_[i] = configs[i]->deviceId;
        auto c = *configs[i];
        c.muted = muted_[i];
        monitors_[i] = std::make_unique<AudioSource>(AudioKind(i), c, a.sampleRate, false, nullptr, nullptr);
    }
    const bool run = interfaceVisible_ && (isActive() || monitors_[0] || monitors_[1]);
    if (run != levelTimer_.isActive()) run ? levelTimer_.start() : levelTimer_.stop();
    if (!run) Q_EMIT levels(0, 0);
}

void Controller::pollLevels() {
    float peak[2] = {};
    for (int i = 0; i < 2; ++i) {
        AudioSource* s = isActive() && session_ ? session_->audio(AudioKind(i)) : monitors_[i].get();
        if (s) peak[i] = s->takePeak();
    }
    Q_EMIT levels(peak[0], peak[1]);
}

bool Controller::muted(AudioKind kind) const { return muted_[int(kind)]; }

void Controller::toggleMute(AudioKind kind) {
    bool& m = muted_[int(kind)];
    m = !m;
    if (isActive() && session_)
        if (auto* s = session_->audio(kind)) s->setMuted(m);
    if (auto& s = monitors_[int(kind)]) s->setMuted(m);
    Q_EMIT stateChanged();
}

float Controller::gain(AudioKind kind) const {
    const auto& a = settings_.recording.audio;
    return (kind == AudioKind::System ? a.system : a.microphone).gain;
}

void Controller::setGain(AudioKind kind, float gain) {
    auto& a = settings_.recording.audio;
    (kind == AudioKind::System ? a.system : a.microphone).gain = gain;
    settings_.touch();
    if (isActive() && session_)
        if (auto* s = session_->audio(kind)) s->setGain(gain);
    if (auto& s = monitors_[int(kind)]) s->setGain(gain);
    Q_EMIT gainChanged();
}

// ---------------------------------------------------------------- recording

void Controller::toggleRecording() {
    switch (state_) {
        case State::Idle: start(); break;
        case State::Countdown:
            countdownTimer_.stop();
            setState(State::Idle);
            Q_EMIT countdownTick(0);
            break;
        case State::Recording:
        case State::Paused: stop(); break;
        default: break;
    }
}

void Controller::start() {
    if (state_ != State::Idle) return;
    if (!encodersKnown_) {
        Q_EMIT message(0, tr("Still checking which encoders work on this computer. Try again in a moment."));
        return;
    }
    openTargetWindow();
    countdown_ = settings_.countdownSeconds;
    if (countdown_ <= 0) {
        beginSession();
        return;
    }
    setState(State::Countdown);
    Q_EMIT countdownTick(countdown_);
    countdownTimer_.start();
}

void Controller::beginSession() {
    setState(State::Starting);
    ++previewGeneration_;
    previewDelay_.stop();
    if (previewWidget_) {
        previewWidget_->renewSurface();
        previewWidget_->target()->maxFps = 20;
        const bool on = settings_.recording.previewWhileRecording && settings_.livePreview;
        previewWidget_->setShowing(on, tr("Preview is off while recording."));
    }
    auto config = settings_.recording;
    config.audio.system.muted = muted_[0];
    config.audio.microphone.muted = muted_[1];
    const auto target = config.previewWhileRecording && settings_.livePreview && previewWidget_ ? previewWidget_->target() : nullptr;
    worker_.post([this, config, target, encoders = encoders_] {
        preview_.reset();  // a display can only be duplicated once per process
        std::shared_ptr<RecordingSession> session;
        QString problem;
        try {
            session = std::make_shared<RecordingSession>(config, encoders, target, journalDir(), [this](RecordingSession::Event e, const std::string& m) {
                onUi([this, e, text = q(m)] { onSessionEvent(e, text); });
            });
        } catch (const std::exception& e) {
            problem = q(e.what());
        }
        onUi([this, session, problem] {
            if (!session) {
                setState(State::Idle);
                Q_EMIT message(2, tr("Recording could not start. %1").arg(problem));
                restartPreview();
                if (afterFinish_) std::exchange(afterFinish_, nullptr)();
                return;
            }
            session_ = session;
            session_->pipeline().setCamera(feed_);
            activeEncoder_ = q(session->plan().label());
            recordedSize_ = {session->outputSize().width, session->outputSize().height};
            if (previewWidget_) previewWidget_->setPictureSize(recordedSize_);
            setState(State::Recording);
            if (afterFinish_) stop();
        });
    });
}

void Controller::onSessionEvent(RecordingSession::Event event, const QString& text) {
    if (event == RecordingSession::Event::Warning) {
        Q_EMIT message(1, text);
        return;
    }
    Q_EMIT message(event == RecordingSession::Event::Failed ? 2 : 1, text);
    if (isActive()) stop();
    else if (state_ == State::Starting && !afterFinish_) afterFinish_ = [] {};  // stop as soon as the start completes
}

void Controller::togglePause() {
    if (!session_ || !isActive()) return;
    if (state_ == State::Recording) {
        session_->pause();
        setState(State::Paused);
    } else {
        session_->resume();
        setState(State::Recording);
    }
}

void Controller::stop() {
    if (!isActive()) return;
    if (previewWidget_) previewWidget_->setShowing(false, tr("Finishing the recording"));
    auto session = std::exchange(session_, nullptr);
    setState(State::Finishing);
    worker_.post([this, session = std::move(session)]() mutable {
        auto r = session->stop([this](double f) { onUi([this, f] { Q_EMIT conversionProgress(f); }); });
        session.reset();
        onUi([this, r] {
            const auto& t = r.totals;
            const auto path = q(r.file);
            if (!r.ok) Q_EMIT message(2, q(r.problem));
            else if (!r.problem.empty()) Q_EMIT message(1, q(r.problem));
            if (r.ok) {
                QString summary = tr("%1 · %2×%3 · %4 FPS · %5").arg(formatDuration(t.seconds)).arg(r.info.size.width).arg(r.info.size.height)
                                      .arg(r.info.fps, 0, 'f', r.info.fps == std::floor(r.info.fps) ? 0 : 2).arg(formatBytes(double(r.info.fileBytes)));
                if (t.droppedFrames) summary += tr(" · %1 dropped frames").arg(t.droppedFrames);
                Q_EMIT recordingFinished(path, r.info, summary, q(r.notice));
            }
            setState(State::Idle);
            if (afterFinish_) std::exchange(afterFinish_, nullptr)();
            restartPreview();
        });
    });
}

void Controller::shutdown(std::function<void()> done) {
    if (state_ == State::Countdown) toggleRecording();
    if (session_) session_->pipeline().setCamera(nullptr);
    feed_.reset();
    stopPreview();
    interfaceVisible_ = false;
    updateMonitors();
    if (state_ == State::Idle) {
        done();
        return;
    }
    afterFinish_ = std::move(done);
    if (isActive()) stop();
}

RecordingStats Controller::stats() const { return session_ ? session_->stats() : RecordingStats{}; }
double Controller::seconds() const { return session_ ? session_->seconds() : 0; }

void Controller::takeScreenshot() {
    if (state_ == State::Finishing || state_ == State::Starting) return;
    const auto dir = settings_.recording.outputDir;
    const auto file = uniquePath(dir / (timestampedName(settings_.recording.filePrefix) + L".png"));
    const auto done = [this](const std::filesystem::path& p, const std::string& error) {
        onUi([this, path = q(p), text = q(error)] {
            if (text.isEmpty()) Q_EMIT screenshotSaved(path);
            else Q_EMIT message(2, tr("The screenshot could not be saved. %1").arg(text));
        });
    };
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (!session_) openTargetWindow();
    if (session_) {
        session_->pipeline().requestScreenshot(file, done);
        return;
    }
    worker_.post([this, file, done, config = settings_.recording] {
        if (preview_) {
            preview_->requestScreenshot(file, done);
            return;
        }
        try {
            auto c = config;
            c.webcam.enabled = false;
            CapturePipeline once(c, openCaptureSource(c, 0), nullptr, {});
            if (!once.waitFirstFrame(2000)) throw Error("Windows delivered no picture");
            const HANDLE finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            once.requestScreenshot(file, [&](const auto& p, const std::string& e) {
                done(p, e);
                SetEvent(finished);
            });
            once.start(nullptr, nullptr, {});
            const bool ok = WaitForSingleObject(finished, 5000) == WAIT_OBJECT_0;
            once.stop();
            CloseHandle(finished);
            if (!ok) throw Error("The capture did not finish in time");
        } catch (const std::exception& e) {
            done(file, e.what());
        }
    });
}

// ---------------------------------------------------------------- encoders

void Controller::probeEncoders(bool force) {
    if (probing_) return;
    const auto cacheFile = AppSettings::dataDir() + QStringLiteral("/encoders.json");
    const auto key = hardwareKey();
    const auto read = [this](const QByteArray& json, const QString& expectedKey) {
        const auto root = QJsonDocument::fromJson(json).object();
        if (!expectedKey.isEmpty() && root[QStringLiteral("key")].toString() != expectedKey) return false;
        const auto list = root[QStringLiteral("encoders")].toArray();
        if (list.isEmpty()) return false;
        encoders_ = knownEncoders();
        for (const auto& v : list) {
            const auto o = v.toObject();
            for (auto& e : encoders_)
                if (q(e.name) == o[QStringLiteral("name")].toString()) {
                    e.available = o[QStringLiteral("available")].toBool();
                    e.detail = o[QStringLiteral("detail")].toString().toStdString();
                }
        }
        encodersKnown_ = true;
        Q_EMIT encodersChanged();
        return true;
    };
    QFile cache(cacheFile);
    if (!force && cache.open(QIODevice::ReadOnly) && read(cache.readAll(), key)) return;

    probing_ = true;
    encodersKnown_ = false;
    Q_EMIT encodersChanged();
    auto* process = new QProcess(this);
    connect(process, &QProcess::finished, this, [=, this](int, QProcess::ExitStatus) {
        probing_ = false;
        const auto output = process->readAllStandardOutput();
        process->deleteLater();
        if (read(output, {})) {
            QDir().mkpath(AppSettings::dataDir());
            auto root = QJsonDocument::fromJson(output).object();
            root[QStringLiteral("key")] = key;
            QFile f(cacheFile);
            if (f.open(QIODevice::WriteOnly)) f.write(QJsonDocument(root).toJson());
            return;
        }
        // A driver crashed inside the helper. CPU encoders need no driver.
        for (auto& e : encoders_) e.available = e.backend == EncoderBackend::Software;
        encodersKnown_ = true;
        Q_EMIT encodersChanged();
        Q_EMIT message(1, tr("The graphics driver failed the encoder test, so only CPU encoders are offered. Updating the driver usually helps."));
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart) return;
        probing_ = false;
        process->deleteLater();
        for (auto& x : encoders_) x.available = x.backend == EncoderBackend::Software;
        encodersKnown_ = true;
        Q_EMIT encodersChanged();
    });
    QTimer::singleShot(30000, process, [process] { process->kill(); });
    process->start(QCoreApplication::applicationFilePath(), {QStringLiteral("--probe-encoders")});
}

QString Controller::plannedEncoder() const {
    if (!encodersKnown_) return tr("Checking encoders…");
    const auto plans = candidatePlans(settings_.recording, encoders_);
    return plans.empty() ? QString() : q(plans.front().label());
}

// ---------------------------------------------------------------- files

void Controller::checkInterrupted() {
    worker_.post([this] {
        auto list = findInterrupted(journalDir());
        if (!list.empty()) onUi([this, list = std::move(list)] { Q_EMIT interruptedFound(list); });
    });
}

void Controller::recover(const std::vector<JournalEntry>& entries) {
    worker_.post([this, entries] {
        for (const auto& e : entries) {
            try {
                const auto file = recoverRecording(e);
                onUi([this, path = q(file)] {
                    Q_EMIT fileCreated(path);
                    Q_EMIT message(0, tr("Recovered %1").arg(QDir::toNativeSeparators(path)));
                });
            } catch (const std::exception& ex) {
                onUi([this, text = q(ex.what())] { Q_EMIT message(2, text); });
            }
        }
    });
}

void Controller::remuxFile(const QString& path, Container container) {
    if (state_ != State::Idle) return;
    setState(State::Finishing);
    worker_.post([this, path, container] {
        const std::filesystem::path source(path.toStdWString());
        auto wanted = source;
        const auto target = uniquePath(wanted.replace_extension(fileExtension(container)));
        QString problem;
        try {
            remux(source, target, [this](double f) {
                onUi([this, f] { Q_EMIT conversionProgress(f); });
                return true;
            });
            const auto check = verifyRecording(target);
            if (!check.ok) throw Error(check.problem);
        } catch (const std::exception& e) {
            problem = q(e.what());
        }
        onUi([this, problem, file = q(target)] {
            setState(State::Idle);
            if (afterFinish_) std::exchange(afterFinish_, nullptr)();
            if (!problem.isEmpty()) {
                Q_EMIT message(2, tr("The conversion failed. %1").arg(problem));
                return;
            }
            Q_EMIT fileCreated(file);
            Q_EMIT message(0, tr("Saved %1").arg(QDir::toNativeSeparators(file)));
        });
    });
}

void Controller::verifyFile(const QString& path) {
    worker_.post([this, path] {
        const auto r = verifyRecording(std::filesystem::path(path.toStdWString()));
        onUi([this, r, name = QFileInfo(path).fileName()] {
            if (r.ok) Q_EMIT message(0, tr("%1 passed the check: it opens, seeks, and its beginning and end decode correctly.").arg(name));
            else Q_EMIT message(2, tr("%1 is damaged. %2").arg(name, q(r.problem)));
        });
    });
}
