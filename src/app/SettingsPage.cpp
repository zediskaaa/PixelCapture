#include "SettingsPage.h"

#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QScrollArea>
#include <QUrl>
#include <QVBoxLayout>

using namespace pc;
using theme::Glyph;

namespace {

QWidget* described(const QString& label, const QString& hint, QWidget* control) {
    auto* row = new QWidget;
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(24);
    auto* text = new QVBoxLayout;
    text->setSpacing(1);
    auto* title = new QLabel(label);
    title->setBuddy(control);
    text->addWidget(title);
    if (!hint.isEmpty()) {
        auto* h = makeLabel(hint, "muted");
        h->setWordWrap(true);
        text->addWidget(h);
    }
    control->setAccessibleName(label);
    layout->addLayout(text, 1);
    layout->addWidget(control, 0, Qt::AlignVCenter);
    return row;
}

}  // namespace

SettingsPage::SettingsPage(Controller& controller, QWidget* parent) : QWidget(parent), controller_(controller), settings_(controller.settings()) {
    setObjectName(QStringLiteral("page"));
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("plain"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);
    auto* content = new QWidget;
    auto* center = new QHBoxLayout(content);
    center->setContentsMargins(24, 18, 24, 24);
    auto* columnWidget = new QWidget(content);
    columnWidget->setMaximumWidth(720);
    auto* layout = new QVBoxLayout(columnWidget);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(14);
    center->addWidget(columnWidget, 1);
    center->addStretch(0);
    scroll->setWidget(content);

    const auto section = [&](const QString& title) {
        if (layout->count()) layout->addSpacing(14);
        layout->addWidget(makeLabel(title, "section"));
    };
    layout->addWidget(makeLabel(tr("Settings"), "heading"));

    section(tr("Files"));
    auto* folder = new QLineEdit(QDir::toNativeSeparators(QString::fromStdWString(settings_.recording.outputDir.wstring())));
    folder->setReadOnly(true);
    folder->setAccessibleName(tr("Output folder"));
    auto* browse = new QPushButton(tr("Change"));
    auto* folderRow = new QWidget;
    auto* folderLayout = new QHBoxLayout(folderRow);
    folderLayout->setContentsMargins(0, 0, 0, 0);
    folderLayout->addWidget(makeLabel(tr("Output folder"), "fieldLabel"));
    folderLayout->addSpacing(12);
    folderLayout->addWidget(folder, 1);
    folderLayout->addWidget(browse);
    layout->addWidget(folderRow);
    connect(browse, &QPushButton::clicked, this, [this, folder] {
        const auto dir = QFileDialog::getExistingDirectory(this, tr("Output folder"), folder->text());
        if (dir.isEmpty()) return;
        settings_.recording.outputDir = QDir::toNativeSeparators(dir).toStdWString();
        folder->setText(QDir::toNativeSeparators(dir));
        settings_.touch();
    });
    auto* prefix = new QLineEdit(QString::fromStdWString(settings_.recording.filePrefix));
    prefix->setMaxLength(60);
    prefix->setFixedWidth(220);
    layout->addWidget(described(tr("File name"), tr("Date and time are added automatically. Existing files are never overwritten."), prefix));
    connect(prefix, &QLineEdit::editingFinished, this, [this, prefix] {
        settings_.recording.filePrefix = prefix->text().trimmed().toStdWString();
        settings_.touch();
    });

    section(tr("Recording"));
    auto* countdown = new CalmComboBox;
    for (const int s : {0, 3, 5, 10}) countdown->addChoice(s ? tr("%1 seconds").arg(s) : tr("Off"), s);
    countdown->select(settings_.countdownSeconds);
    countdown->setFixedWidth(140);
    connect(countdown, &QComboBox::activated, this, [this, countdown] {
        settings_.countdownSeconds = countdown->currentData().toInt();
        settings_.touch();
    });
    layout->addWidget(described(tr("Countdown"), {}, countdown));
    auto* limit = new CalmComboBox;
    for (const int m : {0, 1, 5, 10, 15, 30, 60, 120, 240}) limit->addChoice(!m ? tr("No limit") : m < 60 ? tr("%1 min").arg(m) : tr("%1 h").arg(m / 60), m);
    if (limit->findData(settings_.limitMinutes) < 0) limit->addChoice(tr("%1 min").arg(settings_.limitMinutes), settings_.limitMinutes);
    limit->select(settings_.limitMinutes);
    limit->setFixedWidth(140);
    connect(limit, &QComboBox::activated, this, [this, limit] {
        settings_.limitMinutes = limit->currentData().toInt();
        settings_.touch();
    });
    layout->addWidget(described(tr("Stop automatically after"), {}, limit));
    layout->addWidget(toggle(tr("Minimise while recording"), {}, settings_.minimizeOnRecord));
    layout->addWidget(toggle(tr("Show the recording when it is finished"), tr("Brings PixelCapture to the front and opens Recordings. If you stop with a shortcut in another program, that program stays in front."), settings_.showWhenFinished));
    layout->addWidget(toggle(tr("Show floating toolbar"), tr("Not on top of full-screen programs such as games. The tray icon always shows that a recording is running."), settings_.showToolbar));
    layout->addWidget(toggle(tr("Hide PixelCapture from recordings"),
                             windowsBuild() >= 19041 ? tr("While you record. Screenshots by other programs show it in black during that time.") : tr("Needs Windows 10 version 2004 or newer."),
                             settings_.excludeOwnWindows, [this] { Q_EMIT windowOptionsChanged(); }));

    section(tr("Preview"));
    layout->addWidget(toggle(tr("Live preview"), tr("Turn off to use as little memory as possible."), settings_.livePreview, [this] { controller_.restartPreview(); }));
    layout->addWidget(toggle(tr("Preview while recording"), tr("Only drawn while this window is visible, at 20 pictures per second."), settings_.recording.previewWhileRecording));
    layout->addWidget(toggle(tr("Keep running in the tray when closed"), {}, settings_.closeToTray));

    section(tr("Keyboard shortcuts"));
    const std::pair<QString, QKeySequence*> keys[] = {{tr("Start or stop recording"), &settings_.hotkeyRecord}, {tr("Pause or resume"), &settings_.hotkeyPause},
                                                      {tr("Take screenshot"), &settings_.hotkeyScreenshot}, {tr("Mute or unmute microphone"), &settings_.hotkeyMute}};
    for (const auto& [name, target] : keys) {
        auto* edit = new QKeySequenceEdit(*target);
        edit->setMaximumSequenceLength(1);
        edit->setClearButtonEnabled(true);
        edit->setFixedWidth(220);
        connect(edit, &QKeySequenceEdit::editingFinished, this, [this, edit, target] {
            if (*target == edit->keySequence()) return;
            *target = edit->keySequence();
            settings_.touch();
            Q_EMIT hotkeysChanged();
        });
        layout->addWidget(described(name, {}, edit));
    }
    conflicts_ = makeLabel({}, "muted");
    conflicts_->setWordWrap(true);
    conflicts_->setStyleSheet(QStringLiteral("color: #E8B04A;"));
    conflicts_->hide();
    layout->addWidget(conflicts_);

    section(tr("Encoders on this computer"));
    encoderList_ = new QWidget;
    new QGridLayout(encoderList_);
    layout->addWidget(encoderList_);
    retest_ = new QPushButton(tr("Test again"));
    layout->addWidget(retest_, 0, Qt::AlignLeft);
    connect(retest_, &QPushButton::clicked, this, [this] { controller_.probeEncoders(true); });
    connect(&controller_, &Controller::encodersChanged, this, &SettingsPage::updateEncoders);
    updateEncoders();

    section(tr("About"));
    auto* about = makeLabel(tr("PixelCapture %1. Everything is recorded and processed on this computer. Free software under the GNU GPL, version 3 or later. "
                               "Uses Qt (LGPL), FFmpeg, x264 and x265 (GPL), SVT-AV1 and dav1d (BSD).").arg(QStringLiteral(PIXELCAPTURE_VERSION)), "muted");
    about->setWordWrap(true);
    layout->addWidget(about);
    auto* logs = new QPushButton(tr("Open log folder"));
    layout->addWidget(logs, 0, Qt::AlignLeft);
    connect(logs, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl::fromLocalFile(AppSettings::dataDir())); });
    layout->addStretch(1);
}

QWidget* SettingsPage::toggle(const QString& label, const QString& hint, bool& value, std::function<void()> after) {
    auto* s = new Switch;
    s->setChecked(value);
    connect(s, &Switch::toggled, this, [this, &value, after = std::move(after)](bool on) {
        value = on;
        settings_.touch();
        if (after) after();
    });
    return described(label, hint, s);
}

void SettingsPage::setHotkeyConflicts(const QStringList& conflicts) {
    conflicts_->setText(tr("Already used by another program, choose something else: %1").arg(conflicts.join(QStringLiteral(", "))));
    conflicts_->setVisible(!conflicts.isEmpty());
}

void SettingsPage::updateEncoders() {
    auto* grid = static_cast<QGridLayout*>(encoderList_->layout());
    while (auto* item = grid->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(20);
    grid->setVerticalSpacing(6);
    retest_->setEnabled(controller_.encodersKnown());
    if (!controller_.encodersKnown()) {
        grid->addWidget(makeLabel(tr("Testing encoders…"), "muted"), 0, 0);
        return;
    }
    int row = 0;
    const EncoderBackend order[] = {EncoderBackend::Nvenc, EncoderBackend::Amf, EncoderBackend::Qsv, EncoderBackend::Software};
    for (const auto backend : order) {
        QStringList works;
        QString reason;
        for (const auto& e : controller_.encoders()) {
            if (e.backend != backend) continue;
            if (e.available) works << tr(displayName(e.codec));
            else if (reason.isEmpty()) reason = QString::fromStdString(e.detail);
        }
        grid->addWidget(new QLabel(tr(displayName(backend))), row, 0);
        auto* state = new QLabel(works.isEmpty() ? tr("Not available") : works.join(QStringLiteral(", ")));
        state->setObjectName(works.isEmpty() ? QStringLiteral("muted") : QString());
        if (works.isEmpty()) state->setToolTip(reason);
        grid->addWidget(state, row++, 1);
    }
    grid->setColumnStretch(1, 1);
}
