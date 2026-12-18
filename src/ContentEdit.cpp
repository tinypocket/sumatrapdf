/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// "Edit page content" mode, like the edit tool of PDF-XChange: hovering
// outlines the text line, picture or shape under the pointer; a click
// selects it; dragging moves it, dragging a corner resizes it, a double-click
// on text opens a box to retype it, Delete removes it and the arrow keys
// nudge it. Every change goes into the document straight away (it is saved
// like annotations are), and Ctrl+Z takes the changes back one by one.
//
// Elements are found and edited by PdfContentEdit.cpp; this file is the
// mouse, keyboard and painting side.

#include "base/Base.h"
#include "base/ScopedWin.h"
#include "base/Win.h"
#include "base/Dpi.h"
#include "base/GdiPlusUtil.h"
#include "base/GuessFileType.h"

#include "wingui/UIModels.h"

#include "Settings.h"
#include "DocController.h"
#include "EngineBase.h"
#include "EngineAll.h"
#include "DisplayModel.h"
#include "SumatraPDF.h"
#include "MainWindow.h"
#include "WindowTab.h"
#include "Canvas.h"
#include "Selection.h"
#include "Toolbar.h"
#include "TopBar.h"
#include "Notifications.h"
#include "DrawMode.h"
#include "PdfContentEdit.h"
#include "ContentEdit.h"

// how long the moved element's picture stays painted at its new place after
// a drop, covering the time until the page's new rendering arrives
constexpr uint kPendingShowMs = 1200;
constexpr int kHandlePx = 7;   // resize handle size (logical px)
constexpr int kHitSlackPx = 3; // how near the pointer has to be (logical px)
constexpr int kMaxCachedPages = 6;

enum class EditDrag {
    None,
    Move,
    Resize,
};

// corners, for resizing
enum Corner {
    kCornerTL = 0,
    kCornerTR,
    kCornerBR,
    kCornerBL,
};

struct ContentUndo {
    int pageNo = 0;
    Str content; // the page's content before the change
};

struct ContentEditState {
    MainWindow* win = nullptr;
    bool on = false;

    // what the pages and undo steps belong to: saving reloads the document
    // into a new engine, after which they mean nothing
    EngineBase* engine = nullptr;
    Vec<PdfPageContent*> pages;

    int hoverPage = 0;
    int hoverIdx = -1;
    int selPage = 0;
    int selIdx = -1;

    // mouse
    bool pressed = false;
    EditDrag drag = EditDrag::None;
    int corner = kCornerBR;
    Point downPt;
    Point curPt;
    Rect startRc;   // the selected element on screen when the drag started
    Rect previewRc; // where it would land
    HBITMAP dragBmp = nullptr;

    // after a drop: keep showing the element at its new place for a moment
    Rect pendingFrom;
    Rect pendingTo;
    HBITMAP pendingBmp = nullptr;
    DWORD pendingAt = 0;

    Vec<ContentUndo*> undo;

    // retyping text
    HWND hwndEdit = nullptr;
    HFONT editFont = nullptr;
    WNDPROC editDefProc = nullptr;
    int editPage = 0;
    int editIdx = -1;
    bool editClosing = false;
};

static ContentEditState* GetState(MainWindow* win) {
    return win ? win->contentEdit : nullptr;
}

bool IsContentEditOn(MainWindow* win) {
    ContentEditState* st = GetState(win);
    return st && st->on;
}

static EngineBase* CurrentEngine(MainWindow* win) {
    DisplayModel* dm = win ? win->AsFixed() : nullptr;
    return dm ? dm->GetEngine() : nullptr;
}

bool CanEditContent(MainWindow* win) {
    if (!win || !win->IsDocLoaded() || win->touchView != TouchView::Doc) {
        return false;
    }
    EngineBase* engine = CurrentEngine(win);
    // content editing goes through MuPDF's PDF objects, the same ones
    // annotations use
    return engine && EngineSupportsAnnotations(engine) && engine->kind == kindEngineMupdf;
}

static void FreeBitmap(HBITMAP* bmp) {
    if (*bmp) {
        DeleteObject(*bmp);
        *bmp = nullptr;
    }
}

static void FreePages(ContentEditState* st) {
    for (PdfPageContent* pc : st->pages) {
        PdfContentFree(pc);
    }
    st->pages.Reset();
}

static void ClearUndo(ContentEditState* st) {
    for (ContentUndo* u : st->undo) {
        str::Free(u->content);
        delete u;
    }
    st->undo.Reset();
}

static void ClearSelection(ContentEditState* st) {
    st->hoverPage = 0;
    st->hoverIdx = -1;
    st->selPage = 0;
    st->selIdx = -1;
}

// drops everything that belongs to an engine other than the current one
static void SyncEngine(ContentEditState* st) {
    EngineBase* engine = CurrentEngine(st->win);
    if (st->engine == engine) {
        return;
    }
    FreePages(st);
    ClearUndo(st);
    ClearSelection(st);
    st->engine = engine;
}

static void ForgetPage(ContentEditState* st, int pageNo) {
    int n = len(st->pages);
    for (int i = 0; i < n; i++) {
        if (PdfContentPageNo(st->pages[i]) == pageNo) {
            PdfContentFree(st->pages[i]);
            st->pages.RemoveAt(i);
            return;
        }
    }
}

static PdfPageContent* GetPage(ContentEditState* st, int pageNo) {
    SyncEngine(st);
    if (!st->engine || pageNo < 1 || pageNo > st->engine->PageCount()) {
        return nullptr;
    }
    for (PdfPageContent* pc : st->pages) {
        if (PdfContentPageNo(pc) == pageNo) {
            return pc;
        }
    }
    PdfPageContent* pc = PdfContentLoad(st->engine, pageNo);
    if (!pc) {
        return nullptr;
    }
    // keep a few pages; drop the oldest one that isn't selected
    if (len(st->pages) >= kMaxCachedPages) {
        for (int i = 0; i < len(st->pages); i++) {
            if (PdfContentPageNo(st->pages[i]) != st->selPage) {
                PdfContentFree(st->pages[i]);
                st->pages.RemoveAt(i);
                break;
            }
        }
    }
    st->pages.Append(pc);
    return pc;
}

static PdfElem* GetElem(ContentEditState* st, int pageNo, int idx) {
    if (pageNo <= 0 || idx < 0) {
        return nullptr;
    }
    return PdfContentElem(GetPage(st, pageNo), idx);
}

// the element under a point on the canvas
static bool HitTest(ContentEditState* st, Point pt, int* pageNoOut, int* idxOut) {
    *pageNoOut = 0;
    *idxOut = -1;
    DisplayModel* dm = st->win->AsFixed();
    if (!dm) {
        return false;
    }
    int pageNo = dm->GetPageNoByPoint(pt);
    if (pageNo <= 0) {
        return false;
    }
    PdfPageContent* pc = GetPage(st, pageNo);
    if (!pc) {
        return false;
    }
    float zoom = dm->GetZoomReal(pageNo);
    float slack = zoom > 0 ? (float)DpiScale(st->win->hwndCanvas, kHitSlackPx) / zoom : 2;
    PointF ptPage = dm->CvtFromScreen(pt, pageNo);
    int idx = PdfContentHitTest(pc, ptPage, slack);
    if (idx < 0) {
        return false;
    }
    *pageNoOut = pageNo;
    *idxOut = idx;
    return true;
}

static Rect ElemScreenRect(ContentEditState* st, int pageNo, int idx) {
    DisplayModel* dm = st->win->AsFixed();
    PdfElem* el = GetElem(st, pageNo, idx);
    if (!dm || !el) {
        return {};
    }
    Rect rc = dm->CvtToScreen(pageNo, el->bbox);
    // a hairline still gets a box that can be seen and grabbed
    if (rc.dx < 2) {
        rc.x -= 1;
        rc.dx = 2;
    }
    if (rc.dy < 2) {
        rc.y -= 1;
        rc.dy = 2;
    }
    return rc;
}

static Rect HandleRect(HWND hwnd, Rect rc, int corner) {
    int sz = DpiScale(hwnd, kHandlePx);
    int x = (corner == kCornerTL || corner == kCornerBL) ? rc.x : rc.x + rc.dx;
    int y = (corner == kCornerTL || corner == kCornerTR) ? rc.y : rc.y + rc.dy;
    return Rect(x - sz / 2, y - sz / 2, sz, sz);
}

static int CornerAt(ContentEditState* st, Point pt) {
    if (st->selIdx < 0) {
        return -1;
    }
    Rect rc = ElemScreenRect(st, st->selPage, st->selIdx);
    if (rc.IsEmpty()) {
        return -1;
    }
    int slack = DpiScale(st->win->hwndCanvas, 3);
    for (int c = kCornerTL; c <= kCornerBL; c++) {
        Rect h = HandleRect(st->win->hwndCanvas, rc, c);
        h.Inflate(slack, slack);
        if (h.Contains(pt)) {
            return c;
        }
    }
    return -1;
}

// ----- painting

static void DrawDashedRect(Gdiplus::Graphics& g, Rect rc, Gdiplus::Color col, float width, bool dashed) {
    Gdiplus::Pen pen(col, width);
    if (dashed) {
        pen.SetDashStyle(Gdiplus::DashStyleDash);
    }
    g.DrawRectangle(&pen, (float)rc.x - 1.5f, (float)rc.y - 1.5f, (float)rc.dx + 3, (float)rc.dy + 3);
}

static void PaintBitmapAt(HDC hdc, HBITMAP bmp, Rect from, Rect to) {
    if (!bmp || to.IsEmpty() || from.IsEmpty()) {
        return;
    }
    HDC mem = CreateCompatibleDC(hdc);
    HGDIOBJ old = SelectObject(mem, bmp);
    SetStretchBltMode(hdc, HALFTONE);
    StretchBlt(hdc, to.x, to.y, to.dx, to.dy, mem, 0, 0, from.dx, from.dy, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
}

// covers the element's old place while its picture is shown at the new one
static void PaintVacated(Gdiplus::Graphics& g, Rect rc) {
    Gdiplus::SolidBrush veil(Gdiplus::Color(170, 255, 255, 255));
    g.FillRectangle(&veil, rc.x, rc.y, rc.dx, rc.dy);
}

void PaintContentEditOverlay(MainWindow* win, HDC hdc) {
    ContentEditState* st = GetState(win);
    if (!st || !st->on || !win->AsFixed()) {
        return;
    }
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Color accent(255, 0x19, 0x71, 0xc2);
    Gdiplus::Color accentSoft(200, 0x19, 0x71, 0xc2);

    bool pending = st->pendingBmp && GetTickCount() - st->pendingAt < kPendingShowMs;
    if (pending) {
        PaintVacated(g, st->pendingFrom);
        PaintBitmapAt(hdc, st->pendingBmp, st->pendingFrom, st->pendingTo);
    }

    if (st->drag != EditDrag::None) {
        PaintVacated(g, st->startRc);
        PaintBitmapAt(hdc, st->dragBmp, st->startRc, st->previewRc);
        DrawDashedRect(g, st->previewRc, accent, 1.5f, false);
        return;
    }

    bool sameAsSel = st->hoverPage == st->selPage && st->hoverIdx == st->selIdx;
    if (st->hoverIdx >= 0 && !sameAsSel && !st->hwndEdit) {
        Rect rc = ElemScreenRect(st, st->hoverPage, st->hoverIdx);
        DrawDashedRect(g, rc, accentSoft, 1.0f, true);
    }
    if (st->selIdx >= 0 && !pending) {
        Rect rc = ElemScreenRect(st, st->selPage, st->selIdx);
        if (!rc.IsEmpty()) {
            DrawDashedRect(g, rc, accent, 1.5f, false);
            if (!st->hwndEdit) {
                Gdiplus::SolidBrush white(Gdiplus::Color(255, 255, 255, 255));
                Gdiplus::Pen border(accent, 1.2f);
                for (int c = kCornerTL; c <= kCornerBL; c++) {
                    Rect h = HandleRect(win->hwndCanvas, rc, c);
                    g.FillRectangle(&white, h.x, h.y, h.dx, h.dy);
                    g.DrawRectangle(&border, h.x, h.y, h.dx, h.dy);
                }
            }
        }
    }
}

// a copy of what the canvas shows inside rc, to drag around
static HBITMAP GrabCanvas(HWND hwnd, Rect rc) {
    if (rc.IsEmpty()) {
        return nullptr;
    }
    HDC hdc = GetDC(hwnd);
    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, rc.dx, rc.dy);
    HGDIOBJ old = SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, rc.dx, rc.dy, hdc, rc.x, rc.y, SRCCOPY);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(hwnd, hdc);
    return bmp;
}

// ----- mode on / off

static void UpdateChrome(MainWindow* win) {
    UpdateTopBarForWindow(win);
    ToolbarUpdateStateForWindow(win, false);
}

static void CloseTextEdit(ContentEditState* st, bool commit);

void ToggleContentEdit(MainWindow* win) {
    if (IsContentEditOn(win)) {
        ExitContentEdit(win);
        return;
    }
    if (!CanEditContent(win)) {
        return;
    }
    ExitDrawMode(win);
    ContentEditState* st = GetState(win);
    if (!st) {
        st = new ContentEditState();
        st->win = win;
        win->contentEdit = st;
    }
    st->on = true;
    SyncEngine(st);
    ClearSelection(st);
    // the text selection holds on to page text that edits throw away
    DeleteOldSelectionInfo(win, true);
    logf("content edit: on\n");
    ShowTemporaryNotification(win->hwndCanvas,
                              StrL("Editing page content: click to select, drag to move, drag a corner to resize, "
                                   "double-click text to change it. Del deletes, Ctrl+Z undoes, Esc leaves."),
                              kNotif5SecsTimeOut * 2);
    ScheduleRepaint(win, 0);
    UpdateChrome(win);
}

static void EndDrag(ContentEditState* st) {
    st->pressed = false;
    st->drag = EditDrag::None;
    FreeBitmap(&st->dragBmp);
    if (GetCapture() == st->win->hwndCanvas) {
        ReleaseCapture();
    }
}

void ExitContentEdit(MainWindow* win) {
    ContentEditState* st = GetState(win);
    if (!st || !st->on) {
        return;
    }
    CloseTextEdit(st, true);
    EndDrag(st);
    st->on = false;
    FreePages(st);
    ClearUndo(st);
    ClearSelection(st);
    FreeBitmap(&st->pendingBmp);
    logf("content edit: off\n");
    ScheduleRepaint(win, 0);
    UpdateChrome(win);
}

void DeleteContentEdit(MainWindow* win) {
    ContentEditState* st = GetState(win);
    if (!st) {
        return;
    }
    CloseTextEdit(st, false);
    EndDrag(st);
    FreePages(st);
    ClearUndo(st);
    FreeBitmap(&st->pendingBmp);
    delete st;
    win->contentEdit = nullptr;
}

// ----- making changes

static void AfterChange(ContentEditState* st, int pageNo, Str undoContent) {
    auto* u = new ContentUndo();
    u->pageNo = pageNo;
    u->content = undoContent;
    st->undo.Append(u);
    ForgetPage(st, pageNo);
    st->hoverIdx = -1;
    DeleteOldSelectionInfo(st->win, true);
    MainWindowRerender(st->win);
    ToolbarUpdateStateForWindow(st->win, false);
}

static void ShowEditFailed(ContentEditState* st, const char* why) {
    TempStr msg = str::JoinTemp(StrL("Could not change the page. "), Str(why ? why : ""));
    ShowWarningNotification(st->win->hwndCanvas, msg, kNotif5SecsTimeOut);
}

static bool TransformSelected(ContentEditState* st, PdfEditMatrix m) {
    PdfPageContent* pc = GetPage(st, st->selPage);
    if (!pc) {
        return false;
    }
    Str undo;
    if (!PdfContentTransformElem(st->engine, pc, st->selIdx, m, &undo)) {
        ShowEditFailed(st, nullptr);
        return false;
    }
    // the element keeps its index: the same ops are still there
    AfterChange(st, st->selPage, undo);
    return true;
}

static void DeleteSelected(ContentEditState* st) {
    PdfPageContent* pc = GetPage(st, st->selPage);
    if (!pc || st->selIdx < 0) {
        return;
    }
    Str undo;
    if (!PdfContentDeleteElem(st->engine, pc, st->selIdx, &undo)) {
        ShowEditFailed(st, nullptr);
        return;
    }
    int pageNo = st->selPage;
    st->selIdx = -1;
    st->selPage = 0;
    AfterChange(st, pageNo, undo);
}

static void UndoLast(ContentEditState* st) {
    SyncEngine(st);
    if (len(st->undo) == 0) {
        ShowTemporaryNotification(st->win->hwndCanvas, StrL("Nothing to undo"), kNotif5SecsTimeOut / 2);
        return;
    }
    ContentUndo* u = st->undo.Pop();
    bool ok = PdfContentRestore(st->engine, u->pageNo, u->content, nullptr);
    logf("content edit: undo on page %d: %s\n", u->pageNo, Str(ok ? "ok" : "failed"));
    ForgetPage(st, u->pageNo);
    str::Free(u->content);
    delete u;
    // element indexes on the page may have shifted
    ClearSelection(st);
    DeleteOldSelectionInfo(st->win, true);
    MainWindowRerender(st->win);
    ToolbarUpdateStateForWindow(st->win, false);
}

// re-selects whatever is now at the middle of r (page coordinates), after
// an edit that may have renumbered the page's elements
static void ReselectAt(ContentEditState* st, int pageNo, RectF r) {
    PdfPageContent* pc = GetPage(st, pageNo);
    PointF mid(r.x + r.dx / 2, r.y + r.dy / 2);
    int idx = PdfContentHitTest(pc, mid, 1);
    st->selPage = idx >= 0 ? pageNo : 0;
    st->selIdx = idx;
}

// ----- retyping text

static LRESULT CALLBACK WndProcContentTextEdit(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static void CloseTextEdit(ContentEditState* st, bool commit) {
    if (!st || !st->hwndEdit || st->editClosing) {
        return;
    }
    st->editClosing = true;
    HWND h = st->hwndEdit;
    Str text;
    if (commit) {
        text = str::DupTemp(HwndGetTextTemp(h));
    }
    // unsubclass before destroying so the WM_KILLFOCUS that comes with it
    // doesn't come back here
    SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)st->editDefProc);
    st->hwndEdit = nullptr;
    DestroyWindow(h);
    if (st->editFont) {
        DeleteObject(st->editFont);
        st->editFont = nullptr;
    }
    int pageNo = st->editPage;
    int idx = st->editIdx;
    st->editIdx = -1;
    st->editClosing = false;
    MainWindow* win = st->win;
    HwndSetFocus(win->hwndCanvas);

    PdfElem* el = commit ? GetElem(st, pageNo, idx) : nullptr;
    if (el && !str::Eq(text, el->text)) {
        RectF where = el->bbox;
        PdfPageContent* pc = GetPage(st, pageNo);
        Str undo;
        const char* err = nullptr;
        if (PdfContentSetText(st->engine, pc, idx, text, &undo, &err)) {
            AfterChange(st, pageNo, undo);
            ReselectAt(st, pageNo, where);
        } else {
            ShowEditFailed(st, err);
        }
    }
    ScheduleRepaint(win, 0);
}

static LRESULT CALLBACK WndProcContentTextEdit(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* win = FindMainWindowByHwnd(GetParent(hwnd));
    ContentEditState* st = GetState(win);
    WNDPROC def = st ? st->editDefProc : nullptr;
    if (!st || !def) {
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    switch (msg) {
        case WM_GETDLGCODE:
            return DLGC_WANTALLKEYS;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                CloseTextEdit(st, false);
                return 0;
            }
            if (wp == VK_RETURN || wp == VK_TAB) {
                CloseTextEdit(st, true);
                return 0;
            }
            break;
        case WM_KILLFOCUS:
            // clicking elsewhere keeps what was typed
            CloseTextEdit(st, true);
            return 0;
    }
    return CallWindowProcW(def, hwnd, msg, wp, lp);
}

static bool StartTextEdit(ContentEditState* st, int pageNo, int idx) {
    PdfElem* el = GetElem(st, pageNo, idx);
    DisplayModel* dm = st->win->AsFixed();
    if (!el || el->kind != PdfElemKind::Text || !dm) {
        return false;
    }
    Rect rc = ElemScreenRect(st, pageNo, idx);
    if (dm->ScrollScreenToRect(pageNo, rc)) {
        rc = ElemScreenRect(st, pageNo, idx);
    }
    HWND hwndCanvas = st->win->hwndCanvas;
    float zoom = dm->GetZoomReal(pageNo);
    int fontPx = std::max(9, (int)(el->fontSize * zoom * 0.95f));
    int pad = DpiScale(hwndCanvas, 4);
    int dx = std::max(rc.dx + DpiScale(hwndCanvas, 40), DpiScale(hwndCanvas, 160));
    int dy = std::max(rc.dy, fontPx) + pad * 2;
    int y = rc.y + rc.dy / 2 - dy / 2;
    DWORD style = WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL;
    HMODULE hmod = GetModuleHandleW(nullptr);
    HWND h = CreateWindowExW(0, WC_EDITW, L"", style, rc.x - pad, y, dx, dy, hwndCanvas, nullptr, hmod, nullptr);
    if (!h) {
        return false;
    }
    st->editFont = CreateFontW(-fontPx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                               CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    SetWindowFont(h, st->editFont, TRUE);
    SendMessageW(h, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(pad, pad));
    HwndSetText(h, el->text);
    st->editDefProc = (WNDPROC)GetWindowLongPtrW(h, GWLP_WNDPROC);
    SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)WndProcContentTextEdit);
    st->hwndEdit = h;
    st->editPage = pageNo;
    st->editIdx = idx;
    st->selPage = pageNo;
    st->selIdx = idx;
    HwndSetFocus(h);
    Edit_SetSel(h, 0, -1);
    ScheduleRepaint(st->win, 0);
    return true;
}

// ----- input

bool ContentEditOnMouseDown(MainWindow* win, int x, int y) {
    ContentEditState* st = GetState(win);
    if (!st || !st->on || !CanEditContent(win)) {
        return false;
    }
    CloseTextEdit(st, true);
    Point pt(x, y);
    int corner = CornerAt(st, pt);
    int pageNo = 0;
    int idx = -1;
    if (corner < 0 && !HitTest(st, pt, &pageNo, &idx)) {
        // an empty spot: drop the selection and let the canvas scroll
        if (st->selIdx >= 0) {
            ClearSelection(st);
            ScheduleRepaint(win, 0);
        }
        return false;
    }
    HwndSetFocus(win->hwndFrame);
    if (corner >= 0) {
        st->drag = EditDrag::None;
        st->corner = corner;
    } else {
        st->selPage = pageNo;
        st->selIdx = idx;
        st->corner = -1;
    }
    st->pressed = true;
    st->downPt = pt;
    st->curPt = pt;
    SetCapture(win->hwndCanvas);
    ScheduleRepaint(win, 0);
    return true;
}

// the screen rect a resize from st->corner to pt gives; text and pictures
// keep their proportions unless Shift is down, shapes resize freely
static Rect ResizedRect(ContentEditState* st, Point pt) {
    Rect r = st->startRc;
    int ax = (st->corner == kCornerTL || st->corner == kCornerBL) ? r.x + r.dx : r.x;
    int ay = (st->corner == kCornerTL || st->corner == kCornerTR) ? r.y + r.dy : r.y;
    float w = (float)std::abs(pt.x - ax);
    float h = (float)std::abs(pt.y - ay);
    PdfElem* el = GetElem(st, st->selPage, st->selIdx);
    bool keepRatio = el && el->kind != PdfElemKind::Path;
    if (IsShiftPressed()) {
        keepRatio = !keepRatio;
    }
    if (keepRatio && r.dx > 0 && r.dy > 0) {
        float s = std::max(w / r.dx, h / r.dy);
        w = r.dx * s;
        h = r.dy * s;
    }
    int minPx = DpiScale(st->win->hwndCanvas, 4);
    int nw = std::max(minPx, (int)(w + 0.5f));
    int nh = std::max(minPx, (int)(h + 0.5f));
    int nx = (st->corner == kCornerTL || st->corner == kCornerBL) ? ax - nw : ax;
    int ny = (st->corner == kCornerTL || st->corner == kCornerTR) ? ay - nh : ay;
    return Rect(nx, ny, nw, nh);
}

bool ContentEditOnMouseMove(MainWindow* win, int x, int y) {
    ContentEditState* st = GetState(win);
    if (!st || !st->on || !CanEditContent(win)) {
        return false;
    }
    Point pt(x, y);
    if (st->pressed) {
        st->curPt = pt;
        if (st->drag == EditDrag::None) {
            if (!IsDragDistance(st->downPt.x, x, st->downPt.y, y)) {
                return true;
            }
            st->startRc = ElemScreenRect(st, st->selPage, st->selIdx);
            if (st->startRc.IsEmpty()) {
                EndDrag(st);
                return true;
            }
            st->drag = st->corner >= 0 ? EditDrag::Resize : EditDrag::Move;
            FreeBitmap(&st->dragBmp);
            st->dragBmp = GrabCanvas(win->hwndCanvas, st->startRc);
        }
        if (st->drag == EditDrag::Move) {
            st->previewRc = st->startRc;
            st->previewRc.Offset(x - st->downPt.x, y - st->downPt.y);
        } else {
            st->previewRc = ResizedRect(st, pt);
        }
        ScheduleRepaint(win, 0);
        return true;
    }
    if (win->mouseAction != MouseAction::None) {
        return false; // scrolling the canvas
    }
    int pageNo = 0;
    int idx = -1;
    HitTest(st, pt, &pageNo, &idx);
    if (pageNo != st->hoverPage || idx != st->hoverIdx) {
        st->hoverPage = pageNo;
        st->hoverIdx = idx;
        ScheduleRepaint(win, 0);
    }
    return true;
}

// keeps the dragged picture painted until the page renders again
static void StartPending(ContentEditState* st) {
    FreeBitmap(&st->pendingBmp);
    st->pendingBmp = st->dragBmp;
    st->dragBmp = nullptr;
    st->pendingFrom = st->startRc;
    st->pendingTo = st->previewRc;
    st->pendingAt = GetTickCount();
    SetTimer(st->win->hwndCanvas, kContentEditPendingTimerID, kPendingShowMs, nullptr);
}

void ContentEditOnTimer(MainWindow* win, UINT_PTR timerId) {
    if (timerId != kContentEditPendingTimerID) {
        return;
    }
    KillTimer(win->hwndCanvas, timerId);
    ContentEditState* st = GetState(win);
    if (st) {
        FreeBitmap(&st->pendingBmp);
    }
    ScheduleRepaint(win, 0);
}

bool ContentEditOnMouseUp(MainWindow* win, int x, int y) {
    ContentEditState* st = GetState(win);
    if (!st || !st->pressed) {
        return false;
    }
    st->curPt = Point(x, y);
    EditDrag drag = st->drag;
    DisplayModel* dm = win->AsFixed();
    if (drag == EditDrag::None || !dm) {
        EndDrag(st);
        ScheduleRepaint(win, 0);
        return true;
    }
    PdfElem* el = GetElem(st, st->selPage, st->selIdx);
    PdfEditMatrix m;
    bool change = false;
    if (el && drag == EditDrag::Move) {
        PointF a = dm->CvtFromScreen(st->downPt, st->selPage);
        PointF b = dm->CvtFromScreen(st->curPt, st->selPage);
        m.e = b.x - a.x;
        m.f = b.y - a.y;
        change = m.e != 0 || m.f != 0;
    } else if (el) {
        // the box the element had on screen, mapped onto the box it was
        // dragged to, both in page coordinates (which also covers a rotated
        // view); the corner opposite the dragged one stays where it was
        RectF from = dm->CvtFromScreen(st->startRc, st->selPage);
        RectF to = dm->CvtFromScreen(st->previewRc, st->selPage);
        float sx = from.dx > 0 ? to.dx / from.dx : 1;
        float sy = from.dy > 0 ? to.dy / from.dy : 1;
        m.a = sx;
        m.d = sy;
        m.e = to.x - sx * from.x;
        m.f = to.y - sy * from.y;
        change = sx != 1 || sy != 1;
    }
    EndDrag(st);
    if (change && TransformSelected(st, m)) {
        StartPending(st);
    }
    FreeBitmap(&st->dragBmp);
    ScheduleRepaint(win, 0);
    return true;
}

bool ContentEditOnDoubleClick(MainWindow* win, int x, int y) {
    ContentEditState* st = GetState(win);
    if (!st || !st->on || !CanEditContent(win)) {
        return false;
    }
    int pageNo = 0;
    int idx = -1;
    if (!HitTest(st, Point(x, y), &pageNo, &idx)) {
        return false;
    }
    EndDrag(st);
    PdfElem* el = GetElem(st, pageNo, idx);
    if (el && el->kind == PdfElemKind::Text) {
        StartTextEdit(st, pageNo, idx);
    }
    return true;
}

bool ContentEditSetCursor(MainWindow* win, int x, int y) {
    ContentEditState* st = GetState(win);
    if (!st || !st->on || !CanEditContent(win)) {
        return false;
    }
    Point pt(x, y);
    int corner = st->drag == EditDrag::Resize ? st->corner : CornerAt(st, pt);
    if (corner >= 0) {
        bool nwse = corner == kCornerTL || corner == kCornerBR;
        SetCursorCached(nwse ? IDC_SIZENWSE : IDC_SIZENESW);
        return true;
    }
    if (st->drag == EditDrag::Move) {
        SetCursorCached(IDC_SIZEALL);
        return true;
    }
    int pageNo = 0;
    int idx = -1;
    if (HitTest(st, pt, &pageNo, &idx)) {
        SetCursorCached(IDC_SIZEALL);
        return true;
    }
    return false;
}

bool ContentEditWantsKey(MainWindow* win, WPARAM key) {
    ContentEditState* st = GetState(win);
    if (!st || !st->on || st->hwndEdit) {
        return false;
    }
    if (key == VK_ESCAPE) {
        return true;
    }
    if (IsCtrlPressed()) {
        return key == 'Z';
    }
    if (st->selIdx < 0) {
        return false;
    }
    switch (key) {
        case VK_DELETE:
        case VK_BACK:
        case VK_RETURN:
        case VK_F2:
        case VK_LEFT:
        case VK_RIGHT:
        case VK_UP:
        case VK_DOWN:
            return true;
    }
    return false;
}

bool ContentEditOnKeyDown(MainWindow* win, WPARAM key) {
    ContentEditState* st = GetState(win);
    if (!st || !st->on) {
        return false;
    }
    if (key == VK_ESCAPE) {
        if (st->drag != EditDrag::None || st->pressed) {
            EndDrag(st);
        } else if (st->selIdx >= 0) {
            ClearSelection(st);
        } else {
            ExitContentEdit(win);
            return true;
        }
        ScheduleRepaint(win, 0);
        return true;
    }
    if (!CanEditContent(win)) {
        return false;
    }
    bool ctrl = IsCtrlPressed();
    if (ctrl && key == 'Z') {
        UndoLast(st);
        return true;
    }
    if (st->selIdx < 0 || st->pressed) {
        return false;
    }
    if (key == VK_DELETE || key == VK_BACK) {
        DeleteSelected(st);
        return true;
    }
    if (key == VK_RETURN || key == VK_F2) {
        StartTextEdit(st, st->selPage, st->selIdx);
        return true;
    }
    float step = IsShiftPressed() ? 10.f : 1.f;
    float dx = 0;
    float dy = 0;
    switch (key) {
        case VK_LEFT:
            dx = -step;
            break;
        case VK_RIGHT:
            dx = step;
            break;
        case VK_UP:
            dy = -step;
            break;
        case VK_DOWN:
            dy = step;
            break;
        default:
            return false;
    }
    // a nudge is a step on the screen, so it follows the view's rotation
    DisplayModel* dm = win->AsFixed();
    PointF a = dm->CvtFromScreen(Point(0, 0), st->selPage);
    float zoom = dm->GetZoomReal(st->selPage);
    float px = zoom > 0 ? step * zoom : step;
    PointF b =
        dm->CvtFromScreen(Point(dx != 0 ? (int)(dx / step * px) : 0, dy != 0 ? (int)(dy / step * px) : 0), st->selPage);
    PdfEditMatrix m;
    m.e = b.x - a.x;
    m.f = b.y - a.y;
    TransformSelected(st, m);
    ScheduleRepaint(win, 0);
    return true;
}
