#include "ImageExport.h"
#include <cwctype>

namespace qs {

namespace {

bool GetEncoderClsid(const wchar_t* mimeType, CLSID* pClsid) {
    UINT num = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) {
        return false;
    }
    std::vector<uint8_t> buf(size);
    auto* pInfo = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    if (Gdiplus::GetImageEncoders(num, size, pInfo) != Gdiplus::Ok) {
        return false;
    }
    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(pInfo[i].MimeType, mimeType) == 0) {
            *pClsid = pInfo[i].Clsid;
            return true;
        }
    }
    return false;
}

std::unique_ptr<Gdiplus::Bitmap> WrapDibAsGdiplusBitmap(const DibBuffer& img) {
    // Use 32bppRGB so saved PNG/JPG/BMP never suffers from unintended alpha transparency
    return std::make_unique<Gdiplus::Bitmap>(
        img.Width(),
        img.Height(),
        img.Stride(),
        PixelFormat32bppRGB,
        const_cast<BYTE*>(img.Bits()));
}

HGLOBAL EncodeDibToPngGlobal(const DibBuffer& img) {
    CLSID pngClsid{};
    if (!GetEncoderClsid(L"image/png", &pngClsid)) return nullptr;

    IStream* pStream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, FALSE, &pStream)) || !pStream) {
        return nullptr;
    }

    auto gdipBmp = WrapDibAsGdiplusBitmap(img);
    Gdiplus::Status st = gdipBmp->Save(pStream, &pngClsid, nullptr);

    HGLOBAL hMem = nullptr;
    if (st == Gdiplus::Ok) {
        GetHGlobalFromStream(pStream, &hMem);
    }
    pStream->Release();

    if (st != Gdiplus::Ok && hMem) {
        GlobalFree(hMem);
        hMem = nullptr;
    }
    return hMem;
}

HGLOBAL CreatePacked24BitDibGlobal(const DibBuffer& img) {
    const int w = img.Width();
    const int h = img.Height();
    const int dstRowBytes = (w * 3 + 3) & ~3;
    const size_t pixelBytes = static_cast<size_t>(dstRowBytes) * static_cast<size_t>(h);
    const size_t totalBytes = sizeof(BITMAPINFOHEADER) + pixelBytes;

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, totalBytes);
    if (!hMem) return nullptr;

    uint8_t* ptr = static_cast<uint8_t*>(GlobalLock(hMem));
    if (!ptr) {
        GlobalFree(hMem);
        return nullptr;
    }

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = w;
    bih.biHeight = h; // standard bottom-up DIB for maximum app compatibility
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(pixelBytes);

    memcpy(ptr, &bih, sizeof(bih));
    uint8_t* dstBase = ptr + sizeof(bih);
    const int srcStride = img.Stride();
    const uint8_t* srcBits = img.Bits();

    for (int y = 0; y < h; ++y) {
        const uint8_t* srcRow = srcBits + static_cast<size_t>(h - 1 - y) * srcStride;
        uint8_t* dstRow = dstBase + static_cast<size_t>(y) * dstRowBytes;
        for (int x = 0; x < w; ++x) {
            dstRow[x * 3 + 0] = srcRow[x * 4 + 0];
            dstRow[x * 3 + 1] = srcRow[x * 4 + 1];
            dstRow[x * 3 + 2] = srcRow[x * 4 + 2];
        }
        for (int p = w * 3; p < dstRowBytes; ++p) {
            dstRow[p] = 0;
        }
    }

    GlobalUnlock(hMem);
    return hMem;
}

} // namespace

bool CopyImageToClipboard(HWND owner, const DibBuffer& img) {
    if (!img.IsValid()) return false;

    HGLOBAL hDib = CreatePacked24BitDibGlobal(img);
    if (!hDib) return false;

    HGLOBAL hPng = EncodeDibToPngGlobal(img);

    // Retry briefly if clipboard is transiently locked by another app
    bool opened = false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (OpenClipboard(owner)) {
            opened = true;
            break;
        }
        Sleep(15);
    }

    if (!opened) {
        GlobalFree(hDib);
        if (hPng) GlobalFree(hPng);
        return false;
    }

    EmptyClipboard();

    bool ok = (SetClipboardData(CF_DIB, hDib) != nullptr);
    if (!ok) {
        GlobalFree(hDib);
    }

    if (hPng) {
        UINT pngFmt = RegisterClipboardFormatW(L"PNG");
        if (!pngFmt || !SetClipboardData(pngFmt, hPng)) {
            GlobalFree(hPng);
        }
    }

    CloseClipboard();
    return ok;
}

bool SaveImageToFile(const DibBuffer& img, const std::wstring& filePath) {
    if (!img.IsValid() || filePath.empty()) return false;

    std::wstring ext;
    auto dot = filePath.find_last_of(L'.');
    if (dot != std::wstring::npos) {
        ext = filePath.substr(dot);
        for (auto& ch : ext) ch = static_cast<wchar_t>(towlower(ch));
    }

    const wchar_t* mime = L"image/png";
    bool isJpeg = false;
    if (ext == L".jpg" || ext == L".jpeg") {
        mime = L"image/jpeg";
        isJpeg = true;
    } else if (ext == L".bmp") {
        mime = L"image/bmp";
    }

    CLSID clsid{};
    if (!GetEncoderClsid(mime, &clsid)) return false;

    auto gdipBmp = WrapDibAsGdiplusBitmap(img);
    if (isJpeg) {
        Gdiplus::EncoderParameters params{};
        params.Count = 1;
        params.Parameter[0].Guid = Gdiplus::EncoderQuality;
        params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
        params.Parameter[0].NumberOfValues = 1;
        ULONG quality = 92;
        params.Parameter[0].Value = &quality;
        return gdipBmp->Save(filePath.c_str(), &clsid, &params) == Gdiplus::Ok;
    }

    return gdipBmp->Save(filePath.c_str(), &clsid, nullptr) == Gdiplus::Ok;
}

std::wstring MakeDefaultFilename() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[64] = {};
    wsprintfW(buf, L"QuickShot_%04u%02u%02u_%02u%02u%02u.png",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

bool SaveImageWithDialog(HWND owner, const DibBuffer& img, std::wstring& lastSaveDir, std::wstring* outSavedPath) {
    if (!img.IsValid()) return false;

    std::wstring defName = MakeDefaultFilename();
    wchar_t fileBuf[MAX_PATH * 2] = {};
    wcsncpy_s(fileBuf, defName.c_str(), _TRUNCATE);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"PNG 图像 (*.png)\0*.png\0JPEG 图像 (*.jpg)\0*.jpg\0BMP 图像 (*.bmp)\0*.bmp\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(fileBuf));
    ofn.lpstrInitialDir = lastSaveDir.empty() ? nullptr : lastSaveDir.c_str();
    ofn.lpstrDefExt = L"png";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    if (!GetSaveFileNameW(&ofn)) {
        return false;
    }

    std::wstring chosenPath = fileBuf;
    if (!SaveImageToFile(img, chosenPath)) {
        return false;
    }

    auto slash = chosenPath.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        lastSaveDir = chosenPath.substr(0, slash);
    }
    if (outSavedPath) {
        *outSavedPath = chosenPath;
    }
    return true;
}

} // namespace qs
