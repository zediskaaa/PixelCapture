#pragma once

#include <QAbstractNativeEventFilter>
#include <QKeySequence>
#include <QObject>

#include <functional>
#include <map>

// System-wide shortcuts through RegisterHotKey. No keyboard hook is installed.
class Hotkeys : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
public:
    explicit Hotkeys(QObject* parent = nullptr);
    ~Hotkeys() override;

    // Replaces the shortcut `id`. Returns false when Windows or another program already uses it.
    bool set(int id, const QKeySequence& keys, std::function<void()> action);
    bool nativeEventFilter(const QByteArray& type, void* message, qintptr* result) override;

private:
    std::map<int, std::function<void()>> actions_;
};
