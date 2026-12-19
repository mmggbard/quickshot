#pragma once

#include "Utils.h"
#include <string>

namespace qs {

struct AppConfig {
    UINT hotkeyModifiers = MOD_ALT;   // Default: Alt + Q (avoids WeChat Alt+A conflict)
    UINT hotkeyVk = 'Q';
    std::wstring lastSaveDir;
    int lastColorIndex = 0;           // 0 = WeChat Red
    int lastThicknessIndex = 1;       // 0 = Small, 1 = Medium, 2 = Large
    int lastMosaicMode = 0;           // 0 = SecureRandom (Anti-Depix), 1 = SolidRedact
    int lastRedactColorIndex = 4;     // 4 = Near Black (#1F1F1F) for solid redaction

    void Load();
    void Save() const;

    static std::wstring GetConfigPath();
    static bool IsAutoStartEnabled();
    static bool SetAutoStartEnabled(bool enable);
};

} // namespace qs
