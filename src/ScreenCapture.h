#pragma once

#include "Utils.h"
#include <vector>

namespace qs {

// 32-bit top-down BGRA DIBSection wrapper with direct pixel access and HDC.
class DibBuffer {
public:
    DibBuffer() = default;
    ~DibBuffer() { Destroy(); }

    DibBuffer(const DibBuffer&) = delete;
    DibBuffer& operator=(const DibBuffer&) = delete;

    DibBuffer(DibBuffer&& other) noexcept;
    DibBuffer& operator=(DibBuffer&& other) noexcept;

    bool Create(int width, int height);
    void Destroy();

    bool IsValid() const { return hBitmap_ != nullptr && bits_ != nullptr && width_ > 0 && height_ > 0; }
    int Width() const { return width_; }
    int Height() const { return height_; }
    int Stride() const { return width_ * 4; }
    HDC DC() const { return hDC_; }
    HBITMAP Bitmap() const { return hBitmap_; }
    uint8_t* Bits() { return bits_; }
    const uint8_t* Bits() const { return bits_; }

    // Safe pixel read (returns RGB COLORREF; clamps out-of-bounds)
    COLORREF GetPixelRGB(int x, int y) const;

    // Copy sub-rectangle into a new DibBuffer
    DibBuffer Crop(const RECT& rc) const;

private:
    HDC hDC_ = nullptr;
    HBITMAP hBitmap_ = nullptr;
    HBITMAP hOldBitmap_ = nullptr;
    uint8_t* bits_ = nullptr;
    int width_ = 0;
    int height_ = 0;
};

struct MonitorInfoItem {
    RECT rcMonitor{}; // Relative to virtual screen origin (0,0)
    RECT rcWork{};    // Relative to virtual screen origin (0,0)
    UINT dpi = 96;
};

struct DesktopSnapshot {
    int virtualX = 0;
    int virtualY = 0;
    int width = 0;
    int height = 0;

    DibBuffer orig; // Frozen crisp desktop (alpha normalized to 0xFF)
    DibBuffer dim;  // Pre-darkened backdrop for zero-overhead compositing

    std::vector<RECT> windowRects;         // Visible top-level windows in Z-order (front to back), virtual-origin coords
    std::vector<MonitorInfoItem> monitors; // Individual monitors, virtual-origin coords

    bool CaptureAll(HWND ignoreOwner = nullptr);
    RECT HitTestWindow(int x, int y) const;
    MonitorInfoItem MonitorAt(int x, int y) const;
};

} // namespace qs
