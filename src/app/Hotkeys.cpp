#include "Hotkeys.h"

#include <QCoreApplication>

#include <windows.h>

namespace {

UINT virtualKey(Qt::Key key) {
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24) return UINT(VK_F1 + (key - Qt::Key_F1));
    if ((key >= Qt::Key_A && key <= Qt::Key_Z) || (key >= Qt::Key_0 && key <= Qt::Key_9)) return UINT(key);
    switch (key) {
        case Qt::Key_Print: return VK_SNAPSHOT;
        case Qt::Key_Pause: return VK_PAUSE;
        case Qt::Key_ScrollLock: return VK_SCROLL;
        case Qt::Key_Insert: return VK_INSERT;
        case Qt::Key_Delete: return VK_DELETE;
        case Qt::Key_Home: return VK_HOME;
        case Qt::Key_End: return VK_END;
        case Qt::Key_PageUp: return VK_PRIOR;
        case Qt::Key_PageDown: return VK_NEXT;
        case Qt::Key_Left: return VK_LEFT;
        case Qt::Key_Right: return VK_RIGHT;
        case Qt::Key_Up: return VK_UP;
        case Qt::Key_Down: return VK_DOWN;
        case Qt::Key_Space: return VK_SPACE;
        default: break;
    }
    // Punctuation depends on the keyboard layout.
    if (key > 0x20 && key < 0xFFFF) {
        const SHORT scan = VkKeyScanW(WCHAR(key));
        if (scan != -1) return LOBYTE(scan);
    }
    return 0;
}

}  // namespace

Hotkeys::Hotkeys(QObject* parent) : QObject(parent) { QCoreApplication::instance()->installNativeEventFilter(this); }

Hotkeys::~Hotkeys() {
    for (const auto& [id, action] : actions_) UnregisterHotKey(nullptr, id);
    if (auto* app = QCoreApplication::instance()) app->removeNativeEventFilter(this);
}

bool Hotkeys::set(int id, const QKeySequence& keys, std::function<void()> action) {
    if (actions_.erase(id)) UnregisterHotKey(nullptr, id);
    if (keys.isEmpty()) return true;
    const auto combination = keys[0];
    const UINT key = virtualKey(combination.key());
    if (!key) return false;
    const auto m = combination.keyboardModifiers();
    UINT modifiers = MOD_NOREPEAT;
    if (m & Qt::ControlModifier) modifiers |= MOD_CONTROL;
    if (m & Qt::ShiftModifier) modifiers |= MOD_SHIFT;
    if (m & Qt::AltModifier) modifiers |= MOD_ALT;
    if (m & Qt::MetaModifier) modifiers |= MOD_WIN;
    if (!RegisterHotKey(nullptr, id, modifiers, key)) return false;
    actions_[id] = std::move(action);
    return true;
}

bool Hotkeys::nativeEventFilter(const QByteArray&, void* message, qintptr*) {
    const auto* msg = static_cast<const MSG*>(message);
    if (msg->message != WM_HOTKEY) return false;
    const auto it = actions_.find(int(msg->wParam));
    if (it == actions_.end()) return false;
    it->second();
    return true;
}
