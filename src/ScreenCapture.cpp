#include "ScreenCapture.h"
#include <utility>

namespace qs {

DibBuffer::DibBuffer(DibBuffer&& other) noexcept
    : hDC_(std::exchange(other.hDC_, nullptr)),
      hBitmap_(std::exchange(other.hBitmap_, nullptr)),
      hOldBitmap_(std::exchange(other.hOldBitmap_, nullptr)),
      bits_(std::exchange(other.bits_, nullptr)),
      width_(std::exchange(other.width_, 0)),
      height_(std::exchange(other.height_, 0)) {}

DibBuffer& DibBuffer::operator=(DibBuffer&& other) noexcept {
    if (this != &other) {
        Destroy();
        hDC_ = std::exchange(other.hDC_, nullptr);
        hBitmap_ = std::exchange(other.hBitmap_, nullptr);
        hOldBitmap_ = std::exchange(other.hOldBitmap_, nullptr);
        bits_ = std::exchange(other.bits_, nullptr);
        width_ = std::exchange(other.width_, 0);
        height_ = std::exchange(other.height_, 0);
    }
    return *this;
}

bool DibBuffer::Create(int width, int height) {
    Destroy();
    if (width <= 0 || height <= 0) return false;

    HDC hScreen = GetDC(nullptr);
    if (!hScreen) return false;

    hDC_ = CreateCompatibleDC(hScreen);
    if (!hDC_) {
        ReleaseDC(nullptr, hScreen);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; // top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* pvBits = nullptr;
    hBitmap_ = CreateDIBSection(hDC_, &bmi, DIB_RGB_COLORS, &pvBits, nullptr, 0);
    ReleaseDC(nullptr, hScreen);

    if (!hBitmap_ || !pvBits) {
        Destroy();
        return false;
    }

    hOldBitmap_ = static_cast<HBITMAP>(SelectObject(hDC_, hBitmap_));
    bits_ = static_cast<uint8_t*>(pvBits);
    width_ = width;
    height_ = height;
    return true;
}

void DibBuffer::Destroy() {
    if (hDC_) {
        if (hOldBitmap_) {
            SelectObject(hDC_, hOldBitmap_);
            hOldBitmap_ = nullptr;
        }
        DeleteDC(hDC_);
        hDC_ = nullptr;
    }
    if (hBitmap_) {
        DeleteObject(hBitmap_);
        hBitmap_ = nullptr;
    }
    bits_ = nullptr;
    width_ = 0;
    height_ = 0;
}

COLORREF DibBuffer::GetPixelRGB(int x, int y) const {
    if (!IsValid()) return RGB(0, 0, 0);
    x = std::clamp(x, 0, width_ - 1);
    y = std::clamp(y, 0, height_ - 1);
    const uint8_t* p = bits_ + (static_cast<size_t>(y) * width_ + x) * 4;
    return RGB(p[2], p[1], p[0]); // BGRA -> RGB
}

DibBuffer DibBuffer::Crop(const RECT& rc) const {
    DibBuffer out;
    if (!IsValid()) return out;

    RECT c = ClampRectToBounds(rc, width_, height_);
    int w = RectWidth(c);
    int h = RectHeight(c);
    if (w <= 0 || h <= 0) return out;
    if (!out.Create(w, h)) return out;

    const int srcStride = Stride();
    const int dstStride = out.Stride();
    for (int y = 0; y < h; ++y) {
        const uint8_t* srcRow = bits_ + static_cast<size_t>(c.top + y) * srcStride + static_cast<size_t>(c.left) * 4;
        uint8_t* dstRow = out.bits_ + static_cast<size_t>(y) * dstStride;
        memcpy(dstRow, srcRow, static_cast<size_t>(dstStride));
    }
    return out;
}

namespace {

struct EnumWinCtx {
    int vx = 0;
    int vy = 0;
    int vw = 0;
    int vh = 0;
    DWORD selfPid = 0;
    std::vector<RECT>* outRects = nullptr;
};

bool IsDesktopShellWindow(HWND hwnd) {
    wchar_t cls[64] = {};
    if (GetClassNameW(hwnd, cls, 64) == 0) return false;
    return wcscmp(cls, L"Progman") == 0 ||
           wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"Shell_TrayWnd") == 0 ||
           wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
           wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 && GetWindowTextLengthW(hwnd) == 0;
}

BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumWinCtx*>(lParam);
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;

    // Skip cloaked UWP / other virtual desktop windows on Windows 11
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return TRUE;
    }

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_LAYERED) && (exStyle & WS_EX_TRANSPARENT)) {
        return TRUE;
    }
    if (exStyle & WS_EX_TOOLWINDOW) {
        // Allow visible pinned tool windows only if they belong to other apps with real size; skip tiny helpers
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == ctx->selfPid) return TRUE;
    }

    // Skip desktop background shells (taskbar is allowed if user hovers it? Actually taskbar is handy to snap! Keep taskbar, skip Progman/WorkerW)
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"EdgeUiInputTopWndClass") == 0 ||
        wcscmp(cls, L"ForegroundStaging") == 0 ||
        wcscmp(cls, L"ApplicationFrameInputSinkWindow") == 0) {
        return TRUE;
    }

    // Check layered alpha == 0 (invisible helper windows)
    if (exStyle & WS_EX_LAYERED) {
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0) {
            return TRUE;
        }
    }

    RECT rc{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &rc, sizeof(rc)))) {
        if (!GetWindowRect(hwnd, &rc)) return TRUE;
    }

    // Offset to virtual screen coordinates and clamp
    OffsetRect(&rc, -ctx->vx, -ctx->vy);
    rc = ClampRectToBounds(rc, ctx->vw, ctx->vh);
    if (RectWidth(rc) < 12 || RectHeight(rc) < 12) return TRUE;

    // Avoid duplicate identical rects
    for (const auto& existing : *ctx->outRects) {
        if (EqualRect(&existing, &rc)) return TRUE;
    }

    ctx->outRects->push_back(rc);
    return TRUE;
}

struct EnumMonCtx {
    int vx = 0;
    int vy = 0;
    std::vector<MonitorInfoItem>* out = nullptr;
};

BOOL CALLBACK EnumMonitorsProc(HMONITOR hMon, HDC, LPRECT, LPARAM lParam) {
    auto* ctx = reinterpret_cast<EnumMonCtx*>(lParam);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(hMon, &mi)) {
        MonitorInfoItem item;
        item.rcMonitor = mi.rcMonitor;
        item.rcWork = mi.rcWork;
        OffsetRect(&item.rcMonitor, -ctx->vx, -ctx->vy);
        OffsetRect(&item.rcWork, -ctx->vx, -ctx->vy);
        POINT center{
            (mi.rcMonitor.left + mi.rcMonitor.right) / 2,
            (mi.rcMonitor.top + mi.rcMonitor.bottom) / 2
        };
        item.dpi = GetDpiForPoint(center);
        ctx->out->push_back(item);
    }
    return TRUE;
}

} // namespace

bool DesktopSnapshot::CaptureAll(HWND /*ignoreOwner*/) {
    virtualX = GetSystemMetrics(SM_XVIRTUALSCREEN);
    virtualY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (width <= 0 || height <= 0) return false;

    // 1. Collect monitors
    monitors.clear();
    EnumMonCtx mctx{ virtualX, virtualY, &monitors };
    EnumDisplayMonitors(nullptr, nullptr, EnumMonitorsProc, reinterpret_cast<LPARAM>(&mctx));
    if (monitors.empty()) {
        MonitorInfoItem fallback;
        fallback.rcMonitor = { 0, 0, width, height };
        fallback.rcWork = { 0, 0, width, height };
        fallback.dpi = 96;
        monitors.push_back(fallback);
    }

    // 2. Collect visible top-level windows before our overlay exists
    windowRects.clear();
    windowRects.reserve(64);
    EnumWinCtx wctx{ virtualX, virtualY, width, height, GetCurrentProcessId(), &windowRects };
    EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(&wctx));

    // 3. Allocate orig + dim DIBs and capture entire virtual desktop in one shot
    if (!orig.Create(width, height) || !dim.Create(width, height)) {
        return false;
    }

    HDC hScreen = GetDC(nullptr);
    if (!hScreen) return false;
    BOOL ok = BitBlt(orig.DC(), 0, 0, width, height, hScreen, virtualX, virtualY, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, hScreen);
    if (!ok) return false;

    // 4. Single linear pass: force orig alpha=255 and build pre-darkened backdrop (~52% brightness)
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    uint8_t* src = orig.Bits();
    uint8_t* dst = dim.Bits();
    for (size_t i = 0; i < pixelCount; ++i) {
        const size_t o = i * 4;
        const uint8_t b = src[o + 0];
        const uint8_t g = src[o + 1];
        const uint8_t r = src[o + 2];
        src[o + 3] = 255;

        dst[o + 0] = static_cast<uint8_t>((static_cast<uint32_t>(b) * 133u) >> 8);
        dst[o + 1] = static_cast<uint8_t>((static_cast<uint32_t>(g) * 133u) >> 8);
        dst[o + 2] = static_cast<uint8_t>((static_cast<uint32_t>(r) * 133u) >> 8);
        dst[o + 3] = 255;
    }

    return true;
}

RECT DesktopSnapshot::HitTestWindow(int x, int y) const {
    for (const auto& rc : windowRects) {
        if (PointInRect(x, y, rc)) {
            return rc;
        }
    }
    return MonitorAt(x, y).rcMonitor;
}

MonitorInfoItem DesktopSnapshot::MonitorAt(int x, int y) const {
    for (const auto& m : monitors) {
        if (PointInRect(x, y, m.rcMonitor)) {
            return m;
        }
    }
    if (!monitors.empty()) return monitors.front();
    MonitorInfoItem fallback;
    fallback.rcMonitor = { 0, 0, width, height };
    fallback.rcWork = { 0, 0, width, height };
    fallback.dpi = 96;
    return fallback;
}

} // namespace qs
