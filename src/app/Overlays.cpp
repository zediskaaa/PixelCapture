#include "Overlays.h"

#include "VolumeControl.h"

#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QVBoxLayout>

#include <cmath>

#include <shellapi.h>

using theme::Glyph;

bool excludeFromCapture(QWidget* window, bool exclude) {
    // Older versions reject the flag; blacking the window out instead would be worse than showing it.
    const auto handle = reinterpret_cast<HWND>(window->winId());
    const DWORD wanted = exclude && pc::windowsBuild() >= 19041 ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
    DWORD actual = WDA_NONE;
    return SetWindowDisplayAffinity(handle, wanted) && GetWindowDisplayAffinity(handle, &actual) && (actual != WDA_NONE) == exclude;
}

bool fullScreenProgramInFront() {
    const HWND window = GetForegroundWindow();
    DWORD process = 0;
    if (!window || !GetWindowThreadProcessId(window, &process) || process == GetCurrentProcessId()) return false;
    QUERY_USER_NOTIFICATION_STATE state{};
    if (SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN) return true;
    wchar_t name[16]{};
    GetClassNameW(window, name, int(std::size(name)));
    if (!wcscmp(name, L"Progman") || !wcscmp(name, L"WorkerW")) return false;  // the desktop itself
    if ((GetWindowLongW(window, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) return false;  // maximised at most
    MONITORINFO monitor{sizeof monitor};
    RECT r{};
    if (!GetWindowRect(window, &r) || !GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    const RECT& m = monitor.rcMonitor;
    return r.left <= m.left && r.top <= m.top && r.right >= m.right && r.bottom >= m.bottom;
}

namespace {

// Qt positions windows in scaled coordinates, which cannot express every pixel on mixed-DPI
// desktops. Overlays that must line up with the picture are placed with the native API.
void placePhysical(QWidget* w, const QRect& r) {
    SetWindowPos(reinterpret_cast<HWND>(w->winId()), HWND_TOPMOST, r.x(), r.y(), r.width(), r.height(), SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

constexpr Qt::WindowFlags kOverlayFlags = Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus;

}  // namespace

// ---------------------------------------------------------------- solid overlay

constexpr int kCorner = 9;

SolidOverlay::SolidOverlay() : QWidget(nullptr, kOverlayFlags) {
    setAttribute(Qt::WA_OpaquePaintEvent);
    setAttribute(Qt::WA_ShowWithoutActivating);
}

bool SolidOverlay::event(QEvent* e) {
    const bool handled = QWidget::event(e);
    if (e->type() == QEvent::Resize || e->type() == QEvent::DevicePixelRatioChange) {
        QPainterPath shape;
        shape.addRoundedRect(rect(), kCorner, kCorner);
        setMask(QRegion(shape.toFillPolygon().toPolygon()));
    }
    return handled;
}

void SolidOverlay::paintPanel(QPainter& p, const QColor& fill, const QColor& border) const {
    p.setRenderHint(QPainter::Antialiasing);
    p.fillRect(rect(), border);  // what is left of the corners outside the outline
    p.setPen(QPen(border, 1));
    p.setBrush(fill);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), kCorner, kCorner);
}

// ---------------------------------------------------------------- toolbar

FloatingToolbar::FloatingToolbar(Controller& c) : controller_(c) {
    setWindowTitle(tr("PixelCapture toolbar"));
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    auto* top = new QWidget(this);
    outer->addWidget(top);
    auto* layout = new QHBoxLayout(top);
    layout->setContentsMargins(34, 5, 8, 5);
    layout->setSpacing(2);
    clock_ = makeLabel(QStringLiteral("00:00:00"), "statValue", this);
    clock_->setFixedWidth(62);
    layout->addWidget(clock_);
    pause_ = makeButton(Glyph::Pause, tr("Pause"), "flat", 15, this);
    auto* stop = stop_ = makeButton(Glyph::Stop, tr("Stop recording"), "flat", 15, this);
    stop->setIcon(theme::icon(Glyph::Stop, theme::kRecord));
    audioButton_ = makeButton(Glyph::Sliders, tr("Sound volume"), "flat", 15, this);
    audioButton_->setCheckable(true);
    auto* shot = shot_ = makeButton(Glyph::Camera, tr("Take screenshot"), "flat", 15, this);
    for (auto* b : {pause_, stop, audioButton_, shot}) {
        b->setFixedSize(30, 28);
        b->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(b);
    }
    connect(pause_, &QToolButton::clicked, &c, &Controller::togglePause);
    connect(stop, &QToolButton::clicked, &c, &Controller::stop);
    audioRows_ = new QWidget(this);
    auto* audio = new QVBoxLayout(audioRows_);
    audio->setContentsMargins(8, 0, 10, 8);
    audio->setSpacing(2);
    for (int i = 0; i < 2; ++i) {
        auto* box = new QWidget(audioRows_);
        auto* row = new QHBoxLayout(box);
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(4);
        auto* mute = makeButton(i ? Glyph::Microphone : Glyph::Speaker, {}, "flat", 14, box);
        mute->setFixedSize(28, 26);
        mute->setFocusPolicy(Qt::NoFocus);
        auto* volume = new VolumeControl(c, pc::AudioKind(i), 104, box);
        volume->slider()->setFocusPolicy(Qt::NoFocus);
        row->addWidget(mute);
        row->addWidget(volume);
        audio->addWidget(box);
        connect(mute, &QToolButton::clicked, &c, [&c, i] { c.toggleMute(pc::AudioKind(i)); });
        rows_[i] = {box, mute};
    }
    audioRows_->hide();
    outer->addWidget(audioRows_);
    connect(audioButton_, &QToolButton::toggled, this, [this](bool on) {
        audioRows_->setVisible(on);
        fit();
    });
    connect(shot, &QToolButton::clicked, &c, &Controller::takeScreenshot);
    connect(&c, &Controller::stateChanged, this, &FloatingToolbar::refresh);
    timer_.setInterval(250);
    connect(&timer_, &QTimer::timeout, this, &FloatingToolbar::refresh);
    adjustSize();
}

// Grows upwards when there is no room below, so the volume rows are never behind the taskbar.
void FloatingToolbar::fit() {
    layout()->activate();
    const int before = height();
    adjustSize();
    const auto* s = screen();
    if (!s || !isVisible()) return;
    if (height() > before && geometry().bottom() > s->availableGeometry().bottom()) {
        move(x(), y() - (height() - before));
        movedUp_ = height() - before;
    } else if (height() < before && movedUp_) {
        move(x(), y() + movedUp_);
        movedUp_ = 0;
    }
}

void FloatingToolbar::setShortcuts(const Shortcuts& s) {
    keys_ = s;
    stop_->setToolTip(Shortcuts::tip(tr("Stop recording"), s.record));
    shot_->setToolTip(Shortcuts::tip(tr("Take screenshot"), s.screenshot));
}

void FloatingToolbar::refresh() {
    const bool active = controller_.isActive();
    active ? timer_.start() : timer_.stop();
    if (!isVisible()) return;
    clock_->setText(formatDuration(controller_.seconds()));
    const bool paused = controller_.state() == Controller::State::Paused;
    pause_->setIcon(theme::icon(paused ? Glyph::Play : Glyph::Pause));
    pause_->setToolTip(Shortcuts::tip(paused ? tr("Resume") : tr("Pause"), keys_.pause));
    const auto& a = controller_.settings().recording.audio;
    const bool enabled[] = {a.system.enabled, a.microphone.enabled};
    const QString names[] = {tr("system audio"), tr("microphone")};
    for (int i = 0; i < 2; ++i) {
        const bool muted = controller_.muted(pc::AudioKind(i));
        const Glyph on = i ? Glyph::Microphone : Glyph::Speaker, off = i ? Glyph::MicrophoneOff : Glyph::SpeakerOff;
        rows_[i].box->setVisible(enabled[i]);
        rows_[i].mute->setIcon(theme::icon(muted ? off : on, muted ? theme::kWarning : theme::kText));
        rows_[i].mute->setToolTip(Shortcuts::tip((muted ? tr("Unmute %1") : tr("Mute %1")).arg(names[i]), i ? keys_.mute : QString()));
    }
    audioButton_->setVisible(enabled[0] || enabled[1]);
    update();
}

void FloatingToolbar::showAtSavedPosition() {
    audioButton_->setChecked(false);
    movedUp_ = 0;
    // Before the first picture. A toolbar that Windows will not hide stays away altogether;
    // recordings of a single window never contain it.
    const bool hide = controller_.settings().excludeOwnWindows;
    const auto kind = controller_.settings().recording.target.kind;
    if (!excludeFromCapture(this, hide) && hide && kind != pc::SourceKind::Window) {
        pc::logWarn("The toolbar is not shown because Windows cannot keep it out of the recording");
        return;
    }
    show();
    refresh();
    adjustSize();
    QPoint p = controller_.settings().toolbarPosition;
    const QRect here(p, size());
    bool visible = false;
    for (const auto* s : QGuiApplication::screens()) visible |= s->availableGeometry().contains(here);
    if (!visible) {
        const QRect area = QGuiApplication::primaryScreen()->availableGeometry();
        p = {area.center().x() - width() / 2, area.bottom() - height() - 16};
    }
    move(p);
}

void FloatingToolbar::paintEvent(QPaintEvent*) {
    QPainter p(this);
    paintPanel(p, QColor(0x1D, 0x1B, 0x24), QColor(0x45, 0x40, 0x55));
    p.setPen(Qt::NoPen);
    p.setBrush(controller_.state() == Controller::State::Paused ? theme::kWarning : theme::kRecord);
    p.drawEllipse(QPointF(19, 19), 5, 5);
}

void FloatingToolbar::mousePressEvent(QMouseEvent* e) { grab_ = e->globalPosition().toPoint() - pos(); }
void FloatingToolbar::mouseMoveEvent(QMouseEvent* e) {
    if (e->buttons() & Qt::LeftButton) move(e->globalPosition().toPoint() - grab_);
}
void FloatingToolbar::mouseReleaseEvent(QMouseEvent*) {
    controller_.settings().toolbarPosition = pos() + QPoint(0, movedUp_);
    controller_.settings().save();
}

// ---------------------------------------------------------------- notice

RecordingNotice::RecordingNotice() {
    setWindowTitle(tr("PixelCapture notice"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(42, 12, 16, 12);
    text_ = new QLabel(this);
    text_->setWordWrap(true);
    text_->setFixedWidth(320);
    layout->addWidget(text_);
    timer_.setSingleShot(true);
    timer_.setInterval(9000);
    connect(&timer_, &QTimer::timeout, this, &QWidget::hide);
}

void RecordingNotice::present(const QString& text) {
    text_->setText(text);
    text_->setFixedHeight(text_->heightForWidth(text_->width()));
    adjustSize();
    if (!excludeFromCapture(this, true)) return;
    const QRect area = QGuiApplication::primaryScreen()->availableGeometry();
    move(area.right() - width() - 16, area.bottom() - height() - 16);
    show();
    timer_.start();
}

void RecordingNotice::paintEvent(QPaintEvent*) {
    QPainter p(this);
    paintPanel(p, QColor(0x2A, 0x24, 0x18), QColor(0x5C, 0x4A, 0x22));
    theme::drawGlyph(p, QRect(12, 12, 20, 20), Glyph::Warning, theme::kWarning, 16);
}

// ---------------------------------------------------------------- region frame

RegionFrame::RegionFrame() : QWidget(nullptr, kOverlayFlags | Qt::WindowTransparentForInput) {
    setWindowTitle(tr("PixelCapture region"));
    setAttribute(Qt::WA_ShowWithoutActivating);
}

void RegionFrame::surround(const QRect& physical) {
    constexpr int t = 3;
    const QRect outer = physical.adjusted(-t, -t, t, t);
    placePhysical(this, outer);
    // The hole is cut natively so that not one recorded pixel is covered.
    HRGN frame = CreateRectRgn(0, 0, outer.width(), outer.height());
    HRGN hole = CreateRectRgn(t, t, outer.width() - t, outer.height() - t);
    CombineRgn(frame, frame, hole, RGN_DIFF);
    DeleteObject(hole);
    SetWindowRgn(reinterpret_cast<HWND>(winId()), frame, TRUE);
    show();
    placePhysical(this, outer);
}

void RegionFrame::setPaused(bool paused) {
    paused_ = paused;
    update();
}

void RegionFrame::paintEvent(QPaintEvent*) { QPainter(this).fillRect(rect(), paused_ ? theme::kWarning : theme::kRecord); }

// ---------------------------------------------------------------- countdown

CountdownOverlay::CountdownOverlay() : QWidget(nullptr, kOverlayFlags | Qt::WindowTransparentForInput) {
    setWindowTitle(tr("PixelCapture countdown"));
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
}

void CountdownOverlay::showNumber(int n, const QRect& d) {
    number_ = n;
    if (n <= 0) {
        hide();
        return;
    }
    const int side = std::min(d.width(), d.height()) / 5;
    show();
    placePhysical(this, {d.center().x() - side / 2, d.center().y() - side / 2, side, side});
    update();
}

void CountdownOverlay::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0x14, 0x12, 0x1A, 0xE0));
    p.drawEllipse(rect());
    QFont f = font();
    f.setPixelSize(height() / 2);
    f.setWeight(QFont::DemiBold);
    p.setFont(f);
    p.setPen(theme::kText);
    p.drawText(rect(), Qt::AlignCenter, QString::number(number_));
}

// ---------------------------------------------------------------- region selector

class RegionSelector::Pane : public QWidget {
public:
    Pane(RegionSelector* owner, pc::DisplayInfo display)
        : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint), owner_(owner), display_(std::move(display)) {
        setWindowTitle(tr("Select a region"));
        setAttribute(Qt::WA_TranslucentBackground);
        setCursor(Qt::CrossCursor);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
    }
    const pc::DisplayInfo& display() const { return display_; }
    QRect region() const { return region_; }
    void place() {
        const auto& r = display_.rect;
        show();
        placePhysical(this, {r.x, r.y, r.width, r.height});
    }

protected:
    // Mouse positions come straight from Windows in physical pixels, free of scaling round-off.
    QPoint cursor() const {
        POINT p;
        GetCursorPos(&p);
        return {std::clamp(int(p.x) - display_.rect.x, 0, display_.rect.width), std::clamp(int(p.y) - display_.rect.y, 0, display_.rect.height)};
    }
    void mousePressEvent(QMouseEvent* e) override {
        if (e->button() == Qt::RightButton) {
            owner_->finish(this, false);
            return;
        }
        for (auto* p : owner_->panes_)
            if (p != this) {
                p->region_ = {};
                p->update();
            }
        activateWindow();
        start_ = cursor();
        region_ = {};
        dragging_ = true;
        update();
    }
    void mouseMoveEvent(QMouseEvent*) override {
        if (!dragging_) return;
        const QPoint c = cursor();
        region_ = QRect(QPoint(std::min(start_.x(), c.x()), std::min(start_.y(), c.y())), QSize(std::abs(c.x() - start_.x()), std::abs(c.y() - start_.y())));
        update();
    }
    void mouseReleaseEvent(QMouseEvent*) override { dragging_ = false; update(); }
    void mouseDoubleClickEvent(QMouseEvent*) override {
        region_ = {0, 0, display_.rect.width, display_.rect.height};
        update();
    }
    void keyPressEvent(QKeyEvent* e) override {
        const int step = e->modifiers() & Qt::ControlModifier ? 10 : 1;
        const bool resize = e->modifiers() & Qt::ShiftModifier;
        const auto nudge = [&](int dx, int dy) {
            QRect r = region_;
            if (r.isEmpty()) r = QRect(display_.rect.width / 4, display_.rect.height / 4, display_.rect.width / 2, display_.rect.height / 2);
            else if (resize) r.setSize({std::max(16, r.width() + dx), std::max(16, r.height() + dy)});
            else r.translate(dx, dy);
            r.moveLeft(std::clamp(r.x(), 0, std::max(0, display_.rect.width - r.width())));
            r.moveTop(std::clamp(r.y(), 0, std::max(0, display_.rect.height - r.height())));
            region_ = r & QRect(0, 0, display_.rect.width, display_.rect.height);
            update();
        };
        switch (e->key()) {
            case Qt::Key_Escape: owner_->finish(this, false); break;
            case Qt::Key_Return:
            case Qt::Key_Enter: owner_->finish(this, true); break;
            case Qt::Key_Left: nudge(-step, 0); break;
            case Qt::Key_Right: nudge(step, 0); break;
            case Qt::Key_Up: nudge(0, -step); break;
            case Qt::Key_Down: nudge(0, step); break;
            default: QWidget::keyPressEvent(e);
        }
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const double s = double(width()) / display_.rect.width;
        const QRectF r(region_.x() * s, region_.y() * s, region_.width() * s, region_.height() * s);
        QPainterPath shade;
        shade.addRect(rect());
        if (!region_.isEmpty()) {
            QPainterPath hole;
            hole.addRect(r);
            shade -= hole;
            p.fillRect(r, QColor(0, 0, 0, 1));  // fully transparent pixels would let clicks through
        }
        p.fillPath(shade, QColor(8, 6, 14, 150));
        const auto pill = [&](const QString& text, QPointF at) {
            const QRectF box(at.x(), at.y(), p.fontMetrics().horizontalAdvance(text) + 20, 26);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0x1D, 0x1B, 0x24, 0xF0));
            p.drawRoundedRect(box, 6, 6);
            p.setPen(theme::kText);
            p.drawText(box, Qt::AlignCenter, text);
            p.setRenderHint(QPainter::Antialiasing, false);
        };
        const QString help = region_.isEmpty() ? tr("Drag to select a region. Double-click selects the whole display. Esc cancels.")
                                               : tr("Enter confirms. Arrow keys move, Shift+arrows resize, Esc cancels.");
        pill(help, {(width() - p.fontMetrics().horizontalAdvance(help) - 20) / 2.0, 24});
        if (region_.isEmpty()) return;
        p.setPen(QPen(theme::kAccent, 1));
        p.setBrush(Qt::NoBrush);
        p.drawRect(r.adjusted(-1, -1, 0, 0));
        pill(QStringLiteral("%1 × %2").arg(region_.width()).arg(region_.height()), {r.left(), r.bottom() + 34 < height() ? r.bottom() + 8 : r.bottom() - 34});
    }

private:
    RegionSelector* owner_;
    pc::DisplayInfo display_;
    QRect region_;
    QPoint start_;
    bool dragging_ = false;
};

RegionSelector::RegionSelector(QObject* parent) : QObject(parent) {}
RegionSelector::~RegionSelector() { qDeleteAll(panes_); }

void RegionSelector::begin() {
    if (!panes_.isEmpty()) return;
    for (const auto& d : pc::listDisplays()) panes_ << new Pane(this, d);
    if (panes_.isEmpty()) {
        Q_EMIT cancelled();
        return;
    }
    for (auto* p : panes_) p->place();
    panes_.first()->activateWindow();
    panes_.first()->setFocus();
}

void RegionSelector::finish(Pane* pane, bool accept) {
    const QRect region = pane->region();
    if (accept && (region.width() < 16 || region.height() < 16)) return;
    const auto name = QString::fromStdWString(pane->display().name);
    for (auto* p : std::exchange(panes_, {})) {
        p->hide();
        p->deleteLater();
    }
    if (accept) Q_EMIT selected(name, region);
    else Q_EMIT cancelled();
}
