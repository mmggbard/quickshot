#include "../src/AppConfig.h"
#include "../src/Annotation.h"
#include "../src/ImageExport.h"
#include "../src/ScreenCapture.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <vector>

#define CHECK(cond, msg)                                                   \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "[FAIL] %s (line %d)\n", msg, __LINE__);       \
            return 1;                                                      \
        } else {                                                           \
            printf("[PASS] %s\n", msg);                                    \
        }                                                                  \
    } while (0)

static bool CheckFileMagic(const std::wstring& path, const std::vector<uint8_t>& magic) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::vector<uint8_t> buf(magic.size());
    f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(magic.size()));
    return f.gcount() == static_cast<std::streamsize>(magic.size()) && buf == magic;
}

static double MeanLumaInRect(const qs::DibBuffer& img, RECT r) {
    double sum = 0.0;
    int cnt = 0;
    for (int y = r.top; y < r.bottom; ++y) {
        for (int x = r.left; x < r.right; ++x) {
            COLORREF c = img.GetPixelRGB(x, y);
            sum += 0.299 * GetRValue(c) + 0.587 * GetGValue(c) + 0.114 * GetBValue(c);
            ++cnt;
        }
    }
    return cnt > 0 ? sum / cnt : 0.0;
}

int wmain() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartupInput input{};
    if (Gdiplus::GdiplusStartup(&gdipToken, &input, nullptr) != Gdiplus::Ok) {
        fprintf(stderr, "[FAIL] GdiplusStartup\n");
        return 1;
    }

    int rc = 0;
    {
        // 1. Hotkey formatting checks
        CHECK(qs::FormatHotkey(MOD_ALT, 'Q') == L"Alt+Q", "FormatHotkey Alt+Q");
        CHECK(qs::FormatHotkey(MOD_CONTROL | MOD_SHIFT, 'A') == L"Ctrl+Shift+A", "FormatHotkey Ctrl+Shift+A");
        CHECK(qs::FormatHotkey(0, VK_F1) == L"F1", "FormatHotkey F1");
        CHECK(qs::FormatHotkey(0, VK_SNAPSHOT) == L"PrintScreen", "FormatHotkey PrintScreen");

        // 2. Real desktop capture speed & integrity
        qs::DesktopSnapshot snap;
        auto t0 = std::chrono::steady_clock::now();
        bool captured = snap.CaptureAll();
        auto t1 = std::chrono::steady_clock::now();
        auto capMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        printf("[INFO] Desktop capture %dx%d took %lld ms (monitors=%zu, windows=%zu)\n",
               snap.width, snap.height, static_cast<long long>(capMs),
               snap.monitors.size(), snap.windowRects.size());

        CHECK(captured && snap.orig.IsValid() && snap.dim.IsValid(), "DesktopSnapshot::CaptureAll valid");
        CHECK(!snap.monitors.empty(), "At least one monitor detected");
        CHECK(snap.orig.Bits()[3] == 255 && snap.dim.Bits()[3] == 255, "Alpha channel normalized to 255");

        RECT hitWin = snap.HitTestWindow(snap.width / 2, snap.height / 2);
        CHECK(qs::RectWidth(hitWin) > 0 && qs::RectHeight(hitWin) > 0, "HitTestWindow returns valid rect");

        // 3. Anti-Depix / Anti-AI Secure Mosaic Security Test:
        //    Create a white document with realistic high-contrast black password text ("SecretPass123456")
        //    in the top band, and blank white space in the bottom band.
        //    Traditional box-averaging leaks a huge dark dip over the text band; our wide-median + CSPRNG
        //    secure mosaic must NOT leak the text's ink density AND two independent runs must differ!
        qs::DibBuffer doc;
        CHECK(doc.Create(500, 300), "Create 500x300 password-document test canvas");
        memset(doc.Bits(), 255, static_cast<size_t>(doc.Stride()) * static_cast<size_t>(doc.Height()));
        {
            Gdiplus::Graphics g(doc.DC());
            Gdiplus::FontFamily fam(L"Consolas");
            Gdiplus::Font font(&fam, 20.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            Gdiplus::SolidBrush blackBrush(Gdiplus::Color(255, 0, 0, 0));
            g.DrawString(L"P@ssw0rd_9876543210_SECRET", -1, &font, Gdiplus::PointF(40.0f, 70.0f), &blackBrush);
        }

        // Confirm raw text band genuinely has dark strokes before redaction
        double rawTextLuma = MeanLumaInRect(doc, { 40, 70, 380, 96 });
        double rawBlankLuma = MeanLumaInRect(doc, { 40, 200, 380, 226 });
        printf("[INFO] Raw doc luma: textBand=%.2f, blankBand=%.2f\n", rawTextLuma, rawBlankLuma);
        CHECK(rawBlankLuma - rawTextLuma > 25.0, "Synthetic password text clearly present before mosaic");

        // Apply SecureRandom rect mosaic over BOTH bands on Run 1 and Run 2 (fresh random caches)
        qs::Annotation secRect1;
        secRect1.type = qs::ToolType::Mosaic;
        secRect1.mosaicMode = qs::MosaicMode::SecureRandom;
        secRect1.isRectShape = true;
        secRect1.thicknessLevel = 1;
        secRect1.start = { 30, 50 };
        secRect1.end = { 420, 250 };

        qs::MosaicCache cacheRun1, cacheRun2;
        RECT fullSel{ 0, 0, 500, 300 };
        qs::DibBuffer outRun1 = qs::ComposeFinalImage(doc, fullSel, { secRect1 }, cacheRun1);
        qs::DibBuffer outRun2 = qs::ComposeFinalImage(doc, fullSel, { secRect1 }, cacheRun2);

        double secTextLuma = MeanLumaInRect(outRun1, { 40, 70, 380, 96 });
        double secBlankLuma = MeanLumaInRect(outRun1, { 40, 200, 380, 226 });
        printf("[INFO] SecureMosaic luma: textBand=%.2f, blankBand=%.2f, diff=%.2f\n",
               secTextLuma, secBlankLuma, std::abs(secTextLuma - secBlankLuma));

        // Verify:
        // (a) Text strokes are completely gone (no dark ink density leak — difference is tiny random variance)
        CHECK(std::abs(secTextLuma - secBlankLuma) < 20.0,
              "Anti-Depix: text band has no systematic ink-density darkening leak");
        // (b) Secure mosaic is clearly visible on white background (not pure 255 white)
        CHECK(secTextLuma < 240.0 && secTextLuma > 130.0,
              "Anti-Depix: mosaic pattern is visibly rendered on pure white background");
        // (c) CSPRNG non-determinism: two runs on the exact same input produce different mosaic cells
        int diffPixels = 0;
        for (int y = 70; y < 96; y += 4) {
            for (int x = 40; x < 380; x += 4) {
                if (outRun1.GetPixelRGB(x, y) != outRun2.GetPixelRGB(x, y)) ++diffPixels;
            }
        }
        printf("[INFO] CSPRNG run1 vs run2 differing sampled pixels=%d\n", diffPixels);
        CHECK(diffPixels > 200, "Anti-Depix: CSPRNG produces fresh unpredictable cells per capture");

        // 4. SolidRedact Mode (Information-Theoretically Irreversible 0-bit Residue Test)
        qs::Annotation solidAnn;
        solidAnn.type = qs::ToolType::Mosaic;
        solidAnn.mosaicMode = qs::MosaicMode::SolidRedact;
        solidAnn.isRectShape = true;
        solidAnn.color = qs::kPaletteColors[4]; // Near Black #1F1F1F
        solidAnn.start = { 35, 65 };
        solidAnn.end = { 400, 105 };

        qs::DibBuffer solidOut = qs::ComposeFinalImage(doc, fullSel, { solidAnn }, cacheRun1);
        bool allExactSolid = true;
        for (int y = 65; y < 105; ++y) {
            for (int x = 35; x < 400; ++x) {
                if (solidOut.GetPixelRGB(x, y) != qs::kPaletteColors[4]) {
                    allExactSolid = false;
                    break;
                }
            }
            if (!allExactSolid) break;
        }
        CHECK(allExactSolid, "SolidRedact: 100% pixels inside box overwritten with exact opaque color (0-bit residue)");

        // 5. All other annotation tools + cropped translation accuracy
        RECT sel{ 50, 40, 350, 260 }; // 300x220
        std::vector<qs::Annotation> anns;

        qs::Annotation rectAnn;
        rectAnn.type = qs::ToolType::Rect;
        rectAnn.color = qs::kPaletteColors[0];
        rectAnn.thicknessLevel = 1;
        rectAnn.start = { 60, 50 };
        rectAnn.end = { 160, 120 };
        anns.push_back(rectAnn);

        qs::Annotation ellipseAnn;
        ellipseAnn.type = qs::ToolType::Ellipse;
        ellipseAnn.color = qs::kPaletteColors[3];
        ellipseAnn.thicknessLevel = 1;
        ellipseAnn.start = { 80, 140 };
        ellipseAnn.end = { 180, 220 };
        anns.push_back(ellipseAnn);

        qs::Annotation arrowAnn;
        arrowAnn.type = qs::ToolType::Arrow;
        arrowAnn.color = qs::kPaletteColors[1];
        arrowAnn.thicknessLevel = 2;
        arrowAnn.start = { 70, 230 };
        arrowAnn.end = { 190, 180 };
        anns.push_back(arrowAnn);

        qs::Annotation brushAnn;
        brushAnn.type = qs::ToolType::Brush;
        brushAnn.color = qs::kPaletteColors[2];
        brushAnn.thicknessLevel = 1;
        brushAnn.points = { { 100, 60 }, { 120, 80 }, { 145, 70 } };
        anns.push_back(brushAnn);

        qs::Annotation freeMosaic;
        freeMosaic.type = qs::ToolType::Mosaic;
        freeMosaic.mosaicMode = qs::MosaicMode::SecureRandom;
        freeMosaic.isRectShape = false;
        freeMosaic.thicknessLevel = 1;
        freeMosaic.points = { { 210, 150 }, { 290, 150 } };
        anns.push_back(freeMosaic);

        qs::Annotation textAnn;
        textAnn.type = qs::ToolType::Text;
        textAnn.color = qs::kPaletteColors[4];
        textAnn.thicknessLevel = 1;
        textAnn.start = { 70, 70 };
        textAnn.fontPx = 22.0f;
        textAnn.text = L"QuickShot 安全测试";
        anns.push_back(textAnn);

        qs::DibBuffer composed = qs::ComposeFinalImage(doc, sel, anns, cacheRun1);
        CHECK(composed.IsValid() && composed.Width() == 300 && composed.Height() == 220, "ComposeFinalImage exact crop size");

        COLORREF rectPx = composed.GetPixelRGB(110 - sel.left, 50 - sel.top);
        CHECK(GetRValue(rectPx) > 200 && GetGValue(rectPx) < 110, "Red rectangle rendered at exact translated coords");

        // 6. File export (PNG, JPG, BMP)
        wchar_t tmpDir[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmpDir);
        std::wstring pngPath = std::wstring(tmpDir) + L"quickshot_test_out.png";
        std::wstring jpgPath = std::wstring(tmpDir) + L"quickshot_test_out.jpg";
        std::wstring bmpPath = std::wstring(tmpDir) + L"quickshot_test_out.bmp";

        CHECK(qs::SaveImageToFile(composed, pngPath) && CheckFileMagic(pngPath, { 0x89, 'P', 'N', 'G' }), "Export PNG valid");
        CHECK(qs::SaveImageToFile(composed, jpgPath) && CheckFileMagic(jpgPath, { 0xFF, 0xD8 }), "Export JPG valid");
        CHECK(qs::SaveImageToFile(composed, bmpPath) && CheckFileMagic(bmpPath, { 'B', 'M' }), "Export BMP valid");

        DeleteFileW(pngPath.c_str());
        DeleteFileW(jpgPath.c_str());
        DeleteFileW(bmpPath.c_str());

        // 7. Clipboard dual-format export (CF_DIB + PNG)
        CHECK(qs::CopyImageToClipboard(nullptr, composed), "CopyImageToClipboard succeeded");
        UINT pngFmt = RegisterClipboardFormatW(L"PNG");
        bool hasDib = IsClipboardFormatAvailable(CF_DIB) != FALSE;
        bool hasPng = IsClipboardFormatAvailable(pngFmt) != FALSE;
        CHECK(hasDib && hasPng, "Clipboard contains both CF_DIB and PNG formats");

        if (OpenClipboard(nullptr)) {
            EmptyClipboard();
            CloseClipboard();
        }
    }

    Gdiplus::GdiplusShutdown(gdipToken);
    CoUninitialize();
    printf("\nALL CORE & ANTI-DEPIX SECURITY TESTS PASSED!\n");
    return rc;
}
