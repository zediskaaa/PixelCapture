#include "RecorderPage.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QProgressBar>
#include <QScrollArea>
#include <QVBoxLayout>

#include <cmath>

using namespace pc;
using theme::Glyph;

namespace {

QString w(const std::wstring& s) { return QString::fromStdWString(s); }

QWidget* column(std::initializer_list<QWidget*> children, int spacing = 10) {
    auto* box = new QWidget;
    auto* layout = new QVBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(spacing);
    for (auto* c : children) layout->addWidget(c);
    return box;
}

QFrame* separator() {
    auto* line = new QFrame;
    line->setFixedHeight(1);
    line->setStyleSheet(QStringLiteral("background: #2A2733;"));
    return line;
}

}  // namespace

RecorderPage::RecorderPage(Controller& controller, QWidget* parent) : QWidget(parent), controller_(controller), config_(controller.settings().recording) {
    setObjectName(QStringLiteral("page"));
    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* main = new QVBoxLayout;
    main->setContentsMargins(20, 16, 20, 16);
    main->setSpacing(12);
    banner_ = new Banner(this);
    preview_ = new PreviewWidget(this);
    controller_.setPreviewWidget(preview_);
    main->addWidget(buildSourceBar());
    main->addWidget(banner_);
    main->addWidget(preview_, 1);
    stats_ = buildStats();
    main->addWidget(stats_);
    main->addWidget(cameraBar_ = buildCameraBar());
    main->addWidget(buildTransport());
    root->addLayout(main, 1);
    root->addWidget(buildPanel());

    connect(&controller_, &Controller::stateChanged, this, &RecorderPage::updateState);
    connect(&controller_, &Controller::encodersChanged, this, &RecorderPage::updateSummary);
    connect(&controller_, &Controller::previewChanged, this, &RecorderPage::updateSummary);
    connect(&controller_, &Controller::levels, this, [this](float system, float mic) {
        meter_[0]->setPeak(system);
        meter_[1]->setPeak(mic);
    });
    connect(&controller_, &Controller::conversionProgress, this, [this](double f) {
        progress_->setVisible(controller_.state() == Controller::State::Finishing);
        progress_->setValue(int(f * 1000));
        summary_->setText(tr("Saving as %1 without re-encoding, %2 %").arg(w(fileExtension(config_.container)).mid(1).toUpper()).arg(int(f * 100)));
    });
    connect(preview_, &PreviewWidget::webcamDragged, this, [this](QPointF p) {
        // Centre the overlay under the pointer.
        const float size = config_.webcam.size, height = size * 0.6f;
        config_.webcam.x = std::clamp((float(p.x()) - size / 2) / (1 - size), 0.0f, 1.0f);
        config_.webcam.y = std::clamp((float(p.y()) - height / 2) / (1 - height), 0.0f, 1.0f);
        webcamCorner_->setCurrentIndex(webcamCorner_->count() - 1);
        controller_.applyLiveOptions();
        controller_.settings().touch();
    });
    connect(&selector_, &RegionSelector::selected, this, [this](const QString& display, const QRect& r) {
        controller_.settings().setSourceKind(SourceKind::Region);
        config_.target.displayName = display.toStdWString();
        config_.target.region = {r.x(), r.y(), r.width(), r.height()};
        Q_EMIT selectingRegion(false);
        fillSources();
        changed(true);
    });
    connect(&selector_, &RegionSelector::cancelled, this, [this] {
        if (config_.target.region.empty() && config_.target.kind == SourceKind::Region) controller_.settings().setSourceKind(SourceKind::Display);
        Q_EMIT selectingRegion(false);
        fillSources();
    });
    statsTimer_.setInterval(500);
    connect(&statsTimer_, &QTimer::timeout, this, &RecorderPage::updateStats);
    fillAudioDevices();
    fillWebcams();
    loadSettings();
    fillSources();
    if (config_.target.kind == SourceKind::Webcam) overlaySection_->expand();
    updateState();
}

void RecorderPage::showMessage(Banner::Level level, const QString& text, const QString& action, std::function<void()> onAction) {
    banner_->present(level, text, action, std::move(onAction));
}

void RecorderPage::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (controller_.state() == Controller::State::Idle) {
        fillSources();
        fillAudioDevices();
        fillWebcams();
        loadSettings();
    }
}

// ---------------------------------------------------------------- source

QWidget* RecorderPage::buildSourceBar() {
    auto* bar = new QWidget(this);
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    auto* segments = new QFrame(bar);
    segments->setObjectName(QStringLiteral("segments"));
    auto* inner = new QHBoxLayout(segments);
    inner->setContentsMargins(3, 3, 3, 3);
    inner->setSpacing(2);
    auto* group = new QButtonGroup(this);
    const QString names[] = {tr("Display"), tr("Window"), tr("Region"), tr("Webcam")};
    const Glyph glyphs[] = {Glyph::Display, Glyph::Window, Glyph::Region, Glyph::Webcam};
    for (int i = 0; i < 4; ++i) {
        kind_[i] = new QPushButton(theme::icon(glyphs[i]), QLatin1Char(' ') + names[i], segments);
        kind_[i]->setObjectName(QStringLiteral("segment"));
        kind_[i]->setCheckable(true);
        kind_[i]->setIconSize({14, 14});
        group->addButton(kind_[i], i);
        inner->addWidget(kind_[i]);
    }
    layout->addWidget(segments);
    source_ = new CalmComboBox(bar);
    source_->setAccessibleName(tr("Recording source"));
    source_->setMinimumContentsLength(20);
    layout->addWidget(source_, 1);
    selectRegion_ = new QPushButton(tr("Select region"), bar);
    layout->addWidget(selectRegion_);
    refreshSources_ = makeButton(Glyph::Refresh, tr("Refresh the list"), "flat", 14, bar);
    layout->addWidget(refreshSources_);

    const auto beginRegion = [this] {
        Q_EMIT selectingRegion(true);
        // Leave the main window time to disappear from the desktop.
        QTimer::singleShot(180, this, [this] { selector_.begin(); });
    };
    connect(group, &QButtonGroup::idClicked, this, [this, beginRegion](int id) {
        controller_.settings().setSourceKind(SourceKind(id));
        if (SourceKind(id) == SourceKind::Region && config_.target.region.empty()) {
            beginRegion();
            return;
        }
        fillSources();
        controller_.openTargetWindow();
        if (SourceKind(id) == SourceKind::Webcam) overlaySection_->expand();  // clarity and brightness
        changed(true);
    });
    connect(selectRegion_, &QPushButton::clicked, this, beginRegion);
    connect(refreshSources_, &QToolButton::clicked, this, [this] { fillSources(); });
    connect(source_, &QComboBox::activated, this, [this](int) {
        if (config_.target.kind == SourceKind::Window) {
            config_.target.window = reinterpret_cast<HWND>(source_->currentData().toULongLong());
            controller_.openTargetWindow();
        } else if (config_.target.kind == SourceKind::Webcam) {
            config_.webcam.deviceId = source_->currentData().toString().toStdWString();
            webcam_->setCurrentIndex(std::max(webcam_->findData(source_->currentData()), 0));
        } else {
            const auto name = source_->currentData().toString().toStdWString();
            if (config_.target.kind == SourceKind::Region && name != config_.target.displayName) config_.target.region.x = config_.target.region.y = 0;
            config_.target.displayName = name;
        }
        changed(true);
    });
    return bar;
}

void RecorderPage::fillSources() {
    const auto kind = config_.target.kind;
    kind_[int(kind)]->setChecked(true);
    selectRegion_->setVisible(kind == SourceKind::Region);
    source_->clear();
    if (kind == SourceKind::Window) {
        const auto windows = listWindows();
        for (const auto& x : windows) {
            auto text = w(x.title);
            if (text.size() > 70) text = text.left(69) + QChar(0x2026);
            if (x.isProtected) text += tr("  (blocks capture)");
            source_->addItem(theme::icon(Glyph::Window, theme::kMuted), text, QVariant::fromValue(qulonglong(reinterpret_cast<uintptr_t>(x.handle))));
        }
        int index = source_->findData(QVariant::fromValue(qulonglong(reinterpret_cast<uintptr_t>(config_.target.window))));
        if (index < 0 && !windows.empty()) {
            const auto open = std::find_if(windows.begin(), windows.end(), [](const WindowInfo& x) { return !x.size.empty(); });
            index = open == windows.end() ? 0 : int(open - windows.begin());
            config_.target.window = windows[size_t(index)].handle;
            if (isVisible()) controller_.restartPreview();
        }
        source_->setCurrentIndex(index);
    } else if (kind == SourceKind::Webcam) {
        fillWebcams();
        for (int i = 0; i < webcam_->count(); ++i) source_->addItem(theme::icon(Glyph::Webcam, theme::kMuted), webcam_->itemText(i), webcam_->itemData(i));
        source_->setCurrentIndex(webcam_->currentIndex());
    } else {
        int n = 1, current = 0;
        for (const auto& d : listDisplays()) {
            const QString label = d.label.empty() ? tr("Display %1").arg(n) : w(d.label);
            source_->addItem(theme::icon(Glyph::Display, theme::kMuted),
                             tr("%1  ·  %2 × %3  ·  %4 Hz%5").arg(label).arg(d.rect.width).arg(d.rect.height).arg(int(std::lround(d.refreshHz)))
                                 .arg(d.hdr ? tr("  ·  HDR") : QString()), w(d.name));
            if (d.name == config_.target.displayName) current = source_->count() - 1;
            ++n;
        }
        source_->setCurrentIndex(current);
        if (source_->count()) config_.target.displayName = source_->currentData().toString().toStdWString();
    }
    showWebcamRows();
    showFps();  // the webcam has its own
    updateSummary();
}

// ---------------------------------------------------------------- transport and statistics

QWidget* RecorderPage::buildTransport() {
    auto* bar = new QWidget(this);
    auto* outer = new QVBoxLayout(bar);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(6);
    progress_ = new QProgressBar(bar);
    progress_->setRange(0, 1000);
    progress_->setTextVisible(false);
    progress_->hide();
    outer->addWidget(progress_);
    auto* layout = new QHBoxLayout;
    layout->setSpacing(12);
    outer->addLayout(layout);
    record_ = new RecordButton(bar);
    pause_ = makeButton(Glyph::Pause, tr("Pause"), "round", 15, bar);
    screenshot_ = makeButton(Glyph::Camera, tr("Take screenshot"), "round", 16, bar);
    layout->addWidget(record_);
    layout->addWidget(pause_);
    layout->addWidget(screenshot_);
    camera_ = makeButton(Glyph::Webcam, tr("Turn on virtual camera"), "round", 16, bar);
    layout->addWidget(camera_);
    connect(camera_, &QToolButton::clicked, this, [this] { controller_.setCameraOn(!controller_.cameraOn()); });

    auto* text = new QVBoxLayout;
    text->setSpacing(0);
    clock_ = makeLabel(QStringLiteral("00:00:00"), "clock", bar);
    summary_ = makeLabel({}, "muted", bar);
    summary_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    keysHint_ = makeLabel({}, "muted", bar);
    keysHint_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    keysHint_->setContentsMargins(0, 0, 0, 3);
    auto* clockRow = new QHBoxLayout;
    clockRow->setSpacing(12);
    clockRow->addWidget(clock_);
    clockRow->addWidget(keysHint_, 1, Qt::AlignBottom);
    text->addLayout(clockRow);
    text->addWidget(summary_);
    layout->addSpacing(4);
    layout->addLayout(text, 1);

    auto* meters = new QGridLayout;
    meters->setHorizontalSpacing(8);
    meters->setVerticalSpacing(2);
    const QString names[] = {tr("System audio level"), tr("Microphone level")};
    for (int i = 0; i < 2; ++i) {
        mute_[i] = makeButton(i ? Glyph::Microphone : Glyph::Speaker, {}, "flat", 14, bar);
        meter_[i] = new LevelMeter(bar);
        volume_[i] = new VolumeControl(controller_, AudioKind(i), 130, bar);
        meter_[i]->setFixedWidth(130);
        meter_[i]->setAccessibleName(names[i]);
        auto* stack = new QVBoxLayout;
        stack->setSpacing(1);
        stack->addWidget(volume_[i]);
        stack->addWidget(meter_[i]);
        meters->addWidget(mute_[i], i, 0);
        meters->addLayout(stack, i, 1, Qt::AlignVCenter);
        notRecorded_[i] = makeLabel(tr("Not recorded"), "muted", bar);
        notRecorded_[i]->setFixedWidth(180);
        meters->addWidget(notRecorded_[i], i, 1, Qt::AlignVCenter);
        connect(mute_[i], &QToolButton::clicked, this, [this, i] {
            Switch* on = i ? micOn_ : systemOn_;
            if (on->isChecked()) controller_.toggleMute(AudioKind(i));
            else on->setChecked(true);
        });
    }
    layout->addLayout(meters);
    connect(record_, &QAbstractButton::clicked, &controller_, &Controller::toggleRecording);
    connect(pause_, &QToolButton::clicked, &controller_, &Controller::togglePause);
    connect(screenshot_, &QToolButton::clicked, this, &RecorderPage::screenshotRequested);
    return bar;
}

// Says that the screen is being shared with other programs, for as long as it is.
QWidget* RecorderPage::buildCameraBar() {
    auto* bar = new QFrame(this);
    bar->setObjectName(QStringLiteral("cameraBar"));
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(12, 6, 6, 6);
    layout->setSpacing(10);
    cameraDot_ = new QLabel(bar);
    cameraDot_->setFixedSize(8, 8);
    layout->addWidget(cameraDot_);
    cameraText_ = new QLabel(bar);
    cameraText_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(cameraText_, 1);
    auto* off = new QPushButton(tr("Turn off"), bar);
    layout->addWidget(off);
    connect(off, &QPushButton::clicked, this, [this] { controller_.setCameraOn(false); });
    cameraTimer_.setInterval(500);
    connect(&cameraTimer_, &QTimer::timeout, this, &RecorderPage::updateCamera);
    connect(&controller_, &Controller::cameraChanged, this, &RecorderPage::updateCamera);
    bar->hide();
    return bar;
}

void RecorderPage::updateCamera() {
    const bool on = controller_.cameraOn(), used = controller_.cameraInUse();
    on ? cameraTimer_.start() : cameraTimer_.stop();
    cameraBar_->setVisible(on);
    camera_->setIcon(theme::icon(Glyph::Webcam, on ? theme::kAccent : theme::kText));
    const auto tip = on ? tr("Turn off virtual camera") : tr("Turn on virtual camera");
    camera_->setToolTip(tip);
    camera_->setAccessibleName(tip);
    if (!on) return;
    cameraDot_->setStyleSheet(QStringLiteral("border-radius: 4px; background: %1;").arg((used ? theme::kGood : theme::kMuted).name()));
    cameraText_->setText(used ? tr("Virtual camera is on and in use by another program")
                              : tr("Virtual camera is on. Choose “PixelCapture Virtual Camera” in your browser or app."));
}

QWidget* RecorderPage::buildStats() {
    auto* box = new QWidget(this);
    auto* grid = new QGridLayout(box);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(18);
    grid->setVerticalSpacing(6);
    const QString names[] = {tr("Captured"), tr("Encoded"), tr("Dropped"), tr("Bitrate"), tr("File size"),
                             tr("CPU"), tr("GPU"), tr("Memory"), tr("Disk free"), tr("Encoder")};
    const QString tips[] = {tr("New pictures the screen delivered per second. A still screen delivers none."), tr("Pictures the encoder finished per second"),
                            tr("Frames missing from the file because this computer could not keep up"), tr("Video data written during the last second"),
                            tr("Current size of the recording"), tr("Processor time used by PixelCapture, relative to all cores"),
                            tr("Busiest graphics engine used by PixelCapture"), tr("Private memory of PixelCapture"), tr("Free space on the output drive"),
                            tr("Encoder, colour format and quality setting in use")};
    for (int i = 0; i < 10; ++i) {
        auto* cell = new QWidget(box);
        auto* v = new QVBoxLayout(cell);
        v->setContentsMargins(0, 0, 0, 0);
        v->setSpacing(0);
        v->addWidget(makeLabel(names[i], "statName", cell));
        stat_[i] = makeLabel({}, "statValue", cell);
        stat_[i]->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        v->addWidget(stat_[i]);
        cell->setToolTip(tips[i]);
        grid->addWidget(cell, i / 5, i % 5);
        grid->setColumnStretch(i % 5, 1);
    }
    box->hide();
    return box;
}

void RecorderPage::updateStats() {
    clock_->setText(formatDuration(controller_.seconds()));
    const auto s = controller_.stats();
    const auto percent = [this](double v) { return v < 0 ? tr("n/a") : QStringLiteral("%1 %").arg(v, 0, 'f', v < 10 ? 1 : 0); };
    const QString values[] = {
        tr("%1 FPS").arg(s.capturedFps, 0, 'f', 1), tr("%1 FPS").arg(s.encodedFps, 0, 'f', 1), QString::number(s.droppedFrames),
        s.bitrateMbps < 1 ? tr("%1 kbit/s").arg(s.bitrateMbps * 1000, 0, 'f', 0) : tr("%1 Mbit/s").arg(s.bitrateMbps, 0, 'f', 1), formatBytes(double(s.fileBytes)), percent(s.system.cpuPercent), percent(s.system.gpuPercent),
        formatBytes(double(s.system.privateBytes)), formatBytes(double(s.diskFree)), controller_.activeEncoder().section(QStringLiteral(" ·"), 0, 0)};
    for (int i = 0; i < 10; ++i) stat_[i]->setText(values[i]);
    stat_[9]->setToolTip(controller_.activeEncoder());
    stat_[2]->setStyleSheet(s.droppedFrames ? QStringLiteral("color: #E8B04A;") : QString());
}

// ---------------------------------------------------------------- settings panel

QWidget* RecorderPage::buildPanel() {
    auto* panel = new QFrame(this);
    panel->setObjectName(QStringLiteral("panel"));
    panel->setFixedWidth(316);
    auto* outer = new QVBoxLayout(panel);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(panel);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    panelContent_ = new QWidget;
    auto* layout = new QVBoxLayout(panelContent_);
    layout->setContentsMargins(18, 14, 14, 18);
    layout->setSpacing(10);
    layout->addWidget(new CollapsibleSection(tr("Video"), buildVideoGroup(), true));
    layout->addWidget(separator());
    layout->addWidget(new CollapsibleSection(tr("Audio"), buildAudioGroup(), true));
    layout->addWidget(separator());
    layout->addWidget(overlaySection_ = new CollapsibleSection(tr("Pointer and webcam"), buildOverlayGroup(), false));
    layout->addWidget(separator());
    layout->addWidget(new CollapsibleSection(tr("Advanced"), buildAdvancedGroup(), false));
    layout->addStretch(1);
    scroll->setWidget(panelContent_);
    outer->addWidget(scroll);
    return panel;
}

QWidget* RecorderPage::buildVideoGroup() {
    preset_ = new CalmComboBox;
    for (size_t i = 0; i < presets().size(); ++i) preset_->addChoice(tr(presets()[i].name), int(i));
    preset_->addChoice(tr("Custom"), -1);
    presetHint_ = makeLabel({}, "muted");
    presetHint_->setWordWrap(true);

    size_ = new CalmComboBox;
    size_->addChoice(tr("Native"), QSize(0, 0));
    size_->addChoice(QStringLiteral("720p"), QSize(1280, 720));
    size_->addChoice(QStringLiteral("1080p"), QSize(1920, 1080));
    size_->addChoice(QStringLiteral("1440p"), QSize(2560, 1440));
    size_->addChoice(QStringLiteral("4K"), QSize(3840, 2160));
    size_->addChoice(tr("Custom"), QSize(-1, -1));
    customWidth_ = new QSpinBox;
    customHeight_ = new QSpinBox;
    for (auto* s : {customWidth_, customHeight_}) {
        s->setRange(128, 7680);
        s->setKeyboardTracking(false);
        s->setAccessibleName(s == customWidth_ ? tr("Width") : tr("Height"));
    }
    customSize_ = new QWidget;
    auto* sizeLayout = new QHBoxLayout(customSize_);
    sizeLayout->setContentsMargins(0, 0, 0, 0);
    sizeLayout->addWidget(customWidth_, 1);
    sizeLayout->addWidget(makeLabel(QStringLiteral("×"), "muted"));
    sizeLayout->addWidget(customHeight_, 1);

    fps_ = new CalmComboBox;
    for (const int f : {24, 30, 60, 90, 120, 144, 165, 240}) fps_->addChoice(tr("%1 FPS").arg(f), f);
    fps_->addChoice(tr("Custom"), -1);
    customFps_ = new QSpinBox;
    customFps_->setRange(1, 240);
    customFps_->setSuffix(tr(" FPS"));
    customFps_->setKeyboardTracking(false);
    customFpsRow_ = makeRow(tr("Custom rate"), customFps_);

    quality_ = new CalmComboBox;
    for (int i = 0; i < 5; ++i) quality_->addChoice(tr(displayName(Quality(i))), i);

    connect(preset_, &QComboBox::activated, this, [this] {
        const int i = preset_->currentData().toInt();
        if (i < 0) return;
        applyPreset(config_, presets()[size_t(i)]);
        loadSettings();
        changed(true);
    });
    connect(size_, &QComboBox::activated, this, [this] {
        const auto s = size_->currentData().toSize();
        const bool custom = s.width() < 0;
        customSize_->setVisible(custom);
        config_.exactOutputSize = custom;
        config_.outputSize = custom ? Size{customWidth_->value(), customHeight_->value()} : Size{s.width(), s.height()};
        changed(true);
    });
    for (auto* s : {customWidth_, customHeight_})
        connect(s, &QSpinBox::valueChanged, this, [this] {
            if (loading_) return;
            config_.outputSize = {customWidth_->value(), customHeight_->value()};
            changed(true);
        });
    connect(fps_, &QComboBox::activated, this, [this] {
        const int f = fps_->currentData().toInt();
        customFpsRow_->setVisible(f < 0);
        config_.fps = f < 0 ? customFps_->value() : f;
        changed(false);
    });
    connect(customFps_, &QSpinBox::valueChanged, this, [this](int f) {
        if (loading_) return;
        config_.fps = f;
        changed(false);
    });
    connect(quality_, &QComboBox::activated, this, [this] {
        config_.quality = Quality(quality_->currentData().toInt());
        changed(false);
    });
    advice_ = makeLabel({}, "muted");
    advice_->setWordWrap(true);
    advice_->setStyleSheet(QStringLiteral("color: #E8B04A;"));
    return column({makeRow(tr("Preset"), preset_), presetHint_, makeRow(tr("Resolution"), size_), customSize_, makeRow(tr("Frame rate"), fps_), customFpsRow_,
                   makeRow(tr("Quality"), quality_), advice_});
}

QWidget* RecorderPage::buildAudioGroup() {
    systemOn_ = new Switch;
    systemDevice_ = new CalmComboBox;
    systemRows_ = column({makeRow(tr("Output"), systemDevice_)});
    micOn_ = new Switch;
    micDevice_ = new CalmComboBox;
    noise_ = new Switch;
    micRows_ = column({makeRow(tr("Input"), micDevice_), makeRow(tr("Noise reduction"), noise_)});

    const auto toggle = [this](Switch* s, AudioInputConfig& input, QWidget* rows) {
        connect(s, &Switch::toggled, this, [this, &input, rows](bool on) {
            rows->setVisible(on);
            if (loading_) return;
            input.enabled = on;
            changed(false);
            updateState();
        });
    };
    toggle(systemOn_, config_.audio.system, systemRows_);
    toggle(micOn_, config_.audio.microphone, micRows_);
    connect(systemDevice_, &QComboBox::activated, this, [this] {
        config_.audio.system.deviceId = systemDevice_->currentData().toString().toStdWString();
        changed(false);
    });
    connect(micDevice_, &QComboBox::activated, this, [this] {
        config_.audio.microphone.deviceId = micDevice_->currentData().toString().toStdWString();
        changed(false);
    });
    connect(noise_, &Switch::toggled, this, [this](bool on) {
        if (loading_) return;
        config_.audio.noiseReduction = on;
        changed(false);
    });
    return column({makeRow(tr("System audio"), systemOn_), systemRows_, makeRow(tr("Microphone"), micOn_), micRows_});
}

QWidget* RecorderPage::buildOverlayGroup() {
    cursor_ = new Switch;
    highlight_ = new Switch;
    clicks_ = new Switch;
    webcamOn_ = new Switch;
    webcam_ = new CalmComboBox;
    webcamCorner_ = new CalmComboBox;
    webcamCorner_->addChoice(tr("Bottom right"), QPointF(0.98, 0.98));
    webcamCorner_->addChoice(tr("Bottom left"), QPointF(0.02, 0.98));
    webcamCorner_->addChoice(tr("Top right"), QPointF(0.98, 0.02));
    webcamCorner_->addChoice(tr("Top left"), QPointF(0.02, 0.02));
    webcamCorner_->addChoice(tr("Custom"), QPointF(-1, -1));
    webcamCorner_->setToolTip(tr("Drag inside the preview to place the webcam freely"));
    webcamSize_ = new QSlider(Qt::Horizontal);
    webcamSize_->setRange(8, 60);
    webcamRows_ = column({makeRow(tr("Camera"), webcam_), makeRow(tr("Position"), webcamCorner_), makeRow(tr("Size"), webcamSize_)});
    webcamClarity_ = new QSlider(Qt::Horizontal);
    webcamClarity_->setRange(0, 100);
    webcamClarity_->setToolTip(tr("Removes grain and makes edges crisper. 0 shows the picture as the camera delivers it."));
    webcamBrightness_ = new QSlider(Qt::Horizontal);
    webcamBrightness_->setRange(-100, 100);
    webcamBrightness_->setToolTip(tr("The middle leaves the brightness as it is"));
    webcamLook_ = column({makeRow(tr("Clarity"), webcamClarity_), makeRow(tr("Brightness"), webcamBrightness_)});

    const auto bind = [this](Switch* s, bool& value, bool reopen) {
        connect(s, &Switch::toggled, this, [this, &value, reopen](bool on) {
            if (loading_) return;
            value = on;
            controller_.applyLiveOptions();
            changed(reopen);
        });
    };
    // Graphics Capture draws the pointer itself, so that setting only applies when capture restarts.
    bind(cursor_, config_.captureCursor, true);
    bind(highlight_, config_.highlightCursor, false);
    bind(clicks_, config_.showClicks, false);
    bind(webcamOn_, config_.webcam.enabled, true);
    connect(webcamOn_, &Switch::toggled, this, &RecorderPage::showWebcamRows);
    connect(webcam_, &QComboBox::activated, this, [this] {
        config_.webcam.deviceId = webcam_->currentData().toString().toStdWString();
        changed(true);
    });
    connect(webcamCorner_, &QComboBox::activated, this, [this] {
        const auto p = webcamCorner_->currentData().toPointF();
        if (p.x() < 0) return;
        config_.webcam.x = float(p.x());
        config_.webcam.y = float(p.y());
        controller_.applyLiveOptions();
        changed(false);
    });
    connect(webcamSize_, &QSlider::valueChanged, this, [this](int v) {
        if (loading_) return;
        config_.webcam.size = float(v) / 100;
        controller_.applyLiveOptions();
        controller_.settings().touch();
    });
    for (auto [slider, value] : {std::pair{webcamClarity_, &config_.webcam.clarity}, std::pair{webcamBrightness_, &config_.webcam.brightness}})
        connect(slider, &QSlider::valueChanged, this, [this, value](int v) {
            if (loading_) return;
            *value = float(v) / 100;
            controller_.applyLiveOptions();
            controller_.settings().touch();
        });
    pointerRows_ = column({makeRow(tr("Show pointer"), cursor_), makeRow(tr("Highlight pointer"), highlight_), makeRow(tr("Show clicks"), clicks_)});
    webcamSwitch_ = makeRow(tr("Webcam"), webcamOn_);
    return column({pointerRows_, webcamSwitch_, webcamRows_, webcamLook_});
}

QWidget* RecorderPage::buildAdvancedGroup() {
    const auto combo = [this](std::initializer_list<std::pair<QString, int>> items, auto apply, bool reopen) {
        auto* c = new CalmComboBox;
        for (const auto& [text, value] : items) c->addChoice(text, value);
        connect(c, &QComboBox::activated, this, [this, c, apply, reopen] {
            apply(c->currentData().toInt());
            changed(reopen);
        });
        return c;
    };
    codec_ = combo({{tr("H.264"), 0}, {tr("HEVC (H.265)"), 1}, {tr("AV1"), 2}, {tr("FFV1 (lossless)"), 3}}, [this](int v) { config_.codec = VideoCodec(v); }, false);
    encoder_ = combo({{tr("Automatic"), 0}, {tr("NVIDIA NVENC"), 1}, {tr("AMD AMF"), 2}, {tr("Intel Quick Sync"), 3}, {tr("CPU"), 4}},
                     [this](int v) { config_.backend = EncoderBackend(v); }, false);
    chroma_ = combo({{tr("4:2:0, standard"), 0}, {tr("4:4:4, full detail"), 1}, {tr("RGB, full detail"), 2}}, [this](int v) { config_.chroma = ChromaMode(v); }, false);
    container_ = combo({{tr("MP4"), int(Container::Mp4)}, {tr("MKV"), int(Container::Mkv)}, {tr("MOV"), int(Container::Mov)}}, [this](int v) { config_.container = Container(v); }, false);
    container_->setToolTip(tr("Recording always writes a crash-safe MKV first. MP4 and MOV are created from it without re-encoding."));
    method_ = combo({{tr("Automatic"), 0}, {tr("Windows Graphics Capture"), 1}, {tr("Desktop Duplication"), 2}}, [this](int v) { config_.method = CaptureMethod(v); }, true);
    audioCodec_ = combo({{tr("AAC"), 0}, {tr("FLAC (lossless)"), 1}, {tr("PCM (uncompressed)"), 2}}, [this](int v) { config_.audio.codec = AudioCodec(v); }, false);
    tracks_ = combo({{tr("One mixed track"), 0}, {tr("Separate tracks"), 1}, {tr("Mixed and separate"), 2}}, [this](int v) { config_.audio.layout = TrackLayout(v); }, false);
    rate_ = combo({{tr("44.1 kHz"), 44100}, {tr("48 kHz"), 48000}, {tr("96 kHz"), 96000}}, [this](int v) { config_.audio.sampleRate = v; }, false);
    bitrate_ = combo({{tr("128 kbit/s"), 128}, {tr("192 kbit/s"), 192}, {tr("256 kbit/s"), 256}, {tr("320 kbit/s"), 320}}, [this](int v) { config_.audio.bitrateKbps = v; }, false);
    conflict_ = makeLabel({}, "muted");
    conflict_->setWordWrap(true);
    conflict_->setStyleSheet(QStringLiteral("color: #E8B04A;"));
    return column({conflict_, makeRow(tr("File format"), container_), makeRow(tr("Codec"), codec_), makeRow(tr("Encoder"), encoder_), makeRow(tr("Colour"), chroma_),
                   makeRow(tr("Capture"), method_), makeRow(tr("Audio codec"), audioCodec_), makeRow(tr("Audio bitrate"), bitrate_), makeRow(tr("Sample rate"), rate_),
                   makeRow(tr("Audio tracks"), tracks_)});
}

void RecorderPage::fillAudioDevices() {
    for (const auto& [box, kind, id] : {std::tuple{systemDevice_, AudioKind::System, &config_.audio.system.deviceId},
                                        std::tuple{micDevice_, AudioKind::Microphone, &config_.audio.microphone.deviceId}}) {
        box->clear();
        box->addItem(tr("Windows default"), QString());
        for (const auto& d : listAudioDevices(kind)) box->addItem(w(d.name), w(d.id));
        const int i = box->findData(w(*id));
        // A disconnected device stays selected and is named as such, instead of silently switching.
        if (i < 0) box->addItem(tr("Disconnected device"), w(*id));
        box->select(w(*id));
    }
}

// With the webcam as the source there is no pointer and nothing to place it on.
void RecorderPage::showWebcamRows() {
    const bool whole = config_.target.kind == SourceKind::Webcam, overlay = !whole && config_.webcam.enabled;
    pointerRows_->setVisible(!whole);
    webcamSwitch_->setVisible(!whole);
    webcamRows_->setVisible(overlay);
    webcamLook_->setVisible(whole || overlay);
    preview_->setWebcamPlacement(overlay);
}

void RecorderPage::fillWebcams() {
    webcam_->clear();
    const auto cameras = listWebcams();
    for (const auto& c : cameras) webcam_->addItem(w(c.name), w(c.id));
    if (cameras.empty()) webcam_->addItem(tr("No camera found"), QString());
    const int i = webcam_->findData(w(config_.webcam.deviceId));
    webcam_->setCurrentIndex(std::max(i, 0));
}

void RecorderPage::showFps() {
    const bool was = std::exchange(loading_, true);
    const int index = fps_->findData(config_.fps);
    if (index >= 0) fps_->setCurrentIndex(index);
    else fps_->select(-1);
    customFpsRow_->setVisible(index < 0);
    customFps_->setValue(config_.fps);
    loading_ = was;
}

void RecorderPage::loadSettings() {
    loading_ = true;
    const auto& c = config_;
    const QSize s(c.outputSize.width, c.outputSize.height);
    const int sizeIndex = c.exactOutputSize ? -1 : size_->findData(s);
    if (sizeIndex >= 0) size_->setCurrentIndex(sizeIndex);
    else size_->select(QSize(-1, -1));
    customSize_->setVisible(sizeIndex < 0);
    customWidth_->setValue(s.width() > 0 ? s.width() : 1920);
    customHeight_->setValue(s.height() > 0 ? s.height() : 1080);
    showFps();
    quality_->select(int(c.quality));
    systemOn_->setChecked(c.audio.system.enabled);
    systemRows_->setVisible(c.audio.system.enabled);
    micOn_->setChecked(c.audio.microphone.enabled);
    micRows_->setVisible(c.audio.microphone.enabled);
    noise_->setChecked(c.audio.noiseReduction);
    cursor_->setChecked(c.captureCursor);
    highlight_->setChecked(c.highlightCursor);
    clicks_->setChecked(c.showClicks);
    webcamOn_->setChecked(c.webcam.enabled);
    showWebcamRows();
    webcamClarity_->setValue(int(std::lround(c.webcam.clarity * 100)));
    webcamBrightness_->setValue(int(std::lround(c.webcam.brightness * 100)));
    webcamSize_->setValue(int(std::lround(c.webcam.size * 100)));
    int corner = webcamCorner_->count() - 1;
    for (int i = 0; i < corner; ++i) {
        const auto p = webcamCorner_->itemData(i).toPointF();
        if (std::abs(p.x() - c.webcam.x) < 0.005 && std::abs(p.y() - c.webcam.y) < 0.005) corner = i;
    }
    webcamCorner_->setCurrentIndex(corner);
    codec_->select(int(c.codec));
    encoder_->select(int(c.backend));
    chroma_->select(int(c.chroma));
    container_->select(int(c.container));
    method_->select(int(c.method));
    audioCodec_->select(int(c.audio.codec));
    tracks_->select(int(c.audio.layout));
    rate_->select(c.audio.sampleRate);
    bitrate_->select(c.audio.bitrateKbps);
    loading_ = false;
    updateSummary();
}

void RecorderPage::changed(bool preview) {
    if (loading_) return;
    controller_.settings().touch();
    updateSummary();
    if (preview) controller_.restartPreview();
}

void RecorderPage::updateSummary() {
    if (controller_.state() != Controller::State::Idle) return;
    const int preset = matchingPreset(config_);
    preset_->select(preset);
    presetHint_->setText(preset >= 0 ? tr(presets()[size_t(preset)].description) : QString());
    presetHint_->setVisible(preset >= 0);

    QStringList problems;
    const auto container = containerProblem(config_.container, config_.codec, config_.quality, config_.audio.codec);
    if (!container.empty()) problems << QString::fromStdString(container);
    const auto encoder = controller_.plannedEncoder();
    if (encoder.isEmpty())
        problems << tr("This computer has no working encoder for the chosen codec, encoder and colour. Choose Automatic, or another codec.");
    conflict_->setText(problems.join(QLatin1Char('\n')));
    conflict_->setVisible(!problems.isEmpty());

    Size source;
    const bool minimised = config_.target.kind == SourceKind::Window && IsIconic(config_.target.window);
    if (config_.target.kind == SourceKind::Window) {
        const auto r = windowFrame(config_.target.window);
        if (!minimised) source = {r.width, r.height};
    } else if (config_.target.kind == SourceKind::Webcam) {
        // Known once the camera runs.
    } else if (const auto d = findDisplay(config_.target.displayName)) {
        const auto r = captureCrop(config_, {d->rect.width, d->rect.height});
        source = {r.width, r.height};
    }
    QStringList advice;
    if (!source.empty()) {
        const auto size = resolveOutputSize(source, config_);
        if (size.width > source.width + 1) advice << tr("This resolution is larger than the source. It adds no detail and needs more performance. Native is the best choice.");
        else if (size.width < source.width - 1) advice << tr("This resolution is smaller than the source, so small text loses detail. Native is the sharpest choice.");
    }
    const bool camera = config_.target.kind == SourceKind::Webcam;
    if (const auto d = findDisplay(config_.target.displayName); !camera && d && d->refreshHz > 1 && config_.fps > d->refreshHz + 1)
        advice << tr("The display shows %1 pictures per second. A higher frame rate only repeats them.").arg(std::lround(d->refreshHz));
    advice_->setText(advice.join(QLatin1Char('\n')));
    advice_->setVisible(!advice.isEmpty());
    if (!problems.isEmpty()) {
        summary_->setText(problems.first());
        summary_->setToolTip(problems.join(QLatin1Char('\n')));
        return;
    }
    auto out = source.empty() ? Size{} : resolveOutputSize(source, config_);
    if (camera) out = {preview_->pictureSize().width(), preview_->pictureSize().height()};
    const auto text = (minimised ? tr("Minimised") : camera && out.empty() ? tr("Webcam") : tr("%1 × %2").arg(out.width).arg(out.height)) + tr("  ·  %1 FPS  ·  %2").arg(config_.fps);
    summary_->setText(text.arg(encoder.section(QStringLiteral(" ·"), 0, 0)));
    summary_->setToolTip(text.arg(encoder));
}

void RecorderPage::setShortcuts(const Shortcuts& s) {
    keys_ = s;
    updateState();
}

void RecorderPage::updateState() {
    using State = Controller::State;
    const auto s = controller_.state();
    const bool active = controller_.isActive(), idle = s == State::Idle;
    record_->setRecording(active || s == State::Countdown);
    record_->setEnabled(s != State::Starting && s != State::Finishing);
    pause_->setEnabled(active);
    pause_->setIcon(theme::icon(s == State::Paused ? Glyph::Play : Glyph::Pause));
    pause_->setAccessibleName(s == State::Paused ? tr("Resume") : tr("Pause"));
    pause_->setToolTip(Shortcuts::tip(pause_->accessibleName(), keys_.pause));
    record_->setToolTip(Shortcuts::tip(active ? tr("Stop recording") : tr("Start recording"), keys_.record));
    screenshot_->setToolTip(Shortcuts::tip(tr("Take screenshot"), keys_.screenshot));
    keysHint_->setText(keys_.record.isEmpty() || !(idle || active) ? QString() : (active ? tr("%1 to stop") : tr("%1 to record")).arg(keys_.record));
    screenshot_->setEnabled(idle || active);
    // Encoder and source settings are fixed once a file has been started; volume is not.
    for (QWidget* x : std::initializer_list<QWidget*>{preset_, size_, customSize_, fps_, customFps_, quality_, systemOn_, systemDevice_, micOn_, micDevice_, noise_,
                                                      webcamOn_, webcam_, codec_, encoder_, chroma_, container_, method_, audioCodec_, tracks_, rate_, bitrate_,
                                                      source_, selectRegion_, refreshSources_, kind_[0], kind_[1], kind_[2], kind_[3]})
        x->setEnabled(idle);
    stats_->setVisible(active);
    if (active) {
        statsTimer_.start();
        updateStats();
        summary_->setText(s == State::Paused ? tr("Paused") : tr("Recording  %1 × %2  ·  %3 FPS").arg(controller_.recordedSize().width()).arg(controller_.recordedSize().height()).arg(config_.fps));
    } else {
        statsTimer_.stop();
    }
    if (idle) {
        progress_->hide();
        clock_->setText(QStringLiteral("00:00:00"));
        updateSummary();
    } else if (s == State::Finishing) {
        summary_->setText(tr("Finishing the recording"));
    } else if (s == State::Starting || s == State::Countdown) {
        summary_->setText(tr("Getting ready"));
    }
    const bool enabled[] = {config_.audio.system.enabled, config_.audio.microphone.enabled};
    const QString names[] = {tr("system audio"), tr("microphone")};
    for (int i = 0; i < 2; ++i) {
        const bool muted = controller_.muted(AudioKind(i)) || !enabled[i];
        const Glyph on = i ? Glyph::Microphone : Glyph::Speaker, off = i ? Glyph::MicrophoneOff : Glyph::SpeakerOff;
        mute_[i]->setIcon(theme::icon(muted ? off : on, !enabled[i] ? theme::kMuted : muted ? theme::kWarning : theme::kText));
        const auto action = (!enabled[i] ? tr("Record %1") : muted ? tr("Unmute %1") : tr("Mute %1")).arg(names[i]);
        mute_[i]->setToolTip(Shortcuts::tip(action, i && enabled[i] ? keys_.mute : QString()));
        mute_[i]->setAccessibleName(mute_[i]->toolTip());
        mute_[i]->setEnabled(enabled[i] || idle);  // what goes into the file is fixed once recording runs
        meter_[i]->setVisible(enabled[i]);
        volume_[i]->setVisible(enabled[i]);
        notRecorded_[i]->setVisible(!enabled[i]);
        meter_[i]->setActive(enabled[i] && !muted);
    }
}
