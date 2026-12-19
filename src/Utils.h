#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <commdlg.h>
#include <shlwapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace qs {

// Theme colors (WeChat-inspired crisp Windows 11 palette)
constexpr COLORREF kAccentGreenRef = RGB(0x07, 0xC1, 0x60);
inline Gdiplus::Color AccentGreen(BYTE alpha = 255) {
    return Gdiplus::Color(alpha, 0x07, 0xC1, 0x60);
}

inline int RectWidth(const RECT& r) { return r.right - r.left; }
inline int RectHeight(const RECT& r) { return r.bottom - r.top; }

inline RECT NormalizeRect(int x1, int y1, int x2, int y2) {
    RECT r{};
    r.left = std::min(x1, x2);
    r.top = std::min(y1, y2);
    r.right = std::max(x1, x2);
    r.bottom = std::max(y1, y2);
    return r;
}

inline RECT ClampRectToBounds(RECT r, int maxW, int maxH) {
    r.left = std::clamp<LONG>(r.left, 0, maxW);
    r.top = std::clamp<LONG>(r.top, 0, maxH);
    r.right = std::clamp<LONG>(r.right, 0, maxW);
    r.bottom = std::clamp<LONG>(r.bottom, 0, maxH);
    if (r.right < r.left) std::swap(r.left, r.right);
    if (r.bottom < r.top) std::swap(r.top, r.bottom);
    return r;
}

inline bool PointInRect(int x, int y, const RECT& r) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

inline UINT GetDpiForPoint(POINT screenPt) {
    HMONITOR hMon = MonitorFromPoint(screenPt, MONITOR_DEFAULTTONEAREST);
    if (hMon) {
        using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static auto pGetDpiForMonitor = []() -> GetDpiForMonitorFn {
            HMODULE hShcore = LoadLibraryW(L"shcore.dll");
            return hShcore ? reinterpret_cast<GetDpiForMonitorFn>(GetProcAddress(hShcore, "GetDpiForMonitor")) : nullptr;
        }();
        if (pGetDpiForMonitor) {
            UINT dpiX = 96, dpiY = 96;
            if (SUCCEEDED(pGetDpiForMonitor(hMon, 0 /* MDT_EFFECTIVE_DPI */, &dpiX, &dpiY))) {
                return dpiX;
            }
        }
    }
    return 96;
}

inline int ScaleByDpi(int px96, UINT dpi) {
    return MulDiv(px96, static_cast<int>(dpi), 96);
}

inline float ScaleByDpiF(float px96, UINT dpi) {
    return px96 * (static_cast<float>(dpi) / 96.0f);
}

// Apply Windows 11 rounded corners + dark/light caption hint when available
inline void ApplyWin11WindowStyle(HWND hwnd, bool rounded = true) {
    if (rounded) {
        constexpr DWORD kDwmwaWindowCornerPreference = 33;
        DWORD pref = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &pref, sizeof(pref));
    }
}

// Create rounded rectangle GraphicsPath
inline void AddRoundedRectPath(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float radius) {
    float r = std::min(radius, std::min(w, h) * 0.5f);
    if (r <= 0.5f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    float d = r * 2.0f;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

// Format virtual-key + modifiers into readable hotkey string like "Alt + Q"
inline std::wstring FormatHotkey(UINT modifiers, UINT vk) {
    std::wstring s;
    if (modifiers & MOD_CONTROL) s += L"Ctrl+";
    if (modifiers & MOD_ALT)     s += L"Alt+";
    if (modifiers & MOD_SHIFT)   s += L"Shift+";
    if (modifiers & MOD_WIN)     s += L"Win+";

    if (vk >= 'A' && vk <= 'Z') {
        s.push_back(static_cast<wchar_t>(vk));
    } else if (vk >= '0' && vk <= '9') {
        s.push_back(static_cast<wchar_t>(vk));
    } else if (vk >= VK_F1 && vk <= VK_F24) {
        s += L"F" + std::to_wstring(vk - VK_F1 + 1);
    } else if (vk == VK_SNAPSHOT) {
        s += L"PrintScreen";
    } else if (vk == VK_SPACE) {
        s += L"Space";
    } else if (vk == VK_OEM_3) {
        s += L"`";
    } else {
        UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        wchar_t name[64] = {};
        if (scan && GetKeyNameTextW(static_cast<LONG>(scan << 16), name, 64) > 0) {
            s += name;
        } else {
            wchar_t buf[32] = {};
            wsprintfW(buf, L"VK_%02X", vk);
            s += buf;
        }
    }
    return s;
}

inline bool CopyUnicodeTextToClipboard(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hMem) {
        CloseClipboard();
        return false;
    }
    void* ptr = GlobalLock(hMem);
    if (ptr) {
        memcpy(ptr, text.c_str(), bytes);
        GlobalUnlock(hMem);
        SetClipboardData(CF_UNICODETEXT, hMem);
    } else {
        GlobalFree(hMem);
    }
    CloseClipboard();
    return ptr != nullptr;
}

inline std::wstring GetExePath() {
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, len);
}

inline std::wstring GetExeDir() {
    std::wstring p = GetExePath();
    auto pos = p.find_last_of(L"\\/");
    return pos != std::wstring::npos ? p.substr(0, pos) : L".";
}

} // namespace qs
