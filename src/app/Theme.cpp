#include "Theme.h"

#include <QApplication>
#include <QFont>
#include <QIconEngine>
#include <QPainter>
#include <QPalette>
#include <QStyleFactory>

namespace theme {
namespace {

class GlyphEngine final : public QIconEngine {
public:
    GlyphEngine(Glyph glyph, QColor color) : glyph_(glyph), color_(std::move(color)) {}
    void paint(QPainter* p, const QRect& rect, QIcon::Mode mode, QIcon::State) override {
        QColor c = color_;
        if (mode == QIcon::Disabled) c.setAlpha(90);
        drawGlyph(*p, rect, glyph_, c, rect.height());
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        QPixmap px(size);
        px.fill(Qt::transparent);
        QPainter p(&px);
        paint(&p, QRect(QPoint(), size), mode, state);
        return px;
    }
    QIconEngine* clone() const override { return new GlyphEngine(*this); }

private:
    Glyph glyph_;
    QColor color_;
};

const char* const kStyle = R"(
* { outline: none; }
QWidget { color: #ECEAF3; }
QMainWindow, QDialog, #page { background: #100F14; }
QToolTip { background: #23212B; color: #ECEAF3; border: 1px solid #3A3646; padding: 5px 7px; }

#cameraBar { background: #1D1B26; border: 1px solid #3A3550; border-radius: 8px; }
#rail { background: #18171E; border-right: 1px solid #26242E; }
#rail QToolButton { border: none; border-radius: 8px; color: #A39FB2; padding: 8px 2px 6px 2px; font-size: 11px; }
#rail QToolButton:hover { background: #211F29; color: #ECEAF3; }
#rail QToolButton:checked { background: #2B2640; color: #ECEAF3; }
#rail QToolButton:focus { border: 1px solid #9278F4; }

#panel { background: #18171E; border-left: 1px solid #26242E; }
#panel QScrollArea, #panel QScrollArea > QWidget > QWidget, #plain, #plain > QWidget > QWidget { background: transparent; border: none; }
QLabel#heading { font-size: 20px; font-weight: 600; }
QLabel#section { font-size: 13px; font-weight: 600; }
QLabel#muted, QLabel#fieldLabel { color: #A39FB2; }
QLabel#statValue { font-size: 13px; }
QLabel#statName { color: #8B8799; font-size: 11px; }
QLabel#clock { font-size: 26px; font-weight: 600; }

QPushButton { background: #23212B; border: 1px solid #34313F; border-radius: 6px; padding: 6px 14px; min-height: 18px; }
QPushButton:hover { background: #2B2835; }
QPushButton:pressed { background: #1D1B24; }
QPushButton:disabled { color: #6B6779; background: #1B1A21; border-color: #26242E; }
QPushButton:focus { border-color: #9278F4; }
QPushButton#primary { background: #6F55D9; border-color: #6F55D9; }
QPushButton#primary:hover { background: #7D63E6; }
QPushButton#primary:focus { border-color: #D9D0FF; }
QPushButton#link { background: transparent; border: none; color: #B3A2FA; padding: 4px 6px; }
QPushButton#link:hover { color: #D0C5FF; }
QPushButton#link:focus { text-decoration: underline; }
QPushButton#section { background: transparent; border: 1px solid transparent; border-radius: 6px; text-align: left; padding: 6px 4px; font-size: 13px; font-weight: 600; }
QPushButton#section:hover { background: #211F29; }
QPushButton#section:focus { border-color: #9278F4; }

QPushButton#segment { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 5px 12px; color: #A39FB2; }
QPushButton#segment:hover { color: #ECEAF3; }
QPushButton#segment:checked { background: #2F2947; color: #ECEAF3; }
QPushButton#segment:focus { border-color: #9278F4; }
#segments { background: #18171E; border: 1px solid #26242E; border-radius: 8px; }

QToolButton#round { background: #23212B; border: 1px solid #34313F; border-radius: 20px; }
QToolButton#round:hover { background: #2E2B39; }
QToolButton#round:disabled { background: #18171E; border-color: #23212B; }
QToolButton#round:focus { border-color: #9278F4; }
QToolButton#flat { background: transparent; border: 1px solid transparent; border-radius: 6px; padding: 4px; }
QToolButton#flat:hover { background: #2B2835; }
QToolButton#flat:focus { border-color: #9278F4; }

QComboBox, QSpinBox, QLineEdit, QKeySequenceEdit QLineEdit {
    background: #211F29; border: 1px solid #34313F; border-radius: 6px; padding: 5px 9px; min-height: 18px;
    selection-background-color: #6F55D9; }
QComboBox:hover, QSpinBox:hover, QLineEdit:hover { border-color: #474255; }
QComboBox:focus, QSpinBox:focus, QLineEdit:focus { border-color: #9278F4; }
QComboBox:disabled, QSpinBox:disabled, QLineEdit:disabled { color: #6B6779; background: #1B1A21; border-color: #26242E; }
QComboBox::drop-down { border: none; width: 24px; }
QComboBox::down-arrow { image: url(:/chevron-down.png); width: 12px; height: 12px; }
QComboBox QAbstractItemView { background: #211F29; border: 1px solid #3A3646; padding: 4px; selection-background-color: #3A3258; }
QComboBox QAbstractItemView::item { min-height: 26px; padding: 0 6px; }
QSpinBox { padding-right: 4px; }
QSpinBox::up-button, QSpinBox::down-button { width: 0; }

QSlider { min-height: 20px; }
QSlider::groove:horizontal { height: 4px; background: #34313F; border-radius: 2px; }
QSlider::sub-page:horizontal { background: #7D66DC; border-radius: 2px; }
QSlider::handle:horizontal { background: #ECEAF3; width: 14px; height: 14px; margin: -5px 0; border-radius: 7px; }
QSlider::handle:horizontal:focus { background: #B9A8FF; }
QSlider::sub-page:horizontal:disabled { background: #34313F; }
QSlider::handle:horizontal:disabled { background: #6B6779; }

QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical { background: #3A3646; border-radius: 3px; min-height: 32px; }
QScrollBar::handle:vertical:hover { background: #4E495E; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; width: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QScrollBar:horizontal { height: 0; }

QListView { background: transparent; border: none; }
QProgressBar { background: #23212B; border: none; border-radius: 2px; max-height: 4px; }
QProgressBar::chunk { background: #9278F4; border-radius: 2px; }
QMenu { background: #211F29; border: 1px solid #3A3646; padding: 5px; }
QMenu::item { padding: 6px 22px 6px 12px; border-radius: 4px; }
QMenu::item:selected { background: #3A3258; }
QMenu::item:disabled { color: #6B6779; }
QMenu::separator { height: 1px; background: #34313F; margin: 5px 6px; }

#banner { background: #2A2432; border: 1px solid #453A5C; border-radius: 8px; }
#banner[level="warning"] { background: #2C2619; border-color: #54451F; }
#banner[level="error"] { background: #321C20; border-color: #66303A; }
)";

}  // namespace

void drawGlyph(QPainter& p, const QRect& rect, Glyph glyph, const QColor& color, int pixelSize) {
    QFont font(QStringLiteral("Segoe MDL2 Assets"));
    font.setPixelSize(pixelSize);
    p.save();
    p.setRenderHint(QPainter::TextAntialiasing);
    p.setFont(font);
    p.setPen(color);
    p.drawText(rect, Qt::AlignCenter, QString(QChar(char16_t(glyph))));
    p.restore();
}

QIcon icon(Glyph glyph, const QColor& color) { return QIcon(new GlyphEngine(glyph, color)); }

void apply(QApplication& app) {
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QFont font(QStringLiteral("Segoe UI"));
    font.setPixelSize(13);
    app.setFont(font);
    QPalette p;
    p.setColor(QPalette::Window, kBackground);
    p.setColor(QPalette::Base, kSurface);
    p.setColor(QPalette::AlternateBase, kRaised);
    p.setColor(QPalette::Button, kRaised);
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::ToolTipText}) p.setColor(role, kText);
    p.setColor(QPalette::PlaceholderText, QColor(0x8B, 0x87, 0x99));
    p.setColor(QPalette::Highlight, QColor(0x6F, 0x55, 0xD9));
    p.setColor(QPalette::HighlightedText, Qt::white);
    app.setPalette(p);
    app.setStyleSheet(QString::fromLatin1(kStyle));
}

}  // namespace theme
