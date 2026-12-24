#include "VolumeControl.h"

#include "Widgets.h"

#include <QHBoxLayout>
#include <QSignalBlocker>

#include <cmath>

VolumeControl::VolumeControl(Controller& controller, pc::AudioKind kind, int sliderWidth, QWidget* parent)
    : QWidget(parent), controller_(controller), kind_(kind) {
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    slider_ = new QSlider(Qt::Horizontal, this);
    slider_->setRange(0, 200);
    slider_->setSingleStep(5);
    slider_->setPageStep(10);
    slider_->setFixedWidth(sliderWidth);
    slider_->setAccessibleName(kind == pc::AudioKind::System ? tr("System audio volume") : tr("Microphone volume"));
    slider_->setToolTip(slider_->accessibleName());
    percent_ = makeLabel({}, "muted", this);
    percent_->setFixedWidth(42);
    percent_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    layout->addWidget(slider_);
    layout->addWidget(percent_);
    connect(slider_, &QSlider::valueChanged, this, [this](int v) {
        if (std::abs(v - 100) <= 3) v = 100;  // easy to return to the original volume
        controller_.setGain(kind_, float(v) / 100);
    });
    connect(&controller_, &Controller::gainChanged, this, &VolumeControl::refresh);
    refresh();
}

void VolumeControl::refresh() {
    const int v = int(std::lround(controller_.gain(kind_) * 100));
    const QSignalBlocker quiet(slider_);
    if (std::abs(slider_->value() - v) > 3 || !slider_->isSliderDown()) slider_->setValue(v);
    percent_->setText(QStringLiteral("%1 %").arg(v));
}
