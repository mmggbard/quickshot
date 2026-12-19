#pragma once

#include "ScreenCapture.h"
#include <string>

namespace qs {

// Copies image to Windows clipboard in both CF_DIB (24-bit universal) and PNG (modern lossless) formats.
bool CopyImageToClipboard(HWND owner, const DibBuffer& img);

// Saves image directly to disk as PNG, JPEG, or BMP based on file extension.
bool SaveImageToFile(const DibBuffer& img, const std::wstring& filePath);

// Opens standard Save File dialog and saves image. Updates lastSaveDir on success.
bool SaveImageWithDialog(HWND owner, const DibBuffer& img, std::wstring& lastSaveDir, std::wstring* outSavedPath = nullptr);

// Generates a timestamped default filename like "QuickShot_20261219_123045.png".
std::wstring MakeDefaultFilename();

} // namespace qs
