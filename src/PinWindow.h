#pragma once

#include "AppConfig.h"
#include "ScreenCapture.h"
#include <functional>
#include <memory>
#include <vector>

namespace qs {

class PinWindow {
public:
    PinWindow(HINSTANCE hInst, AppConfig& config, DibBuffer&& img, const RECT& initialScreenRect,
              std::function<void(PinWindow*)> onClosed, std::function<void()> onCloseAll);
    ~PinWindow();

    PinWindow(const PinWindow&) = delete;
    PinWindow& operator=(const PinWindow&) = delete;

    bool Show();
    void Close();
    HWND Handle() const { return hwnd_; }

private:
    static void RegisterPinClass(HINSTANCE hInst);
    static LRESULT CALLBACK WndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void ApplyScale(double newScale, POINT anchorScreen);
    void ApplyAlpha(BYTE newAlpha);
    void ShowContextMenu(POINT screenPt);

    HINSTANCE hInst_ = nullptr;
    AppConfig& config_;
    DibBuffer image_;
    std::unique_ptr<Gdiplus::Bitmap> gdipBitmap_;
    RECT initialScreenRect_{};
    HWND hwnd_ = nullptr;

    double scale_ = 1.0;
    BYTE alpha_ = 255;
    bool hovered_ = false;
    bool trackingMouse_ = false;
    bool dragging_ = false;
    POINT dragOffset_{};

    std::function<void(PinWindow*)> onClosed_;
    std::function<void()> onCloseAll_;
};

class PinManager {
public:
    PinManager(HINSTANCE hInst, AppConfig& config);
    ~PinManager();

    void AddPin(DibBuffer&& img, const RECT& screenRect);
    void CloseAll();
    size_t Count() const { return pins_.size(); }

private:
    void RemovePin(PinWindow* pin);

    HINSTANCE hInst_ = nullptr;
    AppConfig& config_;
    std::vector<std::unique_ptr<PinWindow>> pins_;
};

} // namespace qs
