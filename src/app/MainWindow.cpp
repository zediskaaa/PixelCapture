#include "MainWindow.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDir>
#include <QHBoxLayout>
#include <QMenu>
#include <QPainter>
#include <QVBoxLayout>

#include <dwmapi.h>

using namespace pc;
using theme::Glyph;
using State = Controller::State;

namespace {

QIcon trayIcon(State s) {
    const QIcon base(QStringLiteral(":/pixelcapture.ico"));
    if (s != State::Recording && s != State::Paused) return base;
    // Unmistakable while recording: the icon carries a large red (or amber) dot.
    QIcon out;
    for (const int size : {16, 20, 24, 32, 48}) {
        QPixmap px(size, size);
        px.fill(Qt::transparent);
        QPainter p(&px);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(Qt::white, size / 14.0));
        p.setBrush(s == State::Paused ? theme::kWarning : theme::kRecord);
        p.drawEllipse(QRectF(size * 0.1, size * 0.1, size * 0.8, size * 0.8));
        out.addPixmap(px);
    }
    return out;
}

}  // namespace

MainWindow::MainWindow(AppSettings& settings) : settings_(settings), controller_(settings), toolbar_(controller_) {
    setWindowTitle(QStringLiteral("PixelCapture"));
    setWindowIcon(QIcon(QStringLiteral(":/pixelcapture.ico")));
    resize(1180, 740);
    setMinimumSize(900, 580);

    auto* central = new QWidget(this);
    auto* layout = new QHBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* rail = new QFrame(central);
    rail->setObjectName(QStringLiteral("rail"));
    rail->setFixedWidth(84);
    auto* railLayout = new QVBoxLayout(rail);
    railLayout->setContentsMargins(6, 14, 6, 14);
    railLayout->setSpacing(6);
    pages_ = new QStackedWidget(central);
    recorder_ = new RecorderPage(controller_);
    recordings_ = new RecordingsPage(controller_, history_);
    settingsPage_ = new SettingsPage(controller_);
    const std::tuple<Glyph, QString, QWidget*> entries[] = {
        {Glyph::Recorder, tr("Recorder"), recorder_}, {Glyph::Library, tr("Recordings"), recordings_}, {Glyph::Settings, tr("Settings"), settingsPage_}};
    int i = 0;
    for (const auto& [glyph, name, page] : entries) {
        pages_->addWidget(page);
        auto* b = nav_[i] = new QToolButton(rail);
        b->setIcon(theme::icon(glyph));
        b->setIconSize({20, 20});
        b->setText(name);
        b->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
        b->setCheckable(true);
        b->setAutoExclusive(true);
        b->setFixedSize(72, 56);
        b->setFocusPolicy(Qt::StrongFocus);
        b->setShortcut(QKeySequence(Qt::CTRL | Qt::Key(Qt::Key_1 + i)));
        connect(b, &QToolButton::clicked, this, [this, i] {
            pages_->setCurrentIndex(i);
            updateVisibility();
        });
        railLayout->addWidget(b);
        ++i;
    }
    railLayout->addStretch(1);
    nav_[0]->setChecked(true);
    layout->addWidget(rail);
    layout->addWidget(pages_, 1);
    setCentralWidget(central);

    buildTray();
    connect(&controller_, &Controller::stateChanged, this, &MainWindow::onStateChanged);
    connect(&controller_, &Controller::message, this, &MainWindow::onMessage);
    connect(&controller_, &Controller::countdownTick, this, [this](int n) {
        countdown_.showNumber(fullScreenProgramInFront() ? 0 : n, targetRect());
    });
    connect(&controller_, &Controller::recordingFinished, this, [this](const QString& path, const pc::MediaInfo& info, const QString& summary, const QString& notice) {
        lastRecording_ = path;
        history_.addFinished(path, info);
        const auto show = [this, path] {
            nav_[1]->click();
            recordings_->select(path);
        };
        auto text = tr("Saved %1  (%2)").arg(QFileInfo(path).fileName(), summary);
        if (!notice.isEmpty()) text += QLatin1Char('\n') + notice;
        const auto level = notice.isEmpty() ? Banner::Info : Banner::Warning;
        const bool open = settings_.showWhenFinished && !quitting_;
        if (open) {
            show();
            recordings_->showMessage(level, text);
            if (!stayBehind_) {
                bringToFront();
                return;
            }
        } else {
            recorder_->showMessage(level, text, tr("Show"), show);
        }
        // Nothing pops up unless the user asked to be shown the recording.
        if (open && !fullScreenProgramInFront() && (!isVisible() || isMinimized())) tray_.showMessage(tr("Recording saved"), QFileInfo(path).fileName() + QLatin1Char('\n') + summary, QSystemTrayIcon::Information, 5000);
    });
    connect(&controller_, &Controller::screenshotSaved, this, [this](const QString& path) {
        if (controller_.isActive()) return;  // a notification would end up in the recording
        recorder_->showMessage(Banner::Info, tr("Screenshot saved as %1").arg(QDir::toNativeSeparators(path)));
        if (!isVisible() || isMinimized()) tray_.showMessage(tr("Screenshot saved"), QFileInfo(path).fileName(), QSystemTrayIcon::Information, 3000);
    });
    connect(&controller_, &Controller::fileCreated, &history_, &HistoryStore::add);
    connect(&controller_, &Controller::interruptedFound, this, [this](const std::vector<JournalEntry>& list) {
        recorder_->showMessage(Banner::Warning,
                               list.size() == 1 ? tr("A recording was interrupted. The part already written to disk can be repaired.")
                                                : tr("%1 recordings were interrupted. The parts already written to disk can be repaired.").arg(list.size()),
                               tr("Repair"), [this, list] { controller_.recover(list); });
    });
    connect(recorder_, &RecorderPage::screenshotRequested, this, &MainWindow::takeScreenshot);
    connect(recorder_, &RecorderPage::selectingRegion, this, [this](bool active) {
        if (active) {
            hide();
        } else {
            show();
            activateWindow();
        }
    });
    connect(settingsPage_, &SettingsPage::hotkeysChanged, this, &MainWindow::registerHotkeys);
    connect(settingsPage_, &SettingsPage::windowOptionsChanged, this, &MainWindow::applyCaptureExclusion);
    limitTimer_.setInterval(200);
    connect(&limitTimer_, &QTimer::timeout, this, [this] {
        showOverlays();
        if (settings_.limitMinutes > 0 && controller_.isActive() && controller_.seconds() >= settings_.limitMinutes * 60) {
            onMessage(0, tr("The time limit of %1 minutes was reached.").arg(settings_.limitMinutes));
            stayBehindOtherPrograms();
            controller_.stop();
        }
    });

    // Match the title bar to the dark theme.
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(reinterpret_cast<HWND>(winId()), DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    registerHotkeys();
    applyCaptureExclusion();
    qApp->installEventFilter(this);
    controller_.probeEncoders(false);
    if (settings_.updatedDefaults) {
        settings_.save();
        recorder_->showMessage(Banner::Info, tr("The video settings are now the recommended ones: original size, very sharp, and %1 FPS to match your display. You can change them under Video.").arg(settings_.recording.fps));
    }
    controller_.checkInterrupted();
}

MainWindow::~MainWindow() = default;

void MainWindow::buildTray() {
    trayMenu_ = new QMenu(this);
    trayRecord_ = trayMenu_->addAction(tr("Start recording"), &controller_, &Controller::toggleRecording);
    trayPause_ = trayMenu_->addAction(tr("Pause"), &controller_, &Controller::togglePause);
    trayShot_ = trayMenu_->addAction(tr("Take screenshot"), this, &MainWindow::takeScreenshot);
    trayMenu_->addSeparator();
    trayMenu_->addAction(tr("Open PixelCapture"), this, &MainWindow::bringToFront);
    trayMenu_->addAction(tr("Quit"), this, &MainWindow::quit);
    trayPause_->setEnabled(false);
    tray_.setContextMenu(trayMenu_);
    tray_.setIcon(trayIcon(State::Idle));
    tray_.setToolTip(QStringLiteral("PixelCapture"));
    connect(&tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
        if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick) bringToFront();
    });
    connect(&tray_, &QSystemTrayIcon::messageClicked, this, &MainWindow::bringToFront);
    tray_.show();
}

void MainWindow::registerHotkeys() {
    QStringList conflicts;
    const auto add = [&](int id, const QKeySequence& keys, std::function<void()> action) {
        const auto text = keys.toString(QKeySequence::NativeText);
        if (hotkeys_.set(id, keys, std::move(action))) return text;
        conflicts << text;
        return QString();
    };
    Shortcuts s;
    s.record = add(1, settings_.hotkeyRecord, [this] {
        stayBehindOtherPrograms();
        controller_.toggleRecording();
    });
    s.pause = add(2, settings_.hotkeyPause, [this] { controller_.togglePause(); });
    s.screenshot = add(3, settings_.hotkeyScreenshot, [this] { takeScreenshot(); });
    s.mute = add(4, settings_.hotkeyMute, [this] { controller_.toggleMute(AudioKind::Microphone); });
    settingsPage_->setHotkeyConflicts(conflicts);
    recorder_->setShortcuts(s);
    toolbar_.setShortcuts(s);
    keys_ = s;
    onStateChanged();  // the tray menu shows the keys
}

// Tooltips, menus and dialogs are windows of their own and would be recorded as well.
bool MainWindow::eventFilter(QObject* object, QEvent* e) {
    if (e->type() == QEvent::Show && object->isWidgetType()) {
        auto* w = static_cast<QWidget*>(object);
        if (w->isWindow()) excludeFromCapture(w, hidesFromCapture());
    }
    return QMainWindow::eventFilter(object, e);
}

// Hidden windows are black in everybody's screenshots, so this only lasts as long as needed.
bool MainWindow::hidesFromCapture() const { return settings_.excludeOwnWindows && (controller_.state() != State::Idle || hideForScreenshot_); }

void MainWindow::applyCaptureExclusion() {
    const bool hide = hidesFromCapture();
    for (QWidget* w : QApplication::topLevelWidgets())
        if (w->isVisible()) excludeFromCapture(w, hide);
}

// Called before a start or stop that was not clicked in this program. Taking the focus then would
// throw the user out of a full-screen game.
void MainWindow::stayBehindOtherPrograms() {
    const auto s = controller_.state();
    if (s != State::Starting && s != State::Finishing) stayBehind_ = !QApplication::activeWindow();
}

void MainWindow::takeScreenshot() {
    if (hidesFromCapture() || !settings_.excludeOwnWindows) {
        controller_.takeScreenshot();
        return;
    }
    hideForScreenshot_ = true;
    applyCaptureExclusion();
    // The desktop has to be drawn once more without this window.
    QTimer::singleShot(150, &controller_, &Controller::takeScreenshot);
    QTimer::singleShot(1000, this, [this] {
        hideForScreenshot_ = false;
        applyCaptureExclusion();
    });
}

QRect MainWindow::targetRect() const {
    const auto& t = settings_.recording.target;
    if (t.kind == SourceKind::Window && !IsIconic(t.window)) {
        const auto r = windowFrame(t.window);
        return {r.x, r.y, r.width, r.height};
    }
    const auto d = findDisplay(t.displayName);
    if (!d) return {};
    if (t.kind == SourceKind::Region) {
        const auto r = captureCrop(settings_.recording, {d->rect.width, d->rect.height});
        return {d->rect.x + r.x, d->rect.y + r.y, r.width, r.height};
    }
    return {d->rect.x, d->rect.y, d->rect.width, d->rect.height};
}

void MainWindow::onStateChanged() {
    const auto s = controller_.state();
    const bool active = controller_.isActive();
    applyCaptureExclusion();
    tray_.setIcon(trayIcon(s));
    tray_.setToolTip(s == State::Recording ? tr("PixelCapture is recording") : s == State::Paused ? tr("PixelCapture is paused") : QStringLiteral("PixelCapture"));
    trayRecord_->setText(active ? tr("Stop recording") : s == State::Countdown ? tr("Cancel countdown") : tr("Start recording"));
    trayRecord_->setEnabled(s != State::Starting && s != State::Finishing);
    trayPause_->setEnabled(active);
    trayPause_->setText(s == State::Paused ? tr("Resume") : tr("Pause"));
    const std::pair<QAction*, QString> actions[] = {{trayRecord_, keys_.record}, {trayPause_, keys_.pause}, {trayShot_, keys_.screenshot}};
    for (const auto& [action, keys] : actions) action->setText(action->text().section(QLatin1Char('\t'), 0, 0) + (keys.isEmpty() ? QString() : QLatin1Char('\t') + keys));
    setWindowTitle(s == State::Recording ? tr("Recording - PixelCapture") : s == State::Paused ? tr("Paused - PixelCapture") : QStringLiteral("PixelCapture"));

    // Get out of the picture before the first frame, not after it.
    if ((s == State::Countdown || s == State::Starting) && settings_.minimizeOnRecord && isVisible() && !isMinimized()) {
        minimisedByUs_ = true;
        // showMinimized() also activates the next window, which ends the full-screen mode of a game.
        if (isActiveWindow()) showMinimized();
        else ShowWindow(reinterpret_cast<HWND>(winId()), SW_SHOWMINNOACTIVE);
    }
    if (active) {
        minimisedByUs_ = false;  // only a start that fails or is cancelled brings the window back
        if (!limitTimer_.isActive() && fullScreenProgramInFront()) logInfo("The toolbar waits until the full-screen program is left");
        overlaysWaiting_ = true;
        showOverlays();
        frame_.setPaused(s == State::Paused);
        limitTimer_.start();
    } else {
        overlaysWaiting_ = false;
        waitingNotice_.clear();
        toolbar_.hide();
        frame_.hide();
        limitTimer_.stop();
        if (s == State::Idle && std::exchange(minimisedByUs_, false) && !quitting_ && !stayBehind_) {
            showNormal();
            raise();
        }
    }
    if (s == State::Recording || s == State::Idle) stayBehind_ = false;
}

// Nothing may appear on top of a full-screen game, so this is repeated until the user leaves it.
void MainWindow::showOverlays() {
    if ((!overlaysWaiting_ && waitingNotice_.isEmpty()) || fullScreenProgramInFront()) return;
    if (std::exchange(overlaysWaiting_, false)) {
        if (settings_.showToolbar && !toolbar_.isVisible()) toolbar_.showAtSavedPosition();
        if (settings_.recording.target.kind == SourceKind::Region && !frame_.isVisible()) frame_.surround(targetRect());
    }
    if (!waitingNotice_.isEmpty()) notice_.present(std::exchange(waitingNotice_, {}));
}

void MainWindow::onMessage(int level, const QString& text) {
    const auto l = Banner::Level(level);
    if (pages_->currentWidget() == recordings_) recordings_->showMessage(l, text);
    else recorder_->showMessage(l, text);
    if (level == 0 || (isVisible() && !isMinimized())) return;
    const bool recording = controller_.isActive() || controller_.state() == State::Starting;
    if (recording && settings_.excludeOwnWindows && windowsBuild() >= 19041) {
        waitingNotice_ = text;
        showOverlays();
    } else {
        tray_.showMessage(QStringLiteral("PixelCapture"), text, level == 2 ? QSystemTrayIcon::Critical : QSystemTrayIcon::Warning, 8000);
    }
}

void MainWindow::updateVisibility() {
    // Preview, meters and their devices are only open while the recorder page can be seen.
    controller_.setInterfaceVisible(isVisible() && !isMinimized() && pages_->currentWidget() == recorder_);
}

void MainWindow::showEvent(QShowEvent* e) {
    QMainWindow::showEvent(e);
    updateVisibility();
}

void MainWindow::hideEvent(QHideEvent* e) {
    QMainWindow::hideEvent(e);
    updateVisibility();
}

void MainWindow::changeEvent(QEvent* e) {
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::WindowStateChange) updateVisibility();
}

bool MainWindow::nativeEvent(const QByteArray& type, void* message, qintptr* result) {
    const auto* msg = static_cast<const MSG*>(message);
    // Windows is shutting down or signing out: ask it to wait until the file is complete.
    if (msg->message == WM_QUERYENDSESSION && controller_.state() != State::Idle) {
        ShutdownBlockReasonCreate(reinterpret_cast<HWND>(winId()), L"PixelCapture is finishing a recording");
        controller_.shutdown([this] {
            ShutdownBlockReasonDestroy(reinterpret_cast<HWND>(winId()));
            quit();
        });
        *result = FALSE;
        return true;
    }
    if (msg->message == WM_DISPLAYCHANGE && controller_.state() == State::Idle) controller_.restartPreview();
    return QMainWindow::nativeEvent(type, message, result);
}

void MainWindow::bringToFront() {
    if (isMinimized()) showNormal();
    show();
    raise();
    activateWindow();
    // Windows may refuse to activate a program in the background and only flash its taskbar button.
    // Passing through "topmost" still puts the window above the others.
    const auto window = reinterpret_cast<HWND>(winId());
    for (const HWND place : {HWND_TOPMOST, HWND_NOTOPMOST}) SetWindowPos(window, place, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void MainWindow::closeEvent(QCloseEvent* e) {
    if (quitting_) {
        e->accept();
        return;
    }
    e->ignore();
    if (settings_.closeToTray || controller_.state() != State::Idle) {
        hide();
        if (!trayHintShown_) {
            trayHintShown_ = true;
            tray_.showMessage(QStringLiteral("PixelCapture"), tr("PixelCapture keeps running in the tray. Right-click the icon to quit."), QSystemTrayIcon::Information, 4000);
        }
        return;
    }
    quit();
}

void MainWindow::quit() {
    if (quitting_) return;
    quitting_ = true;
    toolbar_.hide();
    hide();
    settings_.save();
    controller_.shutdown([this] {
        tray_.hide();
        QApplication::quit();
    });
}
