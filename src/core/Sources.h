#pragma once

#include "Types.h"

namespace pc {

struct DisplayInfo {
    std::wstring name;       // \\.\DISPLAY1
    std::wstring label;      // monitor model, when Windows knows it
    HMONITOR monitor = nullptr;
    Rect rect;               // physical pixels on the virtual desktop
    double refreshHz = 0;
    bool primary = false;
    int rotation = 0;        // quarter turns
    double scale = 1.0;      // DPI scale
    LUID adapter{};
    bool hdr = false;
    float sdrWhiteNits = 80.0f;
};

struct WindowInfo {
    HWND handle = nullptr;
    std::wstring title;
    std::wstring process;
    Size size;                 // empty while the window is minimised
    bool isProtected = false;  // the application asked Windows not to allow capture
};

std::vector<DisplayInfo> listDisplays();
std::optional<DisplayInfo> findDisplay(const std::wstring& name);  // empty name: primary
std::vector<WindowInfo> listWindows();
// Visible frame of a window in physical pixels, without the invisible resize border.
Rect windowFrame(HWND window);
bool windowIsProtected(HWND window);
// Windows draws nothing for a minimised window, so it has to be opened before it can be captured.
// Opens it without giving it the focus, below `below` when that is set. Does not wait.
void openMinimisedWindow(HWND window, HWND below = nullptr);

}  // namespace pc
