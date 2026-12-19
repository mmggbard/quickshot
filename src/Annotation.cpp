#include "Annotation.h"
#include <algorithm>
#include <array>
#include <cmath>

// Windows OS CSPRNG in advapi32.dll (zero network dependencies, already linked)
extern "C" BOOLEAN NTAPI SystemFunction036(PVOID RandomBuffer, ULONG RandomBufferLength);

namespace qs {

namespace {

// Fast, high-entropy PRNG seeded exclusively from OS CSPRNG (RtlGenRandom / SystemFunction036)
struct SecurePrng {
    uint64_t s[4]{};

    SecurePrng() {
        if (!SystemFunction036(s, sizeof(s))) {
            // Fallback mix if ever called in an unusual environment
            LARGE_INTEGER qpc{};
            QueryPerformanceCounter(&qpc);
            s[0] = static_cast<uint64_t>(qpc.QuadPart) ^ 0x9E3779B97F4A7C15ULL;
            s[1] = static_cast<uint64_t>(GetCurrentProcessId()) * 0xBF58476D1CE4E5B9ULL;
            s[2] = static_cast<uint64_t>(GetTickCount64()) * 0x94D049BB133111EBULL;
            s[3] = reinterpret_cast<uintptr_t>(this) ^ 0xD6E8FEB86659FD93ULL;
        }
        for (int i = 0; i < 8; ++i) Next();
    }

    static inline uint64_t RotL(uint64_t x, int k) {
        return (x << k) | (x >> (64 - k));
    }

    inline uint64_t Next() {
        const uint64_t result = RotL(s[1] * 5, 7) * 9;
        const uint64_t t = s[1] << 17;
        s[2] ^= s[0];
        s[3] ^= s[1];
        s[1] ^= s[2];
        s[0] ^= s[3];
        s[2] ^= t;
        s[3] = RotL(s[3], 45);
        return result;
    }

    inline int NextRange(int lo, int hi) {
        if (hi <= lo) return lo;
        uint64_t span = static_cast<uint64_t>(hi - lo) + 1ULL;
        return lo + static_cast<int>(Next() % span);
    }
};

inline uint8_t ClampByte(int v) {
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}

// Draws a crisp WeChat-style tapered solid arrow from start -> end.
void DrawWeChatArrow(Gdiplus::Graphics& g, POINT start, POINT end, COLORREF color, int thicknessLevel) {
    const float dx = static_cast<float>(end.x - start.x);
    const float dy = static_cast<float>(end.y - start.y);
    const float len = std::hypot(dx, dy);
    if (len < 3.0f) return;

    const float scale = StrokeWidthForTool(ToolType::Arrow, thicknessLevel);
    const float ux = dx / len;
    const float uy = dy / len;
    const float px = -uy; // perpendicular unit vector
    const float py = ux;

    const float headLen = std::min(len * 0.55f, 16.0f * scale);
    const float headHalfW = headLen * 0.42f;
    const float neckHalfW = headLen * 0.16f;
    const float tailHalfW = std::max(1.0f, 1.4f * scale);

    const float neckDist = len - headLen * 0.80f;
    const float wingDist = len - headLen;

    const float sx = static_cast<float>(start.x);
    const float sy = static_cast<float>(start.y);

    Gdiplus::PointF poly[7] = {
        { sx + px * tailHalfW,                       sy + py * tailHalfW },
        { sx + ux * neckDist + px * neckHalfW,       sy + uy * neckDist + py * neckHalfW },
        { sx + ux * wingDist + px * headHalfW,       sy + uy * wingDist + py * headHalfW },
        { static_cast<float>(end.x),                 static_cast<float>(end.y) },
        { sx + ux * wingDist - px * headHalfW,       sy + uy * wingDist - py * headHalfW },
        { sx + ux * neckDist - px * neckHalfW,       sy + uy * neckDist - py * neckHalfW },
        { sx - px * tailHalfW,                       sy - py * tailHalfW }
    };

    Gdiplus::SolidBrush brush(ColorRefToGdip(color));
    g.FillPolygon(&brush, poly, 7);
    g.FillEllipse(&brush, sx - tailHalfW, sy - tailHalfW, tailHalfW * 2.0f, tailHalfW * 2.0f);
}

void DrawFreehandStroke(Gdiplus::Graphics& g, const std::vector<POINT>& pts, Gdiplus::Pen& pen, Gdiplus::Brush& dotBrush, float diameter) {
    if (pts.empty()) return;
    if (pts.size() == 1) {
        const float r = diameter * 0.5f;
        g.FillEllipse(&dotBrush, pts[0].x - r, pts[0].y - r, diameter, diameter);
        return;
    }

    std::vector<Gdiplus::PointF> fpts;
    fpts.reserve(pts.size());
    for (const auto& p : pts) {
        fpts.emplace_back(static_cast<float>(p.x), static_cast<float>(p.y));
    }

    Gdiplus::GraphicsPath path;
    if (fpts.size() == 2) {
        path.AddLine(fpts[0], fpts[1]);
    } else {
        path.AddCurve(fpts.data(), static_cast<INT>(fpts.size()), 0.35f);
    }
    g.DrawPath(&pen, &path);
}

} // namespace

void MosaicCache::Reset() {
    for (auto& entry : levels_) {
        entry.gdipBitmap.reset();
        entry.dib.Destroy();
    }
}

Gdiplus::Bitmap* MosaicCache::GetOrBuild(const DibBuffer& orig, int thicknessLevel) {
    int idx = std::clamp(thicknessLevel, 0, 2);
    auto& entry = levels_[idx];
    if (entry.gdipBitmap) return entry.gdipBitmap.get();
    if (!orig.IsValid()) return nullptr;

    const int w = orig.Width();
    const int h = orig.Height();
    const int block = MosaicBlockSizeForLevel(idx);
    if (!entry.dib.Create(w, h)) return nullptr;

    // Anti-Depix & Anti-AI Secure Mosaic Algorithm:
    // 1. Cryptographically random grid phase offset prevents pixel-grid alignment attacks.
    // 2. Wide-neighborhood (radius = 3.5 * block) sparse median sampling extracts ONLY the
    //    coarse ambient background tone and completely rejects text strokes / fine details
    //    (unlike traditional box-averaging, which leaks exact per-block ink density!).
    // 3. Coarse bit quantization (step 32) destroys smooth luminance gradients.
    // 4. Independent CSPRNG per-cell luminance & chroma perturbation floods every block with
    //    high-amplitude unpredictable entropy, making inversion by Depix or AI models impossible.
    SecurePrng rng;
    const int phaseX = rng.NextRange(0, block - 1);
    const int phaseY = rng.NextRange(0, block - 1);
    const int wideRadius = std::max(block * 3, 42);

    const uint8_t* src = orig.Bits();
    uint8_t* dst = entry.dib.Bits();
    const int stride = orig.Stride();

    // Sample 11 points across a wide area (far larger than any text character) and take median
    constexpr int kSamples = 11;
    std::array<uint8_t, kSamples> sampB{};
    std::array<uint8_t, kSamples> sampG{};
    std::array<uint8_t, kSamples> sampR{};

    for (int by = -phaseY; by < h; by += block) {
        const int yStart = std::max(0, by);
        const int yEnd = std::min(by + block, h);
        const int cy = (yStart + yEnd) / 2;

        for (int bx = -phaseX; bx < w; bx += block) {
            const int xStart = std::max(0, bx);
            const int xEnd = std::min(bx + block, w);
            const int cx = (xStart + xEnd) / 2;

            for (int k = 0; k < kSamples; ++k) {
                int sx = std::clamp(cx + rng.NextRange(-wideRadius, wideRadius), 0, w - 1);
                int sy = std::clamp(cy + rng.NextRange(-wideRadius, wideRadius), 0, h - 1);
                const uint8_t* p = src + static_cast<size_t>(sy) * stride + static_cast<size_t>(sx) * 4;
                sampB[k] = p[0];
                sampG[k] = p[1];
                sampR[k] = p[2];
            }

            std::nth_element(sampB.begin(), sampB.begin() + kSamples / 2, sampB.end());
            std::nth_element(sampG.begin(), sampG.begin() + kSamples / 2, sampG.end());
            std::nth_element(sampR.begin(), sampR.begin() + kSamples / 2, sampR.end());

            // Coarse 32-level quantization removes subtle tonal gradients
            int baseB = static_cast<int>(sampB[kSamples / 2] & 0xE0) + 16;
            int baseG = static_cast<int>(sampG[kSamples / 2] & 0xE0) + 16;
            int baseR = static_cast<int>(sampR[kSamples / 2] & 0xE0) + 16;

            // Pull extreme white/black slightly inward so the secure mosaic pattern stays
            // visually obvious on pure-white documents or pure-black dark-mode windows
            baseB = std::clamp(baseB, 42, 214);
            baseG = std::clamp(baseG, 42, 214);
            baseR = std::clamp(baseR, 42, 214);

            // Inject strong independent CSPRNG luminance + subtle chroma noise per cell
            const int lumaJitter = rng.NextRange(-40, 40);
            const uint8_t outB = ClampByte(baseB + lumaJitter + rng.NextRange(-16, 16));
            const uint8_t outG = ClampByte(baseG + lumaJitter + rng.NextRange(-16, 16));
            const uint8_t outR = ClampByte(baseR + lumaJitter + rng.NextRange(-16, 16));

            for (int y = yStart; y < yEnd; ++y) {
                uint8_t* row = dst + static_cast<size_t>(y) * stride;
                for (int x = xStart; x < xEnd; ++x) {
                    const size_t o = static_cast<size_t>(x) * 4;
                    row[o + 0] = outB;
                    row[o + 1] = outG;
                    row[o + 2] = outR;
                    row[o + 3] = 255;
                }
            }
        }
    }

    entry.gdipBitmap = std::make_unique<Gdiplus::Bitmap>(
        w, h, stride, PixelFormat32bppRGB, entry.dib.Bits());
    return entry.gdipBitmap.get();
}

void DrawAnnotation(Gdiplus::Graphics& g, const Annotation& ann, const DibBuffer& orig, MosaicCache& mosaicCache) {
    switch (ann.type) {
        case ToolType::Rect: {
            RECT r = NormalizeRect(ann.start.x, ann.start.y, ann.end.x, ann.end.y);
            if (RectWidth(r) < 1 && RectHeight(r) < 1) return;
            float sw = StrokeWidthForTool(ToolType::Rect, ann.thicknessLevel);
            Gdiplus::Pen pen(ColorRefToGdip(ann.color), sw);
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            g.DrawRectangle(&pen,
                static_cast<float>(r.left), static_cast<float>(r.top),
                static_cast<float>(RectWidth(r)), static_cast<float>(RectHeight(r)));
            break;
        }
        case ToolType::Ellipse: {
            RECT r = NormalizeRect(ann.start.x, ann.start.y, ann.end.x, ann.end.y);
            if (RectWidth(r) < 1 && RectHeight(r) < 1) return;
            float sw = StrokeWidthForTool(ToolType::Ellipse, ann.thicknessLevel);
            Gdiplus::Pen pen(ColorRefToGdip(ann.color), sw);
            g.DrawEllipse(&pen,
                static_cast<float>(r.left), static_cast<float>(r.top),
                static_cast<float>(RectWidth(r)), static_cast<float>(RectHeight(r)));
            break;
        }
        case ToolType::Arrow: {
            DrawWeChatArrow(g, ann.start, ann.end, ann.color, ann.thicknessLevel);
            break;
        }
        case ToolType::Brush: {
            float sw = StrokeWidthForTool(ToolType::Brush, ann.thicknessLevel);
            Gdiplus::SolidBrush dotBrush(ColorRefToGdip(ann.color));
            Gdiplus::Pen pen(ColorRefToGdip(ann.color), sw);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            DrawFreehandStroke(g, ann.points, pen, dotBrush, sw);
            break;
        }
        case ToolType::Mosaic: {
            if (ann.mosaicMode == MosaicMode::SolidRedact) {
                Gdiplus::SolidBrush solidBrush(ColorRefToGdip(ann.color, 255));
                if (ann.isRectShape) {
                    RECT r = NormalizeRect(ann.start.x, ann.start.y, ann.end.x, ann.end.y);
                    if (RectWidth(r) < 1 || RectHeight(r) < 1) return;
                    auto oldSmooth = g.GetSmoothingMode();
                    g.SetSmoothingMode(Gdiplus::SmoothingModeNone);
                    g.FillRectangle(&solidBrush, r.left, r.top, RectWidth(r), RectHeight(r));
                    g.SetSmoothingMode(oldSmooth);
                } else {
                    float sw = StrokeWidthForTool(ToolType::Mosaic, ann.thicknessLevel);
                    Gdiplus::Pen pen(ColorRefToGdip(ann.color, 255), sw);
                    pen.SetStartCap(Gdiplus::LineCapRound);
                    pen.SetEndCap(Gdiplus::LineCapRound);
                    pen.SetLineJoin(Gdiplus::LineJoinRound);
                    DrawFreehandStroke(g, ann.points, pen, solidBrush, sw);
                }
            } else {
                Gdiplus::Bitmap* mosaicBmp = mosaicCache.GetOrBuild(orig, ann.thicknessLevel);
                if (!mosaicBmp) return;
                Gdiplus::TextureBrush texBrush(mosaicBmp);
                if (ann.isRectShape) {
                    RECT r = NormalizeRect(ann.start.x, ann.start.y, ann.end.x, ann.end.y);
                    if (RectWidth(r) < 1 || RectHeight(r) < 1) return;
                    auto oldSmooth = g.GetSmoothingMode();
                    g.SetSmoothingMode(Gdiplus::SmoothingModeNone);
                    g.FillRectangle(&texBrush, r.left, r.top, RectWidth(r), RectHeight(r));
                    g.SetSmoothingMode(oldSmooth);
                } else {
                    float sw = StrokeWidthForTool(ToolType::Mosaic, ann.thicknessLevel);
                    Gdiplus::Pen pen(&texBrush, sw);
                    pen.SetStartCap(Gdiplus::LineCapRound);
                    pen.SetEndCap(Gdiplus::LineCapRound);
                    pen.SetLineJoin(Gdiplus::LineJoinRound);
                    DrawFreehandStroke(g, ann.points, pen, texBrush, sw);
                }
            }
            break;
        }
        case ToolType::Text: {
            if (ann.text.empty()) return;
            float px = ann.fontPx > 4.0f ? ann.fontPx : StrokeWidthForTool(ToolType::Text, ann.thicknessLevel);
            Gdiplus::FontFamily family(L"Microsoft YaHei UI");
            Gdiplus::Font font(&family, px, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            Gdiplus::SolidBrush brush(ColorRefToGdip(ann.color));
            Gdiplus::StringFormat fmt(Gdiplus::StringFormat::GenericTypographic());
            fmt.SetFormatFlags(fmt.GetFormatFlags() | Gdiplus::StringFormatFlagsMeasureTrailingSpaces);

            auto oldHint = g.GetTextRenderingHint();
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
            g.DrawString(
                ann.text.c_str(),
                static_cast<INT>(ann.text.size()),
                &font,
                Gdiplus::PointF(static_cast<float>(ann.start.x), static_cast<float>(ann.start.y)),
                &fmt,
                &brush);
            g.SetTextRenderingHint(oldHint);
            break;
        }
        default:
            break;
    }
}

DibBuffer ComposeFinalImage(
    const DibBuffer& orig,
    const RECT& selectionRect,
    const std::vector<Annotation>& annotations,
    MosaicCache& mosaicCache)
{
    DibBuffer out = orig.Crop(selectionRect);
    if (!out.IsValid() || annotations.empty()) {
        return out;
    }

    RECT clamped = ClampRectToBounds(selectionRect, orig.Width(), orig.Height());

    Gdiplus::Graphics g(out.DC());
    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.TranslateTransform(static_cast<float>(-clamped.left), static_cast<float>(-clamped.top));

    for (const auto& ann : annotations) {
        DrawAnnotation(g, ann, orig, mosaicCache);
    }

    // Ensure alpha byte stays 255 everywhere after GDI+ compositing
    const size_t count = static_cast<size_t>(out.Width()) * static_cast<size_t>(out.Height());
    uint8_t* bits = out.Bits();
    for (size_t i = 0; i < count; ++i) {
        bits[i * 4 + 3] = 255;
    }

    return out;
}

} // namespace qs
