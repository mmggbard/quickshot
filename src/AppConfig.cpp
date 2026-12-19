#include "AppConfig.h"
#include <shlobj.h>

namespace qs {

namespace {
constexpr wchar_t kAutoStartRegPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kAutoStartValueName[] = L"QuickShot";
} // namespace

std::wstring AppConfig::GetConfigPath() {
    // Portable mode: if portable.ini exists alongside QuickShot.exe, use it.
    std::wstring exeDir = GetExeDir();
    std::wstring portableIni = exeDir + L"\\portable.ini";
    if (GetFileAttributesW(portableIni.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return portableIni;
    }

    wchar_t appData[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appData))) {
        std::wstring dir = std::wstring(appData) + L"\\QuickShot";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\config.ini";
    }
    return exeDir + L"\\config.ini";
}

void AppConfig::Load() {
    std::wstring path = GetConfigPath();
    hotkeyModifiers = GetPrivateProfileIntW(L"Hotkey", L"Modifiers", MOD_ALT, path.c_str());
    hotkeyVk = GetPrivateProfileIntW(L"Hotkey", L"VK", 'Q', path.c_str());

    // Sanity check hotkey
    if (hotkeyVk == 0 || hotkeyVk == VK_ESCAPE) {
        hotkeyModifiers = MOD_ALT;
        hotkeyVk = 'Q';
    }

    lastColorIndex = std::clamp<int>(
        static_cast<int>(GetPrivateProfileIntW(L"Editor", L"ColorIndex", 0, path.c_str())),
        0, 5);
    lastThicknessIndex = std::clamp<int>(
        static_cast<int>(GetPrivateProfileIntW(L"Editor", L"ThicknessIndex", 1, path.c_str())),
        0, 2);
    lastMosaicMode = std::clamp<int>(
        static_cast<int>(GetPrivateProfileIntW(L"Editor", L"MosaicMode", 0, path.c_str())),
        0, 1);
    lastRedactColorIndex = std::clamp<int>(
        static_cast<int>(GetPrivateProfileIntW(L"Editor", L"RedactColorIndex", 4, path.c_str())),
        0, 5);

    wchar_t dirBuf[MAX_PATH * 2] = {};
    GetPrivateProfileStringW(L"General", L"LastSaveDir", L"", dirBuf, static_cast<DWORD>(std::size(dirBuf)), path.c_str());
    lastSaveDir = dirBuf;

    if (lastSaveDir.empty()) {
        wchar_t picDir[MAX_PATH] = {};
        if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, 0, picDir))) {
            lastSaveDir = picDir;
        }
    }
}

void AppConfig::Save() const {
    std::wstring path = GetConfigPath();
    WritePrivateProfileStringW(L"Hotkey", L"Modifiers", std::to_wstring(hotkeyModifiers).c_str(), path.c_str());
    WritePrivateProfileStringW(L"Hotkey", L"VK", std::to_wstring(hotkeyVk).c_str(), path.c_str());
    WritePrivateProfileStringW(L"Editor", L"ColorIndex", std::to_wstring(lastColorIndex).c_str(), path.c_str());
    WritePrivateProfileStringW(L"Editor", L"ThicknessIndex", std::to_wstring(lastThicknessIndex).c_str(), path.c_str());
    WritePrivateProfileStringW(L"Editor", L"MosaicMode", std::to_wstring(lastMosaicMode).c_str(), path.c_str());
    WritePrivateProfileStringW(L"Editor", L"RedactColorIndex", std::to_wstring(lastRedactColorIndex).c_str(), path.c_str());
    WritePrivateProfileStringW(L"General", L"LastSaveDir", lastSaveDir.c_str(), path.c_str());
}

bool AppConfig::IsAutoStartEnabled() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAutoStartRegPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t val[MAX_PATH * 2] = {};
    DWORD type = 0;
    DWORD size = sizeof(val);
    LONG rc = RegQueryValueExW(hKey, kAutoStartValueName, nullptr, &type, reinterpret_cast<BYTE*>(val), &size);
    RegCloseKey(hKey);
    return rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && val[0] != L'\0';
}

bool AppConfig::SetAutoStartEnabled(bool enable) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAutoStartRegPath, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = ERROR_SUCCESS;
    if (enable) {
        std::wstring cmd = L"\"" + GetExePath() + L"\"";
        rc = RegSetValueExW(
            hKey, kAutoStartValueName, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(cmd.c_str()),
            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(hKey, kAutoStartValueName);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(hKey);
    return rc == ERROR_SUCCESS;
}

} // namespace qs
