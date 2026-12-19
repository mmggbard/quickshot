#pragma once

#include "ScreenCapture.h"
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace qs {

enum class ToolType {
    None = 0,
    Rect,
    Ellipse,
    Arrow,
    Brush,
    Mosaic,
    Text
};

enum class MosaicMode {
    SecureRandom = 0, // Anti-Depix / Anti-AI: random phase + wide-median backdrop + CSPRNG per-cell perturbation
    SolidRedact  = 1  // Information-theoretically irreversible: 100% opaque solid color overwrite (0-bit residue)
};

constexpr std::array<COLORREF, 6> kPaletteColors = {
    RGB(0xF5, 0x4A, 0x45), // 0: WeChat Red
    RGB(0xFF, 0xBB, 0x00), // 1: Yellow
    RGB(0x14, 0x7E, 0xFF), // 2: Blue
    RGB(0x07, 0xC1, 0x60), // 3: WeChat Green
    RGB(0x1F, 0x1F, 0x1F), // 4: Near Black
    RGB(0xFF, 0xFF, 0xFF)  // 5: White
};

inline Gdiplus::Color ColorRefToGdip(COLORREF c, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

inline float StrokeWidthForTool(ToolType tool, int thicknessLevel) {
    thicknessLevel = std::clamp(thicknessLevel, 0, 2);
    switch (tool) {
        case ToolType::Rect:
        case ToolType::Ellipse: {
            constexpr float kWidths[3] = { 2.0f, 4.0f, 6.0f };
            return kWidths[thicknessLevel];
        }
        case ToolType::Brush: {
            constexpr float kWidths[3] = { 2.5f, 5.0f, 9.5f };
            return kWidths[thicknessLevel];
        }
        case ToolType::Mosaic: {
            constexpr float kWidths[3] = { 22.0f, 36.0f, 54.0f };
            return kWidths[thicknessLevel];
        }
        case ToolType::Arrow: {
            constexpr float kWidths[3] = { 1.0f, 1.45f, 2.0f }; // scale multiplier
            return kWidths[thicknessLevel];
        }
        case ToolType::Text: {
            constexpr float kFontPx[3] = { 18.0f, 26.0f, 36.0f };
            return kFontPx[thicknessLevel];
        }
        default:
            return 3.0f;
    }
}

inline int MosaicBlockSizeForLevel(int thicknessLevel) {
    // Larger blocks + randomized grid phase destroy glyph/feature resolution
    constexpr int kBlocks[3] = { 12, 18, 28 };
    return kBlocks[std::clamp(thicknessLevel, 0, 2)];
}

struct Annotation {
    ToolType type = ToolType::None;
    COLORREF color = kPaletteColors[0];
    int thicknessLevel = 1; // 0=small, 1=medium, 2=large

    // Mosaic enhancements
    MosaicMode mosaicMode = MosaicMode::SecureRandom;
    bool isRectShape = false; // When true on Mosaic, fills rectangle [start, end] cleanly (Shift+drag)

    // For Rect / Ellipse / Arrow / Text origin / Rect-mode Mosaic
    POINT start{};
    POINT end{};

    // For Brush / freehand Mosaic strokes
    std::vector<POINT> points;

    // For Text
    std::wstring text;
    float fontPx = 24.0f; // Physical pixel font height at creation time
};

// Lazily builds cryptographically randomized, anti-Depix / anti-AI mosaic textures.
class MosaicCache {
public:
    void Reset();
    Gdiplus::Bitmap* GetOrBuild(const DibBuffer& orig, int thicknessLevel);

private:
    struct LevelEntry {
        DibBuffer dib;
        std::unique_ptr<Gdiplus::Bitmap> gdipBitmap;
    };
    std::array<LevelEntry, 3> levels_;
};

// Renders a single annotation in virtual-screen coordinates onto the given Graphics.
void DrawAnnotation(Gdiplus::Graphics& g, const Annotation& ann, const DibBuffer& orig, MosaicCache& mosaicCache);

// Composes the final cropped image with all annotations applied (clean, no UI handles).
DibBuffer ComposeFinalImage(
    const DibBuffer& orig,
    const RECT& selectionRect,
    const std::vector<Annotation>& annotations,
    MosaicCache& mosaicCache);

} // namespace qs
