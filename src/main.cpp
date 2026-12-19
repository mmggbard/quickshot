#include "AppConfig.h"
#include "CaptureOverlay.h"
#include "PinWindow.h"
#include "SettingsDialog.h"
#include "Utils.h"
#include "../res/resource.h"

#include <memory>

namespace {

constexpr wchar_t kMainClassName[] = L"QuickShot_Main_Class";
constexpr wchar_t kSingleInstanceMutex[] = L"Local\\QuickShot_SingleInstance_Mutex";

class QuickShotApp {
public:
    explicit QuickShotApp(HINSTANCE hInst)
        : hInst_(hInst),
          overlay_(hInst, config_),
          pinMgr_(hInst, config_) {}

    int Run(bool captureOnLaunch) {
        config_.Load();
        RegisterMainClass();

        taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

        hwnd_ = CreateWindowExW(
            0, kMainClassName, L"QuickShot",
            WS_OVERLAPPEDWINDOW,
            0, 0, 0, 0,
            nullptr, nullptr, hInst_, this);
        if (!hwnd_) return 1;

        AddTrayIcon();
        RegisterCaptureHotkey(false);

        if (captureOnLaunch) {
            PostMessageW(hwnd_, WM_TRIGGER_CAPTURE, 0, 0);
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        UnregisterHotKey(hwnd_, HOTKEY_CAPTURE);
        RemoveTrayIcon();
        pinMgr_.CloseAll();
        return static_cast<int>(msg.wParam);
    }

private:
    void RegisterMainClass() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = WndProcStatic;
        wc.hInstance = hInst_;
        wc.hIcon = LoadIconW(hInst_, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.lpszClassName = kMainClassName;
        RegisterClassExW(&wc);
    }

    void AddTrayIcon() {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = LoadIconW(hInst_, MAKEINTRESOURCEW(IDI_APP_ICON));

        std::wstring tip = L"QuickShot 极简截图 (" + qs::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk) + L")";
        wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);

        Shell_NotifyIconW(NIM_ADD, &nid);
        trayAdded_ = true;
    }

    void UpdateTrayTooltip() {
        if (!trayAdded_) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        nid.uFlags = NIF_TIP;
        std::wstring tip = L"QuickShot 极简截图 (" + qs::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk) + L")";
        wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void RemoveTrayIcon() {
        if (!trayAdded_) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        trayAdded_ = false;
    }

    bool RegisterCaptureHotkey(bool showErrorPopup) {
        UnregisterHotKey(hwnd_, HOTKEY_CAPTURE);
        if (RegisterHotKey(hwnd_, HOTKEY_CAPTURE, config_.hotkeyModifiers | MOD_NOREPEAT, config_.hotkeyVk)) {
            UpdateTrayTooltip();
            return true;
        }
        if (showErrorPopup) {
            std::wstring hk = qs::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk);
            std::wstring msg = L"快捷键 " + hk + L" 已被其他程序占用。\n请通过托盘右键菜单“快捷键设置”更换其他按键。";
            MessageBoxW(hwnd_, msg.c_str(), L"QuickShot", MB_OK | MB_ICONWARNING);
        }
        return false;
    }

    void StartCapture() {
        if (overlay_.IsActive() || settingsOpen_) return;
        overlay_.Start(hwnd_, [this](qs::OverlayResult&& res) {
            if (res.kind == qs::OverlayResultKind::Pinned && res.image.IsValid()) {
                pinMgr_.AddPin(std::move(res.image), res.screenRect);
            }
        });
    }

    void OpenHotkeySettings() {
        if (settingsOpen_ || overlay_.IsActive()) return;
        settingsOpen_ = true;

        // Temporarily unregister current hotkey so the user can even re-press it cleanly
        UINT prevMods = config_.hotkeyModifiers;
        UINT prevVk = config_.hotkeyVk;
        UnregisterHotKey(hwnd_, HOTKEY_CAPTURE);

        UINT newMods = prevMods;
        UINT newVk = prevVk;
        if (qs::ShowHotkeySettingsDialog(hInst_, hwnd_, newMods, newVk)) {
            config_.hotkeyModifiers = newMods;
            config_.hotkeyVk = newVk;
            if (RegisterCaptureHotkey(true)) {
                config_.Save();
            } else {
                // Roll back to previous working hotkey
                config_.hotkeyModifiers = prevMods;
                config_.hotkeyVk = prevVk;
                RegisterCaptureHotkey(false);
            }
        } else {
            RegisterCaptureHotkey(false);
        }

        settingsOpen_ = false;
    }

    void ShowTrayMenu() {
        HMENU hMenu = CreatePopupMenu();
        if (!hMenu) return;

        std::wstring captureLabel = L"开始截图 (" + qs::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk) + L")";
        AppendMenuW(hMenu, MF_STRING, IDM_TRAY_CAPTURE, captureLabel.c_str());
        SetMenuDefaultItem(hMenu, IDM_TRAY_CAPTURE, FALSE);

        size_t pinCount = pinMgr_.Count();
        std::wstring pinLabel = pinCount > 0
            ? (L"关闭所有贴图 (" + std::to_wstring(pinCount) + L")")
            : L"关闭所有贴图";
        AppendMenuW(hMenu, MF_STRING | (pinCount == 0 ? MF_GRAYED : 0), IDM_TRAY_CLOSE_PINS, pinLabel.c_str());

        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(hMenu, MF_STRING, IDM_TRAY_HOTKEY, L"快捷键设置...");
        AppendMenuW(hMenu, MF_STRING | (qs::AppConfig::IsAutoStartEnabled() ? MF_CHECKED : 0),
                    IDM_TRAY_AUTOSTART, L"开机自动启动");
        AppendMenuW(hMenu, MF_STRING, IDM_TRAY_ABOUT, L"关于 QuickShot");
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(hMenu, MF_STRING, IDM_TRAY_EXIT, L"退出");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd_);
        TrackPopupMenu(hMenu, TPM_LEFTALIGN | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
        PostMessageW(hwnd_, WM_NULL, 0, 0);
        DestroyMenu(hMenu);
    }

    void ShowAboutDialog() {
        std::wstring hk = qs::FormatHotkey(config_.hotkeyModifiers, config_.hotkeyVk);
        std::wstring text =
            L"QuickShot v1.0.0 — Windows 11 极简高速截图工具\n\n"
            L"• 触发截图：" + hk + L" 或左键点击托盘图标\n"
            L"• 常用标注：1矩形  2椭圆  3箭头  4画笔  5马赛克  6文字\n"
            L"• 快捷操作：Enter/双击复制 · Ctrl+S保存 · T钉在桌面\n"
            L"• 撤销重做：Ctrl+Z / Ctrl+Y · 方向键 1px 微调\n"
            L"• 取色放大镜：选区前按 C 复制色值，Shift 切换 HEX/RGB\n\n"
            L"纯原生 C++20/Win32 构建，零第三方依赖，完全离线无联网。";
        MessageBoxW(hwnd_, text.c_str(), L"关于 QuickShot", MB_OK | MB_ICONINFORMATION);
    }

    static LRESULT CALLBACK WndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        QuickShotApp* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = reinterpret_cast<QuickShotApp*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<QuickShotApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self) return self->WndProc(hwnd, msg, wParam, lParam);
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (taskbarCreatedMsg_ != 0 && msg == taskbarCreatedMsg_) {
            trayAdded_ = false;
            AddTrayIcon();
            return 0;
        }

        switch (msg) {
            case WM_HOTKEY:
                if (wParam == HOTKEY_CAPTURE) {
                    StartCapture();
                }
                return 0;

            case WM_TRIGGER_CAPTURE:
                StartCapture();
                return 0;

            case WM_TRAYICON:
                switch (LOWORD(lParam)) {
                    case WM_LBUTTONUP:
                        StartCapture();
                        break;
                    case WM_RBUTTONUP:
                    case WM_CONTEXTMENU:
                        ShowTrayMenu();
                        break;
                    default:
                        break;
                }
                return 0;

            case WM_COMMAND:
                switch (LOWORD(wParam)) {
                    case IDM_TRAY_CAPTURE:
                        StartCapture();
                        break;
                    case IDM_TRAY_CLOSE_PINS:
                        pinMgr_.CloseAll();
                        break;
                    case IDM_TRAY_HOTKEY:
                        OpenHotkeySettings();
                        break;
                    case IDM_TRAY_AUTOSTART: {
                        bool currentlyOn = qs::AppConfig::IsAutoStartEnabled();
                        qs::AppConfig::SetAutoStartEnabled(!currentlyOn);
                        break;
                    }
                    case IDM_TRAY_ABOUT:
                        ShowAboutDialog();
                        break;
                    case IDM_TRAY_EXIT:
                        DestroyWindow(hwnd);
                        break;
                    default:
                        break;
                }
                return 0;

            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;

            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
    bool trayAdded_ = false;
    bool settingsOpen_ = false;

    qs::AppConfig config_;
    qs::CaptureOverlay overlay_;
    qs::PinManager pinMgr_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int) {
    // Enforce Per-Monitor V2 DPI awareness before any Win32/GDI calls
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Single-instance check: re-launching QuickShot.exe triggers a capture immediately!
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND existing = FindWindowW(kMainClassName, nullptr)) {
            PostMessageW(existing, WM_TRIGGER_CAPTURE, 0, 0);
        }
        CloseHandle(hMutex);
        return 0;
    }

    // Initialize COM (for IStream / Save dialog) & GDI+
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartupInput gdipInput{};
    if (Gdiplus::GdiplusStartup(&gdipToken, &gdipInput, nullptr) != Gdiplus::Ok) {
        if (SUCCEEDED(hrCom)) CoUninitialize();
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    bool captureNow = (lpCmdLine && wcsstr(lpCmdLine, L"--capture") != nullptr);

    int exitCode = 0;
    {
        QuickShotApp app(hInst);
        exitCode = app.Run(captureNow);
    }

    Gdiplus::GdiplusShutdown(gdipToken);
    if (SUCCEEDED(hrCom)) CoUninitialize();
    if (hMutex) CloseHandle(hMutex);
    return exitCode;
}
