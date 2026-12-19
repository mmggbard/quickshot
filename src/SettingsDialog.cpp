#include "SettingsDialog.h"
#include "../res/resource.h"

namespace qs {

namespace {

constexpr wchar_t kSettingsClassName[] = L"QuickShot_HotkeyDialog_Class";
constexpr int IDC_HOTKEY_BOX = 3001;
constexpr int IDC_BTN_RESET  = 3002;
constexpr int IDC_BTN_OK     = 3003;
constexpr int IDC_BTN_CANCEL = 3004;

struct HotkeyDlgState {
    UINT mods = MOD_ALT;
    UINT vk = 'Q';
    bool accepted = false;
    bool finished = false;
    HWND hwnd = nullptr;
    HWND editBox = nullptr;
    HFONT uiFont = nullptr;
    HFONT boldFont = nullptr;
    WNDPROC origEditProc = nullptr;
};

HotkeyDlgState* g_dlgState = nullptr;

bool IsModifierKey(WPARAM vk) {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_LWIN || vk == VK_RWIN;
}

bool IsAcceptableMainKey(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return true;
    if (vk >= '0' && vk <= '9') return true;
    if (vk >= VK_F1 && vk <= VK_F24) return true;
    if (vk == VK_SNAPSHOT || vk == VK_SPACE || vk == VK_OEM_3) return true;
    return false;
}

LRESULT CALLBACK HotkeyEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    HotkeyDlgState* st = g_dlgState;
    if (!st) return DefWindowProcW(hwnd, msg, wParam, lParam);

    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        if (wParam == VK_ESCAPE) {
            st->finished = true;
            return 0;
        }
        if (wParam == VK_RETURN) {
            st->accepted = true;
            st->finished = true;
            return 0;
        }
        if (IsModifierKey(wParam)) {
            return 0;
        }
        if (IsAcceptableMainKey(wParam)) {
            UINT m = 0;
            if (GetKeyState(VK_CONTROL) & 0x8000) m |= MOD_CONTROL;
            if (GetKeyState(VK_MENU) & 0x8000)    m |= MOD_ALT;
            if (GetKeyState(VK_SHIFT) & 0x8000)   m |= MOD_SHIFT;

            // Allow bare F1-F24 or PrintScreen; letter/digit keys require at least one modifier
            bool isFuncOrPrtSc = (wParam >= VK_F1 && wParam <= VK_F24) || wParam == VK_SNAPSHOT;
            if (m != 0 || isFuncOrPrtSc) {
                st->mods = m;
                st->vk = static_cast<UINT>(wParam);
                std::wstring label = FormatHotkey(st->mods, st->vk);
                SetWindowTextW(hwnd, label.c_str());
            }
        }
        return 0;
    }
    if (msg == WM_CHAR || msg == WM_SYSCHAR) {
        return 0; // Suppress beep and raw char insertion
    }
    return CallWindowProcW(st->origEditProc, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK SettingsWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    HotkeyDlgState* st = g_dlgState;
    switch (msg) {
        case WM_COMMAND: {
            switch (LOWORD(wParam)) {
                case IDC_BTN_RESET:
                    if (st) {
                        st->mods = MOD_ALT;
                        st->vk = 'Q';
                        SetWindowTextW(st->editBox, FormatHotkey(st->mods, st->vk).c_str());
                        SetFocus(st->editBox);
                    }
                    return 0;
                case IDC_BTN_OK:
                    if (st) {
                        st->accepted = true;
                        st->finished = true;
                    }
                    return 0;
                case IDC_BTN_CANCEL:
                    if (st) {
                        st->accepted = false;
                        st->finished = true;
                    }
                    return 0;
                default:
                    break;
            }
            break;
        }

        case WM_CLOSE:
            if (st) {
                st->accepted = false;
                st->finished = true;
            }
            return 0;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

bool ShowHotkeySettingsDialog(HINSTANCE hInst, HWND owner, UINT& inOutModifiers, UINT& inOutVk) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = SettingsWndProc;
        wc.hInstance = hInst;
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        wc.lpszClassName = kSettingsClassName;
        RegisterClassExW(&wc);
        registered = true;
    }

    HotkeyDlgState st;
    st.mods = inOutModifiers;
    st.vk = inOutVk;
    g_dlgState = &st;

    POINT cursor{};
    GetCursorPos(&cursor);
    UINT dpi = GetDpiForPoint(cursor);
    auto S = [dpi](int v) { return ScaleByDpi(v, dpi); };

    const int clientW = S(360);
    const int clientH = S(178);
    RECT wr{ 0, 0, clientW, clientH };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRectEx(&wr, style, FALSE, WS_EX_DLGMODALFRAME);
    int winW = RectWidth(wr);
    int winH = RectHeight(wr);

    HMONITOR hMon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(hMon, &mi);
    int x = (mi.rcWork.left + mi.rcWork.right - winW) / 2;
    int y = (mi.rcWork.top + mi.rcWork.bottom - winH) / 2;

    st.hwnd = CreateWindowExW(
        WS_EX_DLGMODALFRAME | WS_EX_TOPMOST,
        kSettingsClassName,
        L"QuickShot - 截图快捷键设置",
        style,
        x, y, winW, winH,
        owner, nullptr, hInst, nullptr);

    if (!st.hwnd) {
        g_dlgState = nullptr;
        return false;
    }

    ApplyWin11WindowStyle(st.hwnd, true);

    st.uiFont = CreateFontW(-S(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    st.boldFont = CreateFontW(-S(16), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");

    HWND lbl1 = CreateWindowExW(0, L"STATIC", L"点击下方输入框后，直接按下新的截图快捷键：",
                                WS_CHILD | WS_VISIBLE, S(20), S(18), S(320), S(22),
                                st.hwnd, nullptr, hInst, nullptr);
    SendMessageW(lbl1, WM_SETFONT, reinterpret_cast<WPARAM>(st.uiFont), TRUE);

    st.editBox = CreateWindowExW(
        WS_EX_CLIENTEDGE, L"EDIT", FormatHotkey(st.mods, st.vk).c_str(),
        WS_CHILD | WS_VISIBLE | ES_CENTER | ES_READONLY,
        S(20), S(48), S(320), S(36),
        st.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_HOTKEY_BOX)), hInst, nullptr);
    SendMessageW(st.editBox, WM_SETFONT, reinterpret_cast<WPARAM>(st.boldFont), TRUE);

    st.origEditProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(st.editBox, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HotkeyEditProc)));

    HWND lblHint = CreateWindowExW(0, L"STATIC", L"支持 Alt/Ctrl/Shift 组合键，或 F1~F12 / PrintScreen 单键",
                                   WS_CHILD | WS_VISIBLE, S(20), S(92), S(320), S(20),
                                   st.hwnd, nullptr, hInst, nullptr);
    SendMessageW(lblHint, WM_SETFONT, reinterpret_cast<WPARAM>(st.uiFont), TRUE);

    HWND btnReset = CreateWindowExW(0, L"BUTTON", L"恢复默认 (Alt+Q)",
                                    WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                    S(20), S(128), S(124), S(32),
                                    st.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_RESET)), hInst, nullptr);
    HWND btnOk = CreateWindowExW(0, L"BUTTON", L"确定",
                                 WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                 S(186), S(128), S(72), S(32),
                                 st.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_OK)), hInst, nullptr);
    HWND btnCancel = CreateWindowExW(0, L"BUTTON", L"取消",
                                     WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                     S(268), S(128), S(72), S(32),
                                     st.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_BTN_CANCEL)), hInst, nullptr);

    SendMessageW(btnReset, WM_SETFONT, reinterpret_cast<WPARAM>(st.uiFont), TRUE);
    SendMessageW(btnOk, WM_SETFONT, reinterpret_cast<WPARAM>(st.uiFont), TRUE);
    SendMessageW(btnCancel, WM_SETFONT, reinterpret_cast<WPARAM>(st.uiFont), TRUE);

    ShowWindow(st.hwnd, SW_SHOW);
    SetForegroundWindow(st.hwnd);
    SetFocus(st.editBox);

    MSG msg{};
    while (!st.finished && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (st.origEditProc && st.editBox) {
        SetWindowLongPtrW(st.editBox, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(st.origEditProc));
    }
    DestroyWindow(st.hwnd);
    if (st.uiFont) DeleteObject(st.uiFont);
    if (st.boldFont) DeleteObject(st.boldFont);
    g_dlgState = nullptr;

    if (st.accepted) {
        inOutModifiers = st.mods;
        inOutVk = st.vk;
        return true;
    }
    return false;
}

} // namespace qs
