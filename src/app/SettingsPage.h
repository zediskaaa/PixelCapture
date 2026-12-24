#pragma once

#include "Controller.h"
#include "Widgets.h"

#include <QLineEdit>

class QKeySequenceEdit;
class QVBoxLayout;

class SettingsPage : public QWidget {
    Q_OBJECT
public:
    explicit SettingsPage(Controller& controller, QWidget* parent = nullptr);
    // Marks shortcuts Windows refused because another program owns them.
    void setHotkeyConflicts(const QStringList& conflicts);

Q_SIGNALS:
    void hotkeysChanged();
    void windowOptionsChanged();

private:
    QWidget* toggle(const QString& label, const QString& hint, bool& value, std::function<void()> after = {});
    void updateEncoders();

    Controller& controller_;
    AppSettings& settings_;
    QLabel* conflicts_;
    QWidget* encoderList_;
    QPushButton* retest_;
};
