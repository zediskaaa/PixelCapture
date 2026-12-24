#pragma once

#include "Controller.h"

#include <QLabel>
#include <QPointer>
#include <QToolButton>
#include <QWidget>

// Keeps a window out of every screen capture, including ours. Windows 10 2004 or newer.
// Returns whether the window really is in the requested state: Windows refuses to hide windows
// with per-pixel transparency, so anything that must stay out of recordings has to be opaque.
bool excludeFromCapture(QWidget* window, bool exclude);

// Whether another program, such as a game, fills its whole display. A window that appears on top
// of it can end its full-screen mode, even if that window never takes the focus.
bool fullScreenProgramInFront();

// Opaque borderless window whose rounded corners are cut out of its shape.
class SolidOverlay : public QWidget {
public:
    SolidOverlay();

protected:
    bool event(QEvent*) override;
    void paintPanel(QPainter& p, const QColor& fill, const QColor& border) const;
};

// The global shortcuts that Windows accepted, as text. Empty ones are not in use.
struct Shortcuts {
    QString record, pause, screenshot, mute;
    static QString tip(const QString& text, const QString& keys) { return keys.isEmpty() ? text : text + QStringLiteral(" (") + keys + QLatin1Char(')'); }
};

// Small always-on-top bar shown while recording.
class FloatingToolbar : public SolidOverlay {
    Q_OBJECT
public:
    explicit FloatingToolbar(Controller& controller);
    void showAtSavedPosition();
    void setShortcuts(const Shortcuts& s);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;

private:
    void refresh();
    void fit();
    Controller& controller_;
    QLabel* clock_;
    QToolButton *pause_, *stop_, *shot_, *audioButton_;
    struct Row { QWidget* box; QToolButton* mute; } rows_[2];
    QWidget* audioRows_;
    Shortcuts keys_;
    QTimer timer_;
    QPoint grab_;
    int movedUp_ = 0;
};

// Warning shown while recording. Unlike a Windows notification it does not end up in the video.
class RecordingNotice : public SolidOverlay {
    Q_OBJECT
public:
    RecordingNotice();
    void present(const QString& text);

protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override { hide(); }

private:
    QLabel* text_;
    QTimer timer_;
};

// Outline just outside the recorded region.
class RegionFrame : public QWidget {
    Q_OBJECT
public:
    RegionFrame();
    void surround(const QRect& physical);
    void setPaused(bool paused);

protected:
    void paintEvent(QPaintEvent*) override;

private:
    bool paused_ = false;
};

// Large number in the middle of the recorded display.
class CountdownOverlay : public QWidget {
    Q_OBJECT
public:
    CountdownOverlay();
    void showNumber(int n, const QRect& physicalDisplay);

protected:
    void paintEvent(QPaintEvent*) override;

private:
    int number_ = 0;
};

// Covers all displays and lets the user drag out a region in physical pixels.
class RegionSelector : public QObject {
    Q_OBJECT
public:
    explicit RegionSelector(QObject* parent = nullptr);
    ~RegionSelector() override;
    void begin();

Q_SIGNALS:
    // `region` is relative to the display and in physical pixels.
    void selected(const QString& display, const QRect& region);
    void cancelled();

private:
    class Pane;
    void finish(Pane* pane, bool accept);
    QVector<Pane*> panes_;
};
