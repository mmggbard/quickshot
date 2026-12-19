#include "PinWindow.h"
#include "ImageExport.h"
#include "../res/resource.h"
#include <windowsx.h>

namespace qs {

namespace {
constexpr wchar_t kPinClassName[] = L"QuickShot_PinWindow_Class";
constexpr int kPinBorderPx = 2;
} // namespace

PinWindow::PinWindow(
    HINSTANCE hInst,
    AppConfig& config,
    DibBuffer&& img,
    const RECT& initialScreenRect,
    std::function<void(PinWindow*)> onClosed,
    std::function<void()> onCloseAll)
    : hInst_(hInst),
      config_(config),
      image_(std::move(img)),
      initialScreenRect_(initialScreenRect),
      onClosed_(std::move(onClosed)),
      onCloseAll_(std::move(onCloseAll))
{
    if (image_.IsValid()) {
        gdipBitmap_ = std::make_unique<Gdiplus::Bitmap>(
            image_.Width(), image_.Height(), image_.Stride(),
            PixelFormat32bppRGB, image_.Bits());
    }
}

PinWindow::~PinWindow() {
    if (hwnd_) {
        HWND w = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(w);
    }
}

void PinWindow::RegisterPinClass(HINSTANCE hInst) {
    static bool registered = false;
    if (registered) return;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS | CS_DROPSHADOW;
    wc.lpfnWndProc = WndProcStatic;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
    wc.lpszClassName = kPinClassName;
    RegisterClassExW(&wc);
    registered = true;
}

bool PinWindow::Show() {
    if (!image_.IsValid() || hwnd_) return false;
    RegisterPinClass(hInst_);

    const int w = image_.Width() + kPinBorderPx * 2;
    const int h = image_.Height() + kPinBorderPx * 2;
    const int x = initialScreenRect_.left - kPinBorderPx;
    const int y = initialScreenRect_.top - kPinBorderPx;

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        kPinClassName,
        L"QuickShot Pin",
        WS_POPUP,
        x, y, w, h,
        nullptr, nullptr, hInst_, this);

    if (!hwnd_) return false;

    SetLayeredWindowAttributes(hwnd_, 0, alpha_, LWA_ALPHA);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd_);
    return true;
}

void PinWindow::Close() {
    if (hwnd_) {
        HWND w = hwnd_;
        hwnd_ = nullptr;
        DestroyWindow(w);
    }
    auto cb = std::move(onClosed_);
    if (cb) cb(this);
}

LRESULT CALLBACK PinWindow::WndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PinWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<PinWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<PinWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->WndProc(hwnd, msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT PinWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT client{};
            GetClientRect(hwnd, &client);
            const int cw = RectWidth(client);
            const int ch = RectHeight(client);
            const int imgW = std::max(1, cw - kPinBorderPx * 2);
            const int imgH = std::max(1, ch - kPinBorderPx * 2);

            // Border frame
            HBRUSH borderBrush = CreateSolidBrush(hovered_ ? kAccentGreenRef : RGB(180, 188, 198));
            FillRect(hdc, &client, borderBrush);
            DeleteObject(borderBrush);

            if (image_.IsValid()) {
                if (imgW == image_.Width() && imgH == image_.Height()) {
                    // Pixel-perfect 1:1 BitBlt at 100% scale
                    BitBlt(hdc, kPinBorderPx, kPinBorderPx, imgW, imgH, image_.DC(), 0, 0, SRCCOPY);
                } else if (gdipBitmap_) {
                    Gdiplus::Graphics g(hdc);
                    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
                    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
                    g.DrawImage(gdipBitmap_.get(), kPinBorderPx, kPinBorderPx, imgW, imgH);
                }
            }

            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_LBUTTONDOWN: {
            SetForegroundWindow(hwnd);
            SetFocus(hwnd);
            dragging_ = true;
            POINT screenPt{};
            GetCursorPos(&screenPt);
            RECT wndRc{};
            GetWindowRect(hwnd, &wndRc);
            dragOffset_ = { screenPt.x - wndRc.left, screenPt.y - wndRc.top };
            SetCapture(hwnd);
            return 0;
        }

        case WM_MOUSEMOVE: {
            if (!trackingMouse_) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                trackingMouse_ = true;
                if (!hovered_) {
                    hovered_ = true;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            if (dragging_) {
                POINT screenPt{};
                GetCursorPos(&screenPt);
                SetWindowPos(hwnd, nullptr,
                    screenPt.x - dragOffset_.x, screenPt.y - dragOffset_.y,
                    0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            return 0;
        }

        case WM_MOUSELEAVE: {
            trackingMouse_ = false;
            if (hovered_) {
                hovered_ = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (dragging_) {
                dragging_ = false;
                if (GetCapture() == hwnd) ReleaseCapture();
            }
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            Close();
            return 0;
        }

        case WM_RBUTTONUP: {
            POINT screenPt{};
            GetCursorPos(&screenPt);
            ShowContextMenu(screenPt);
            return 0;
        }

        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (GetKeyState(VK_MENU) & 0x8000) {
                // Alt + Wheel adjusts opacity (30% ~ 100%)
                int a = static_cast<int>(alpha_) + (delta > 0 ? 18 : -18);
                ApplyAlpha(static_cast<BYTE>(std::clamp(a, 76, 255)));
            } else {
                // Wheel zooms smoothly around cursor
                POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                double factor = (delta > 0) ? 1.1 : (1.0 / 1.1);
                ApplyScale(scale_ * factor, screenPt);
            }
            return 0;
        }

        case WM_KEYDOWN: {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (wParam == VK_ESCAPE) {
                Close();
                return 0;
            }
            if (ctrl && wParam == 'C') {
                CopyImageToClipboard(hwnd, image_);
                return 0;
            }
            if (ctrl && wParam == 'S') {
                SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                if (SaveImageWithDialog(hwnd, image_, config_.lastSaveDir)) {
                    config_.Save();
                }
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                return 0;
            }
            if (wParam == '0' || wParam == VK_NUMPAD0) {
                RECT rc{};
                GetWindowRect(hwnd, &rc);
                ApplyScale(1.0, { (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 });
                return 0;
            }
            break;
        }

        case WM_COMMAND: {
            switch (LOWORD(wParam)) {
                case IDM_PIN_COPY:
                    CopyImageToClipboard(hwnd, image_);
                    break;
                case IDM_PIN_SAVE:
                    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    if (SaveImageWithDialog(hwnd, image_, config_.lastSaveDir)) {
                        config_.Save();
                    }
                    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    break;
                case IDM_PIN_RESET_ZOOM: {
                    RECT rc{};
                    GetWindowRect(hwnd, &rc);
                    ApplyScale(1.0, { (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 });
                    break;
                }
                case IDM_PIN_ALPHA_100: ApplyAlpha(255); break;
                case IDM_PIN_ALPHA_85:  ApplyAlpha(217); break;
                case IDM_PIN_ALPHA_70:  ApplyAlpha(178); break;
                case IDM_PIN_ALPHA_50:  ApplyAlpha(128); break;
                case IDM_PIN_CLOSE:
                    Close();
                    break;
                case IDM_PIN_CLOSE_ALL:
                    if (onCloseAll_) onCloseAll_();
                    break;
                default:
                    break;
            }
            return 0;
        }

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void PinWindow::ApplyScale(double newScale, POINT anchorScreen) {
    newScale = std::clamp(newScale, 0.2, 5.0);
    if (std::abs(newScale - 1.0) < 0.04) newScale = 1.0;

    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    const int oldW = std::max(1, static_cast<int>(RectWidth(rc)));
    const int oldH = std::max(1, static_cast<int>(RectHeight(rc)));

    const int newW = std::max(32, static_cast<int>(std::round(image_.Width() * newScale))) + kPinBorderPx * 2;
    const int newH = std::max(32, static_cast<int>(std::round(image_.Height() * newScale))) + kPinBorderPx * 2;

    const double rx = static_cast<double>(anchorScreen.x - rc.left) / oldW;
    const double ry = static_cast<double>(anchorScreen.y - rc.top) / oldH;
    const int nx = static_cast<int>(std::round(anchorScreen.x - rx * newW));
    const int ny = static_cast<int>(std::round(anchorScreen.y - ry * newH));

    scale_ = newScale;
    SetWindowPos(hwnd_, HWND_TOPMOST, nx, ny, newW, newH, SWP_NOACTIVATE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void PinWindow::ApplyAlpha(BYTE newAlpha) {
    alpha_ = newAlpha;
    if (hwnd_) {
        SetLayeredWindowAttributes(hwnd_, 0, alpha_, LWA_ALPHA);
    }
}

void PinWindow::ShowContextMenu(POINT screenPt) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;

    AppendMenuW(hMenu, MF_STRING, IDM_PIN_COPY, L"复制图像 (Ctrl+C)");
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_SAVE, L"另存为... (Ctrl+S)");
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_RESET_ZOOM, L"重置原始大小 (0)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    HMENU hAlpha = CreatePopupMenu();
    AppendMenuW(hAlpha, MF_STRING | (alpha_ >= 245 ? MF_CHECKED : 0), IDM_PIN_ALPHA_100, L"100% (不透明)");
    AppendMenuW(hAlpha, MF_STRING | (alpha_ >= 200 && alpha_ < 245 ? MF_CHECKED : 0), IDM_PIN_ALPHA_85, L"85%");
    AppendMenuW(hAlpha, MF_STRING | (alpha_ >= 155 && alpha_ < 200 ? MF_CHECKED : 0), IDM_PIN_ALPHA_70, L"70%");
    AppendMenuW(hAlpha, MF_STRING | (alpha_ < 155 ? MF_CHECKED : 0), IDM_PIN_ALPHA_50, L"50%");
    AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hAlpha), L"不透明度 (Alt+滚轮)");

    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_CLOSE, L"关闭此贴图 (双击 / Esc)");
    AppendMenuW(hMenu, MF_STRING, IDM_PIN_CLOSE_ALL, L"关闭所有贴图");

    SetForegroundWindow(hwnd_);
    TrackPopupMenu(hMenu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, hwnd_, nullptr);
    DestroyMenu(hMenu);
}

// ============================================================================
// PinManager
// ============================================================================

PinManager::PinManager(HINSTANCE hInst, AppConfig& config)
    : hInst_(hInst), config_(config) {}

PinManager::~PinManager() {
    CloseAll();
}

void PinManager::AddPin(DibBuffer&& img, const RECT& screenRect) {
    auto pin = std::make_unique<PinWindow>(
        hInst_, config_, std::move(img), screenRect,
        [this](PinWindow* p) { RemovePin(p); },
        [this]() { CloseAll(); });
    if (pin->Show()) {
        pins_.push_back(std::move(pin));
    }
}

void PinManager::RemovePin(PinWindow* pin) {
    pins_.erase(
        std::remove_if(pins_.begin(), pins_.end(),
                       [pin](const std::unique_ptr<PinWindow>& item) { return item.get() == pin; }),
        pins_.end());
}

void PinManager::CloseAll() {
    auto old = std::move(pins_);
    pins_.clear();
    // unique_ptr destructors destroy each HWND cleanly without re-entering onClosed_
}

} // namespace qs
