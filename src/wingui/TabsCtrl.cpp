/* Copyright 2024 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

#include "base/Base.h"
#include "base/Win.h"
#include "base/Dpi.h"

#include "wingui/UIModels.h"

#include "wingui/Layout.h"
#include "wingui/WinGui.h"
#include "wingui/Anim.h"

#include "Theme.h"
#include "TouchMetrics.h"

// Forward declaration - defined in MainWindow.cpp
struct MainWindow;
MainWindow* FindMainWindowByHwnd(HWND hwnd);

//--- Tabs

static Kind kindTabs = "tabs";

// non-selected tabs narrower than this hide their close button so that
// clicks drag/select instead of accidentally closing the tab
constexpr int kMinTabWidthForClose = 64;

using Gdiplus::Bitmap;
using Gdiplus::Color;
using Gdiplus::CompositingQualityHighQuality;
using Gdiplus::Font;
using Gdiplus::Graphics;
using Gdiplus::GraphicsPath;
using Gdiplus::Ok;
using Gdiplus::PathData;
using Gdiplus::Pen;
using Gdiplus::Region;
using Gdiplus::SolidBrush;
using Gdiplus::Status;
using Gdiplus::StringAlignmentCenter;
using Gdiplus::StringFormat;
using Gdiplus::TextRenderingHintClearTypeGridFit;
using Gdiplus::UnitPixel;

static void HwndTabsSetItemSize(HWND hwnd, Size sz) {
    TabCtrl_SetItemSize(hwnd, sz.dx, sz.dy);
}

// hwnd is kept LTR (like the canvas); UI direction comes from the parent frame
static bool IsTabsRtl(HWND hwnd) {
    HWND parent = GetParent(hwnd);
    return parent && HwndIsRtl(parent);
}

TabInfo::~TabInfo() {
    str::Free(text);
    str::Free(tooltip);
}

void TabsCtrl::ScheduleRepaint() {
    HwndScheduleRepaint(hwnd);
}

// Calculates tab's elements, based on its width and height.
// Generates a GraphicsPath, which is used for painting the tab, etc.
// --- tab hover cross-fade -------------------------------------------------
// Owned here rather than on TabsCtrl: AnimVal/AnimTimer would need Anim.h in
// WinGui.h, which has no include guard. Only one tab strip is hovered at a
// time, so one set of state plus the control that owns it is enough.
constexpr UINT_PTR kTabHoverTimerId = 31;
static TabsCtrl* gHoverCtrl = nullptr;
static int gAnimHotTab = -1;
static int gAnimPrevHotTab = -1;
static AnimVal gTabHotIn;
static AnimVal gTabHotOut;

// 0..1 hover weight for one tab, whatever the animation state
static float TabHoverAmount(TabsCtrl* ctrl, int idx, int tabUnderMouse) {
    if (gHoverCtrl != ctrl || !AnimEnabled()) {
        return (idx == tabUnderMouse) ? 1.0f : 0.0f;
    }
    if (idx == gAnimHotTab) {
        return gTabHotIn.Value();
    }
    if (idx == gAnimPrevHotTab) {
        return gTabHotOut.Value();
    }
    return (idx == tabUnderMouse) ? 1.0f : 0.0f;
}

static void UpdateTabHoverTimer(TabsCtrl* ctrl) {
    if (!ctrl || !ctrl->hwnd) {
        return;
    }
    if (gTabHotIn.IsAnimating() || gTabHotOut.IsAnimating()) {
        SetTimer(ctrl->hwnd, kTabHoverTimerId, kAnimTickMs, nullptr);
    } else {
        KillTimer(ctrl->hwnd, kTabHoverTimerId);
    }
}

static void SetTabHovered(TabsCtrl* ctrl, int idx) {
    if (gHoverCtrl != ctrl) {
        gHoverCtrl = ctrl;
        gAnimHotTab = -1;
        gAnimPrevHotTab = -1;
        gTabHotIn.Set(0.0f);
        gTabHotOut.Set(0.0f);
    }
    if (idx == gAnimHotTab) {
        return;
    }
    if (AnimEnabled()) {
        // the tab being left fades out from wherever it currently is
        gAnimPrevHotTab = gAnimHotTab;
        gTabHotOut.Set(gTabHotIn.Value());
        gTabHotOut.SetTarget(0.0f, kAnimHoverMs);
        gAnimHotTab = idx;
        gTabHotIn.Set(0.0f);
        gTabHotIn.SetTarget(idx >= 0 ? 1.0f : 0.0f, kAnimHoverMs);
        UpdateTabHoverTimer(ctrl);
    } else {
        gAnimHotTab = idx;
        gAnimPrevHotTab = -1;
    }
    HwndScheduleRepaint(ctrl->hwnd);
}

// The app's "larger tabs" preference, pushed down from app code the same way
// AnimSetAppEnabled bridges the animation pref: wingui must not read
// GlobalPrefs itself. Scales the pill width; the strip height and font are
// scaled by the app side (see TouchTitleBarTabsDy).
static bool gLargerTabs = false;
// wraps a long label onto a second line instead of cutting it with an ellipsis
static bool gTwoRowTabs = false;

void TabsSetLargerTabs(bool larger) {
    gLargerTabs = larger;
}

bool TabsLargerTabs() {
    return gLargerTabs;
}

void TabsSetTwoRowTabs(bool twoRow) {
    gTwoRowTabs = twoRow;
}

bool TabsTwoRowTabs() {
    return gTwoRowTabs;
}

void TabsCtrl::LayoutTabs() {
    Rect rect = HwndClientRect(hwnd);
    int dy = rect.dy;
    // The native tab control and our TabInfo vector are updated by separate
    // operations. Either operation can synchronously pump mouse/paint messages,
    // so use only the entries present in both collections during that brief gap.
    int nTabs = std::min(TabCount(), len(tabs));
    if (nTabs == 0) {
        previewButtonRect = {};
        addButtonRect = {};
        menuButtonRect = {};
        // Do not ScheduleRepaint here: an empty bar with a forced repaint can
        // re-enter layout/paint forever if something keeps calling LayoutTabs
        // (issue #5861). The parent hides the control when there are no tabs.
        return;
    }
    // hidden tabs (the touch Library/Web host) claim no strip space, so the
    // width has to be divided among the visible ones or the real tabs come out
    // narrower than the bar can actually fit
    int nVisible = 0;
    for (int i = 0; i < nTabs; i++) {
        if (!tabs[i]->isHidden) {
            nVisible++;
        }
    }
    int dx;
    if (tabWidthFrozen && frozenTabDx > 0) {
        dx = frozenTabDx;
    } else {
        // preview + add + "...", each 28 wide with 4px gaps
        int controlReserve = inTitleBar ? DpiScale(hwnd, 100) : 5;
        auto maxDx = (rect.dx - controlReserve) / std::max(nVisible, 1);
        if (inTitleBar) {
            int minDx = gLargerTabs ? kTabPillLargeMinDx : kTabPillMinDx;
            int maxPillDx = gLargerTabs ? kTabPillLargeMaxDx : kTabPillMaxDx;
            dx = std::clamp(maxDx, DpiScale(hwnd, minDx), DpiScale(hwnd, maxPillDx));
        } else {
            dx = std::min(tabDefaultDx, maxDx);
        }
    }
    Size newTabSize = {dx, dy};
    bool sizeChanged = (newTabSize.dx != tabSize.dx || newTabSize.dy != tabSize.dy);
    tabSize = newTabSize;
    if (IsRunningOnWine()) {
        logf("TabsCtrl::LayoutTabs: hwnd=%p client=(%d,%d) tabSize=(%d,%d) nTabs=%d\n", hwnd, rect.dx, rect.dy,
             tabSize.dx, tabSize.dy, nTabs);
    }

    int closeDy = DpiScale(hwnd, 16);
    int closeDx = closeDy;
    int closeY = (dy - closeDy) / 2;
    // logfa("  closeDx: %d, closeDy: %d\n", closeDx, closeDy);

    bool isRtl = IsTabsRtl(hwnd);
    // padding between close circle and tab edge; the title-bar pill gives it
    // the same room the label gets on the other side
    int closePad = inTitleBar ? DpiScale(hwnd, 14) : 8;

    HFONT hfont = GetFont();
    int titleControlDx = inTitleBar ? DpiScale(hwnd, 28) : 0;
    int titleControlGap = inTitleBar ? DpiScale(hwnd, 4) : 0;
    // the preview switcher leads the strip: its cards drop down under the tabs
    // themselves (anchored to the first one), so the button belongs beside them
    previewButtonRect = inTitleBar ? Rect{0, (dy - titleControlDx) / 2, titleControlDx, titleControlDx} : Rect{};
    int x = isRtl ? rect.dx - titleControlDx - titleControlGap : titleControlDx + titleControlGap;
    int xEnd;
    TooltipInfo* tools = AllocArrayTemp<TooltipInfo>(nTabs);
    for (int i = 0; i < nTabs; i++) {
        // bounded loop with a valid index: index tabs directly instead of going
        // through GetTab (which re-issues TCM_GETITEMCOUNT each call)
        TabInfo* ti = tabs[i];
        if (ti->isHidden) {
            // empty rect also makes TabStateFromMousePosition miss it
            ti->r = {};
            ti->rClose = {};
            ti->rCloseHit = {};
            ti->titleSize = {};
            ti->titlePos = {};
            if (withToolTips) {
                tools[i].s = nullptr;
                tools[i].id = i;
                tools[i].r = {};
            }
            continue;
        }
        if (isRtl) {
            xEnd = x - dx;
            ti->r = {xEnd, 0, dx, dy};
            ti->rClose = {xEnd + closePad, closeY, closeDx, closeDy};
            ti->rCloseHit = {xEnd, 0, closeDx + (2 * closePad), dy};
        } else {
            xEnd = x + dx;
            ti->r = {x, 0, dx, dy};
            ti->rClose = {xEnd - closeDx - closePad, closeY, closeDx, closeDy};
            ti->rCloseHit = {xEnd - closeDx - (2 * closePad), 0, closeDx + (2 * closePad), dy};
        }
        ti->titleSize = HwndMeasureText(hwnd, ti->text, hfont);
        if (IsRunningOnWine() && i == 0) {
            logf("TabsCtrl::LayoutTabs: titleSize=(%d,%d) fontDyPx=%d\n", ti->titleSize.dx, ti->titleSize.dy,
                 FontDyPx(hwnd, hfont));
        }
        int y = (dy - ti->titleSize.dy) / 2;
        // logfa("  ti->titleSize.dy: %d\n", ti->titleSize.dy);
        y = std::max(y, 0);
        if (isRtl) {
            ti->titlePos = {xEnd + dx - 2 - ti->titleSize.dx, y};
        } else {
            ti->titlePos = {x + 2, y};
        }
        if (withToolTips) {
            tools[i].s = ti->tooltip;
            tools[i].id = i;
            tools[i].r = ti->r;
        }
        x = xEnd;
    }
    if (inTitleBar) {
        int cy = (dy - titleControlDx) / 2;
        int step = titleControlDx + titleControlGap;
        int ax = isRtl ? x - titleControlGap - titleControlDx : x + titleControlGap;
        addButtonRect = Rect{ax, cy, titleControlDx, titleControlDx};
        int mx = isRtl ? ax - step : ax + step;
        menuButtonRect = Rect{mx, cy, titleControlDx, titleControlDx};
    } else {
        addButtonRect = {};
        menuButtonRect = {};
    }

    // Tabs keep a minimum width, so in a narrow window they run past the end of
    // the strip. Pan the whole strip (switcher, tabs, + and "...") by scrollX
    // then, so every tab can be brought into view.
    int contentDx;
    if (isRtl) {
        contentDx = rect.dx - (inTitleBar ? menuButtonRect.x : x);
    } else {
        contentDx = inTitleBar ? menuButtonRect.x + menuButtonRect.dx : x;
    }
    scrollMaxX = std::max(0, contentDx - rect.dx);
    scrollX = std::clamp(scrollX, 0, scrollMaxX);
    int shift = isRtl ? scrollX : -scrollX;
    if (shift != 0) {
        previewButtonRect.x += shift;
        addButtonRect.x += shift;
        menuButtonRect.x += shift;
        for (int i = 0; i < nTabs; i++) {
            TabInfo* ti = tabs[i];
            if (ti->isHidden) {
                continue;
            }
            ti->r.x += shift;
            ti->rClose.x += shift;
            ti->rCloseHit.x += shift;
            ti->titlePos.x += shift;
            if (withToolTips) {
                tools[i].r = ti->r;
            }
        }
    }

    if (withToolTips) {
        HWND ttHwnd = GetToolTipsHwnd();
        TooltipRemoveAll(ttHwnd);
        TooltipAddTools(ttHwnd, hwnd, tools, nTabs);
    }

    // The native control still holds the hidden tab (it owns the tab list) and
    // lays its items out itself. Handing it a width derived from the *visible*
    // count makes it conclude its tabs overflow, and it grows spin buttons
    // (msctls_updown32) over our chrome. It is only bookkeeping here - every
    // pixel is owner-drawn from ti->r - so give it a size that always fits.
    Size nativeSize = tabSize;
    // slack for the control's own per-item padding, or "exactly fits" by our
    // arithmetic is still an overflow by its own
    int fitDx = std::max(1, (rect.dx - DpiScale(hwnd, 24)) / std::max(nTabs, 1));
    nativeSize.dx = std::min(tabSize.dx, fitDx);
    bool nativeChanged = (nativeSize.dx != lastNativeTabDx);
    lastNativeTabDx = nativeSize.dx;

    // TabCtrl_SetItemSize always invalidates; skip when size is unchanged to
    // avoid a paint storm after last-tab close / caption relayout (#5861).
    if (sizeChanged || nativeChanged) {
        HwndTabsSetItemSize(hwnd, nativeSize);
    }

    // Belt and braces: whatever it concludes about overflow, the native
    // control's spin buttons must never show. They are a real child window it
    // creates for itself, and they were landing on top of the "..." button.
    HWND spinner = FindWindowExW(hwnd, nullptr, L"msctls_updown32", nullptr);
    while (spinner) {
        if (IsWindowVisible(spinner)) {
            ShowWindow(spinner, SW_HIDE);
        }
        spinner = FindWindowExW(hwnd, spinner, L"msctls_updown32", nullptr);
    }

    // a newly selected tab (e.g. one just opened at the end of an overflowing
    // strip) is brought into view once its rect is known
    int sel = GetSelected();
    if (sel != scrolledToSelected) {
        scrolledToSelected = sel;
        ScrollTabIntoView(sel);
    }
}

// Finds the index of the tab, which contains the given point.
TabsCtrl::MouseState TabsCtrl::TabStateFromMousePosition(const Point& p) {
    TabsCtrl::MouseState res;
    Point pt = p;
    if (pt.x < 0 || pt.y < 0) {
        return res;
    }
    int nTabs = std::min(TabCount(), len(tabs));
    for (int i = 0; i < nTabs; i++) {
        TabInfo* ti = tabs[i];
        if (ti->isHidden) {
            continue;
        }
        Rect r = ti->r;
        // logfa("testing i=%d rect: %d %d %d %d pt: %d %d\n", i, ti->r.x, ti->r.y, ti->r.dx, ti->r.dy, pt.x, pt.y);
        if (!r.Contains(pt)) {
            continue;
        }
        res.tabIdx = i;
        bool isSelected = (i == GetSelected());
        bool closeActive = isSelected || r.dx >= kMinTabWidthForClose;
        res.overClose = closeActive && ti->rCloseHit.Contains(pt);
        res.tabInfo = ti;
        Rect rightHalf = r;
        int halfDx = r.dx / 2;
        rightHalf.x = r.x + halfDx;
        rightHalf.dx = halfDx;
        res.inRightHalf = rightHalf.Contains(pt);
        return res;
    }

    return res;
}

static Gdiplus::Color GdipCol(COLORREF c) {
    return GdiRgbFromCOLORREF(c);
}

static COLORREF TabTextColorForBackground(COLORREF tabBg) {
    COLORREF text = ThemeWindowTextColor();
    if (abs((int)GetLightness(text) - (int)GetLightness(tabBg)) >= 80) {
        return text;
    }
    return IsLightColor(tabBg) ? RGB(0, 0, 0) : RGB(255, 255, 255);
}

bool TabsCtrl::IsValidIdx(int idx) {
    return idx >= 0 && idx < TabCount() && idx < len(tabs);
}

// a tab is drawn as a pill: a rounded rect whose radius is half its height
static void FillPill(Graphics& gfx, const Rect& r, COLORREF col, int requestedRadius = -1) {
    // a narrow tab (many tabs open) is narrower than it is tall; without the
    // clamp the corner arcs overlap and the tab is drawn as a circle
    int radius = requestedRadius >= 0 ? std::min(requestedRadius, std::min(r.dy, r.dx) / 2) : std::min(r.dy, r.dx) / 2;
    int d = radius * 2;
    if (d <= 0) {
        return;
    }
    Gdiplus::GraphicsPath path;
    path.AddArc(r.x, r.y, d, d, 180.0f, 90.0f);
    path.AddArc(r.x + r.dx - d, r.y, d, d, 270.0f, 90.0f);
    path.AddArc(r.x + r.dx - d, r.y + r.dy - d, d, d, 0.0f, 90.0f);
    path.AddArc(r.x, r.y + r.dy - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
    SolidBrush br(GdipCol(col));
    auto prevSmooth = gfx.GetSmoothingMode();
    auto prevComp = gfx.GetCompositingMode();
    gfx.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    gfx.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
    gfx.FillPath(&br, &path);
    gfx.SetSmoothingMode(prevSmooth);
    gfx.SetCompositingMode(prevComp);
}

// A browser-style tab: rounded top corners, square bottom corners, meant to
// be drawn full-height so its flat bottom edge sits flush against whatever is
// directly below the strip - the point being that a tab reads as growing out
// of the page below it, not as a chip floating inside the bar.
static void FillTabShape(Graphics& gfx, const Rect& r, COLORREF col, int radius) {
    int d = std::min(radius * 2, std::min(r.dy * 2, r.dx));
    if (d <= 0 || r.dy <= 0) {
        return;
    }
    Gdiplus::GraphicsPath path;
    path.AddArc(r.x, r.y, d, d, 180.0f, 90.0f);
    path.AddArc(r.x + r.dx - d, r.y, d, d, 270.0f, 90.0f);
    path.AddLine(r.x + r.dx, r.y + r.dy, r.x, r.y + r.dy);
    path.CloseFigure();
    SolidBrush br(GdipCol(col));
    auto prevSmooth = gfx.GetSmoothingMode();
    auto prevComp = gfx.GetCompositingMode();
    gfx.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    gfx.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
    gfx.FillPath(&br, &path);
    gfx.SetSmoothingMode(prevSmooth);
    gfx.SetCompositingMode(prevComp);
}

// The top and sides of a tab shape, no bottom line: an unselected tab's
// outline stops where the shape meets the bar. Half-pixel offsets keep a 1px
// antialiased pen on one pixel row instead of smeared over two.
static void StrokeTabShapeTop(Graphics& gfx, const Rect& r, COLORREF col, int radius) {
    int d = std::min(radius * 2, std::min(r.dy * 2, r.dx));
    if (d <= 0 || r.dy <= 0) {
        return;
    }
    Gdiplus::REAL x = (Gdiplus::REAL)r.x + 0.5f;
    Gdiplus::REAL y = (Gdiplus::REAL)r.y + 0.5f;
    Gdiplus::REAL dx = (Gdiplus::REAL)r.dx - 1.0f;
    Gdiplus::REAL dy = (Gdiplus::REAL)r.dy;
    Gdiplus::REAL rd = (Gdiplus::REAL)d;
    Gdiplus::GraphicsPath path;
    path.AddLine(x, y + dy, x, y + rd / 2);
    path.AddArc(x, y, rd, rd, 180.0f, 90.0f);
    path.AddArc(x + dx - rd, y, rd, rd, 270.0f, 90.0f);
    path.AddLine(x + dx, y + rd / 2, x + dx, y + dy);
    Pen pen(GdipCol(col), 1.0f);
    auto prevSmooth = gfx.GetSmoothingMode();
    auto prevComp = gfx.GetCompositingMode();
    gfx.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    gfx.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
    gfx.DrawPath(&pen, &path);
    gfx.SetSmoothingMode(prevSmooth);
    gfx.SetCompositingMode(prevComp);
}

static void DrawRoundedOutline(Graphics& gfx, Pen& pen, int x, int y, int dx, int dy, int radius) {
    int d = std::min(radius * 2, std::min(dx, dy));
    GraphicsPath path;
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + dx - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + dx - d, y + dy - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + dy - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
    gfx.DrawPath(&pen, &path);
}

void TabsCtrl::Paint(HDC hdc, const Rect& rc) {
    // verify the cursor is actually inside the tab control; if not, ignore stale lastMousePos
    Point cursorPos = HwndGetCursorPos(hwnd);
    Rect clientRc = HwndClientRect(hwnd);
    bool mouseInside = clientRc.Contains(cursorPos);
    TabsCtrl::MouseState tabState;
    if (mouseInside) {
        tabState = TabStateFromMousePosition(cursorPos);
    }
    int tabUnderMouse = tabState.tabIdx;
    bool overClose = tabState.overClose && tabState.tabInfo && tabState.tabInfo->canClose;
    int selectedIdx = GetSelected();
    if (IsValidIdx(tabForceShowSelected)) {
        selectedIdx = tabForceShowSelected;
    }

    // logfa("TabsCtrl::Paint, underMouse: %d, overClose: %d, selected: %d, rc: pos: (%d, %d), size: (%d, %d)\n",
    //  tabUnderMouse, (int)overClose, selectedIdx, rc.left, rc.top, RectDx(rc), RectDy(rc));

    Graphics gfx(hdc);
    gfx.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
    gfx.SetCompositingQuality(CompositingQualityHighQuality);
    gfx.SetSmoothingMode(Gdiplus::SmoothingModeNone);
    gfx.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    gfx.SetPageUnit(UnitPixel);

    COLORREF tabBarBg = inTitleBar ? ThemeHotBackgroundColor() : ThemeControlBackgroundColor();
    SolidBrush br(GdipCol(tabBarBg));

    // 12pt was small for a filename you are meant to read at a glance; the
    // strip is 48px tall so 13 fits with room to spare. "Larger tabs" takes it
    // to 16 along with the wider pills and taller strip.
    int tabFontSize = gLargerTabs ? 16 : 13;
    if (gTwoRowTabs) {
        // two lines in the same strip height: the label pays for its second
        // line with a couple of points rather than with a taller tab bar
        tabFontSize -= gLargerTabs ? 3 : 2;
    }
    HFONT normalFont = inTitleBar ? HdcGetUiFont(hdc, tabFontSize) : GetFont();
    HFONT selectedFont = inTitleBar ? HdcGetUiFont(hdc, tabFontSize, FW_SEMIBOLD) : GetFont();
    Font fNormal(hdc, normalFont);
    Font fSelected(hdc, selectedFont);

    Gdiplus::Rect gr = ToGdipRect(rc);
    gfx.FillRectangle(&br, gr);

    StringFormat sf(StringFormat::GenericDefault());
    sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    if (IsTabsRtl(hwnd)) {
        sf.SetAlignment(Gdiplus::StringAlignmentFar);
    }

    TabInfo* ti;
    int n = std::min(TabCount(), len(tabs));
    Rect r;
    Gdiplus::RectF rTxt;
    // the bar itself is the control background and an unselected tab is just
    // bar (no pill), so the selected pill has to be the darker shade
    COLORREF tabBgSelected = inTitleBar ? ThemeControlBackgroundColor() : AccentColor(tabBarBg, 25);
    // In the title bar an unselected tab gets a shape of its own, one step off
    // the bar (darker on a light theme, lighter on a dark one) with an edge,
    // so the strip reads as a row of tabs rather than one block and loose
    // text. The classic strip keeps them flat.
    COLORREF tabBgBackground = inTitleBar ? AccentColor(tabBarBg, 8) : tabBarBg;
    COLORREF tabBgHighlight = AccentColor(tabBarBg, inTitleBar ? 16 : 12);
    COLORREF tabEdge = ThemeEdgeColor();

    COLORREF tabBgCol;
    for (int i = 0; i < n; i++) {
        // A hidden tab is never drawn - including when it is the selected one,
        // which is the point: with the touch Library current, no tab in the
        // strip is painted as selected.
        if (tabs[i]->isHidden) {
            continue;
        }
        // Get the correct colors based on the state and the current theme
        tabBgCol = tabBgBackground;
        bool isSelected = selectedIdx == i;
        bool isUnderMouse = tabUnderMouse == i;
        if (isSelected) {
            tabBgCol = tabBgSelected;
        } else {
            float hoverAmt = TabHoverAmount(this, i, tabUnderMouse);
            if (hoverAmt > 0.0f) {
                tabBgCol = AnimLerpColor(tabBgBackground, tabBgHighlight, hoverAmt);
            }
        }

        // bounded loop with a valid index: index tabs directly (avoids the
        // per-iteration TCM_GETITEMCOUNT round-trip GetTab does)
        ti = tabs[i];

        // use per-tab color if explicitly set
        if (!IsSpecialColor(ti->tabColor)) {
            tabBgCol = ti->tabColor;
            if (!isSelected) {
                tabBgCol = AccentColor(ti->tabColor, isUnderMouse ? 35 : 25);
            }
        }

        COLORREF textColor = inTitleBar ? ThemeWindowTextColor() : TabTextColorForBackground(tabBgCol);

        gfx.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);

        // the shape's rect: the selected tab fills the strip's full height and
        // merges with the page below; an unselected one starts 4px lower, so
        // the selected tab stands proud of the row
        Rect rShape = ti->r;
        if (inTitleBar && !isSelected) {
            int drop = DpiScale(hwnd, 4);
            rShape.y += drop;
            rShape.dy -= drop;
        }
        // draw background. An unselected tab that isn't hovered has the same
        // color as the bar, so drawing a pill for it would just be a no-op
        // shape with antialiased edges over the bar; skip it.
        if (tabBgCol != tabBarBg) {
            Rect rPill = rShape;
            int gap = DpiScale(hwnd, kTabPillGap);
            rPill.x += gap / 2;
            rPill.dx -= gap;
            if (inTitleBar) {
                // Full strip height with a flat bottom, not a shorter pill
                // centered in it: the selected tab's fill then reaches the
                // strip's own bottom edge, which is where FillTabShape's
                // caller lines its color up with the page below.
                FillTabShape(gfx, rPill, tabBgCol, DpiScale(hwnd, 10));
                if (!isSelected) {
                    StrokeTabShapeTop(gfx, rPill, tabEdge, DpiScale(hwnd, 10));
                }
            } else {
                FillPill(gfx, rPill, tabBgCol, -1);
            }
        }

        // debug: paint close hit area in light green
        if (false && ti->canClose && (i == tabUnderMouse)) {
            Gdiplus::SolidBrush dbgBr(Gdiplus::Color(80, 0, 255, 0));
            gfx.FillRectangle(&dbgBr, ToGdipRect(ti->rCloseHit));
        }

        // draw text, centered in the shape rather than the strip
        gfx.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
        r = ti->rClose;
        rTxt = ToGdipRectF(rShape);
        // browser tabs give the label more room to breathe than 8px; the
        // classic (non-title-bar) strip keeps its old, tighter spacing
        int textPad = inTitleBar ? DpiScale(hwnd, 14) : 8;
        if (IsTabsRtl(hwnd)) {
            // RTL: [pad | close | text | pad]
            rTxt.X += (Gdiplus::REAL)(textPad + r.dx);
        } else {
            // LTR: [pad | text | close | pad]
            rTxt.X += (Gdiplus::REAL)textPad;
        }
        rTxt.Width -= (Gdiplus::REAL)(textPad + r.dx + textPad);
        br.SetColor(GdipCol(textColor));
        WCHAR* ws = CWStrTemp(ti->text);
        Font* font = isSelected ? &fSelected : &fNormal;
        if (gTwoRowTabs) {
            // Two lines: wrap at a word if one fits, else mid-word, and clip
            // the rest. sf is shared and configured for one no-wrap line, so
            // this needs its own format rather than mutating it.
            StringFormat sf2(StringFormat::GenericDefault());
            sf2.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
            sf2.SetLineAlignment(StringAlignmentCenter);
            // GenericDefault wraps to as many lines as the rect is tall enough
            // to hold - nothing here says "two". The tab's row height leaves
            // room for more than two lines of this font, so a long title was
            // wrapping to three. Clamp the layout rect to exactly two line
            // heights (centered in the taller tab) and cut anything that
            // still doesn't fit, rather than trusting the rect's real height.
            sf2.SetFormatFlags(sf2.GetFormatFlags() | Gdiplus::StringFormatFlagsLineLimit);
            // both lines start at the same left edge; the default alignment
            // let a wrapped second line drift
            sf2.SetAlignment(IsTabsRtl(hwnd) ? Gdiplus::StringAlignmentFar : Gdiplus::StringAlignmentNear);
            Gdiplus::RectF rTxt2 = rTxt;
            // LineLimit drops any line that does not fit *entirely*, so a rect
            // measured at exactly two line heights loses the second one to
            // rounding. A couple of pixels of slack keeps both.
            Gdiplus::REAL twoLineDy = font->GetHeight(&gfx) * 2.0f + 2.0f;
            if (twoLineDy < rTxt2.Height) {
                rTxt2.Y += (rTxt2.Height - twoLineDy) / 2.0f;
                rTxt2.Height = twoLineDy;
            } else {
                // the pill is only just tall enough: give the two lines the
                // whole of it rather than letting LineLimit drop the second
                rTxt2.Height = std::max(rTxt2.Height, twoLineDy);
            }
            gfx.DrawString(ws, -1, font, rTxt2, &sf2, &br);
        } else {
            gfx.DrawString(ws, -1, font, rTxt, &sf, &br);
        }

        // draw red dot after tab text for dirty (unsaved) tabs
        if (ti->isDirty) {
            gfx.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
            // measure actual rendered text width (may be truncated with ellipsis)
            Gdiplus::RectF bounds;
            gfx.MeasureString(ws, -1, font, rTxt, &sf, &bounds);
            int dotRadius = DpiScale(hwnd, 3);
            int dotX = (int)(bounds.X + bounds.Width) + dotRadius;
            // clamp to not exceed the text area
            int maxX = (int)(rTxt.X + rTxt.Width) - (dotRadius * 2);
            dotX = std::min(dotX, maxX);
            int dotY = ti->r.y + ((ti->r.dy - (dotRadius * 2)) / 2);
            SolidBrush redBr(Color(255, 0xEE, 0x22, 0x22));
            gfx.FillEllipse(&redBr, dotX, dotY, dotRadius * 2, dotRadius * 2);
            gfx.SetSmoothingMode(Gdiplus::SmoothingModeNone);
        }
        bool closeVisible =
            ti->canClose && (inTitleBar || isSelected || (isUnderMouse && ti->r.dx >= kMinTabWidthForClose));
        if (closeVisible) {
            DrawCloseButtonArgs closeArgs;
            closeArgs.hdc = hdc;
            closeArgs.r = ti->rClose;
            closeArgs.isHover = overClose && isUnderMouse;
            closeArgs.colBg = tabBgCol;
            if (inTitleBar) {
                // centered in the shape, muted on an unselected tab, and a
                // hover circle in the edge color rather than the classic red
                closeArgs.r.y += (rShape.y - ti->r.y) / 2;
                closeArgs.colX = isSelected ? ThemeWindowTextColor() : ThemeWindowDarkerTextColor();
                closeArgs.colXHover = ThemeWindowTextColor();
                closeArgs.colHoverBg = tabEdge;
            }
            DrawCloseButton(closeArgs);
        }
    }

    if (inTitleBar && n > 0) {
        Pen iconPen(GdipCol(ThemeWindowDarkerTextColor()), (Gdiplus::REAL)std::max(1, DpiScale(hwnd, 1)));
        iconPen.SetStartCap(Gdiplus::LineCapRound);
        iconPen.SetEndCap(Gdiplus::LineCapRound);
        gfx.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Rect p = previewButtonRect;
        int ix = p.x + (p.dx - DpiScale(hwnd, 14)) / 2;
        int iy = p.y + (p.dy - DpiScale(hwnd, 12)) / 2;
        int iw = DpiScale(hwnd, 11);
        int ih = DpiScale(hwnd, 8);
        DrawRoundedOutline(gfx, iconPen, ix + DpiScale(hwnd, 3), iy, iw, ih, DpiScale(hwnd, 2));
        DrawRoundedOutline(gfx, iconPen, ix, iy + DpiScale(hwnd, 3), iw, ih, DpiScale(hwnd, 2));

        Rect a = addButtonRect;
        int cx = a.x + a.dx / 2;
        int cy = a.y + a.dy / 2;
        int arm = DpiScale(hwnd, 5);
        gfx.DrawLine(&iconPen, cx - arm, cy, cx + arm, cy);
        gfx.DrawLine(&iconPen, cx, cy - arm, cx, cy + arm);

        // "..." overflow: three dots on the same baseline as the + arms
        Rect m = menuButtonRect;
        int mcx = m.x + m.dx / 2;
        int mcy = m.y + m.dy / 2;
        int dotR = std::max(1, DpiScale(hwnd, 2));
        int dotGap = DpiScale(hwnd, 5);
        SolidBrush dotBr(GdipCol(ThemeWindowDarkerTextColor()));
        for (int k = -1; k <= 1; k++) {
            gfx.FillEllipse(&dotBr, mcx + (k * dotGap) - dotR, mcy - dotR, dotR * 2, dotR * 2);
        }
    }
}

HBITMAP TabsCtrl::RenderForDragging(int idx) {
    TabInfo* ti = GetTab(idx);
    if (!ti) {
        return nullptr;
    }
    Bitmap bitmap(ti->r.dx, ti->r.dy);
    Graphics* gfx = Graphics::FromImage(&bitmap);
    // DrawString() on a bitmap does not work with CompositingModeSourceCopy - obscure bug.
    gfx->SetCompositingMode(Gdiplus::CompositingModeSourceOver);
    gfx->SetCompositingQuality(CompositingQualityHighQuality);
    gfx->SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    gfx->SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    gfx->SetPageUnit(UnitPixel);

    StringFormat sf(StringFormat::GenericDefault());
    sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);

    COLORREF bgCol = tabSelectedBg;
    COLORREF textCol = tabSelectedText;

    SolidBrush br(GdipCol(bgCol));
    Gdiplus::Rect gr(0, 0, ti->r.dx, ti->r.dy);
    gfx->FillRectangle(&br, gr);

    HDC hdc = GetDC(hwnd);
    Font f(hdc, GetFont());
    ReleaseDC(hwnd, hdc);

    Gdiplus::RectF rTxt(0, 0, (float)ti->r.dx, (float)ti->r.dy);
    rTxt.X += 8;
    rTxt.Width -= (8 + 8);
    br.SetColor(GdipCol(textCol));
    WCHAR* ws = CWStrTemp(ti->text);
    gfx->DrawString(ws, -1, &f, rTxt, &sf, &br);

    HBITMAP ret;
    bitmap.GetHBITMAP(Color(255, 255, 255), &ret);
    delete gfx;
    return ret;
}

TabsCtrl::TabsCtrl() {
    kind = kindTabs;
}

// must be called after LayoutTabs()
static void TabsCtrlUpdateAfterChangingTabsCount(TabsCtrl* tabs) {
    HWND hwnd = tabs->hwnd;
    if (GetCapture() == hwnd) {
        ReleaseCapture();
    }
    tabs->tabBeingClosed = -1;
    Point mousePos = HwndGetCursorPos(hwnd);
    auto tabState = tabs->TabStateFromMousePosition(mousePos);
    bool canClose = tabState.tabInfo && tabState.tabInfo->canClose;
    bool overClose = tabState.overClose && canClose;
    int tabUnderMouse = tabState.tabIdx;
    tabs->tabHighlighted = tabUnderMouse;
    tabs->tabHighlightedClose = overClose ? tabUnderMouse : -1;
    if (tabs->draggingTab) {
        tabs->draggingTab = false;
        ImageList_EndDrag();
    }
}

TabsCtrl::~TabsCtrl() {}

static void TriggerSelectionChanged(TabsCtrl* tabs) {
    if (!tabs->onSelectionChanged.IsValid()) {
        return;
    }
    TabsCtrl::SelectionChangedEvent ev;
    ev.tabs = tabs;
    tabs->onSelectionChanged.Call(&ev);
}

static bool TriggerSelectionChanging(TabsCtrl* tabs) {
    if (!tabs->onSelectionChanging.IsValid()) {
        // allow changing
        return false;
    }

    TabsCtrl::SelectionChangingEvent ev;
    tabs->onSelectionChanging.Call(&ev);
    return (LRESULT)ev.preventChanging;
}

static void TriggerTabMigration(TabsCtrl* tabs, int tabIdx, Point p) {
    if (!tabs->onTabMigration.IsValid()) {
        return;
    }
    TabsCtrl::MigrationEvent ev;
    ev.tabs = tabs;
    ev.tabIdx = tabIdx;
    ev.releasePoint = p;
    tabs->onTabMigration.Call(&ev);
}

static void TriggerTabClosed(TabsCtrl* tabs, int tabIdx) {
    if ((tabIdx < 0) || !tabs->onTabClosed.IsValid()) {
        return;
    }
    TabsCtrl::ClosedEvent ev;
    ev.tabs = tabs;
    ev.tabIdx = tabIdx;
    tabs->onTabClosed.Call(&ev);
}

static void TriggerTabDragged(TabsCtrl* tabs, int tab1, int tab2) {
    if (!tabs->onTabDragged.IsValid()) {
        return;
    }
    TabsCtrl::DraggedEvent ev;
    ev.tabs = tabs;
    ev.tab1 = tab1;
    ev.tab2 = tab2;
    tabs->onTabDragged.Call(&ev);
}

static void UpdateAfterDrag(TabsCtrl* tabsCtrl, int tabIdxFrom, int tabIdxTo) {
    int nTabs = tabsCtrl->TabCount();
    bool badState = (tabIdxFrom == tabIdxTo) || (tabIdxFrom < 0) || (tabIdxTo < 0) || (tabIdxFrom >= nTabs) ||
                    (tabIdxTo > nTabs) || (tabIdxFrom >= len(tabsCtrl->tabs)) || (tabIdxTo > len(tabsCtrl->tabs));
    if (badState) {
        logfa("tabIdxFrom: %d, tabIdxTo: %d, nTabs: %d\n", tabIdxFrom, tabIdxTo, nTabs);
        ReportDebugIf(true);
        return;
    }

    auto&& tabs = tabsCtrl->tabs;
    TabInfo* moved = tabs[tabIdxFrom];
    tabs.RemoveAt(tabIdxFrom);
    if (tabIdxFrom < tabIdxTo) {
        // we moved from left to right e.g. from 1 to 3
        // after removing 1 we insert not at 3 but 2
        tabIdxTo -= 1;
    }
    tabs.InsertAt(tabIdxTo, moved);
    tabsCtrl->SetSelected(tabIdxTo);
    tabsCtrl->LayoutTabs();
    TabsCtrlUpdateAfterChangingTabsCount(tabsCtrl);
}

LRESULT TabsCtrl::OnNotifyReflect(WPARAM /*wp*/, LPARAM lp) {
    NMHDR* hdr = (NMHDR*)lp;
    switch (hdr->code) {
        case TCN_SELCHANGING:
            return (LRESULT)TriggerSelectionChanging(this);

        case TCN_SELCHANGE:
            TriggerSelectionChanged(this);
            HwndScheduleRepaint(hwnd);
            break;

        case TTN_GETDISPINFOA:
        case TTN_GETDISPINFOW:
            break;
    }
    return 0;
}

static bool CanDragTab(TabInfo* tab) {
    if (tab->isPinned) return false;
    return true;
}

// Windows turns a finger tap into a mouse click at the same spot and leaves the
// cursor sitting there, so the tool tip's hover timer fires a second later over
// a tab nobody is pointing at any more. The documented marker for an input the
// system synthesized from touch or a pen.
static bool MouseMsgIsFromTouch() {
    return (GetMessageExtraInfo() & 0xffffff80) == 0xff515700;
}

// not in every SDK the code builds with
constexpr UINT WM_TOUCHHOLD_POINTERUPDATE = 0x0245;
constexpr UINT WM_TOUCHHOLD_POINTERDOWN = 0x0246;
constexpr UINT WM_TOUCHHOLD_POINTERUP = 0x0247;
constexpr UINT_PTR kTouchHoldTimerId = 32;

// whether the finger stayed put for kTouchHoldToDragMs before it started to
// slide. Without pointer messages (none seen) it counts as a quick slide.
static bool TouchWasHeld(TabsCtrl* tabs) {
    if (tabs->touchDownTick == 0) {
        return false;
    }
    u64 movedAt = tabs->touchMoved ? tabs->touchMoveTick : GetTickCount64();
    return movedAt - tabs->touchDownTick >= (u64)kTouchHoldToDragMs;
}

// Turns a held finger's press (touchPanPending) into the mouse's tab drag:
// the tab it went down on is selected and becomes the one being dragged.
static bool StartTouchTabDrag(TabsCtrl* tabs) {
    HWND hwnd = tabs->hwnd;
    int idx = tabs->TabStateFromMousePosition({tabs->panStartX, tabs->panStartY}).tabIdx;
    TabInfo* ti = tabs->GetTab(idx);
    if (!ti || ti->isPinned) {
        return false;
    }
    // where on the tab the finger is, taken before selecting can scroll it
    Point grab{tabs->panStartX - ti->r.x, tabs->panStartY - ti->r.y};
    tabs->touchPanPending = false;
    tabs->touchPanning = false;
    if (idx != tabs->GetSelected()) {
        if (TriggerSelectionChanging(tabs)) {
            ReleaseCapture();
            return true;
        }
        tabs->SetSelected(idx);
        TriggerSelectionChanged(tabs);
        // can pump messages, which can close tabs
        if (!tabs->GetTab(idx)) {
            ReleaseCapture();
            return true;
        }
        HwndRepaintNow(hwnd);
    }
    tabs->tabHighlighted = idx;
    tabs->grabLocation = grab;
    if (GetCapture() != hwnd) {
        SetCapture(hwnd);
    }
    return true;
}

LRESULT TabsCtrl::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Point mousePos = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
    if (WM_MOUSELEAVE == msg) {
        mousePos = HwndGetCursorPos(hwnd);
    }

    // tool tips off while the tab strip is being used with a finger, back on at
    // the next real mouse move
    if (withToolTips && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) {
        bool touch = MouseMsgIsFromTouch();
        if (touch != tooltipsOffForTouch) {
            tooltipsOffForTouch = touch;
            HWND ttHwnd = GetToolTipsHwnd();
            if (ttHwnd) {
                SendMessageW(ttHwnd, TTM_ACTIVATE, touch ? FALSE : TRUE, 0);
            }
        }
    }

    TabsCtrl::MouseState tabState;

    bool overClose = false;
    bool canClose = true;
    int tabUnderMouse = -1;

    if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg == WM_MOUSELEAVE)) {
        tabState = TabStateFromMousePosition(mousePos);
        tabUnderMouse = tabState.tabIdx;
        canClose = tabState.tabInfo && tabState.tabInfo->canClose;
        overClose = tabState.overClose && canClose;
        lastMousePos = mousePos;
        // hover cross-fade follows whatever the pointer is over
        SetTabHovered(this, (msg == WM_MOUSELEAVE) ? -1 : tabUnderMouse);
        // TempStr msgName = WinMsgNameTemp(msg);
        //  logfa("msg; %s, tabUnderMouse: %d, overClose: %d\n", msgName, tabUnderMouse, (int)overClose);
    }

    // The finger's contact, seen before the system turns it into mouse
    // messages (which it does whatever we do with these, as they go on to
    // DefWindowProc). Only used to time how long the finger was held still.
    if (msg == WM_TOUCHHOLD_POINTERDOWN) {
        touchDown = true;
        touchMoved = false;
        touchDownTick = GetTickCount64();
        touchMoveTick = 0;
        touchDownPos = HwndScreenToClient(hwnd, Point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        SetTimer(hwnd, kTouchHoldTimerId, kTouchHoldToDragMs, nullptr);
    } else if (msg == WM_TOUCHHOLD_POINTERUPDATE && touchDown && !touchMoved) {
        Point p = HwndScreenToClient(hwnd, Point{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        if (abs(p.x - touchDownPos.x) > GetSystemMetrics(SM_CXDRAG) ||
            abs(p.y - touchDownPos.y) > GetSystemMetrics(SM_CYDRAG)) {
            touchMoved = true;
            touchMoveTick = GetTickCount64();
            KillTimer(hwnd, kTouchHoldTimerId);
        }
    } else if (msg == WM_TOUCHHOLD_POINTERUP) {
        touchDown = false;
        KillTimer(hwnd, kTouchHoldTimerId);
    }

    // a finger on the strip (see WM_LBUTTONDOWN): sliding it pans the tabs, a
    // tap without sliding selects the tab under it, and holding it still first
    // picks the tab up so the slide moves it instead
    if (touchPanPending) {
        if (msg == WM_CAPTURECHANGED) {
            touchPanPending = false;
            touchPanning = false;
        } else if (msg == WM_MOUSEMOVE) {
            int dx = mousePos.x - panStartX;
            int dy = mousePos.y - panStartY;
            if (!touchPanning && (abs(dx) > GetSystemMetrics(SM_CXDRAG) || abs(dy) > GetSystemMetrics(SM_CYDRAG))) {
                if (TouchWasHeld(this) && StartTouchTabDrag(this)) {
                    // now an ordinary tab drag: handled below like the mouse's
                } else {
                    touchPanning = true;
                }
            }
            if (touchPanPending) {
                if (touchPanning) {
                    // the content follows the finger
                    int target = panStartScrollX + (IsTabsRtl(hwnd) ? dx : -dx);
                    ScrollBy(target - scrollX);
                }
                return 0;
            }
        } else if (msg == WM_LBUTTONUP) {
            bool wasPanning = touchPanning;
            touchPanPending = false;
            touchPanning = false;
            ReleaseCapture();
            if (wasPanning || tabUnderMouse < 0 || tabUnderMouse == GetSelected()) {
                return 0;
            }
            if (!TriggerSelectionChanging(this)) {
                SetSelected(tabUnderMouse);
                TriggerSelectionChanged(this);
                HwndRepaintNow(hwnd);
            }
            return 0;
        }
    }

    if (draggingTab && msg == WM_MOUSEMOVE) {
        Point p = HwndMapWindowPoint(hwnd, nullptr, mousePos);
        // logfa("%s moving to: %d %d\n", WinMsgNameTemp(msg), p.x, p.y);
        ImageList_DragMove(p.x, p.y);
        return 0;
    }

    // Check if mouse has moved beyond system drag threshold
    bool beyondDragThreshold = false;
    if (msg == WM_MOUSEMOVE && GetCapture() == hwnd && !draggingTab) {
        TabInfo* highlighted = GetTab(tabHighlighted);
        if (highlighted) {
            int cxDrag = GetSystemMetrics(SM_CXDRAG);
            int cyDrag = GetSystemMetrics(SM_CYDRAG);
            beyondDragThreshold = (abs(mousePos.x - grabLocation.x - highlighted->r.x) > cxDrag) ||
                                  (abs(mousePos.y - grabLocation.y - highlighted->r.y) > cyDrag);
        }
    }

    switch (msg) {
        case WM_NCHITTEST: {
            if (false) {
                return HTCLIENT;
            }
            // parts that are HTTRANSPARENT are used to move the window
            if (!inTitleBar || hwnd == GetCapture()) {
                return HTCLIENT;
            }
            mousePos = HwndScreenToClient(hwnd, mousePos);
            if (previewButtonRect.Contains(mousePos) || addButtonRect.Contains(mousePos) ||
                menuButtonRect.Contains(mousePos)) {
                return HTCLIENT;
            }
            tabState = TabStateFromMousePosition(mousePos);
            if (tabState.tabIdx >= 0) {
                return HTCLIENT;
            }
            return HTTRANSPARENT;
        }

        case WM_SIZE:
            LayoutTabs();
            break;

        case WM_TIMER:
            if (wp == kTabHoverTimerId) {
                HwndScheduleRepaint(hwnd);
                UpdateTabHoverTimer(this);
                return 0;
            }
            if (wp == kTouchHoldTimerId) {
                // the finger has been held still long enough to pick the tab
                // up: select it now, so it shows before the finger moves
                KillTimer(hwnd, kTouchHoldTimerId);
                if (!touchDown || touchMoved || touchPanning || draggingTab) {
                    return 0;
                }
                int idx = TabStateFromMousePosition(touchDownPos).tabIdx;
                TabInfo* ti = GetTab(idx);
                if (ti && !ti->isPinned && idx != GetSelected() && !TriggerSelectionChanging(this)) {
                    SetSelected(idx);
                    TriggerSelectionChanged(this);
                    HwndRepaintNow(hwnd);
                }
                return 0;
            }
            break;

        case WM_MOUSELEAVE:
            SetTabHovered(this, -1);
            if (previewHovered) {
                previewHovered = false;
                onPreviewHover.Call(false);
            }
            if (tabWidthFrozen) {
                tabWidthFrozen = false;
                LayoutTabs();
            }
            if (tabHighlighted != tabUnderMouse || tabHighlightedClose != -1) {
                tabHighlighted = tabUnderMouse;
                tabHighlightedClose = -1;
                HwndScheduleRepaint(hwnd);
            }
            break;

        case WM_MOUSEMOVE: {
            TrackMouseLeave(hwnd);
            bool overPreview = inTitleBar && previewButtonRect.Contains(mousePos);
            if (overPreview != previewHovered) {
                previewHovered = overPreview;
                onPreviewHover.Call(overPreview);
            }
            bool isDragging = (GetCapture() == hwnd);
            int hl = tabHighlighted;
            if (isDragging && beyondDragThreshold) {
                if (hl < 0) {
                    return 0;
                }
                // move the tab out: draw it as a image and drag around the screen
                draggingTab = true;
                TabInfo* thl = GetTab(hl);
                HBITMAP hbmp = RenderForDragging(hl);
                if (!hbmp) {
                    logfa("TabsCtrl::WndProc: RenderForDragging failed for tab %d\n", hl);
                    return 0;
                }
                HIMAGELIST himl = ImageList_Create(thl->r.dx, thl->r.dy, 0, 1, 0);
                ImageList_Add(himl, hbmp, NULL);
                ImageList_BeginDrag(himl, 0, grabLocation.x, grabLocation.y);
                DeleteObject(hbmp);
                DeleteObject(himl);
                Point p = HwndMapWindowPoint(hwnd, nullptr, mousePos);
                ImageList_DragEnter(nullptr, p.x, p.y);
                return 0;
            }

            if (hl != tabUnderMouse) {
                tabHighlighted = tabUnderMouse;
                // logf("tab: WM_MOUSEMOVE: tabHighlighted = tabUnderMouse: %d\n", tabHighlighted);
                // note: hl == -1 possible repro: we start drag, a file gets loaded via DDE etc.
                // which re-layouts tabs and mouse is no longer over a tab
                if (isDragging && hl != -1 && tabUnderMouse != -1) {
                    // send notification if the highlighted tab is dragged over another
                    if (!CanDragTab(GetTab(tabUnderMouse))) {
                        TriggerTabDragged(this, hl, tabUnderMouse);
                        UpdateAfterDrag(this, hl, tabUnderMouse);
                    }
                } else {
                    // highlight a different tab
                    HwndScheduleRepaint(hwnd);
                }
                return 0;
            }
            int xHl = -1;
            if (overClose && !isDragging) {
                xHl = hl;
            }
            // logfa("inX=%d, hl=%d, xHl=%d, xHighlighted=%d\n", (int)inX, hl, xHl, tab->xHighlighted);
            if (tabHighlightedClose != xHl) {
                // logfa("before invalidate, xHl=%d, xHighlited=%d\n", xHl, tab->xHighlighted);
                tabHighlightedClose = xHl;
                HwndScheduleRepaint(hwnd);
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            if (inTitleBar && (previewButtonRect.Contains(mousePos) || addButtonRect.Contains(mousePos) ||
                               menuButtonRect.Contains(mousePos))) {
                return 0;
            }
            tabHighlighted = tabUnderMouse;
            if (overClose) {
                HwndScheduleRepaint(hwnd);
                tabBeingClosed = tabUnderMouse;
                return 0;
            }
            // With a finger, a quick slide pans the strip (to tabs that don't
            // fit) and only a press held still first moves the tab, so the two
            // can't be confused. Hold off the selection until we know which,
            // or whether it is a tap.
            if (MouseMsgIsFromTouch()) {
                touchPanPending = true;
                touchPanning = false;
                // the button-down can come only once the finger has moved:
                // start from where it touched down
                Point start = touchDown ? touchDownPos : mousePos;
                panStartX = start.x;
                panStartY = start.y;
                panStartScrollX = scrollX;
                SetCapture(hwnd);
                return 0;
            }
            if (tabUnderMouse < 0) {
                return 0;
            }

            int selectedTab = GetSelected();
            if (tabUnderMouse != selectedTab) {
                bool stopChange = TriggerSelectionChanging(this);
                if (stopChange) {
                    return 0;
                }
                SetSelected(tabUnderMouse);
                TriggerSelectionChanged(this);
                // LoadModelIntoTab() can pump messages; ensure tabs are fully painted.
                HwndRepaintNow(hwnd);
            }
            // SetSelected/TriggerSelectionChanged above can pump messages
            // (LoadModelIntoTab), which may remove tabs and leave tabUnderMouse
            // stale (>= TabCount()); GetTab then returns nullptr.
            TabInfo* ti = GetTab(tabUnderMouse);
            if (!ti || ti->isPinned) {
                return 0;
            }

            grabLocation.x = mousePos.x - ti->r.x;
            grabLocation.y = mousePos.y - ti->r.y;
            SetCapture(hwnd);
            return 0;
        }

        case WM_LBUTTONUP: {
            if (inTitleBar && previewButtonRect.Contains(mousePos)) {
                if (onPreview.IsValid()) {
                    onPreview.Call();
                }
                return 0;
            }
            if (inTitleBar && addButtonRect.Contains(mousePos)) {
                if (onNewTab.IsValid()) {
                    onNewTab.Call();
                }
                return 0;
            }
            if (inTitleBar && menuButtonRect.Contains(mousePos)) {
                if (onTabMenu.IsValid()) {
                    onTabMenu.Call();
                }
                return 0;
            }
            bool isDragging = (GetCapture() == hwnd);
            if (isDragging) {
                ReleaseCapture();
            }
            if (tabBeingClosed != -1 && tabUnderMouse == tabBeingClosed && overClose) {
                // freeze tab widths so next close button stays under cursor
                // unfreezes when mouse leaves the tab control
                frozenTabDx = tabSize.dx;
                tabWidthFrozen = true;
                // send notification that the tab is closed
                TriggerTabClosed(this, tabBeingClosed);
                // TriggerTabClosed() might have destroyed the window and this TabsCtrl
                if (!FindMainWindowByHwnd(hwnd)) {
                    return 0;
                }
                HwndScheduleRepaint(hwnd);
                tabBeingClosed = -1;
                return 0;
            }
            // we don't always get WM_MOUSEMOVE before WM_LBUTTONUP so
            // update tabHighlighted
            tabHighlighted = tabUnderMouse;

            if (!draggingTab) {
                return 0;
            }
            draggingTab = false;
            ImageList_EndDrag();
            int selectedTab = GetSelected();
            if (tabUnderMouse < 0) {
                // migrate to new/different window
                Point scPoint = HwndClientToScreen(hwnd, mousePos);
                TriggerTabMigration(this, selectedTab, scPoint);
                return 0;
            }
            int dstIdx = tabUnderMouse;
            if (tabState.inRightHalf) {
                dstIdx++;
            }
            if (dstIdx == selectedTab) {
                return 0;
            }
            TabInfo* dstTab = GetTab(dstIdx);
            if (dstTab && dstTab->isPinned) {
                return 0;
            }
            TriggerTabDragged(this, selectedTab, dstIdx);
            UpdateAfterDrag(this, selectedTab, dstIdx);
            HwndScheduleRepaint(hwnd);
            return 0;
        }

        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            // the wheel pans a strip whose tabs don't fit
            if (scrollMaxX <= 0) {
                break;
            }
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            // wheel down and tilt right go toward the end of the tabs
            int dir = (msg == WM_MOUSEWHEEL) ? -delta : delta;
            int step = std::max(tabSize.dx / 2, DpiScale(hwnd, 40));
            ScrollBy(MulDiv(dir, step, WHEEL_DELTA));
            return 0;
        }

        case WM_MBUTTONDOWN: {
            // middle-clicking unconditionally closes the tab

            tabBeingClosed = tabUnderMouse;
            if (tabBeingClosed < 0 || !canClose) {
                return 0;
            }
            TriggerTabClosed(this, tabBeingClosed);
            // TriggerTabClosed() might have destroyed the window and this TabsCtrl
            if (!FindMainWindowByHwnd(hwnd)) {
                return 0;
            }
            HwndScheduleRepaint(hwnd);
            return 0;
        }

        case WM_ERASEBKGND:
            // We paint the full client in WM_PAINT. Don't erase here: TabCtrl_SetCurSel
            // invalidates native (LTR) item rects while we lay out tabs manually in RTL.
            return TRUE;

        case WM_NCPAINT: // NOLINT(bugprone-branch-clone): same return, different reasons
            return 0;    // prevent native tab control from drawing its edge

        case WM_NCCALCSIZE:
            return 0; // remove non-client area so no edge is reserved

        case WM_PAINT: {
            // BeginPaint / EndPaint only to consume the update region: ValidateRect
            // doesn't clear it on a hidden control, so WM_PAINT was regenerated
            // forever (fullscreen hides the tab bar), starving the low-priority
            // WM_TIMER that drives smooth wheel scrolling (issue #5865).
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            defer {
                EndPaint(hwnd, &ps);
            };
            if (!IsWindowVisible(hwnd)) {
                return 0;
            }
            Rect clientRc = HwndClientRect(hwnd);
            if (clientRc.IsEmpty()) {
                return 0;
            }
            // TabCtrl_SetCurSel invalidates native (LTR) item rects; we lay out tabs
            // manually (RTL tabs start from the right), so paint through an unclipped
            // GetDC() rather than ps.hdc, which is clipped to the update region.
            HDC hdc = GetDC(hwnd);
            DoubleBuffer buffer(hwnd, clientRc);
            Paint(buffer.GetDC(), clientRc);
            buffer.Flush(hdc);
            ReleaseDC(hwnd, hdc);
            return 0;
        }
    }

    return WndProcDefault(hwnd, msg, wp, lp);
}

HWND TabsCtrl::Create(TabsCtrl::CreateArgs& args) {
    CreateControlArgs cargs;
    cargs.parent = args.parent;
    cargs.isRtl = args.isRtl;
    cargs.font = args.font;
    cargs.className = WC_TABCONTROLW;
    withToolTips = args.withToolTips;
    tabDefaultDx = args.tabDefaultDx;

    cargs.style = WS_CHILD | WS_CLIPSIBLINGS | WS_VISIBLE | TCS_FOCUSNEVER | TCS_FIXEDWIDTH | TCS_FORCELABELLEFT;
    if (withToolTips) {
        cargs.style |= TCS_TOOLTIPS;
    }

    HWND hwnd = CreateControl(cargs);
    if (!hwnd) {
        return nullptr;
    }

    if (withToolTips) {
        HWND ttHwnd = GetToolTipsHwnd();
        HwndSetWindowStyle(ttHwnd, TTS_NOPREFIX, true);
    }
    return hwnd;
}

Size TabsCtrl::GetIdealSize() {
    Size sz{32, 128};
    return sz;
}

int TabsCtrl::TabCount() {
    int n = TabCtrl_GetItemCount(hwnd);
    return n;
}

// takes ownership of tab
int TabsCtrl::InsertTab(int idx, TabInfo* tab, bool update) {
    ReportIf(idx < 0);
    TCITEMW item{};
    item.mask = TCIF_TEXT;
    item.pszText = CWStrTemp(tab->text);
    int res = TabCtrl_InsertItem(hwnd, idx, &item);
    if (res < 0) {
        return res;
    }
    tabs.InsertAt(idx, tab);
    if (update) {
        // LayoutTabs() must be before SetSelected() because SetSelected()
        // triggers sync repaint which paints tab texts in wrong positions
        // because we didn't position them yet in layout.
        LayoutTabs();
        SetSelected(idx);
        TabsCtrlUpdateAfterChangingTabsCount(this);
    }
    return idx;
}

void TabsCtrl::SetTextAndTooltip(int idx, Str text, Str tooltip) {
    TabInfo* tab = GetTab(idx);
    str::ReplaceWithCopy(&tab->text, text);
    str::ReplaceWithCopy(&tab->tooltip, tooltip);
    LayoutTabs();
    // Immediate paint so F2 rename / path changes show without waiting for
    // hover or the next idle paint (tabs-in-titlebar caption especially).
    HwndRepaintNow(hwnd);
}

void TabsCtrl::SetTabDirty(int idx, bool dirty) {
    TabInfo* tab = GetTab(idx);
    if (tab && tab->isDirty != dirty) {
        tab->isDirty = dirty;
        LayoutTabs(); // rebuilds tooltips from current ti->tooltip values
        // LayoutTabs only schedules a repaint; force it so the dirty (red dot)
        // indicator updates immediately (e.g. right after editing a form field)
        HwndRepaintNow(hwnd);
    }
}

// returns userData because it's not owned by TabsCtrl
UINT_PTR TabsCtrl::RemoveTab(int idx) {
    int nNativeTabs = TabCount();
    bool invalidIdx = idx < 0 || idx >= nNativeTabs || idx >= len(tabs);
    ReportIf(invalidIdx);
    if (invalidIdx) {
        logf("TabsCtrl::RemoveTab(): idx=%d, native tabs=%d, tab data=%d\n", idx, nNativeTabs, len(tabs));
        return 0;
    }
    int selectedTab = GetSelected();
    BOOL ok = TabCtrl_DeleteItem(hwnd, idx);
    ReportIf(!ok);
    if (!ok) {
        return 0;
    }
    TabInfo* tab = tabs[idx];
    UINT_PTR userData = tab->userData;
    tabs.RemoveAt(idx);
    delete tab;
    if (TabCount() > 0 && selectedTab >= 0) {
        if (idx < selectedTab) {
            selectedTab--;
        } else if (idx == selectedTab) {
            selectedTab = 0;
        }
        SetSelected(selectedTab);
    }
    LayoutTabs();
    TabsCtrlUpdateAfterChangingTabsCount(this);
    return userData;
}

void TabsCtrl::SwapTabs(int idx1, int idx2) {
    bool invalidIdx = idx1 < 0 || idx2 < 0 || idx1 >= len(tabs) || idx2 >= len(tabs);
    ReportIf(invalidIdx);
    if (invalidIdx) {
        return;
    }
    TabInfo* tmp = tabs[idx1];
    tabs[idx1] = tabs[idx2];
    tabs[idx2] = tmp;
}

// Note: the caller should take care of deleting userData
void TabsCtrl::RemoveAllTabs() {
    TabCtrl_DeleteAllItems(hwnd);
    DeleteVecMembers(tabs);
    tabs.Reset();
    LayoutTabs();
    TabsCtrlUpdateAfterChangingTabsCount(this);
}

TabInfo* TabsCtrl::GetTab(int idx) {
    // This is the fail-safe accessor for tab indices that legitimately go out
    // of range: -1 ("no tab" - TabCtrl_GetCurSel with nothing selected,
    // tabUnderMouse/tabHighlighted when not over a tab) and a stale index that
    // can briefly occur during teardown / DDE-triggered reload. Both are
    // expected, so just bail to nullptr (callers must null-check).
    // Bound against the tabs Vec we actually index, not the native control
    // count: InsertTab adds to the native control before the Vec, so the two
    // can transiently disagree.
    if (idx < 0 || idx >= len(tabs)) {
        if (idx < -1) {
            // no sentinel ever produces an index below -1: treat as corruption
            ReportIf(true);
        } else if (idx != -1) {
            // idx >= tabs.Size() (idx >= 0): rare - a stale index during teardown
            // or a caller off-by-one. Log a breadcrumb so genuine caller bugs stay
            // diagnosable, without uploading a debug report. -1 ("no tab" sentinel)
            // is ubiquitous, so stay silent for it.
            logf("TabsCtrl::GetTab: out-of-range idx=%d (tabs=%d)\n", idx, len(tabs));
        }
        return nullptr;
    }
    return tabs[idx];
}

int TabsCtrl::GetSelected() {
    int idx = TabCtrl_GetCurSel(hwnd);
    return idx;
}

int TabsCtrl::SetSelected(int idx) {
    int nTabs = TabCount();
    if (idx < 0 || idx >= nTabs || idx >= len(tabs)) {
        logf("TabsCtrl::SetSelected(): idx: %d, native tabs: %d, tab data: %d\n", idx, nTabs, len(tabs));
        ReportIf(true);
        return -1;
    }
    // Suppress native tab invalidation (LTR item rects); we repaint the full client.
    SendMessageW(hwnd, WM_SETREDRAW, FALSE, 0);
    int prevSelectedIdx = TabCtrl_SetCurSel(hwnd, idx);
    SendMessageW(hwnd, WM_SETREDRAW, TRUE, 0);
    ScrollTabIntoView(idx);
    HwndRepaintNow(hwnd);
    return prevSelectedIdx;
}

// pan the strip by dx pixels of content (positive: toward the end of the tabs)
void TabsCtrl::ScrollBy(int dx) {
    int newScrollX = std::clamp(scrollX + dx, 0, scrollMaxX);
    if (newScrollX == scrollX) {
        return;
    }
    scrollX = newScrollX;
    LayoutTabs();
    HwndScheduleRepaint(hwnd);
}

// when the strip overflows, pan it so tab idx is fully visible
void TabsCtrl::ScrollTabIntoView(int idx) {
    if (scrollMaxX <= 0 || idx < 0 || idx >= len(tabs) || tabs[idx]->isHidden) {
        return;
    }
    Rect r = tabs[idx]->r;
    int clientDx = HwndClientRect(hwnd).dx;
    // how far the tab has to move on screen to be fully inside the strip
    int move = 0;
    if (r.x < 0) {
        move = -r.x;
    } else if (r.x + r.dx > clientDx) {
        move = clientDx - (r.x + r.dx);
    }
    if (move == 0) {
        return;
    }
    // LTR content moves left as scrollX grows, RTL content moves right
    ScrollBy(IsTabsRtl(hwnd) ? move : -move);
}

void TabsCtrl::SetHighlighted(int idx) {
    int oldSelectedIdx = GetSelected();
    if (IsValidIdx(tabForceShowSelected)) {
        oldSelectedIdx = tabForceShowSelected;
    }
    int newSelectedIdx = GetSelected();
    if (IsValidIdx(idx)) {
        newSelectedIdx = idx;
    }
    if (tabForceShowSelected == idx) {
        return;
    }
    tabForceShowSelected = idx;
    if (oldSelectedIdx == newSelectedIdx) {
        return;
    }
    HwndRepaintNow(hwnd);
}

HWND TabsCtrl::GetToolTipsHwnd() {
    HWND res = TabCtrl_GetToolTips(hwnd);
    return res;
}
