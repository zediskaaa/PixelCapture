#include "Widgets.h"

#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using theme::Glyph;

Switch::Switch(QWidget* parent) : QAbstractButton(parent) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void Switch::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) p.setOpacity(0.45);
    const QRectF track = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
    p.setPen(hasFocus() ? QPen(QColor(0xD9, 0xD0, 0xFF), 1.5) : QPen(isChecked() ? QColor(0x7D, 0x63, 0xE6) : QColor(0x4A, 0x46, 0x58), 1));
    p.setBrush(isChecked() ? QColor(0x7D, 0x63, 0xE6) : QColor(0x2B, 0x28, 0x35));
    p.drawRoundedRect(track, track.height() / 2, track.height() / 2);
    const double d = track.height() - 6;
    const bool right = isChecked() != (layoutDirection() == Qt::RightToLeft);
    p.setPen(Qt::NoPen);
    p.setBrush(isChecked() ? QColor(Qt::white) : QColor(0xA3, 0x9F, 0xB2));
    p.drawEllipse(QRectF(right ? track.right() - 3 - d : track.left() + 3, track.top() + 3, d, d));
}

LevelMeter::LevelMeter(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFixedHeight(6);
}

void LevelMeter::setActive(bool active) {
    if (active_ == active) return;
    active_ = active;
    if (!active) shown_ = 0;
    update();
}

void LevelMeter::setPeak(float linear) {
    // -60 dB .. 0 dB across the width.
    const float db = linear > 0.001f ? 20 * std::log10(linear) : -60.0f;
    const float level = std::clamp((db + 60) / 60, 0.0f, 1.0f);
    const float next = std::max(level, shown_ - 0.045f);
    if (std::abs(next - shown_) * float(width()) < 0.5f) return;
    shown_ = next;
    update();
}

void LevelMeter::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0x2B, 0x28, 0x35));
    p.drawRoundedRect(rect(), 3, 3);
    if (!active_ || shown_ <= 0) return;
    const double w = width() * double(shown_);
    p.setClipRect(QRectF(0, 0, w, height()));
    p.setBrush(theme::kGood);
    p.drawRoundedRect(rect(), 3, 3);
    // Above -12 dB and -3 dB.
    p.setClipRect(QRectF(width() * 0.8, 0, std::max(0.0, w - width() * 0.8), height()));
    p.setBrush(theme::kWarning);
    p.drawRoundedRect(rect(), 3, 3);
    p.setClipRect(QRectF(width() * 0.95, 0, std::max(0.0, w - width() * 0.95), height()));
    p.setBrush(theme::kRecord);
    p.drawRoundedRect(rect(), 3, 3);
}

CollapsibleSection::CollapsibleSection(const QString& title, QWidget* content, bool open, QWidget* parent)
    : QWidget(parent), header_(new QPushButton(title, this)), content_(content) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    header_->setObjectName(QStringLiteral("section"));
    header_->setCheckable(true);
    header_->setChecked(open);
    header_->setIconSize({10, 10});
    layout->addWidget(header_);
    layout->addWidget(content_);
    const auto show = [this](bool on) {
        header_->setIcon(theme::icon(on ? Glyph::Down : Glyph::Right, theme::kMuted));
        content_->setVisible(on);
    };
    connect(header_, &QPushButton::toggled, this, show);
    show(open);
}

RecordButton::RecordButton(QWidget* parent) : QAbstractButton(parent) {
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setFixedSize(sizeHint());
    setRecording(false);
}

void RecordButton::setRecording(bool recording) {
    recording_ = recording;
    setAccessibleName(recording ? tr("Stop recording") : tr("Start recording"));
    setToolTip(accessibleName());
    update();
}

void RecordButton::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) p.setOpacity(0.45);
    const QRectF ring = QRectF(rect()).adjusted(2, 2, -2, -2);
    p.setPen(QPen(hasFocus() ? QColor(0xD9, 0xD0, 0xFF) : QColor(0x57, 0x52, 0x68), 2));
    p.setBrush(theme::kSurface);
    p.drawEllipse(ring);
    p.setPen(Qt::NoPen);
    p.setBrush(isDown() ? theme::kRecord.darker(125) : underMouse() ? theme::kRecord.lighter(112) : theme::kRecord);
    const QPointF c = ring.center();
    if (recording_) p.drawRoundedRect(QRectF(c.x() - 9, c.y() - 9, 18, 18), 3, 3);
    else p.drawEllipse(c, 17, 17);
}

Banner::Banner(QWidget* parent) : QFrame(parent), icon_(new QLabel(this)), text_(new QLabel(this)), action_(new QPushButton(this)) {
    setObjectName(QStringLiteral("banner"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(12, 8, 6, 8);
    layout->setSpacing(10);
    text_->setWordWrap(true);
    text_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    action_->setObjectName(QStringLiteral("link"));
    auto* close = makeButton(Glyph::Close, tr("Dismiss"), "flat", 10, this);
    layout->addWidget(icon_, 0, Qt::AlignTop);
    layout->addWidget(text_, 1);
    layout->addWidget(action_);
    layout->addWidget(close, 0, Qt::AlignTop);
    connect(close, &QToolButton::clicked, this, &QWidget::hide);
    connect(action_, &QPushButton::clicked, this, [this] {
        hide();
        if (callback_) callback_();
    });
    hide();
}

void Banner::present(Level level, const QString& text, const QString& action, std::function<void()> onAction) {
    static const char* const names[] = {"info", "warning", "error"};
    setProperty("level", QLatin1String(names[level]));
    style()->unpolish(this);
    style()->polish(this);
    const QColor color = level == Error ? theme::kRecord : level == Warning ? theme::kWarning : theme::kAccent;
    icon_->setPixmap(theme::icon(level == Info ? Glyph::Info : Glyph::Warning, color).pixmap(QSize(16, 16), devicePixelRatioF()));
    text_->setText(text);
    action_->setText(action);
    action_->setVisible(!action.isEmpty());
    callback_ = std::move(onAction);
    show();
}

// ---------------------------------------------------------------- preview

PreviewWidget::PreviewWidget(QWidget* parent) : QWidget(parent) {
    setMinimumSize(320, 180);
    setAttribute(Qt::WA_OpaquePaintEvent);
}

PreviewWidget::~PreviewWidget() {
    target_->visible = false;
    target_->window = nullptr;
    if (surface_) DestroyWindow(surface_);
}

void PreviewWidget::renewSurface() {
    static const ATOM windowClass = [] {
        WNDCLASSW wc{};
        wc.lpfnWndProc = [](HWND w, UINT m, WPARAM a, LPARAM b) -> LRESULT {
            // Mouse input belongs to the Qt widget underneath.
            if (m == WM_NCHITTEST) return HTTRANSPARENT;
            if (m == WM_ERASEBKGND) return 1;
            return DefWindowProcW(w, m, a, b);
        };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"PixelCapturePreview";
        return RegisterClassW(&wc);
    }();
    const HWND old = surface_;
    // The previous pipeline may still be running; it must not touch the new surface.
    target_->visible = false;
    target_->window = nullptr;
    target_ = std::make_shared<pc::PreviewTarget>();
    surface_ = CreateWindowExW(WS_EX_NOPARENTNOTIFY, MAKEINTATOM(windowClass), L"", WS_CHILD, 0, 0, 16, 16, reinterpret_cast<HWND>(winId()), nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    target_->window = surface_;
    updateGeometryOfSurface();
    if (old) DestroyWindow(old);
}

void PreviewWidget::setShowing(bool showing, const QString& placeholder) {
    showing_ = showing;
    placeholder_ = placeholder;
    updateGeometryOfSurface();
    update();
}

void PreviewWidget::updateGeometryOfSurface() {
    const double dpr = devicePixelRatioF();
    const int w = int(std::lround(width() * dpr)), h = int(std::lround(height() * dpr));
    target_->width = w;
    target_->height = h;
    const bool on = showing_ && isVisible() && !window()->isMinimized();
    target_->visible = on;
    if (surface_) {
        MoveWindow(surface_, 0, 0, w, h, FALSE);
        ShowWindow(surface_, on ? SW_SHOWNA : SW_HIDE);
    }
}

void PreviewWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(0x0B, 0x0A, 0x0F));
    if (showing_ || placeholder_.isEmpty()) return;
    p.setPen(theme::kMuted);
    p.drawText(rect().adjusted(40, 0, -40, 0), int(Qt::AlignCenter) | int(Qt::TextWordWrap), placeholder_);
}

void PreviewWidget::resizeEvent(QResizeEvent*) { updateGeometryOfSurface(); }
void PreviewWidget::showEvent(QShowEvent*) { updateGeometryOfSurface(); }
void PreviewWidget::hideEvent(QHideEvent*) { updateGeometryOfSurface(); }

void PreviewWidget::mousePressEvent(QMouseEvent* e) { mouseMoveEvent(e); }

void PreviewWidget::mouseMoveEvent(QMouseEvent* e) {
    if (!placing_ || !(e->buttons() & Qt::LeftButton) || picture_.isEmpty()) return;
    const QSizeF shown = QSizeF(picture_).scaled(QSizeF(size()), Qt::KeepAspectRatio);
    const QPointF corner((width() - shown.width()) / 2, (height() - shown.height()) / 2);
    const QPointF at = e->position() - corner;
    Q_EMIT webcamDragged({std::clamp(at.x() / shown.width(), 0.0, 1.0), std::clamp(at.y() / shown.height(), 0.0, 1.0)});
}

// ---------------------------------------------------------------- helpers

QToolButton* makeButton(Glyph glyph, const QString& tip, const char* style, int size, QWidget* parent) {
    auto* b = new QToolButton(parent);
    b->setObjectName(QLatin1String(style));
    b->setIcon(theme::icon(glyph));
    b->setIconSize({size, size});
    b->setToolTip(tip);
    b->setAccessibleName(tip);
    b->setCursor(Qt::PointingHandCursor);
    b->setFocusPolicy(Qt::StrongFocus);
    if (qstrcmp(style, "round") == 0) b->setFixedSize(40, 40);
    return b;
}

QLabel* makeLabel(const QString& text, const char* style, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setObjectName(QLatin1String(style));
    return l;
}

QWidget* makeRow(const QString& label, QWidget* control, QWidget* parent) {
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    auto* text = makeLabel(label, "fieldLabel", row);
    text->setBuddy(control);
    control->setAccessibleName(label);
    const bool wide = control->sizePolicy().horizontalPolicy() != QSizePolicy::Fixed;
    layout->addWidget(text, wide ? 2 : 1);
    layout->addWidget(control, wide ? 3 : 0);
    return row;
}

CalmComboBox::CalmComboBox(QWidget* parent) : QComboBox(parent) {
    setFocusPolicy(Qt::StrongFocus);
    // Long device names must not widen the panel.
    setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    setMinimumContentsLength(6);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void CalmComboBox::select(const QVariant& value) {
    const int i = findData(value);
    if (i >= 0) setCurrentIndex(i);
}

void CalmComboBox::wheelEvent(QWheelEvent* e) {
    if (hasFocus()) QComboBox::wheelEvent(e);
    else e->ignore();
}

QString formatDuration(double seconds) {
    const auto s = qint64(std::max(0.0, seconds));
    return QStringLiteral("%1:%2:%3").arg(s / 3600, 2, 10, QLatin1Char('0')).arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0'));
}

QString formatBytes(double b) {
    if (b >= 1024.0 * 1024 * 1024) return QStringLiteral("%1 GB").arg(b / (1024.0 * 1024 * 1024), 0, 'f', b < 100.0 * 1024 * 1024 * 1024 ? 1 : 0);
    if (b >= 1024.0 * 1024) return QStringLiteral("%1 MB").arg(b / (1024.0 * 1024), 0, 'f', b < 100.0 * 1024 * 1024 ? 1 : 0);
    return QStringLiteral("%1 KB").arg(b / 1024, 0, 'f', 0);
}
