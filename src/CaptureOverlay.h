#pragma once

#include "Annotation.h"
#include "AppConfig.h"
#include "ScreenCapture.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace qs {

enum class OverlayResultKind {
    Cancelled = 0,
    CopiedToClipboard,
    SavedToFile,
    Pinned
};

struct OverlayResult {
    OverlayResultKind kind = OverlayResultKind::Cancelled;
    DibBuffer image;           // Valid when kind == Pinned
    RECT screenRect{};         // Screen coordinates of selection (for Pinned window placement)
    std::wstring savedPath;    // Valid when kind == SavedToFile
};

class CaptureOverlay {
public:
    using CompletionCallback = std::function<void(OverlayResult&&)>;

    CaptureOverlay(HINSTANCE hInst, AppConfig& config);
    ~CaptureOverlay();

    CaptureOverlay(const CaptureOverlay&) = delete;
    CaptureOverlay& operator=(const CaptureOverlay&) = delete;

    // Captures desktop immediately and opens the fullscreen interactive overlay.
    bool Start(HWND ownerWnd, CompletionCallback onComplete);
    bool IsActive() const { return hwnd_ != nullptr; }
    void Cancel();

private:
    enum class Phase {
        Hovering,   // Auto-detecting windows before user clicks/drags
        Selecting,  // Dragging initial selection rectangle
        Selected    // Selection established; move/resize handles or annotate
    };

    enum class DragMode {
        None = 0,
        SelectNew,
        MoveSelection,
        ResizeTL, ResizeT, ResizeTR,
        ResizeR,  ResizeBR, ResizeB,
        ResizeBL, ResizeL,
        DrawAnnotation
    };

    enum class ToolbarBtnId {
        None = 0,
        Rect,
        Ellipse,
        Arrow,
        Brush,
        Mosaic,
        Text,
        Undo,
        Redo,
        Pin,
        Save,
        Cancel,
        Done
    };

    struct ToolbarBtn {
        ToolbarBtnId id = ToolbarBtnId::None;
        RECT rc{};
        const wchar_t* tooltip = L"";
        bool separatorBefore = false;
    };

    enum class SubPanelItemKind {
        Thickness = 0,
        Color,
        MosaicMode
    };

    struct SubPanelItem {
        SubPanelItemKind kind = SubPanelItemKind::Thickness;
        int index = 0;
        RECT rc{};
        bool separatorBefore = false;
    };

    static LRESULT CALLBACK WndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    static LRESULT CALLBACK TextEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    void RegisterOverlayClass();
    void CloseOverlay(OverlayResult&& result);

    // Painting pipeline
    void RenderFrame();
    void DrawSelectionAndHandles(Gdiplus::Graphics& g, UINT dpi);
    void DrawSizeBadge(Gdiplus::Graphics& g, const RECT& targetRect, UINT dpi);
    void DrawMagnifier(Gdiplus::Graphics& g, POINT pt, UINT dpi);
    void DrawToolbar(Gdiplus::Graphics& g, UINT dpi);
    void DrawSubPanel(Gdiplus::Graphics& g, UINT dpi);
    void DrawTooltip(Gdiplus::Graphics& g, UINT dpi);
    void DrawToast(Gdiplus::Graphics& g, UINT dpi);
    void DrawToolbarIcon(Gdiplus::Graphics& g, ToolbarBtnId id, const Gdiplus::RectF& rc, Gdiplus::Color col, float strokeW);

    // Layout & hit testing
    void UpdateToolbarLayout();
    DragMode HitTestSelectionHandle(POINT pt, UINT dpi) const;
    ToolbarBtnId HitTestToolbar(POINT pt) const;
    bool HitTestSubPanel(POINT pt, SubPanelItemKind& outKind, int& outIndex) const;
    void UpdateCursorForPoint(POINT pt);

    // Actions
    void SelectTool(ToolType tool);
    void ExecuteToolbarAction(ToolbarBtnId id);
    void CommitTextEdit();
    void CancelTextEdit();
    void BeginTextEditAt(POINT pt);
    void UpdateTextEditFontAndSize();
    void Undo();
    void Redo();
    void FinishCopy();
    void FinishPin();
    void FinishSave();
    void ShowToastMessage(const std::wstring& msg, DWORD durationMs = 1300);

    // Input handlers
    void OnLButtonDown(POINT pt);
    void OnLButtonDblClk(POINT pt);
    void OnMouseMove(POINT pt);
    void OnLButtonUp(POINT pt);
    void OnRButtonUp(POINT pt);
    void OnKeyDown(WPARAM vk);

    HINSTANCE hInst_ = nullptr;
    AppConfig& config_;
    HWND ownerWnd_ = nullptr;
    HWND hwnd_ = nullptr;
    CompletionCallback onComplete_;

    DesktopSnapshot snapshot_;
    DibBuffer canvas_;
    MosaicCache mosaicCache_;

    Phase phase_ = Phase::Hovering;
    DragMode dragMode_ = DragMode::None;

    RECT hoveredWinRect_{};
    RECT selectionRect_{};
    RECT dragStartSelection_{};
    POINT dragStartPt_{};
    POINT cursorPt_{};
    bool hasCursorPt_ = false;
    bool colorHexMode_ = true; // true = #RRGGBB, false = RGB(r,g,b)
    bool fullVirtualSelected_ = false;

    // Annotations & undo/redo
    ToolType activeTool_ = ToolType::None;
    int colorIndex_ = 0;
    int thicknessIndex_ = 1;
    MosaicMode mosaicMode_ = MosaicMode::SecureRandom;
    int redactColorIndex_ = 4;
    std::vector<Annotation> annotations_;
    std::vector<Annotation> redoStack_;
    Annotation currentAnn_;
    bool drawingAnn_ = false;

    // Inline IME text editing
    HWND textEdit_ = nullptr;
    WNDPROC origEditProc_ = nullptr;
    HFONT textEditFont_ = nullptr;
    HBRUSH textEditBgBrush_ = nullptr;
    POINT textOrigin_{};
    float textFontPx_ = 24.0f;

    // Toolbar layout cache
    RECT toolbarRect_{};
    RECT subPanelRect_{};
    std::vector<ToolbarBtn> toolbarBtns_;
    std::vector<SubPanelItem> subPanelItems_;
    ToolbarBtnId hoveredBtn_ = ToolbarBtnId::None;

    // Toast notification inside overlay (e.g. color copied)
    std::wstring toastText_;
    DWORD toastExpireTick_ = 0;
    bool savingModal_ = false;
    RECT prevDirtyRect_{};
    bool canvasHasDimBackdrop_ = false;
};

} // namespace qs
