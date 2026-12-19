#pragma once

#include "Utils.h"

namespace qs {

// Opens a clean Windows 11 modal window letting the user press any new global hotkey.
// Returns true if the user confirmed a new hotkey (inOutModifiers & inOutVk updated).
bool ShowHotkeySettingsDialog(HINSTANCE hInst, HWND owner, UINT& inOutModifiers, UINT& inOutVk);

} // namespace qs
