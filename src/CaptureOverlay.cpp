#include "CaptureOverlay.h"
#include "ImageExport.h"
#include <windowsx.h>

namespace qs {

namespace {
constexpr wchar_t kOverlayClassName[] = L"QuickShot_CaptureOverlay_Class";
constexpr UINT_PTR kToastTimerId = 101;
constexpr int kTextEditCtrlId = 5001;

// Active instance pointer for EDIT subclassing (only one capture overlay exists at a time)
CaptureOverlay* g_activeOverlayForEdit = nullptr;
} // namespace

CaptureOverlay::CaptureOverlay(HINSTANCE hInst, AppConfig& config)
    : hInst_(hInst), config_(config) {
    colorIndex_ = config_.lastColorIndex;
    thicknessIndex_ = config_.lastThicknessIndex;
    mosaicMode_ = static_cast<MosaicMode>(std::clamp(config_.lastMosaicMode, 0, 1));
    redactColorIndex_ = std::clamp(config_.lastRedactColorIndex, 0, 5);
}

CaptureOverlay::~CaptureOverlay() {
    Cancel();
}

void CaptureOverlay::RegisterOverlayClass() {
    static bool registered = false;
    if (registered) return;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProcStatic;
    wc.hInstance = hInst_;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = kOverlayClassName;
    RegisterClassExW(&wc);
    registered = true;
}

bool CaptureOverlay::Start(HWND ownerWnd, CompletionCallback onComplete) {
    if (hwnd_) return false;

    ownerWnd_ = ownerWnd;
    onComplete_ = std::move(onComplete);
    colorIndex_ = std::clamp(config_.lastColorIndex, 0, 5);
    thicknessIndex_ = std::clamp(config_.lastThicknessIndex, 0, 2);
    mosaicMode_ = static_cast<MosaicMode>(std::clamp(config_.lastMosaicMode, 0, 1));
    redactColorIndex_ = std::clamp(config_.lastRedactColorIndex, 0, 5);

    // Reset state
    phase_ = Phase::Hovering;
    dragMode_ = DragMode::None;
    activeTool_ = ToolType::None;
    annotations_.clear();
    redoStack_.clear();
    mosaicCache_.Reset();
    drawingAnn_ = false;
    hoveredBtn_ = ToolbarBtnId::None;
    toastText_.clear();
    toastExpireTick_ = 0;
    fullVirtualSelected_ = false;
    savingModal_ = false;
    prevDirtyRect_ = {};
    canvasHasDimBackdrop_ = false;

    // 1. Capture entire virtual desktop & visible windows BEFORE creating our overlay
    if (!snapshot_.CaptureAll(ownerWnd)) {
        return false;
    }
    if (!canvas_.Create(snapshot_.width, snapshot_.height)) {
        return false;
    }
    // Pre-populate canvas once with darkened backdrop so subsequent frames only restore prevDirtyRect_
    memcpy(canvas_.Bits(), snapshot_.dim.Bits(),
           static_cast<size_t>(canvas_.Stride()) * static_cast<size_t>(canvas_.Height()));
    canvasHasDimBackdrop_ = true;

    // Initialize cursor & hovered window immediately
    POINT screenPt{};
    GetCursorPos(&screenPt);
    cursorPt_ = { screenPt.x - snapshot_.virtualX, screenPt.y - snapshot_.virtualY };
    hasCursorPt_ = true;
    hoveredWinRect_ = snapshot_.HitTestWindow(cursorPt_.x, cursorPt_.y);
    selectionRect_ = {};

    RegisterOverlayClass();

    // 2. Create topmost borderless overlay covering all monitors
    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kOverlayClassName,
        L"QuickShot Overlay",
        WS_POPUP | WS_CLIPCHILDREN,
        snapshot_.virtualX, snapshot_.virtualY,
        snapshot_.width, snapshot_.height,
        nullptr, nullptr, hInst_, this);

    if (!hwnd_) {
        canvas_.Destroy();
        return false;
    }

    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    InvalidateRect(hwnd_, nullptr, FALSE);
    UpdateWindow(hwnd_);
    return true;
}

void CaptureOverlay::Cancel() {
    if (!hwnd_) return;
    OverlayResult res;
    res.kind = OverlayResultKind::Cancelled;
    CloseOverlay(std::move(res));
}

void CaptureOverlay::CloseOverlay(OverlayResult&& result) {
    CancelTextEdit();

    // Save editor preferences
    config_.lastColorIndex = colorIndex_;
    config_.lastThicknessIndex = thicknessIndex_;
    config_.lastMosaicMode = static_cast<int>(mosaicMode_);
    config_.lastRedactColorIndex = redactColorIndex_;
    config_.Save();

    HWND wnd = hwnd_;
    hwnd_ = nullptr;
    if (wnd) {
        KillTimer(wnd, kToastTimerId);
        DestroyWindow(wnd);
    }

    // Free large desktop bitmaps immediately and hint Windows to trim working set back to ~3MB
    mosaicCache_.Reset();
    canvas_.Destroy();
    snapshot_.orig.Destroy();
    snapshot_.dim.Destroy();
    snapshot_.windowRects.clear();
    annotations_.clear();
    redoStack_.clear();
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));

    auto cb = std::move(onComplete_);
    if (cb) {
        cb(std::move(result));
    }
}

LRESULT CALLBACK CaptureOverlay::WndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    CaptureOverlay* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<CaptureOverlay*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<CaptureOverlay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) {
        return self->WndProc(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CaptureOverlay::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1; // Double-buffered full redraw in WM_PAINT

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            RenderFrame();
            const int rx = ps.rcPaint.left;
            const int ry = ps.rcPaint.top;
            const int rw = RectWidth(ps.rcPaint);
            const int rh = RectHeight(ps.rcPaint);
            if (rw > 0 && rh > 0) {
                BitBlt(hdc, rx, ry, rw, rh, canvas_.DC(), rx, ry, SRCCOPY);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnMouseMove(pt);
            return 0;
        }

        case WM_LBUTTONDOWN: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnLButtonDown(pt);
            return 0;
        }

        case WM_LBUTTONDBLCLK: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnLButtonDblClk(pt);
            return 0;
        }

        case WM_LBUTTONUP: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnLButtonUp(pt);
            return 0;
        }

        case WM_RBUTTONUP: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            OnRButtonUp(pt);
            return 0;
        }

        case WM_KEYDOWN: {
            OnKeyDown(wParam);
            return 0;
        }

        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT && hwnd == reinterpret_cast<HWND>(wParam)) {
                UpdateCursorForPoint(cursorPt_);
                return TRUE;
            }
            break;
        }

        case WM_CTLCOLOREDIT: {
            if (reinterpret_cast<HWND>(lParam) == textEdit_) {
                HDC hdc = reinterpret_cast<HDC>(wParam);
                COLORREF col = kPaletteColors[colorIndex_];
                SetTextColor(hdc, col);
                // Choose contrasting crisp background for the temporary edit box
                bool isLightText = (GetRValue(col) + GetGValue(col) + GetBValue(col)) > 550;
                COLORREF bg = isLightText ? RGB(32, 32, 36) : RGB(255, 255, 255);
                SetBkColor(hdc, bg);
                if (textEditBgBrush_) DeleteObject(textEditBgBrush_);
                textEditBgBrush_ = CreateSolidBrush(bg);
                return reinterpret_cast<LRESULT>(textEditBgBrush_);
            }
            break;
        }

        case WM_COMMAND: {
            if (LOWORD(wParam) == kTextEditCtrlId && HIWORD(wParam) == EN_CHANGE) {
                UpdateTextEditFontAndSize();
                return 0;
            }
            break;
        }

        case WM_TIMER: {
            if (wParam == kToastTimerId) {
                if (GetTickCount() >= toastExpireTick_) {
                    toastText_.clear();
                    KillTimer(hwnd, kToastTimerId);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            break;
        }

        case WM_ACTIVATE: {
            if (LOWORD(wParam) == WA_INACTIVE && !savingModal_ && !textEdit_) {
                // Keep overlay topmost if user accidentally clicks taskbar/secondary UI? No, keep focus smooth.
            }
            break;
        }

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ============================================================================
// Rendering Pipeline (Zero-Flicker Double Buffer)
// ============================================================================

void CaptureOverlay::RenderFrame() {
    if (!canvas_.IsValid() || !snapshot_.dim.IsValid() || !snapshot_.orig.IsValid()) return;

    // 1. Restore only the previously drawn dirty region from darkened backdrop (avoids 55MB/frame memcpy on dual-4K!)
    if (!canvasHasDimBackdrop_) {
        memcpy(canvas_.Bits(), snapshot_.dim.Bits(),
               static_cast<size_t>(canvas_.Stride()) * static_cast<size_t>(canvas_.Height()));
        canvasHasDimBackdrop_ = true;
    } else if (RectWidth(prevDirtyRect_) > 0 && RectHeight(prevDirtyRect_) > 0) {
        BitBlt(canvas_.DC(),
               prevDirtyRect_.left, prevDirtyRect_.top,
               RectWidth(prevDirtyRect_), RectHeight(prevDirtyRect_),
               snapshot_.dim.DC(),
               prevDirtyRect_.left, prevDirtyRect_.top,
               SRCCOPY);
    }

    RECT curDirty{};
    auto expandDirty = [&](RECT r, int pad) {
        if (RectWidth(r) <= 0 || RectHeight(r) <= 0) return;
        InflateRect(&r, pad, pad);
        r = ClampRectToBounds(r, snapshot_.width, snapshot_.height);
        if (RectWidth(curDirty) <= 0 || RectHeight(curDirty) <= 0) {
            curDirty = r;
        } else {
            UnionRect(&curDirty, &curDirty, &r);
        }
    };

    const RECT activeRect = (phase_ == Phase::Hovering) ? hoveredWinRect_ : selectionRect_;
    const bool hasActiveRect = RectWidth(activeRect) > 0 && RectHeight(activeRect) > 0;

    // 2. Restore crisp original desktop inside the active selection/hover area
    if (hasActiveRect) {
        BitBlt(canvas_.DC(),
               activeRect.left, activeRect.top,
               RectWidth(activeRect), RectHeight(activeRect),
               snapshot_.orig.DC(),
               activeRect.left, activeRect.top,
               SRCCOPY);
    }

    Gdiplus::Graphics g(canvas_.DC());
    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);

    // 3. Draw committed & in-progress annotations clipped strictly to selectionRect_
    if (phase_ == Phase::Selected && hasActiveRect) {
        g.SetClip(Gdiplus::Rect(selectionRect_.left, selectionRect_.top,
                                RectWidth(selectionRect_), RectHeight(selectionRect_)));
        for (const auto& ann : annotations_) {
            DrawAnnotation(g, ann, snapshot_.orig, mosaicCache_);
        }
        if (drawingAnn_) {
            DrawAnnotation(g, currentAnn_, snapshot_.orig, mosaicCache_);
            if (currentAnn_.type == ToolType::Mosaic && currentAnn_.isRectShape) {
                RECT mr = NormalizeRect(currentAnn_.start.x, currentAnn_.start.y, currentAnn_.end.x, currentAnn_.end.y);
                if (RectWidth(mr) > 1 && RectHeight(mr) > 1) {
                    Gdiplus::Pen guidePen(AccentGreen(220), 1.5f);
                    guidePen.SetDashStyle(Gdiplus::DashStyleDash);
                    g.DrawRectangle(&guidePen,
                        static_cast<float>(mr.left), static_cast<float>(mr.top),
                        static_cast<float>(RectWidth(mr)), static_cast<float>(RectHeight(mr)));
                }
            }
        }
        g.ResetClip();
    }

    const UINT cursorDpi = snapshot_.MonitorAt(cursorPt_.x, cursorPt_.y).dpi;
    const UINT selDpi = hasActiveRect
        ? snapshot_.MonitorAt((activeRect.left + activeRect.right) / 2,
                              (activeRect.top + activeRect.bottom) / 2).dpi
        : cursorDpi;

    // 4. Selection border & resize handles + size badge
    if (hasActiveRect) {
        DrawSelectionAndHandles(g, selDpi);
        DrawSizeBadge(g, activeRect, selDpi);
        // Active rect + handles + size badge above/inside top-left
        RECT withBadge = activeRect;
        withBadge.top -= ScaleByDpi(44, selDpi);
        withBadge.right = std::max<LONG>(withBadge.right, activeRect.left + ScaleByDpi(180, selDpi));
        expandDirty(withBadge, ScaleByDpi(16, selDpi));
    }

    // 5. Pixel magnifier & color picker when hovering, dragging new selection, or resizing
    bool showMagnifier = hasCursorPt_ && (
        phase_ == Phase::Hovering ||
        phase_ == Phase::Selecting ||
        (dragMode_ >= DragMode::ResizeTL && dragMode_ <= DragMode::ResizeL));
    if (showMagnifier) {
        DrawMagnifier(g, cursorPt_, cursorDpi);
        int magSpan = ScaleByDpi(240, cursorDpi);
        expandDirty({ cursorPt_.x - magSpan, cursorPt_.y - magSpan, cursorPt_.x + magSpan, cursorPt_.y + magSpan }, 8);
    }

    // 6. Floating WeChat-style toolbar & sub-panel
    if (phase_ == Phase::Selected && hasActiveRect && dragMode_ != DragMode::MoveSelection &&
        !(dragMode_ >= DragMode::ResizeTL && dragMode_ <= DragMode::ResizeL)) {
        UpdateToolbarLayout();
        DrawToolbar(g, selDpi);
        expandDirty(toolbarRect_, ScaleByDpi(48, selDpi)); // includes tooltip & shadow
        if (activeTool_ != ToolType::None) {
            DrawSubPanel(g, selDpi);
            expandDirty(subPanelRect_, ScaleByDpi(16, selDpi));
        }
        if (hoveredBtn_ != ToolbarBtnId::None) {
            DrawTooltip(g, selDpi);
        }
    }

    // 7. Toast (e.g. color copied)
    if (!toastText_.empty()) {
        DrawToast(g, cursorDpi);
        const MonitorInfoItem mon = snapshot_.MonitorAt(cursorPt_.x, cursorPt_.y);
        RECT toastBand{ mon.rcMonitor.left, mon.rcMonitor.top, mon.rcMonitor.right, mon.rcMonitor.top + ScaleByDpi(120, cursorDpi) };
        expandDirty(toastBand, 8);
    }

    prevDirtyRect_ = curDirty;
}

void CaptureOverlay::DrawSelectionAndHandles(Gdiplus::Graphics& g, UINT dpi) {
    const RECT rc = (phase_ == Phase::Hovering) ? hoveredWinRect_ : selectionRect_;
    const float borderW = (phase_ == Phase::Hovering) ? ScaleByDpiF(2.5f, dpi) : ScaleByDpiF(1.8f, dpi);

    Gdiplus::Pen borderPen(AccentGreen(), borderW);
    g.DrawRectangle(&borderPen,
        static_cast<float>(rc.left), static_cast<float>(rc.top),
        static_cast<float>(RectWidth(rc)), static_cast<float>(RectHeight(rc)));

    // Draw 8 crisp circular handles in Selected mode when not using a drawing tool
    if (phase_ == Phase::Selected && activeTool_ == ToolType::None) {
        const float r = ScaleByDpiF(4.0f, dpi);
        const float cx = (rc.left + rc.right) * 0.5f;
        const float cy = (rc.top + rc.bottom) * 0.5f;
        const Gdiplus::PointF pts[8] = {
            { static_cast<float>(rc.left),  static_cast<float>(rc.top) },
            { cx,                           static_cast<float>(rc.top) },
            { static_cast<float>(rc.right), static_cast<float>(rc.top) },
            { static_cast<float>(rc.right), cy },
            { static_cast<float>(rc.right), static_cast<float>(rc.bottom) },
            { cx,                           static_cast<float>(rc.bottom) },
            { static_cast<float>(rc.left),  static_cast<float>(rc.bottom) },
            { static_cast<float>(rc.left),  cy }
        };

        Gdiplus::SolidBrush fillWhite(Gdiplus::Color(255, 255, 255, 255));
        Gdiplus::Pen ringPen(AccentGreen(), ScaleByDpiF(1.5f, dpi));
        for (const auto& p : pts) {
            g.FillEllipse(&fillWhite, p.X - r, p.Y - r, r * 2.0f, r * 2.0f);
            g.DrawEllipse(&ringPen, p.X - r, p.Y - r, r * 2.0f, r * 2.0f);
        }
    }
}

void CaptureOverlay::DrawSizeBadge(Gdiplus::Graphics& g, const RECT& targetRect, UINT dpi) {
    wchar_t label[64] = {};
    wsprintfW(label, L"%d × %d", RectWidth(targetRect), RectHeight(targetRect));

    const float fontPx = ScaleByDpiF(12.0f, dpi);
    Gdiplus::FontFamily family(L"Segoe UI");
    Gdiplus::Font font(&family, fontPx, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

    Gdiplus::RectF textBounds{};
    g.MeasureString(label, -1, &font, Gdiplus::PointF(0, 0), &textBounds);

    const float padX = ScaleByDpiF(8.0f, dpi);
    const float padY = ScaleByDpiF(3.5f, dpi);
    const float boxW = textBounds.Width + padX * 2.0f;
    const float boxH = textBounds.Height + padY * 2.0f;
    const float margin = ScaleByDpiF(6.0f, dpi);

    const MonitorInfoItem mon = snapshot_.MonitorAt(targetRect.left, targetRect.top);
    float bx = static_cast<float>(targetRect.left);
    float by = static_cast<float>(targetRect.top) - boxH - margin;
    if (by < mon.rcMonitor.top + 4) {
        by = static_cast<float>(targetRect.top) + margin;
        bx = static_cast<float>(targetRect.left) + margin;
    }
    if (bx + boxW > mon.rcMonitor.right - 4) {
        bx = static_cast<float>(mon.rcMonitor.right) - boxW - 4.0f;
    }

    Gdiplus::GraphicsPath bgPath;
    AddRoundedRectPath(bgPath, bx, by, boxW, boxH, ScaleByDpiF(4.0f, dpi));
    Gdiplus::SolidBrush bgBrush(Gdiplus::Color(215, 22, 24, 28));
    g.FillPath(&bgBrush, &bgPath);

    Gdiplus::SolidBrush textBrush(Gdiplus::Color(255, 245, 247, 250));
    auto oldHint = g.GetTextRenderingHint();
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    g.DrawString(label, -1, &font, Gdiplus::PointF(bx + padX, by + padY), &textBrush);
    g.SetTextRenderingHint(oldHint);
}

void CaptureOverlay::DrawMagnifier(Gdiplus::Graphics& g, POINT pt, UINT dpi) {
    constexpr int kSampleCols = 15;
    constexpr int kSampleRows = 11;
    const int zoom = std::max(6, ScaleByDpi(8, dpi));
    const int viewW = kSampleCols * zoom;
    const int viewH = kSampleRows * zoom;
    const int infoH = ScaleByDpi(48, dpi);
    const int totalW = viewW + 2;
    const int totalH = viewH + infoH + 2;
    const int offset = ScaleByDpi(18, dpi);

    const MonitorInfoItem mon = snapshot_.MonitorAt(pt.x, pt.y);
    int mx = pt.x + offset;
    int my = pt.y + offset;
    if (mx + totalW > mon.rcMonitor.right - 6) mx = pt.x - offset - totalW;
    if (my + totalH > mon.rcMonitor.bottom - 6) my = pt.y - offset - totalH;
    mx = std::clamp<int>(mx, mon.rcMonitor.left + 4, std::max<int>(mon.rcMonitor.left + 4, mon.rcMonitor.right - totalW - 4));
    my = std::clamp<int>(my, mon.rcMonitor.top + 4, std::max<int>(mon.rcMonitor.top + 4, mon.rcMonitor.bottom - totalH - 4));

    // Drop shadow
    Gdiplus::GraphicsPath shadowPath;
    AddRoundedRectPath(shadowPath, static_cast<float>(mx + 2), static_cast<float>(my + 4),
                       static_cast<float>(totalW), static_cast<float>(totalH), ScaleByDpiF(6.0f, dpi));
    Gdiplus::SolidBrush shadowBrush(Gdiplus::Color(110, 0, 0, 0));
    g.FillPath(&shadowBrush, &shadowPath);

    // Outer container
    Gdiplus::SolidBrush panelBg(Gdiplus::Color(242, 24, 26, 30));
    g.FillRectangle(&panelBg, mx, my, totalW, totalH);

    // Nearest-neighbor pixel zoom grid
    const int halfC = kSampleCols / 2;
    const int halfR = kSampleRows / 2;
    const int vx0 = mx + 1;
    const int vy0 = my + 1;

    auto oldSmooth = g.GetSmoothingMode();
    g.SetSmoothingMode(Gdiplus::SmoothingModeNone);
    for (int r = 0; r < kSampleRows; ++r) {
        for (int c = 0; c < kSampleCols; ++c) {
            int sx = pt.x + (c - halfC);
            int sy = pt.y + (r - halfR);
            COLORREF px = snapshot_.orig.GetPixelRGB(sx, sy);
            Gdiplus::SolidBrush cellBrush(ColorRefToGdip(px));
            g.FillRectangle(&cellBrush, vx0 + c * zoom, vy0 + r * zoom, zoom, zoom);
        }
    }

    // Crosshair highlighting center pixel
    const int centerX = vx0 + halfC * zoom;
    const int centerY = vy0 + halfR * zoom;
    Gdiplus::SolidBrush crossBand(AccentGreen(110));
    g.FillRectangle(&crossBand, vx0, centerY, halfC * zoom, zoom);
    g.FillRectangle(&crossBand, centerX + zoom, centerY, halfC * zoom, zoom);
    g.FillRectangle(&crossBand, centerX, vy0, zoom, halfR * zoom);
    g.FillRectangle(&crossBand, centerX, centerY + zoom, zoom, halfR * zoom);

    Gdiplus::Pen centerBoxPen(Gdiplus::Color(255, 255, 255, 255), 1.5f);
    g.DrawRectangle(&centerBoxPen, centerX, centerY, zoom, zoom);

    // Crisp outer border
    Gdiplus::Pen framePen(Gdiplus::Color(220, 70, 76, 86), 1.0f);
    g.DrawRectangle(&framePen, mx, my, totalW - 1, totalH - 1);
    g.SetSmoothingMode(oldSmooth);

    // Bottom info section: color swatch + HEX/RGB + coordinates
    COLORREF centerCol = snapshot_.orig.GetPixelRGB(pt.x, pt.y);
    const int infoY = vy0 + viewH;
    const int pad = ScaleByDpi(7, dpi);
    const int swatchSize = ScaleByDpi(11, dpi);

    Gdiplus::SolidBrush swatchBrush(ColorRefToGdip(centerCol));
    g.FillRectangle(&swatchBrush, mx + pad, infoY + pad + 1, swatchSize, swatchSize);
    Gdiplus::Pen swatchBorder(Gdiplus::Color(200, 255, 255, 255), 1.0f);
    g.DrawRectangle(&swatchBorder, mx + pad, infoY + pad + 1, swatchSize, swatchSize);

    wchar_t line1[64] = {};
    if (colorHexMode_) {
        wsprintfW(line1, L"#%02X%02X%02X", GetRValue(centerCol), GetGValue(centerCol), GetBValue(centerCol));
    } else {
        wsprintfW(line1, L"%d, %d, %d", GetRValue(centerCol), GetGValue(centerCol), GetBValue(centerCol));
    }
    wchar_t line2[64] = {};
    wsprintfW(line2, L"(%d, %d)  C复制", pt.x, pt.y);

    Gdiplus::FontFamily monoFam(L"Consolas");
    Gdiplus::FontFamily uiFam(L"Microsoft YaHei UI");
    Gdiplus::Font font1(&monoFam, ScaleByDpiF(11.5f, dpi), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font font2(&uiFam, ScaleByDpiF(10.5f, dpi), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

    Gdiplus::SolidBrush whiteText(Gdiplus::Color(255, 244, 246, 250));
    Gdiplus::SolidBrush mutedText(Gdiplus::Color(210, 170, 178, 190));

    auto oldHint = g.GetTextRenderingHint();
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    g.DrawString(line1, -1, &font1, Gdiplus::PointF(static_cast<float>(mx + pad + swatchSize + 6), static_cast<float>(infoY + pad - 1)), &whiteText);
    g.DrawString(line2, -1, &font2, Gdiplus::PointF(static_cast<float>(mx + pad), static_cast<float>(infoY + pad + ScaleByDpi(18, dpi))), &mutedText);
    g.SetTextRenderingHint(oldHint);
}

// ============================================================================
// WeChat-style Floating Toolbar & Sub-panel Layout + Drawing
// ============================================================================

void CaptureOverlay::UpdateToolbarLayout() {
    const UINT dpi = snapshot_.MonitorAt(
        (selectionRect_.left + selectionRect_.right) / 2,
        (selectionRect_.top + selectionRect_.bottom) / 2).dpi;

    struct Def {
        ToolbarBtnId id;
        const wchar_t* tip;
        bool sep;
    };
    static constexpr Def kDefs[] = {
        { ToolbarBtnId::Rect,    L"矩形 (1)",         false },
        { ToolbarBtnId::Ellipse, L"椭圆 (2)",         false },
        { ToolbarBtnId::Arrow,   L"箭头 (3)",         false },
        { ToolbarBtnId::Brush,   L"画笔 (4)",         false },
        { ToolbarBtnId::Mosaic,  L"安全马赛克 (5) · Shift拉矩形", false },
        { ToolbarBtnId::Text,    L"文字 (6)",         false },
        { ToolbarBtnId::Undo,    L"撤销 (Ctrl+Z)",    true  },
        { ToolbarBtnId::Redo,    L"重做 (Ctrl+Y)",    false },
        { ToolbarBtnId::Pin,     L"钉在桌面 (T)",     true  },
        { ToolbarBtnId::Save,    L"保存 (Ctrl+S)",    false },
        { ToolbarBtnId::Cancel,  L"取消 (Esc)",       false },
        { ToolbarBtnId::Done,    L"完成并复制 (Enter)", false }
    };

    const int btnSize = ScaleByDpi(32, dpi);
    const int btnGap = ScaleByDpi(2, dpi);
    const int sepWidth = ScaleByDpi(9, dpi);
    const int padX = ScaleByDpi(6, dpi);
    const int padY = ScaleByDpi(4, dpi);

    int totalW = padX * 2;
    for (size_t i = 0; i < std::size(kDefs); ++i) {
        if (kDefs[i].sep) totalW += sepWidth;
        totalW += btnSize;
        if (i + 1 < std::size(kDefs) && !kDefs[i + 1].sep) totalW += btnGap;
    }
    const int totalH = btnSize + padY * 2;
    const int margin = ScaleByDpi(8, dpi);

    // Sub-panel height if open
    const bool hasSubPanel = (activeTool_ != ToolType::None);
    const int subH = hasSubPanel ? ScaleByDpi(36, dpi) : 0;
    const int subGap = hasSubPanel ? ScaleByDpi(6, dpi) : 0;
    const int neededBelow = totalH + margin + subH + subGap;

    const MonitorInfoItem mon = snapshot_.MonitorAt(selectionRect_.right - 1, selectionRect_.bottom - 1);

    // Horizontal: align right edge of toolbar with selection right edge, clamped to monitor
    int tx = selectionRect_.right - totalW;
    tx = std::clamp<int>(tx, mon.rcMonitor.left + 6, std::max<int>(mon.rcMonitor.left + 6, mon.rcMonitor.right - totalW - 6));

    // Vertical: prefer below selection; else above selection; else inside bottom-right of selection
    int ty = selectionRect_.bottom + margin;
    bool subAbove = false;
    if (selectionRect_.bottom + neededBelow <= mon.rcMonitor.bottom - 4) {
        ty = selectionRect_.bottom + margin;
        subAbove = false;
    } else if (selectionRect_.top - neededBelow >= mon.rcMonitor.top + 4) {
        ty = selectionRect_.top - margin - totalH;
        subAbove = true;
    } else {
        ty = std::min<int>(selectionRect_.bottom - margin - totalH, mon.rcMonitor.bottom - totalH - 6);
        if (hasSubPanel && ty - subGap - subH >= mon.rcMonitor.top + 4) {
            subAbove = true;
        }
    }

    toolbarRect_ = { tx, ty, tx + totalW, ty + totalH };
    toolbarBtns_.clear();
    toolbarBtns_.reserve(std::size(kDefs));

    int curX = tx + padX;
    for (size_t i = 0; i < std::size(kDefs); ++i) {
        if (kDefs[i].sep) curX += sepWidth;
        ToolbarBtn b;
        b.id = kDefs[i].id;
        b.tooltip = kDefs[i].tip;
        b.separatorBefore = kDefs[i].sep;
        b.rc = { curX, ty + padY, curX + btnSize, ty + padY + btnSize };
        toolbarBtns_.push_back(b);
        curX += btnSize;
        if (i + 1 < std::size(kDefs) && !kDefs[i + 1].sep) curX += btnGap;
    }

    // Sub-panel layout (thickness dots + optional mosaic modes + color swatches)
    subPanelItems_.clear();
    if (!hasSubPanel) {
        subPanelRect_ = {};
        return;
    }

    const bool isMosaic = (activeTool_ == ToolType::Mosaic);
    const bool showColors = (!isMosaic || mosaicMode_ == MosaicMode::SolidRedact);
    const int itemSize = ScaleByDpi(24, dpi);
    const int itemGap = ScaleByDpi(4, dpi);
    const int subPadX = ScaleByDpi(10, dpi);
    const int modeBtnW = ScaleByDpi(54, dpi);
    const int modeBtnGap = ScaleByDpi(4, dpi);

    int subW = subPadX * 2 + 3 * itemSize + 2 * itemGap;
    if (isMosaic) {
        subW += sepWidth + 2 * modeBtnW + modeBtnGap;
    }
    if (showColors) {
        subW += sepWidth + 6 * itemSize + 5 * itemGap;
    }

    int sx = tx;
    sx = std::clamp<int>(sx, mon.rcMonitor.left + 6, std::max<int>(mon.rcMonitor.left + 6, mon.rcMonitor.right - subW - 6));
    int sy = subAbove ? (ty - subGap - subH) : (ty + totalH + subGap);
    subPanelRect_ = { sx, sy, sx + subW, sy + subH };

    int ix = sx + subPadX;
    int iy = sy + (subH - itemSize) / 2;
    for (int t = 0; t < 3; ++t) {
        subPanelItems_.push_back({ SubPanelItemKind::Thickness, t, { ix, iy, ix + itemSize, iy + itemSize }, false });
        ix += itemSize + (t < 2 ? itemGap : 0);
    }

    if (isMosaic) {
        ix += sepWidth;
        subPanelItems_.push_back({ SubPanelItemKind::MosaicMode, 0, { ix, iy, ix + modeBtnW, iy + itemSize }, true });
        ix += modeBtnW + modeBtnGap;
        subPanelItems_.push_back({ SubPanelItemKind::MosaicMode, 1, { ix, iy, ix + modeBtnW, iy + itemSize }, false });
        ix += modeBtnW;
    }

    if (showColors) {
        ix += sepWidth;
        for (int c = 0; c < 6; ++c) {
            subPanelItems_.push_back({ SubPanelItemKind::Color, c, { ix, iy, ix + itemSize, iy + itemSize }, c == 0 });
            ix += itemSize + (c < 5 ? itemGap : 0);
        }
    }
}

void CaptureOverlay::DrawToolbar(Gdiplus::Graphics& g, UINT dpi) {
    const float radius = ScaleByDpiF(8.0f, dpi);
    const float x = static_cast<float>(toolbarRect_.left);
    const float y = static_cast<float>(toolbarRect_.top);
    const float w = static_cast<float>(RectWidth(toolbarRect_));
    const float h = static_cast<float>(RectHeight(toolbarRect_));

    // Soft elevated shadow
    Gdiplus::GraphicsPath shadowPath;
    AddRoundedRectPath(shadowPath, x, y + ScaleByDpiF(3.0f, dpi), w, h, radius);
    Gdiplus::SolidBrush shadowBrush(Gdiplus::Color(65, 0, 0, 0));
    g.FillPath(&shadowBrush, &shadowPath);

    // Crisp Win11 light floating card
    Gdiplus::GraphicsPath bgPath;
    AddRoundedRectPath(bgPath, x, y, w, h, radius);
    Gdiplus::SolidBrush bgBrush(Gdiplus::Color(250, 252, 253, 254));
    g.FillPath(&bgBrush, &bgPath);

    Gdiplus::Pen borderPen(Gdiplus::Color(220, 214, 219, 226), 1.0f);
    g.DrawPath(&borderPen, &bgPath);

    const float strokeW = ScaleByDpiF(1.75f, dpi);
    Gdiplus::Pen sepPen(Gdiplus::Color(255, 224, 228, 234), 1.0f);

    for (const auto& btn : toolbarBtns_) {
        if (btn.separatorBefore) {
            float sx = static_cast<float>(btn.rc.left) - ScaleByDpiF(4.5f, dpi);
            g.DrawLine(&sepPen, sx, y + ScaleByDpiF(9.0f, dpi), sx, y + h - ScaleByDpiF(9.0f, dpi));
        }

        bool isActive = false;
        switch (btn.id) {
            case ToolbarBtnId::Rect:    isActive = (activeTool_ == ToolType::Rect); break;
            case ToolbarBtnId::Ellipse: isActive = (activeTool_ == ToolType::Ellipse); break;
            case ToolbarBtnId::Arrow:   isActive = (activeTool_ == ToolType::Arrow); break;
            case ToolbarBtnId::Brush:   isActive = (activeTool_ == ToolType::Brush); break;
            case ToolbarBtnId::Mosaic:  isActive = (activeTool_ == ToolType::Mosaic); break;
            case ToolbarBtnId::Text:    isActive = (activeTool_ == ToolType::Text); break;
            default: break;
        }

        bool isDisabled = (btn.id == ToolbarBtnId::Undo && annotations_.empty()) ||
                          (btn.id == ToolbarBtnId::Redo && redoStack_.empty());
        bool isHovered = (!isDisabled && btn.id == hoveredBtn_);

        const float bx = static_cast<float>(btn.rc.left);
        const float by = static_cast<float>(btn.rc.top);
        const float bw = static_cast<float>(RectWidth(btn.rc));
        const float bh = static_cast<float>(RectHeight(btn.rc));

        if (isActive || isHovered) {
            Gdiplus::GraphicsPath hp;
            AddRoundedRectPath(hp, bx, by, bw, bh, ScaleByDpiF(5.0f, dpi));
            Gdiplus::Color fillCol = isActive
                ? Gdiplus::Color(32, 0x07, 0xC1, 0x60)
                : Gdiplus::Color(255, 236, 240, 245);
            if (btn.id == ToolbarBtnId::Done && isHovered) {
                fillCol = Gdiplus::Color(28, 0x07, 0xC1, 0x60);
            } else if (btn.id == ToolbarBtnId::Cancel && isHovered) {
                fillCol = Gdiplus::Color(24, 0xF5, 0x4A, 0x45);
            }
            Gdiplus::SolidBrush hb(fillCol);
            g.FillPath(&hb, &hp);
        }

        Gdiplus::Color iconCol(255, 52, 58, 66);
        if (isDisabled) {
            iconCol = Gdiplus::Color(255, 192, 198, 206);
        } else if (isActive || btn.id == ToolbarBtnId::Done) {
            iconCol = AccentGreen();
        } else if (btn.id == ToolbarBtnId::Cancel) {
            iconCol = isHovered ? Gdiplus::Color(255, 235, 65, 60) : Gdiplus::Color(255, 100, 108, 118);
        }

        const float inset = ScaleByDpiF(7.0f, dpi);
        Gdiplus::RectF iconRc(bx + inset, by + inset, bw - inset * 2.0f, bh - inset * 2.0f);
        DrawToolbarIcon(g, btn.id, iconRc, iconCol, strokeW);
    }
}

void CaptureOverlay::DrawToolbarIcon(Gdiplus::Graphics& g, ToolbarBtnId id, const Gdiplus::RectF& r, Gdiplus::Color col, float sw) {
    Gdiplus::Pen pen(col, sw);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    Gdiplus::SolidBrush brush(col);

    const float x = r.X, y = r.Y, w = r.Width, h = r.Height;

    switch (id) {
        case ToolbarBtnId::Rect: {
            Gdiplus::GraphicsPath p;
            AddRoundedRectPath(p, x + w * 0.08f, y + h * 0.14f, w * 0.84f, h * 0.72f, 2.0f);
            g.DrawPath(&pen, &p);
            break;
        }
        case ToolbarBtnId::Ellipse: {
            g.DrawEllipse(&pen, x + w * 0.08f, y + h * 0.12f, w * 0.84f, h * 0.76f);
            break;
        }
        case ToolbarBtnId::Arrow: {
            // Crisp diagonal arrow pointing top-right
            Gdiplus::PointF pts[7] = {
                { x + w * 0.14f, y + h * 0.86f },
                { x + w * 0.60f, y + h * 0.34f },
                { x + w * 0.42f, y + h * 0.24f },
                { x + w * 0.88f, y + h * 0.12f },
                { x + w * 0.76f, y + h * 0.58f },
                { x + w * 0.66f, y + h * 0.40f },
                { x + w * 0.20f, y + h * 0.88f }
            };
            g.FillPolygon(&brush, pts, 7);
            break;
        }
        case ToolbarBtnId::Brush: {
            // Smooth S-curve brush stroke
            Gdiplus::PointF pts[4] = {
                { x + w * 0.12f, y + h * 0.80f },
                { x + w * 0.35f, y + h * 0.20f },
                { x + w * 0.65f, y + h * 0.78f },
                { x + w * 0.88f, y + h * 0.22f }
            };
            g.DrawBezier(&pen, pts[0], pts[1], pts[2], pts[3]);
            break;
        }
        case ToolbarBtnId::Mosaic: {
            // 3x3 mosaic grid
            const float cell = w / 3.0f;
            for (int row = 0; row < 3; ++row) {
                for (int c = 0; c < 3; ++c) {
                    if ((row + c) % 2 == 0) {
                        g.FillRectangle(&brush, x + c * cell + 0.5f, y + row * cell + 0.5f, cell - 1.0f, cell - 1.0f);
                    } else {
                        Gdiplus::SolidBrush light(Gdiplus::Color(75, col.GetR(), col.GetG(), col.GetB()));
                        g.FillRectangle(&light, x + c * cell + 0.5f, y + row * cell + 0.5f, cell - 1.0f, cell - 1.0f);
                    }
                }
            }
            break;
        }
        case ToolbarBtnId::Text: {
            // Clean "A" glyph
            g.DrawLine(&pen, x + w * 0.16f, y + h * 0.86f, x + w * 0.50f, y + h * 0.12f);
            g.DrawLine(&pen, x + w * 0.84f, y + h * 0.86f, x + w * 0.50f, y + h * 0.12f);
            g.DrawLine(&pen, x + w * 0.28f, y + h * 0.62f, x + w * 0.72f, y + h * 0.62f);
            break;
        }
        case ToolbarBtnId::Undo: {
            // Curved undo arrow left
            g.DrawArc(&pen, x + w * 0.16f, y + h * 0.34f, w * 0.70f, h * 0.54f, 230.0f, 185.0f);
            g.DrawLine(&pen, x + w * 0.16f, y + h * 0.42f, x + w * 0.40f, y + h * 0.22f);
            g.DrawLine(&pen, x + w * 0.16f, y + h * 0.42f, x + w * 0.42f, y + h * 0.52f);
            break;
        }
        case ToolbarBtnId::Redo: {
            // Curved redo arrow right
            g.DrawArc(&pen, x + w * 0.14f, y + h * 0.34f, w * 0.70f, h * 0.54f, 125.0f, 185.0f);
            g.DrawLine(&pen, x + w * 0.84f, y + h * 0.42f, x + w * 0.60f, y + h * 0.22f);
            g.DrawLine(&pen, x + w * 0.84f, y + h * 0.42f, x + w * 0.58f, y + h * 0.52f);
            break;
        }
        case ToolbarBtnId::Pin: {
            // Push-pin icon
            g.DrawLine(&pen, x + w * 0.34f, y + h * 0.16f, x + w * 0.66f, y + h * 0.16f);
            g.DrawLine(&pen, x + w * 0.38f, y + h * 0.18f, x + w * 0.30f, y + h * 0.56f);
            g.DrawLine(&pen, x + w * 0.62f, y + h * 0.18f, x + w * 0.70f, y + h * 0.56f);
            g.DrawLine(&pen, x + w * 0.22f, y + h * 0.56f, x + w * 0.78f, y + h * 0.56f);
            g.DrawLine(&pen, x + w * 0.50f, y + h * 0.56f, x + w * 0.50f, y + h * 0.90f);
            break;
        }
        case ToolbarBtnId::Save: {
            // Download tray + downward arrow
            g.DrawLine(&pen, x + w * 0.50f, y + h * 0.14f, x + w * 0.50f, y + h * 0.66f);
            g.DrawLine(&pen, x + w * 0.28f, y + h * 0.46f, x + w * 0.50f, y + h * 0.68f);
            g.DrawLine(&pen, x + w * 0.72f, y + h * 0.46f, x + w * 0.50f, y + h * 0.68f);
            Gdiplus::PointF tray[4] = {
                { x + w * 0.14f, y + h * 0.66f },
                { x + w * 0.14f, y + h * 0.86f },
                { x + w * 0.86f, y + h * 0.86f },
                { x + w * 0.86f, y + h * 0.66f }
            };
            g.DrawLines(&pen, tray, 4);
            break;
        }
        case ToolbarBtnId::Cancel: {
            g.DrawLine(&pen, x + w * 0.20f, y + h * 0.20f, x + w * 0.80f, y + h * 0.80f);
            g.DrawLine(&pen, x + w * 0.80f, y + h * 0.20f, x + w * 0.20f, y + h * 0.80f);
            break;
        }
        case ToolbarBtnId::Done: {
            Gdiplus::Pen boldPen(col, sw * 1.25f);
            boldPen.SetStartCap(Gdiplus::LineCapRound);
            boldPen.SetEndCap(Gdiplus::LineCapRound);
            boldPen.SetLineJoin(Gdiplus::LineJoinRound);
            Gdiplus::PointF chk[3] = {
                { x + w * 0.12f, y + h * 0.52f },
                { x + w * 0.40f, y + h * 0.80f },
                { x + w * 0.88f, y + h * 0.22f }
            };
            g.DrawLines(&boldPen, chk, 3);
            break;
        }
        default:
            break;
    }
}

void CaptureOverlay::DrawSubPanel(Gdiplus::Graphics& g, UINT dpi) {
    if (RectWidth(subPanelRect_) <= 0) return;

    const float radius = ScaleByDpiF(7.0f, dpi);
    const float x = static_cast<float>(subPanelRect_.left);
    const float y = static_cast<float>(subPanelRect_.top);
    const float w = static_cast<float>(RectWidth(subPanelRect_));
    const float h = static_cast<float>(RectHeight(subPanelRect_));

    Gdiplus::GraphicsPath shadowPath;
    AddRoundedRectPath(shadowPath, x, y + ScaleByDpiF(2.5f, dpi), w, h, radius);
    Gdiplus::SolidBrush shadowBrush(Gdiplus::Color(55, 0, 0, 0));
    g.FillPath(&shadowBrush, &shadowPath);

    Gdiplus::GraphicsPath bgPath;
    AddRoundedRectPath(bgPath, x, y, w, h, radius);
    Gdiplus::SolidBrush bgBrush(Gdiplus::Color(250, 252, 253, 254));
    g.FillPath(&bgBrush, &bgPath);

    Gdiplus::Pen borderPen(Gdiplus::Color(220, 214, 219, 226), 1.0f);
    g.DrawPath(&borderPen, &bgPath);

    const int activeColorIdx = (activeTool_ == ToolType::Mosaic) ? redactColorIndex_ : colorIndex_;
    Gdiplus::Pen sepPen(Gdiplus::Color(255, 224, 228, 234), 1.0f);
    Gdiplus::FontFamily uiFam(L"Microsoft YaHei UI");
    Gdiplus::Font modeFont(&uiFam, ScaleByDpiF(11.0f, dpi), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat centerFmt;
    centerFmt.SetAlignment(Gdiplus::StringAlignmentCenter);
    centerFmt.SetLineAlignment(Gdiplus::StringAlignmentCenter);

    for (const auto& item : subPanelItems_) {
        if (item.separatorBefore) {
            float sx = static_cast<float>(item.rc.left) - ScaleByDpiF(4.5f, dpi);
            g.DrawLine(&sepPen, sx, y + ScaleByDpiF(8.0f, dpi), sx, y + h - ScaleByDpiF(8.0f, dpi));
        }

        const float cx = (item.rc.left + item.rc.right) * 0.5f;
        const float cy = (item.rc.top + item.rc.bottom) * 0.5f;

        if (item.kind == SubPanelItemKind::Thickness) {
            constexpr float kRadii[3] = { 3.0f, 5.2f, 7.4f };
            const float r = ScaleByDpiF(kRadii[item.index], dpi);
            const bool selected = (item.index == thicknessIndex_);
            Gdiplus::SolidBrush dotBrush(selected ? AccentGreen() : Gdiplus::Color(255, 130, 138, 150));
            g.FillEllipse(&dotBrush, cx - r, cy - r, r * 2.0f, r * 2.0f);
            if (selected) {
                Gdiplus::Pen ring(AccentGreen(110), ScaleByDpiF(1.6f, dpi));
                const float rr = r + ScaleByDpiF(2.6f, dpi);
                g.DrawEllipse(&ring, cx - rr, cy - rr, rr * 2.0f, rr * 2.0f);
            }
        } else if (item.kind == SubPanelItemKind::MosaicMode) {
            const bool selected = (static_cast<int>(mosaicMode_) == item.index);
            const float bx = static_cast<float>(item.rc.left);
            const float by = static_cast<float>(item.rc.top);
            const float bw = static_cast<float>(RectWidth(item.rc));
            const float bh = static_cast<float>(RectHeight(item.rc));

            Gdiplus::GraphicsPath pill;
            AddRoundedRectPath(pill, bx, by, bw, bh, ScaleByDpiF(4.5f, dpi));
            Gdiplus::SolidBrush pillBg(selected
                ? Gdiplus::Color(36, 0x07, 0xC1, 0x60)
                : Gdiplus::Color(255, 242, 244, 248));
            g.FillPath(&pillBg, &pill);
            if (selected) {
                Gdiplus::Pen pillBorder(AccentGreen(190), 1.0f);
                g.DrawPath(&pillBorder, &pill);
            }

            const wchar_t* label = (item.index == 0) ? L"防还原" : L"实心遮";
            Gdiplus::SolidBrush textBrush(selected ? AccentGreen() : Gdiplus::Color(255, 72, 78, 88));
            auto oldHint = g.GetTextRenderingHint();
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
            g.DrawString(label, -1, &modeFont, Gdiplus::RectF(bx, by, bw, bh), &centerFmt, &textBrush);
            g.SetTextRenderingHint(oldHint);
        } else {
            const float r = ScaleByDpiF(7.2f, dpi);
            const COLORREF c = kPaletteColors[item.index];
            Gdiplus::SolidBrush swatch(ColorRefToGdip(c));
            g.FillEllipse(&swatch, cx - r, cy - r, r * 2.0f, r * 2.0f);

            // Subtle outline for white swatch
            if (item.index == 5) {
                Gdiplus::Pen whiteOutline(Gdiplus::Color(255, 195, 200, 208), 1.0f);
                g.DrawEllipse(&whiteOutline, cx - r, cy - r, r * 2.0f, r * 2.0f);
            }

            if (item.index == activeColorIdx) {
                Gdiplus::Pen selRing(AccentGreen(), ScaleByDpiF(1.8f, dpi));
                const float rr = r + ScaleByDpiF(2.5f, dpi);
                g.DrawEllipse(&selRing, cx - rr, cy - rr, rr * 2.0f, rr * 2.0f);
            }
        }
    }
}

void CaptureOverlay::DrawTooltip(Gdiplus::Graphics& g, UINT dpi) {
    const ToolbarBtn* target = nullptr;
    for (const auto& b : toolbarBtns_) {
        if (b.id == hoveredBtn_) {
            target = &b;
            break;
        }
    }
    if (!target || !target->tooltip || !target->tooltip[0]) return;

    Gdiplus::FontFamily fam(L"Microsoft YaHei UI");
    Gdiplus::Font font(&fam, ScaleByDpiF(11.5f, dpi), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::RectF bounds{};
    g.MeasureString(target->tooltip, -1, &font, Gdiplus::PointF(0, 0), &bounds);

    const float padX = ScaleByDpiF(7.0f, dpi);
    const float padY = ScaleByDpiF(3.5f, dpi);
    const float w = bounds.Width + padX * 2.0f;
    const float h = bounds.Height + padY * 2.0f;
    const float gap = ScaleByDpiF(6.0f, dpi);

    const MonitorInfoItem mon = snapshot_.MonitorAt(target->rc.left, target->rc.top);
    float x = (target->rc.left + target->rc.right) * 0.5f - w * 0.5f;
    x = std::clamp(x, static_cast<float>(mon.rcMonitor.left + 4), static_cast<float>(mon.rcMonitor.right) - w - 4.0f);

    // Place opposite to sub-panel when possible so tooltip never covers sub-panel
    bool subIsBelow = (RectHeight(subPanelRect_) > 0 && subPanelRect_.top > toolbarRect_.top);
    float y = subIsBelow ? (toolbarRect_.top - h - gap) : (toolbarRect_.bottom + gap);
    if (y < mon.rcMonitor.top + 4) y = toolbarRect_.bottom + gap;
    if (y + h > mon.rcMonitor.bottom - 4) y = toolbarRect_.top - h - gap;

    Gdiplus::GraphicsPath p;
    AddRoundedRectPath(p, x, y, w, h, ScaleByDpiF(4.0f, dpi));
    Gdiplus::SolidBrush bg(Gdiplus::Color(228, 28, 30, 36));
    g.FillPath(&bg, &p);

    Gdiplus::SolidBrush fg(Gdiplus::Color(255, 248, 250, 252));
    auto oldHint = g.GetTextRenderingHint();
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    g.DrawString(target->tooltip, -1, &font, Gdiplus::PointF(x + padX, y + padY), &fg);
    g.SetTextRenderingHint(oldHint);
}

void CaptureOverlay::DrawToast(Gdiplus::Graphics& g, UINT dpi) {
    const MonitorInfoItem mon = snapshot_.MonitorAt(cursorPt_.x, cursorPt_.y);
    Gdiplus::FontFamily fam(L"Microsoft YaHei UI");
    Gdiplus::Font font(&fam, ScaleByDpiF(13.0f, dpi), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::RectF bounds{};
    g.MeasureString(toastText_.c_str(), -1, &font, Gdiplus::PointF(0, 0), &bounds);

    const float padX = ScaleByDpiF(14.0f, dpi);
    const float padY = ScaleByDpiF(7.0f, dpi);
    const float w = bounds.Width + padX * 2.0f;
    const float h = bounds.Height + padY * 2.0f;
    const float x = (mon.rcMonitor.left + mon.rcMonitor.right) * 0.5f - w * 0.5f;
    const float y = static_cast<float>(mon.rcMonitor.top) + ScaleByDpiF(36.0f, dpi);

    Gdiplus::GraphicsPath p;
    AddRoundedRectPath(p, x, y, w, h, h * 0.5f);
    Gdiplus::SolidBrush bg(Gdiplus::Color(235, 0x07, 0xC1, 0x60));
    g.FillPath(&bg, &p);

    Gdiplus::SolidBrush fg(Gdiplus::Color(255, 255, 255, 255));
    auto oldHint = g.GetTextRenderingHint();
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    g.DrawString(toastText_.c_str(), -1, &font, Gdiplus::PointF(x + padX, y + padY), &fg);
    g.SetTextRenderingHint(oldHint);
}

// ============================================================================
// Hit Testing & Cursors
// ============================================================================

CaptureOverlay::DragMode CaptureOverlay::HitTestSelectionHandle(POINT pt, UINT dpi) const {
    if (phase_ != Phase::Selected || activeTool_ != ToolType::None) return DragMode::None;

    const int hitR = ScaleByDpi(8, dpi);
    const RECT& r = selectionRect_;
    const int cx = (r.left + r.right) / 2;
    const int cy = (r.top + r.bottom) / 2;

    auto nearPt = [&](int x, int y) {
        return std::abs(pt.x - x) <= hitR && std::abs(pt.y - y) <= hitR;
    };

    if (nearPt(r.left, r.top))     return DragMode::ResizeTL;
    if (nearPt(r.right, r.top))    return DragMode::ResizeTR;
    if (nearPt(r.right, r.bottom)) return DragMode::ResizeBR;
    if (nearPt(r.left, r.bottom))  return DragMode::ResizeBL;
    if (nearPt(cx, r.top))         return DragMode::ResizeT;
    if (nearPt(r.right, cy))       return DragMode::ResizeR;
    if (nearPt(cx, r.bottom))      return DragMode::ResizeB;
    if (nearPt(r.left, cy))        return DragMode::ResizeL;

    // Also allow grabbing anywhere along the edges
    const int edgeTol = ScaleByDpi(5, dpi);
    if (pt.x >= r.left - edgeTol && pt.x <= r.right + edgeTol) {
        if (std::abs(pt.y - r.top) <= edgeTol)    return DragMode::ResizeT;
        if (std::abs(pt.y - r.bottom) <= edgeTol) return DragMode::ResizeB;
    }
    if (pt.y >= r.top - edgeTol && pt.y <= r.bottom + edgeTol) {
        if (std::abs(pt.x - r.left) <= edgeTol)  return DragMode::ResizeL;
        if (std::abs(pt.x - r.right) <= edgeTol) return DragMode::ResizeR;
    }

    if (PointInRect(pt.x, pt.y, r)) return DragMode::MoveSelection;
    return DragMode::None;
}

CaptureOverlay::ToolbarBtnId CaptureOverlay::HitTestToolbar(POINT pt) const {
    if (phase_ != Phase::Selected) return ToolbarBtnId::None;
    for (const auto& btn : toolbarBtns_) {
        if (PointInRect(pt.x, pt.y, btn.rc)) return btn.id;
    }
    return ToolbarBtnId::None;
}

bool CaptureOverlay::HitTestSubPanel(POINT pt, SubPanelItemKind& outKind, int& outIndex) const {
    if (phase_ != Phase::Selected || activeTool_ == ToolType::None) return false;
    for (const auto& item : subPanelItems_) {
        if (PointInRect(pt.x, pt.y, item.rc)) {
            outKind = item.kind;
            outIndex = item.index;
            return true;
        }
    }
    return false;
}

void CaptureOverlay::UpdateCursorForPoint(POINT pt) {
    LPCWSTR cursorId = IDC_CROSS;
    if (phase_ == Phase::Selected) {
        if (PointInRect(pt.x, pt.y, toolbarRect_) ||
            (activeTool_ != ToolType::None && PointInRect(pt.x, pt.y, subPanelRect_))) {
            cursorId = IDC_ARROW;
        } else if (activeTool_ != ToolType::None) {
            if (PointInRect(pt.x, pt.y, selectionRect_)) {
                cursorId = (activeTool_ == ToolType::Text) ? IDC_IBEAM : IDC_CROSS;
            } else {
                cursorId = IDC_ARROW;
            }
        } else {
            const UINT dpi = snapshot_.MonitorAt(pt.x, pt.y).dpi;
            switch (HitTestSelectionHandle(pt, dpi)) {
                case DragMode::ResizeTL:
                case DragMode::ResizeBR: cursorId = IDC_SIZENWSE; break;
                case DragMode::ResizeTR:
                case DragMode::ResizeBL: cursorId = IDC_SIZENESW; break;
                case DragMode::ResizeT:
                case DragMode::ResizeB:  cursorId = IDC_SIZENS;   break;
                case DragMode::ResizeL:
                case DragMode::ResizeR:  cursorId = IDC_SIZEWE;   break;
                case DragMode::MoveSelection: cursorId = IDC_SIZEALL; break;
                default: cursorId = IDC_CROSS; break;
            }
        }
    }
    SetCursor(LoadCursorW(nullptr, cursorId));
}

// ============================================================================
// Inline Text Editor (Native Win32 EDIT with full Chinese IME support)
// ============================================================================

LRESULT CALLBACK CaptureOverlay::TextEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    CaptureOverlay* self = g_activeOverlayForEdit;
    if (self && hwnd == self->textEdit_) {
        if (msg == WM_KEYDOWN) {
            if (wParam == VK_ESCAPE) {
                self->CancelTextEdit();
                return 0;
            }
            if (wParam == VK_RETURN && (GetKeyState(VK_CONTROL) & 0x8000)) {
                self->CommitTextEdit();
                return 0;
            }
        }
        return CallWindowProcW(self->origEditProc_, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void CaptureOverlay::BeginTextEditAt(POINT pt) {
    CommitTextEdit();

    const UINT dpi = snapshot_.MonitorAt(pt.x, pt.y).dpi;
    textFontPx_ = ScaleByDpiF(StrokeWidthForTool(ToolType::Text, thicknessIndex_), dpi);
    textOrigin_ = pt;

    const int minW = std::max(ScaleByDpi(80, dpi), 60);
    const int minH = static_cast<int>(std::ceil(textFontPx_ * 1.45f)) + 8;

    int ex = std::clamp<int>(pt.x, selectionRect_.left, std::max<int>(selectionRect_.left, selectionRect_.right - 36));
    int ey = std::clamp<int>(pt.y, selectionRect_.top, std::max<int>(selectionRect_.top, selectionRect_.bottom - minH));
    textOrigin_ = { ex, ey };

    textEdit_ = CreateWindowExW(
        0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_AUTOHSCROLL | ES_AUTOVSCROLL | ES_WANTRETURN,
        ex, ey, std::min<int>(minW, std::max<int>(36, selectionRect_.right - ex)), minH,
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kTextEditCtrlId)), hInst_, nullptr);

    if (!textEdit_) return;

    g_activeOverlayForEdit = this;
    origEditProc_ = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(textEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(TextEditSubclassProc)));

    UpdateTextEditFontAndSize();
    SetFocus(textEdit_);
}

void CaptureOverlay::UpdateTextEditFontAndSize() {
    if (!textEdit_) return;

    const UINT dpi = snapshot_.MonitorAt(textOrigin_.x, textOrigin_.y).dpi;
    textFontPx_ = ScaleByDpiF(StrokeWidthForTool(ToolType::Text, thicknessIndex_), dpi);

    HFONT newFont = CreateFontW(
        -static_cast<int>(std::round(textFontPx_)), 0, 0, 0, FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
    if (newFont) {
        SendMessageW(textEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(newFont), TRUE);
        if (textEditFont_) DeleteObject(textEditFont_);
        textEditFont_ = newFont;
    }

    int len = GetWindowTextLengthW(textEdit_);
    std::wstring txt(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(textEdit_, txt.data(), len + 1);
    txt.resize(static_cast<size_t>(len));

    HDC hdc = GetDC(textEdit_);
    HFONT oldF = static_cast<HFONT>(SelectObject(hdc, textEditFont_));

    int maxLineW = ScaleByDpi(80, dpi);
    int lines = 1;
    size_t pos = 0;
    while (pos <= txt.size()) {
        size_t nl = txt.find(L'\n', pos);
        std::wstring line = (nl == std::wstring::npos) ? txt.substr(pos) : txt.substr(pos, nl - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        SIZE sz{};
        if (!line.empty()) {
            GetTextExtentPoint32W(hdc, line.c_str(), static_cast<int>(line.size()), &sz);
            maxLineW = std::max<int>(maxLineW, sz.cx + ScaleByDpi(24, dpi));
        }
        if (nl == std::wstring::npos) break;
        ++lines;
        pos = nl + 1;
    }

    TEXTMETRICW tm{};
    GetTextMetricsW(hdc, &tm);
    SelectObject(hdc, oldF);
    ReleaseDC(textEdit_, hdc);

    const int lineH = std::max<int>(tm.tmHeight + tm.tmExternalLeading, static_cast<int>(textFontPx_ * 1.25f));
    int maxAvailW = std::max<int>(48, selectionRect_.right - textOrigin_.x);
    int maxAvailH = std::max<int>(lineH + 10, selectionRect_.bottom - textOrigin_.y);
    int w = std::min<int>(maxLineW, maxAvailW);
    int h = std::min<int>(lines * lineH + ScaleByDpi(12, dpi), maxAvailH);

    SetWindowPos(textEdit_, nullptr, textOrigin_.x, textOrigin_.y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(textEdit_, nullptr, TRUE);
}

void CaptureOverlay::CommitTextEdit() {
    if (!textEdit_) return;

    int len = GetWindowTextLengthW(textEdit_);
    std::wstring txt;
    if (len > 0) {
        txt.resize(static_cast<size_t>(len) + 1);
        GetWindowTextW(textEdit_, txt.data(), len + 1);
        txt.resize(static_cast<size_t>(len));
    }

    // Trim whitespace-only check
    bool hasContent = false;
    for (wchar_t ch : txt) {
        if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') {
            hasContent = true;
            break;
        }
    }

    if (hasContent) {
        Annotation ann;
        ann.type = ToolType::Text;
        ann.color = kPaletteColors[colorIndex_];
        ann.thicknessLevel = thicknessIndex_;
        ann.start = { textOrigin_.x + 2, textOrigin_.y + 2 };
        ann.text = std::move(txt);
        ann.fontPx = textFontPx_;
        annotations_.push_back(std::move(ann));
        redoStack_.clear();
    }

    CancelTextEdit();
}

void CaptureOverlay::CancelTextEdit() {
    if (textEdit_) {
        if (origEditProc_) {
            SetWindowLongPtrW(textEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(origEditProc_));
            origEditProc_ = nullptr;
        }
        DestroyWindow(textEdit_);
        textEdit_ = nullptr;
        g_activeOverlayForEdit = nullptr;
    }
    if (textEditFont_) {
        DeleteObject(textEditFont_);
        textEditFont_ = nullptr;
    }
    if (textEditBgBrush_) {
        DeleteObject(textEditBgBrush_);
        textEditBgBrush_ = nullptr;
    }
    if (hwnd_) {
        SetFocus(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

// ============================================================================
// Actions
// ============================================================================

void CaptureOverlay::SelectTool(ToolType tool) {
    CommitTextEdit();
    activeTool_ = (activeTool_ == tool) ? ToolType::None : tool;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void CaptureOverlay::Undo() {
    CommitTextEdit();
    if (!annotations_.empty()) {
        redoStack_.push_back(std::move(annotations_.back()));
        annotations_.pop_back();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void CaptureOverlay::Redo() {
    CommitTextEdit();
    if (!redoStack_.empty()) {
        annotations_.push_back(std::move(redoStack_.back()));
        redoStack_.pop_back();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void CaptureOverlay::FinishCopy() {
    CommitTextEdit();
    if (phase_ != Phase::Selected || RectWidth(selectionRect_) <= 0 || RectHeight(selectionRect_) <= 0) {
        Cancel();
        return;
    }
    DibBuffer finalImg = ComposeFinalImage(snapshot_.orig, selectionRect_, annotations_, mosaicCache_);
    CopyImageToClipboard(ownerWnd_ ? ownerWnd_ : hwnd_, finalImg);

    OverlayResult res;
    res.kind = OverlayResultKind::CopiedToClipboard;
    CloseOverlay(std::move(res));
}

void CaptureOverlay::FinishPin() {
    CommitTextEdit();
    if (phase_ != Phase::Selected || RectWidth(selectionRect_) <= 0 || RectHeight(selectionRect_) <= 0) {
        return;
    }
    OverlayResult res;
    res.kind = OverlayResultKind::Pinned;
    res.image = ComposeFinalImage(snapshot_.orig, selectionRect_, annotations_, mosaicCache_);
    res.screenRect = {
        selectionRect_.left + snapshot_.virtualX,
        selectionRect_.top + snapshot_.virtualY,
        selectionRect_.right + snapshot_.virtualX,
        selectionRect_.bottom + snapshot_.virtualY
    };
    CloseOverlay(std::move(res));
}

void CaptureOverlay::FinishSave() {
    CommitTextEdit();
    if (phase_ != Phase::Selected || RectWidth(selectionRect_) <= 0 || RectHeight(selectionRect_) <= 0) {
        return;
    }
    DibBuffer finalImg = ComposeFinalImage(snapshot_.orig, selectionRect_, annotations_, mosaicCache_);

    // Allow the standard Save File dialog to appear cleanly above our overlay
    savingModal_ = true;
    SetWindowPos(hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    std::wstring savedPath;
    bool saved = SaveImageWithDialog(hwnd_, finalImg, config_.lastSaveDir, &savedPath);
    savingModal_ = false;

    if (saved) {
        OverlayResult res;
        res.kind = OverlayResultKind::SavedToFile;
        res.savedPath = std::move(savedPath);
        CloseOverlay(std::move(res));
    } else if (hwnd_) {
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(hwnd_);
        SetFocus(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void CaptureOverlay::ExecuteToolbarAction(ToolbarBtnId id) {
    switch (id) {
        case ToolbarBtnId::Rect:    SelectTool(ToolType::Rect); break;
        case ToolbarBtnId::Ellipse: SelectTool(ToolType::Ellipse); break;
        case ToolbarBtnId::Arrow:   SelectTool(ToolType::Arrow); break;
        case ToolbarBtnId::Brush:   SelectTool(ToolType::Brush); break;
        case ToolbarBtnId::Mosaic:  SelectTool(ToolType::Mosaic); break;
        case ToolbarBtnId::Text:    SelectTool(ToolType::Text); break;
        case ToolbarBtnId::Undo:    Undo(); break;
        case ToolbarBtnId::Redo:    Redo(); break;
        case ToolbarBtnId::Pin:     FinishPin(); break;
        case ToolbarBtnId::Save:    FinishSave(); break;
        case ToolbarBtnId::Cancel:  Cancel(); break;
        case ToolbarBtnId::Done:    FinishCopy(); break;
        default: break;
    }
}

void CaptureOverlay::ShowToastMessage(const std::wstring& msg, DWORD durationMs) {
    toastText_ = msg;
    toastExpireTick_ = GetTickCount() + durationMs;
    SetTimer(hwnd_, kToastTimerId, 120, nullptr);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

// ============================================================================
// Mouse & Keyboard Handling
// ============================================================================

void CaptureOverlay::OnLButtonDown(POINT pt) {
    cursorPt_ = pt;
    hasCursorPt_ = true;

    if (phase_ == Phase::Hovering) {
        phase_ = Phase::Selecting;
        dragMode_ = DragMode::SelectNew;
        dragStartPt_ = pt;
        selectionRect_ = { pt.x, pt.y, pt.x, pt.y };
        SetCapture(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (phase_ == Phase::Selected) {
        // 1. Check toolbar click first
        ToolbarBtnId btn = HitTestToolbar(pt);
        if (btn != ToolbarBtnId::None) {
            ExecuteToolbarAction(btn);
            return;
        }
        // 2. Check sub-panel click
        SubPanelItemKind itemKind = SubPanelItemKind::Thickness;
        int idx = 0;
        if (HitTestSubPanel(pt, itemKind, idx)) {
            if (itemKind == SubPanelItemKind::Thickness) {
                thicknessIndex_ = idx;
            } else if (itemKind == SubPanelItemKind::MosaicMode) {
                mosaicMode_ = static_cast<MosaicMode>(idx);
            } else if (itemKind == SubPanelItemKind::Color) {
                if (activeTool_ == ToolType::Mosaic) {
                    redactColorIndex_ = idx;
                } else {
                    colorIndex_ = idx;
                }
            }
            if (textEdit_) {
                UpdateTextEditFontAndSize();
                SetFocus(textEdit_);
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        // Absorb clicks on toolbar/subpanel padding
        if (PointInRect(pt.x, pt.y, toolbarRect_) ||
            (activeTool_ != ToolType::None && PointInRect(pt.x, pt.y, subPanelRect_))) {
            return;
        }

        // 3. Active annotation tool
        if (activeTool_ != ToolType::None) {
            if (activeTool_ == ToolType::Text) {
                if (textEdit_) {
                    CommitTextEdit();
                    // If user clicked inside selection elsewhere, immediately start new text box?
                    // Better UX like WeChat: first click outside commits current text; clicking again starts new.
                    return;
                }
                if (PointInRect(pt.x, pt.y, selectionRect_)) {
                    BeginTextEditAt(pt);
                }
                return;
            }

            if (PointInRect(pt.x, pt.y, selectionRect_)) {
                dragMode_ = DragMode::DrawAnnotation;
                drawingAnn_ = true;
                currentAnn_ = {};
                currentAnn_.type = activeTool_;
                currentAnn_.color = kPaletteColors[(activeTool_ == ToolType::Mosaic) ? redactColorIndex_ : colorIndex_];
                currentAnn_.thicknessLevel = thicknessIndex_;
                currentAnn_.mosaicMode = mosaicMode_;
                currentAnn_.isRectShape = (activeTool_ == ToolType::Mosaic) && ((GetKeyState(VK_SHIFT) & 0x8000) != 0);
                currentAnn_.start = pt;
                currentAnn_.end = pt;
                if (activeTool_ == ToolType::Brush || (activeTool_ == ToolType::Mosaic && !currentAnn_.isRectShape)) {
                    currentAnn_.points.push_back(pt);
                }
                SetCapture(hwnd_);
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return;
        }

        // 4. Selection move / resize handles
        const UINT dpi = snapshot_.MonitorAt(pt.x, pt.y).dpi;
        DragMode hit = HitTestSelectionHandle(pt, dpi);
        if (hit != DragMode::None) {
            dragMode_ = hit;
            dragStartPt_ = pt;
            dragStartSelection_ = selectionRect_;
            SetCapture(hwnd_);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }
}

void CaptureOverlay::OnLButtonDblClk(POINT pt) {
    if (phase_ == Phase::Selected && activeTool_ == ToolType::None) {
        if (PointInRect(pt.x, pt.y, selectionRect_) &&
            !PointInRect(pt.x, pt.y, toolbarRect_)) {
            FinishCopy();
        }
    }
}

void CaptureOverlay::OnMouseMove(POINT pt) {
    cursorPt_ = pt;
    hasCursorPt_ = true;

    if (phase_ == Phase::Hovering) {
        hoveredWinRect_ = snapshot_.HitTestWindow(pt.x, pt.y);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (phase_ == Phase::Selecting && dragMode_ == DragMode::SelectNew) {
        selectionRect_ = ClampRectToBounds(
            NormalizeRect(dragStartPt_.x, dragStartPt_.y, pt.x, pt.y),
            snapshot_.width, snapshot_.height);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (phase_ == Phase::Selected) {
        if (dragMode_ == DragMode::DrawAnnotation && drawingAnn_) {
            POINT clampedPt{
                std::clamp<LONG>(pt.x, selectionRect_.left, selectionRect_.right),
                std::clamp<LONG>(pt.y, selectionRect_.top, selectionRect_.bottom)
            };
            if (currentAnn_.type == ToolType::Brush ||
                (currentAnn_.type == ToolType::Mosaic && !currentAnn_.isRectShape)) {
                if (currentAnn_.points.empty() ||
                    std::hypot(clampedPt.x - currentAnn_.points.back().x,
                               clampedPt.y - currentAnn_.points.back().y) >= 2.0) {
                    currentAnn_.points.push_back(clampedPt);
                }
            } else if (currentAnn_.type == ToolType::Mosaic && currentAnn_.isRectShape) {
                currentAnn_.end = clampedPt;
            } else {
                // Hold Shift to constrain square/circle or 45-degree arrow
                if (GetKeyState(VK_SHIFT) & 0x8000) {
                    int dx = clampedPt.x - currentAnn_.start.x;
                    int dy = clampedPt.y - currentAnn_.start.y;
                    if (currentAnn_.type == ToolType::Rect || currentAnn_.type == ToolType::Ellipse) {
                        int side = std::max(std::abs(dx), std::abs(dy));
                        clampedPt.x = currentAnn_.start.x + (dx >= 0 ? side : -side);
                        clampedPt.y = currentAnn_.start.y + (dy >= 0 ? side : -side);
                    } else if (currentAnn_.type == ToolType::Arrow) {
                        double angle = std::atan2(static_cast<double>(dy), static_cast<double>(dx));
                        constexpr double kStep = 3.14159265358979323846 / 4.0;
                        double snapped = std::round(angle / kStep) * kStep;
                        double dist = std::hypot(static_cast<double>(dx), static_cast<double>(dy));
                        clampedPt.x = currentAnn_.start.x + static_cast<int>(std::round(std::cos(snapped) * dist));
                        clampedPt.y = currentAnn_.start.y + static_cast<int>(std::round(std::sin(snapped) * dist));
                    }
                }
                currentAnn_.end = clampedPt;
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        if (dragMode_ == DragMode::MoveSelection) {
            int dx = pt.x - dragStartPt_.x;
            int dy = pt.y - dragStartPt_.y;
            int w = RectWidth(dragStartSelection_);
            int h = RectHeight(dragStartSelection_);
            int nl = std::clamp<int>(dragStartSelection_.left + dx, 0, snapshot_.width - w);
            int nt = std::clamp<int>(dragStartSelection_.top + dy, 0, snapshot_.height - h);
            selectionRect_ = { nl, nt, nl + w, nt + h };
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        if (dragMode_ >= DragMode::ResizeTL && dragMode_ <= DragMode::ResizeL) {
            RECT r = dragStartSelection_;
            switch (dragMode_) {
                case DragMode::ResizeTL: r.left = pt.x;  r.top = pt.y; break;
                case DragMode::ResizeT:  r.top = pt.y;   break;
                case DragMode::ResizeTR: r.right = pt.x; r.top = pt.y; break;
                case DragMode::ResizeR:  r.right = pt.x; break;
                case DragMode::ResizeBR: r.right = pt.x; r.bottom = pt.y; break;
                case DragMode::ResizeB:  r.bottom = pt.y; break;
                case DragMode::ResizeBL: r.left = pt.x;  r.bottom = pt.y; break;
                case DragMode::ResizeL:  r.left = pt.x;  break;
                default: break;
            }
            RECT norm = NormalizeRect(r.left, r.top, r.right, r.bottom);
            norm = ClampRectToBounds(norm, snapshot_.width, snapshot_.height);
            if (RectWidth(norm) >= 4 && RectHeight(norm) >= 4) {
                selectionRect_ = norm;
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        // Hover state for toolbar buttons
        ToolbarBtnId newHover = HitTestToolbar(pt);
        if (newHover != hoveredBtn_) {
            hoveredBtn_ = newHover;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        UpdateCursorForPoint(pt);
    }
}

void CaptureOverlay::OnLButtonUp(POINT pt) {
    cursorPt_ = pt;
    if (GetCapture() == hwnd_) {
        ReleaseCapture();
    }

    if (phase_ == Phase::Selecting && dragMode_ == DragMode::SelectNew) {
        dragMode_ = DragMode::None;
        RECT r = ClampRectToBounds(
            NormalizeRect(dragStartPt_.x, dragStartPt_.y, pt.x, pt.y),
            snapshot_.width, snapshot_.height);
        if (RectWidth(r) < 5 && RectHeight(r) < 5) {
            // Single click without drag -> snap to auto-detected window!
            selectionRect_ = hoveredWinRect_;
        } else {
            selectionRect_ = r;
        }
        if (RectWidth(selectionRect_) >= 4 && RectHeight(selectionRect_) >= 4) {
            phase_ = Phase::Selected;
        } else {
            phase_ = Phase::Hovering;
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (dragMode_ == DragMode::DrawAnnotation && drawingAnn_) {
        dragMode_ = DragMode::None;
        drawingAnn_ = false;
        bool valid = true;
        if (currentAnn_.type == ToolType::Rect ||
            currentAnn_.type == ToolType::Ellipse ||
            currentAnn_.type == ToolType::Arrow ||
            (currentAnn_.type == ToolType::Mosaic && currentAnn_.isRectShape)) {
            valid = std::hypot(currentAnn_.end.x - currentAnn_.start.x,
                               currentAnn_.end.y - currentAnn_.start.y) >= 3.0;
        } else if (currentAnn_.type == ToolType::Brush || currentAnn_.type == ToolType::Mosaic) {
            valid = !currentAnn_.points.empty();
        }
        if (valid) {
            annotations_.push_back(std::move(currentAnn_));
            redoStack_.clear();
        }
        currentAnn_ = {};
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (dragMode_ != DragMode::None) {
        dragMode_ = DragMode::None;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void CaptureOverlay::OnRButtonUp(POINT /*pt*/) {
    if (textEdit_) {
        CancelTextEdit();
        return;
    }
    if (phase_ == Phase::Selected) {
        // Like WeChat: right-click resets selection to re-pick; right-click again exits
        if (activeTool_ != ToolType::None) {
            activeTool_ = ToolType::None;
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
        phase_ = Phase::Hovering;
        selectionRect_ = {};
        annotations_.clear();
        redoStack_.clear();
        hoveredBtn_ = ToolbarBtnId::None;
        hoveredWinRect_ = snapshot_.HitTestWindow(cursorPt_.x, cursorPt_.y);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    Cancel();
}

void CaptureOverlay::OnKeyDown(WPARAM vk) {
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (vk == VK_ESCAPE) {
        if (textEdit_) {
            CancelTextEdit();
        } else if (activeTool_ != ToolType::None) {
            activeTool_ = ToolType::None;
            InvalidateRect(hwnd_, nullptr, FALSE);
        } else {
            Cancel();
        }
        return;
    }

    if (vk == VK_RETURN) {
        if (phase_ == Phase::Hovering && RectWidth(hoveredWinRect_) > 0) {
            selectionRect_ = hoveredWinRect_;
            phase_ = Phase::Selected;
        }
        FinishCopy();
        return;
    }

    if (ctrl && vk == 'Z') {
        if (shift) Redo(); else Undo();
        return;
    }
    if (ctrl && vk == 'Y') {
        Redo();
        return;
    }
    if (ctrl && vk == 'C') {
        if (phase_ == Phase::Selected) {
            FinishCopy();
        }
        return;
    }
    if (ctrl && vk == 'S') {
        if (phase_ == Phase::Selected) {
            FinishSave();
        }
        return;
    }
    if (ctrl && vk == 'A') {
        if (!fullVirtualSelected_ || snapshot_.monitors.size() <= 1) {
            selectionRect_ = snapshot_.MonitorAt(cursorPt_.x, cursorPt_.y).rcMonitor;
            fullVirtualSelected_ = true;
        } else {
            selectionRect_ = { 0, 0, snapshot_.width, snapshot_.height };
            fullVirtualSelected_ = false;
        }
        phase_ = Phase::Selected;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // Color picker hotkeys (when hovering/selecting or no text edit active)
    if (!ctrl && vk == 'C' && phase_ != Phase::Selected) {
        COLORREF col = snapshot_.orig.GetPixelRGB(cursorPt_.x, cursorPt_.y);
        wchar_t buf[64] = {};
        if (colorHexMode_) {
            wsprintfW(buf, L"#%02X%02X%02X", GetRValue(col), GetGValue(col), GetBValue(col));
        } else {
            wsprintfW(buf, L"rgb(%d, %d, %d)", GetRValue(col), GetGValue(col), GetBValue(col));
        }
        CopyUnicodeTextToClipboard(hwnd_, buf);
        ShowToastMessage(std::wstring(L"已复制色值 ") + buf);
        return;
    }
    if (vk == VK_SHIFT && phase_ != Phase::Selected) {
        colorHexMode_ = !colorHexMode_;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    // Quick tool shortcuts when selection exists
    if (phase_ == Phase::Selected && !ctrl) {
        switch (vk) {
            case '1': SelectTool(ToolType::Rect);    return;
            case '2': SelectTool(ToolType::Ellipse); return;
            case '3': SelectTool(ToolType::Arrow);   return;
            case '4': SelectTool(ToolType::Brush);   return;
            case '5': SelectTool(ToolType::Mosaic);  return;
            case '6': SelectTool(ToolType::Text);    return;
            case 'T': FinishPin();                   return;
            default: break;
        }

        // 1px precision adjustment with arrow keys
        int dx = 0, dy = 0;
        if (vk == VK_LEFT)  dx = -1;
        if (vk == VK_RIGHT) dx =  1;
        if (vk == VK_UP)    dy = -1;
        if (vk == VK_DOWN)  dy =  1;
        if (dx != 0 || dy != 0) {
            if (shift) {
                selectionRect_.right = std::clamp<LONG>(selectionRect_.right + dx, selectionRect_.left + 4, snapshot_.width);
                selectionRect_.bottom = std::clamp<LONG>(selectionRect_.bottom + dy, selectionRect_.top + 4, snapshot_.height);
            } else {
                int w = RectWidth(selectionRect_);
                int h = RectHeight(selectionRect_);
                int nl = std::clamp<int>(selectionRect_.left + dx, 0, snapshot_.width - w);
                int nt = std::clamp<int>(selectionRect_.top + dy, 0, snapshot_.height - h);
                selectionRect_ = { nl, nt, nl + w, nt + h };
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }
}

} // namespace qs
