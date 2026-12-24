#pragma once

#include "CapturePipeline.h"
#include "Theme.h"

#include <QAbstractButton>
#include <QComboBox>
#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QWidget>

#include <functional>
#include <memory>

// On/off switch with keyboard focus ring.
class Switch : public QAbstractButton {
    Q_OBJECT
public:
    explicit Switch(QWidget* parent = nullptr);
    QSize sizeHint() const override { return {36, 20}; }

protected:
    void paintEvent(QPaintEvent*) override;
};

// Peak meter in decibels with a slow fall-off.
class LevelMeter : public QWidget {
    Q_OBJECT
public:
    explicit LevelMeter(QWidget* parent = nullptr);
    void setPeak(float linear);
    void setActive(bool active);
    QSize sizeHint() const override { return {120, 6}; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    float shown_ = 0;  // 0..1 along the bar
    bool active_ = true;
};

// Heading that shows or hides its content.
class CollapsibleSection : public QWidget {
    Q_OBJECT
public:
    CollapsibleSection(const QString& title, QWidget* content, bool open, QWidget* parent = nullptr);
    void expand() { header_->setChecked(true); }

private:
    QPushButton* header_;
    QWidget* content_;
};

// Round record button; turns into a stop square while recording.
class RecordButton : public QAbstractButton {
    Q_OBJECT
public:
    explicit RecordButton(QWidget* parent = nullptr);
    void setRecording(bool recording);
    QSize sizeHint() const override { return {52, 52}; }

protected:
    void paintEvent(QPaintEvent*) override;

private:
    bool recording_ = false;
};

// Dismissible message with an optional action.
class Banner : public QFrame {
    Q_OBJECT
public:
    enum Level { Info, Warning, Error };
    explicit Banner(QWidget* parent = nullptr);
    void present(Level level, const QString& text, const QString& action = {}, std::function<void()> onAction = {});

private:
    QLabel* icon_;
    QLabel* text_;
    QPushButton* action_;
    std::function<void()> callback_;
};

// Hosts the native child window the capture pipeline draws the live picture into. A new child is
// made for every pipeline because a window can only ever belong to one flip-model swap chain.
class PreviewWidget : public QWidget {
    Q_OBJECT
public:
    explicit PreviewWidget(QWidget* parent = nullptr);
    ~PreviewWidget() override;

    const std::shared_ptr<pc::PreviewTarget>& target() const { return target_; }
    // Fresh surface for a new pipeline.
    void renewSurface();
    void setShowing(bool showing, const QString& placeholder = {});
    // Size of the recorded picture, to translate mouse positions while placing the webcam.
    void setPictureSize(QSize size) { picture_ = size; }
    QSize pictureSize() const { return picture_; }
    void setWebcamPlacement(bool enabled) { placing_ = enabled; }

Q_SIGNALS:
    // Position inside the picture, 0..1 in both directions.
    void webcamDragged(QPointF position);

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void showEvent(QShowEvent*) override;
    void hideEvent(QHideEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;

private:
    void updateGeometryOfSurface();
    std::shared_ptr<pc::PreviewTarget> target_ = std::make_shared<pc::PreviewTarget>();
    HWND surface_ = nullptr;
    bool showing_ = false;
    bool placing_ = false;
    QSize picture_;
    QString placeholder_;
};

QToolButton* makeButton(theme::Glyph glyph, const QString& tip, const char* style, int size, QWidget* parent);
QLabel* makeLabel(const QString& text, const char* style, QWidget* parent = nullptr);
// A label on the left, a control on the right, connected for screen readers.
QWidget* makeRow(const QString& label, QWidget* control, QWidget* parent = nullptr);

// Combo box that ignores the mouse wheel unless it has the focus, so scrolling a panel never
// changes a setting.
class CalmComboBox : public QComboBox {
    Q_OBJECT
public:
    explicit CalmComboBox(QWidget* parent = nullptr);
    void addChoice(const QString& text, const QVariant& value) { addItem(text, value); }
    void select(const QVariant& value);
protected:
    void wheelEvent(QWheelEvent* e) override;
};

QString formatDuration(double seconds);
QString formatBytes(double bytes);
