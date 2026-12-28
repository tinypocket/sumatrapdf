/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

/* How to think of display logic: physical screen of size
   viewPort.Size() is a window into (possibly much larger)
   total area (canvas) of size canvasSize.

   In DM_SINGLE_PAGE mode total area is the size of currently displayed page
   given current zoom level and rotation.
   In DM_CONTINUOUS mode canvas area consist of all pages rendered sequentially
   with a given zoom level and rotation. canvasSize.dy is the sum of heights
   of all pages plus spaces between them and canvasSize.dx is the size of
   the widest page.

   A possible configuration could look like this:

 -----------------------------------
 |                                 |
 |          -------------          |
 |          | window    |          |
 |          | i.e.      |          |
 |          | view port |          |
 |          -------------          |
 |                                 |
 |                                 |
 |    canvas                       |
 |                                 |
 |                                 |
 |                                 |
 |                                 |
 -----------------------------------

  We calculate the canvas size and position of each page we display on the
  canvas.

  Changing zoom level or rotation requires recalculation of canvas size and
  position of pages in it.

  We keep the offset of view port relative to canvas. The offset changes
  due to scrolling (with keys or using scrollbars).

  To draw we calculate which part of each page overlaps draw area, we render
  those pages to a bitmap and display those bitmaps.
*/

#include "base/Base.h"
#include "base/Win.h"
#include "base/Dpi.h"
#include "base/Pixmap.h"
#include "base/Timer.h"

#include "wingui/UIModels.h"

#include "Settings.h"
#include "DisplayMode.h"
#include "DocumentLayout.h"
#include "DocController.h"
#include "EngineBase.h"
#include "base/GuessFileType.h"
#include "EngineAll.h"
#include "MarginScan.h"
#include "DisplayModel.h"
#include "GlobalPrefs.h"
#include "SumatraPDF.h"
#include "PdfSync.h"
#include "ProgressUpdateUI.h"
#include "TextSelection.h"
#include "TextSearch.h"
#include "RenderCache.h"
#include "base/UITask.h"
#include "base/File.h"
#include "AppTools.h"
#include "WindowTab.h"
#include "MainWindow.h"

// if true, we pre-render the pages right before and after the visible pages
bool gPredictiveRender = true;

static int ColumnsFromDisplayMode(DisplayMode displayMode) {
    if (!IsSingle(displayMode)) {
        return 2;
    }
    return 1;
}

ScrollState::ScrollState(int page, double x, double y) {
    this->page = page;
    this->x = x;
    this->y = y;
}

bool ScrollState::operator==(const ScrollState& other) const {
    return page == other.page && x == other.x && y == other.y;
}

Str DisplayModel::GetFilePath() const {
    return engine->FilePath();
}

Str DisplayModel::GetDefaultFileExt() const {
    return engine->defaultExt;
}

int DisplayModel::PageCount() const {
    if (!engine) {
        return 0;
    }
    return engine->PageCount();
}

TempStr DisplayModel::GetPropertyTemp(DocProp prop) {
    return engine->GetPropertyTemp(prop);
}

void DisplayModel::GoToPage(int pageNo, bool addNavPoint) {
    GoToPage(pageNo, 0, addNavPoint);
}

DisplayMode DisplayModel::GetDisplayMode() const {
    return displayMode;
}

TocTree* DisplayModel::GetToc() {
    if (!engine) {
        return nullptr;
    }
    return engine->GetToc();
}

IPageDestination* DisplayModel::GetNamedDest(Str name) {
    return engine->GetNamedDest(name);
}

void DisplayModel::CreateThumbnail(Size size, const OnBitmapRendered* saveThumbnail) {
    cb->RenderThumbnail(this, size, saveThumbnail);
}

// page labels (optional)
bool DisplayModel::HasPageLabels() const {
    return engine->HasPageLabels();
}

TempStr DisplayModel::GetPageLabeTemp(int pageNo) const {
    return engine->GetPageLabeTemp(pageNo);
}

int DisplayModel::GetPageByLabel(Str label) const {
    return engine->GetPageByLabel(label);
}

// common shortcuts
bool DisplayModel::ValidPageNo(int pageNo) const {
    if (!engine) {
        return false;
    }
    return 1 <= pageNo && pageNo <= engine->PageCount();
}

bool DisplayModel::GoToPrevPage(bool toBottom) {
    return GoToPrevPage(toBottom ? -1 : 0);
}

DisplayModel* DisplayModel::AsFixed() {
    return this;
}

EngineBase* DisplayModel::GetEngine() const {
    return engine;
}

Kind DisplayModel::GetEngineType() const {
    if (!engine) {
        return nullptr;
    }
    return engine->kind;
}

int DisplayModel::GetRotation() const {
    return rotation;
}

Rect DisplayModel::GetViewPort() const {
    return viewPort;
}

bool DisplayModel::IsHScrollbarVisible() const {
    return viewPort.dx < totalViewPortSize.dx;
}

bool DisplayModel::IsVScrollbarVisible() const {
    return viewPort.dy < totalViewPortSize.dy;
}

bool DisplayModel::NeedHScroll() const {
    return viewPort.dx < canvasSize.dx;
}

bool DisplayModel::NeedVScroll() const {
    return viewPort.dy < canvasSize.dy;
}

bool DisplayModel::CanScrollRight() const {
    return viewPort.x + viewPort.dx < canvasSize.dx;
}

bool DisplayModel::CanScrollLeft() const {
    return viewPort.x > 0;
}

bool DisplayModel::CanScrollDown() const {
    if (viewPort.dy >= canvasSize.dy) {
        return false;
    }
    return viewPort.y + viewPort.dy < canvasSize.dy;
}

bool DisplayModel::CanScrollUp() const {
    return viewPort.y > 0;
}

Size DisplayModel::GetCanvasSize() const {
    return canvasSize;
}

void DisplayModel::SetDisplayR2L(bool r2l) {
    displayR2L = r2l;
}

bool DisplayModel::GetDisplayR2L() const {
    return displayR2L;
}

// toRight: user moved/keyed toward the right (VK_RIGHT, swipe right).
// LTR: right = next page; manga R2L: left = next page (issue #3964).
bool DisplayModel::GoToPageHorizontal(bool toRight) {
    bool goNext = toRight != displayR2L;
    if (goNext) {
        return GoToNextPage();
    }
    return GoToPrevPage();
}

void DisplayModel::RepaintDisplay() {
    cb->Repaint();
}

static bool IsDisplayModelValid(DisplayModel* dm) {
    for (MainWindow* win : gWindows) {
        for (WindowTab* tab : win->Tabs()) {
            if (tab->AsFixed() == dm) {
                return true;
            }
        }
    }
    return false;
}

static void RenderFinishedOnUIThread(PageRenderRequest* req) {
    if (!IsDisplayModelValid(req->dm)) {
        delete req;
        return;
    }
    req->dm->RenderFinished(req);
    delete req;
}

void DisplayModel::RenderFinishedAsync(PageRenderRequest* req) {
    if (req->abort) {
        return;
    }
    auto* copy = new PageRenderRequest(*req);
    auto fn = MkFunc0(RenderFinishedOnUIThread, copy);
    uitask::Post(fn, "RenderFinished");
}

void DisplayModel::RenderFinished(PageRenderRequest* req) {
    if (req->errorCode != 0) {
        PageInfo* pageInfo = GetPageInfo(req->pageNo);
        if (pageInfo) {
            pageInfo->failedToRender = true;
        }
        RepaintDisplay();
    } else if (PageVisibleNearby(req->pageNo)) {
        RepaintDisplay();
    }
    // continue chained predictive rendering: render the next predicted page
    // (RequestPredictiveRendering stops the chain if the origin page is no
    // longer visible). A failed render still continues the chain so one bad
    // page doesn't stop predicting the rest.
    if (req->nPredictiveRequests > 0) {
        cb->RequestPredictiveRendering(this, req->predictiveOriginPageNo, req->predictiveRequests,
                                       req->nPredictiveRequests);
    }
}

bool DisplayModel::InPresentation() const {
    return inPresentation;
}

void DisplayModel::GetDisplayState(FileState* fs) {
    Str fileNameA = engine->FilePath();
    SetFileStatePath(fs, fileNameA);

    fs->useDefaultState = !gGlobalPrefs->rememberStatePerDocument;

    str::ReplaceWithCopy(&fs->displayMode, DisplayModeToString(inPresentation ? presDisplayMode : GetDisplayMode()));
    ZoomToString(&fs->zoom, inPresentation ? presZoomVirtual : zoomVirtual, fs);

    ScrollState ss = GetScrollState();
    fs->pageNo = ss.page;
    fs->scrollPos = PointF();
    if (!inPresentation) {
        fs->scrollPos = PointF((float)ss.x, (float)ss.y);
    }
    fs->rotation = rotation;
    fs->displayR2L = displayR2L;
    fs->trimTop = manualTrimTop;
    fs->trimBottom = manualTrimBottom;

    str::Free(fs->decryptionKey);
    fs->decryptionKey = engine->decryptionKey.s ? str::Dup(engine->decryptionKey.s) : nullptr;
}

// how much blank page is left above and below the content when trimming, so a
// cropped page still reads as a page rather than as text butted against an edge
constexpr float kSmartMarginPadPt = 6.0f;
// the least space between pages when trimming; the Android reader has the same
constexpr int kSmartMarginGapDy = 12;

// The synchronous form, for the manual trim dialog's suggestion; layout gets
// the same result from the background scan instead.
void DisplayModel::DetectRunningHeaderFooter() const {
    if (smartHfChecked) {
        return;
    }
    smartHfChecked = true;
    ScanRunningBands(engine, &smartHfTopPt, &smartHfBottomPt);
}

int DisplayModel::PageMarginExpandedEdges(int pageNo) const {
    for (const MarginExpansion& e : marginExpanded) {
        if (e.pageNo == pageNo) {
            return e.edges;
        }
    }
    return allMarginsExpanded ? kPageEdgesAll : 0;
}

void DisplayModel::SetPageMarginExpanded(int pageNo, int edges, bool expanded) {
    int before = PageMarginExpandedEdges(pageNo);
    int now = expanded ? (before | edges) : (before & ~edges);
    int usual = allMarginsExpanded ? kPageEdgesAll : 0;
    for (int i = 0; i < len(marginExpanded); i++) {
        if (marginExpanded[i].pageNo == pageNo) {
            marginExpanded.RemoveAt(i);
            break;
        }
    }
    if (now != usual) {
        marginExpanded.Append({pageNo, now});
    }
}

void DisplayModel::SetAllMarginsExpanded(bool expanded) {
    marginExpanded.Reset();
    allMarginsExpanded = expanded;
}

// A change of the settings starts over: with every header given back by hand,
// turning "Smart header & footer" on would do nothing.
void DisplayModel::ForgetExpandedMarginsIfPrefsChanged() {
    if (layoutSmartMargins != gGlobalPrefs->smartMargins ||
        layoutSmartHeaderFooter != gGlobalPrefs->smartHeaderFooter) {
        SetAllMarginsExpanded(false);
    }
}

// the edges this page is actually showing less of than its full height
int DisplayModel::PageMarginTrimmedEdges(int pageNo) const {
    if (!gGlobalPrefs->smartMargins) {
        return 0;
    }
    RectF media = PageMediaBox(pageNo);
    RectF display = PageDisplayBox(pageNo);
    int edges = 0;
    if (display.y > media.y + 1.0f) {
        edges |= kPageEdgeTop;
    }
    if (display.y + display.dy < media.y + media.dy - 1.0f) {
        edges |= kPageEdgeBottom;
    }
    return edges;
}

// --- background smart-margin scan ------------------------------------------
// Reading every page of a long book takes seconds. A worker does it (MarginScan).
// Results land on the UI thread in one batch, the layout is redone once with
// the view held in place, and progress reaches the window through the
// controller callback. A model that went away meanwhile is recognised by its
// absence from gLiveDisplayModels; a scan made stale by a prefs change by its
// generation.
static Vec<DisplayModel*> gLiveDisplayModels;

struct SmartMarginScan {
    DisplayModel* dm = nullptr;
    int gen = 0;
    EngineBase* engine = nullptr; // held with a ref for the scan's duration
    MarginScanResult result;
};

struct SmartMarginProgress {
    DisplayModel* dm = nullptr;
    int gen = 0;
    int done = 0;
    int total = 0;
};

static bool SmartScanIsCurrent(DisplayModel* dm, int gen) {
    return gLiveDisplayModels.Contains(dm) && dm->smartScanGen == gen;
}

static void SmartMarginScanProgressUi(SmartMarginProgress* p) {
    if (SmartScanIsCurrent(p->dm, p->gen) && p->dm->cb) {
        p->dm->cb->SmartMarginScanProgress(p->dm, p->done, p->total);
    }
    delete p;
}

static void SmartMarginScanFinishedUi(SmartMarginScan* s) {
    DisplayModel* dm = s->dm;
    if (SmartScanIsCurrent(dm, s->gen)) {
        dm->smartScanRunning = false;
        dm->smartHfChecked = true;
        dm->smartHfTopPt = s->result.headerDy;
        dm->smartHfBottomPt = s->result.footerDy;
        dm->trimPages = s->result.pages;
        for (int i = 0; i < len(dm->trimPages); i++) {
            const TrimPage& t = dm->trimPages[i];
            PageInfo* pi = dm->GetPageInfo(i + 1);
            if (t.hasContent && pi && pi->contentBox.IsEmpty()) {
                RectF media = dm->PageMediaBox(i + 1);
                pi->contentBox = RectF{media.x + t.left * media.dx, media.y + t.contentTop * media.dy,
                                       (t.right - t.left) * media.dx, (t.contentBottom - t.contentTop) * media.dy};
            }
        }
        // bitmaps rendered before the crop was known are of the untrimmed
        // page and would be blitted as-is into the trimmed slots
        gRenderCache->DropRendersForDisplayModel(dm);
        dm->RelayoutKeepingPlace();
        if (dm->cb) {
            dm->cb->SmartMarginScanProgress(dm, 1, 1);
            dm->cb->Repaint();
        }
    }
    s->engine->Release();
    delete s;
}

static void PostSmartMarginProgress(SmartMarginScan* s, int done) {
    auto* p = new SmartMarginProgress();
    p->dm = s->dm;
    p->gen = s->gen;
    p->done = done;
    p->total = s->engine->PageCount();
    uitask::Post(MkFunc0<SmartMarginProgress>(SmartMarginScanProgressUi, p), "SmartMarginScanProgress");
}

static void SmartMarginScanThread(SmartMarginScan* s) {
    ScanDocumentMargins(s->engine, MkFunc1<SmartMarginScan, int>(PostSmartMarginProgress, s), s->result);
    uitask::Post(MkFunc0<SmartMarginScan>(SmartMarginScanFinishedUi, s), "SmartMarginScanFinished");
}

void DisplayModel::StartSmartMarginScan() const {
    if (smartScanRunning || !engine) {
        return;
    }
    smartScanRunning = true;
    auto* s = new SmartMarginScan();
    s->dm = const_cast<DisplayModel*>(this);
    s->gen = smartScanGen;
    s->engine = engine;
    engine->AddRef();
    RunAsync(MkFunc0<SmartMarginScan>(SmartMarginScanThread, s), "SmartMarginScan");
}

void DisplayModel::InvalidateSmartMargins(bool rescan) {
    if (rescan) {
        smartScanGen++;
        smartScanRunning = false;
        smartHfChecked = false;
        trimPages.Reset();
    }
    // tiles rendered for the old crop don't fit the new page slots: the page
    // came out scaled and clipped until a zoom change re-rendered it
    gRenderCache->DropRendersForDisplayModel(this);
}

// The manual trim is deliberately independent of "smart margins": a scanned
// book gets nothing from the automatic pass, and asking the reader to turn on a
// setting that does nothing for their document before they can use the one that
// does would be perverse.
RectF DisplayModel::ApplyManualTrim(RectF box, RectF media) const {
    if (manualTrimTop <= 0.0f && manualTrimBottom <= 0.0f) {
        return box;
    }
    float top = std::max(box.y, media.y + media.dy * manualTrimTop);
    float bottom = std::min(box.y + box.dy, media.y + media.dy * (1.0f - manualTrimBottom));
    if (bottom - top < media.dy * 0.05f) {
        return box; // a trim that would leave a sliver is a mis-set trim
    }
    box.y = top;
    box.dy = bottom - top;
    return box;
}

// The automatic detector already knows how to find a running header on a
// document it can read. Rather than open the manual dialog on nothing, open it
// on that, and let the reader adjust or clear it. A suggestion carries none of
// the risk of an automatic crop: it is shown on six pages before it applies.
bool DisplayModel::SuggestHeaderFooterTrim(float* topOut, float* bottomOut) const {
    *topOut = 0.0f;
    *bottomOut = 0.0f;
    DetectRunningHeaderFooter();
    float pageDy = PageMediaBox(1).dy;
    if (pageDy <= 0.0f) {
        return false;
    }
    // a little past the band itself, so the rule that usually sits under a
    // running header goes with it
    float pad = kSmartMarginPadPt * 2.0f;
    if (smartHfTopPt > 0.0f) {
        *topOut = std::clamp((smartHfTopPt + pad) / pageDy, 0.0f, 0.45f);
    }
    if (smartHfBottomPt > 0.0f) {
        *bottomOut = std::clamp((smartHfBottomPt + pad) / pageDy, 0.0f, 0.45f);
    }
    return *topOut > 0.0f || *bottomOut > 0.0f;
}

void DisplayModel::SetManualTrim(float top, float bottom) {
    manualTrimTop = std::clamp(top, 0.0f, 0.45f);
    manualTrimBottom = std::clamp(bottom, 0.0f, 0.45f);
}

RectF DisplayModel::PageDisplayBox(int pageNo) const {
    RectF media = PageMediaBox(pageNo);
    if (media.IsEmpty()) {
        return media;
    }
    int expanded = PageMarginExpandedEdges(pageNo);
    if (expanded == kPageEdgesAll) {
        return media; // user asked for this page's margins back
    }
    RectF box = PageTrimmedBox(pageNo, media);
    // and the edges they asked back one at a time
    float top = (expanded & kPageEdgeTop) ? media.y : box.y;
    float bottom = (expanded & kPageEdgeBottom) ? media.y + media.dy : box.y + box.dy;
    box.y = top;
    box.dy = bottom - top;
    return box;
}

RectF DisplayModel::PageTrimmedBox(int pageNo, RectF media) const {
    if (!gGlobalPrefs->smartMargins) {
        return ApplyManualTrim(media, media);
    }
    // Until the background scan lands the page is shown untrimmed: reading every
    // page of a long book inside one layout froze the window.
    if (pageNo < 1 || pageNo > len(trimPages)) {
        StartSmartMarginScan();
        return ApplyManualTrim(media, media);
    }
    // Trim vertically only. The width is what the zoom is computed from, so
    // touching it would change how large the text renders - the user asked for
    // less scrolling, not a different zoom.
    float top;
    float bottom;
    GetTrim(trimPages[pageNo - 1], pageNo - 1, PageCount(), media.dy, gGlobalPrefs->smartHeaderFooter,
            gGlobalPrefs->hideFootnotes, &top, &bottom);
    RectF box = media;
    box.y = media.y + top * media.dy;
    box.dy = (bottom - top) * media.dy;
    return ApplyManualTrim(box, media);
}

PointF DisplayModel::PageCropOffset(int pageNo, float zoom) const {
    // Not gated on smartMargins: the manual trim crops the display box too, and
    // without the matching offset the page is blitted at the wrong place -
    // content shifted down by exactly the band that was cropped. Comparing the
    // two boxes below already returns zero when nothing was cropped.
    RectF media = PageMediaBox(pageNo);
    RectF display = PageDisplayBox(pageNo);
    if (media == display) {
        return PointF();
    }
    // Let Transform place both boxes, so this stays correct under rotation:
    // what is "the top margin" in page space can be any edge on screen.
    RectF mediaDev = engine->Transform(media, pageNo, zoom, rotation);
    RectF displayDev = engine->Transform(display, pageNo, zoom, rotation);
    return PointF(displayDev.x - mediaDev.x, displayDev.y - mediaDev.y);
}

// Whether the scan knows where the pages' text is. It is the same scan as the
// smart margins', and the Android reader's Smart width goes by it as well.
bool DisplayModel::HasSmartSides() const {
    return IsSmartWidthZoom(zoomVirtual) && len(trimPages) == PageCount();
}

// The part of the page Smart Width fits to the window: without the dirt at the
// edges of a scan, and without what smart margins hide.
RectF DisplayModel::SmartWidthBox(int pageNo) const {
    RectF box = PageMediaBox(pageNo);
    const TrimPage& page = trimPages[pageNo - 1];
    bool hideHf = gGlobalPrefs->smartMargins && gGlobalPrefs->smartHeaderFooter;
    float left;
    float right;
    GetSides(page, pageNo - 1, PageCount(), hideHf, gGlobalPrefs->hideFootnotes, &left, &right);
    float top = page.hasContent ? page.contentTop : 0;
    float bottom = page.hasContent ? page.contentBottom : 1;
    return RectF(box.x + left * box.dx, box.y + top * box.dy, (right - left) * box.dx, (bottom - top) * box.dy);
}

void DisplayModel::FindSteadyWidth() {
    smartSteadyDx = 0;
    if (!HasSmartSides() || !gGlobalPrefs->smartWidthSameTextSize) {
        return;
    }
    std::vector<TrimPage> pages;
    std::vector<float> pageDx;
    for (int i = 0; i < len(trimPages); i++) {
        pages.push_back(trimPages[i]);
        pageDx.push_back(PageMediaBox(i + 1).dx);
    }
    bool hideHf = gGlobalPrefs->smartMargins && gGlobalPrefs->smartHeaderFooter;
    smartSteadyDx = GetSteadyWidth(pages, pageDx, hideHf, gGlobalPrefs->hideFootnotes);
}

SizeF DisplayModel::PageSizeAfterRotation(int pageNo, bool fitToContent) const {
    PageInfo* pageInfo = GetPageInfo(pageNo);
    ReportIf(!pageInfo);

    if (fitToContent && HasSmartSides()) {
        SizeF size = engine->Transform(SmartWidthBox(pageNo), pageNo, 1.0, rotation).Size();
        if (rotation % 180 == 0) {
            size.dx = std::max(size.dx, smartSteadyDx);
        }
        return size;
    }
    if (fitToContent && pageInfo->contentBox.IsEmpty()) {
        pageInfo->contentBox = engine->PageContentBox(pageNo);
        if (pageInfo->contentBox.IsEmpty()) {
            return PageSizeAfterRotation(pageNo);
        }
    }

    // Deliberately the MEDIA box, not the display box: this size is what the
    // zoom is calculated from (CalcZoomReal). Feeding it the trimmed height
    // made fit-page solve for a much shorter page and roughly double the zoom,
    // which blew the page out past the viewport width. Smart margins changes
    // how much space a page occupies, never how large it renders.
    RectF pageBox = PageMediaBox(pageNo);
    RectF box = fitToContent ? pageInfo->contentBox : pageBox;
    return engine->Transform(box, pageNo, 1.0, rotation).Size();
}

/* given 'columns' and an absolute 'pageNo', return the number of the first
   page in a row to which a 'pageNo' belongs e.g. if 'columns' is 2 and we
   have 5 pages in 3 rows (depending on showCover):

   Pages   Result           Pages   Result           Pages   Result (R2L)
   (1,2)   1                  (1)   1                (2,1)   1
   (3,4)   3                (2,3)   2                (4,3)   3
   (5)     5                (4,5)   4                  (5)   5
 */
static int FirstPageInARowNo(int pageNo, int columns, bool showCover) {
    if (showCover && columns > 1) {
        pageNo++;
    }
    int firstPageNo = pageNo - ((pageNo - 1) % columns);
    if (showCover && columns > 1 && firstPageNo > 1) {
        firstPageNo--;
    }
    return firstPageNo;
}

static int LastPageInARowNo(int pageNo, int columns, bool showCover, int pageCount) {
    int lastPageNo = FirstPageInARowNo(pageNo, columns, showCover) + columns - 1;
    if (showCover && pageNo < columns) {
        lastPageNo--;
    }
    return std::min(lastPageNo, pageCount);
}

// Stable-view nav point tracking: remember views the user dwelled on so
// that Back / Forward have history entries for plain scrolling and page
// turns, without turning every intermediate scroll position into a fake
// history entry. A view becomes a candidate once it is reached; it is
// committed into navHistory by the next view-changing operation, but only
// if the user stayed on it for long enough.
static constexpr DWORD64 kStableNavPointDelayMs = 1500;

static bool IsValidNavScrollState(const ScrollState& ss) {
    return ss.page > 0;
}

// two views count as "the same" when they show the same page within about
// half a viewport of each other, so small scroll adjustments don't create
// distinct history entries
static bool IsMeaningfullyDifferentNavScrollState(DisplayModel* dm, const ScrollState& a, const ScrollState& b) {
    if (!IsValidNavScrollState(a) || !IsValidNavScrollState(b)) {
        return true;
    }
    if (a.page != b.page) {
        return true;
    }
    Rect viewPort = dm->GetViewPort();
    double minDx = std::max(32.0, viewPort.dx * 0.50);
    double minDy = std::max(32.0, viewPort.dy * 0.50);
    return fabs(a.x - b.x) > minDx || fabs(a.y - b.y) > minDy;
}

// called right before an explicit view change with the current (pre-change)
// scroll state. Returns true if that view should be committed to navHistory
// (i.e. the caller should AddNavPoint()).
static bool ShouldCommitStableNavPointBeforeViewChange(DisplayModel* dm, const ScrollState& curr) {
    auto& nav = dm->stableNavPoint;
    if (nav.suppress || !IsValidNavScrollState(curr)) {
        return false;
    }

    DWORD64 now = GetTickCount64();

    // first explicit user movement: remember the initial view so that Back
    // can return to it. AddNavPoint() de-duplicates exact repeats.
    if (!nav.hasPending) {
        nav.pending = curr;
        nav.pendingTick = now;
        nav.hasPending = true;
        nav.lastCommitted = curr;
        nav.hasLastCommitted = true;
        return true;
    }

    // the visible view changed since the last candidate was recorded; start
    // the stability window again instead of committing an intermediate view
    if (IsMeaningfullyDifferentNavScrollState(dm, curr, nav.pending)) {
        nav.pending = curr;
        nav.pendingTick = now;
        return false;
    }

    if (now - nav.pendingTick < kStableNavPointDelayMs) {
        return false;
    }

    if (nav.hasLastCommitted && !IsMeaningfullyDifferentNavScrollState(dm, curr, nav.lastCommitted)) {
        return false;
    }

    nav.lastCommitted = curr;
    nav.hasLastCommitted = true;
    return true;
}

// called after a view change completed; the new view becomes the candidate
// for the next stable nav point
static void RememberStableNavPointCandidateAfterViewChange(DisplayModel* dm, const ScrollState& curr) {
    auto& nav = dm->stableNavPoint;
    if (nav.suppress || !IsValidNavScrollState(curr)) {
        return;
    }
    nav.pending = curr;
    nav.pendingTick = GetTickCount64();
    nav.hasPending = true;
}

// must call SetInitialViewSettings() after creation
DisplayModel::DisplayModel(EngineBase* engine, DocControllerCallback* cb) : DocController(cb) {
    this->engine = engine;
    ReportIf(!engine || engine->PageCount() <= 0);
    engineType = engine->kind;
    gLiveDisplayModels.Append(this);

    SetUiDpi(96);

    textSelection = new TextSelection(engine);
    textSearch = new TextSearch(engine);
}

// WindowMargin and PageSpacing are screen-space sizes written by the user at
// 100% scaling, so they have to be scaled to the dpi of the window showing the
// document. Called again from the WM_DPICHANGED path so moving the window to a
// monitor with different scaling re-scales them (the caller relayouts).
void DisplayModel::SetUiDpi(int dpi) {
    if (dpi <= 0) {
        dpi = 96;
    }
    uiDpi = dpi;
    WindowMargin m;
    Size sp;
    if (!engine->IsImageCollection()) {
        m = gGlobalPrefs->fixedPageUI.windowMargin;
        sp = gGlobalPrefs->fixedPageUI.pageSpacing;
    } else {
        m = gGlobalPrefs->comicBookUI.windowMargin;
        sp = gGlobalPrefs->comicBookUI.pageSpacing;
    }
    auto scale = [dpi](int n) -> int { return MulDiv(n, dpi, 96); };
    windowMargin = {scale(m.top), scale(m.right), scale(m.bottom), scale(m.left)};
    pageSpacing = {scale(sp.dx), scale(sp.dy)};
#ifdef DRAW_PAGE_SHADOWS
    windowMargin.top += scale(3);
    windowMargin.bottom += scale(5);
    windowMargin.right += scale(3);
    windowMargin.left += scale(1);
    pageSpacing.dx += scale(4);
    pageSpacing.dy += scale(4);
#endif
}

DisplayModel::~DisplayModel() {
    logf("~DisplayModel: 0x%p\n", this);
    gLiveDisplayModels.Remove(this);
    pauseRendering = true;
    if (cb) {
        cb->CleanUp(this);
    }

    delete pdfSync;
    delete textSearch;
    delete textSelection;
    SafeEngineRelease(&engine);
    free(pagesInfo);
}

RectF DisplayModel::PageMediaBox(int pageNo) const {
    PageInfo* pi = GetPageInfo(pageNo);
    if (!pi) return RectF();
    if (pi->state == PageInfoState::Known) {
        return pi->_mediaBox;
    }
    if (pi->state == PageInfoState::Error) {
        return RectF();
    }
    pi->_mediaBox = engine->PageMediabox(pageNo);
    if (pi->_mediaBox.IsEmpty()) {
        float fileDPI = engine->GetFileDPI();
        if (0 == GetMeasurementSystem()) {
            pi->_mediaBox = RectF(0, 0, (float)(21.0 / 2.54 * fileDPI), (float)(29.7 / 2.54 * fileDPI));
        } else {
            pi->_mediaBox = RectF(0, 0, (float)(8.5 * fileDPI), 11 * fileDPI);
        }
        pi->state = PageInfoState::Error;
    } else {
        pi->state = PageInfoState::Known;
    }
    return pi->_mediaBox;
}

PageInfo* DisplayModel::GetPageInfo(int pageNo) const {
    if (!ValidPageNo(pageNo)) {
        return nullptr;
    }
    ReportIf(!pagesInfo);
    PageInfo* pi = &(pagesInfo[pageNo - 1]);
    return pi;
}

static DocumentLayoutMargin ToDocumentLayoutMargin(WindowMargin margin) {
    return {margin.top, margin.right, margin.bottom, margin.left};
}

static void CopyDocumentLayoutToPageInfo(const DisplayModel* dm, const DocumentLayout& layout) {
    for (int pageNo = 1; pageNo <= dm->PageCount(); pageNo++) {
        PageInfo* pageInfo = dm->GetPageInfo(pageNo);
        const DocumentLayoutPage* page = layout.GetPage(pageNo);
        if (!pageInfo || !page) {
            continue;
        }
        pageInfo->pos = page->pos;
        pageInfo->visibleRatio = page->visibleRatio;
        pageInfo->pageOnScreen = page->pageOnScreen;
        pageInfo->zoomReal = page->zoomReal;
        pageInfo->isShown = page->isShown;
    }
}

// Call this before the first Relayout
void DisplayModel::SetInitialViewSettings(DisplayMode newDisplayMode, int newStartPage, Size viewPort, int screenDPI) {
    totalViewPortSize = viewPort;
    if (screenDPI <= 0) {
        // a non-positive DPI (e.g. from bogus CustomScreenDPI in settings)
        // would make dpiFactor and therefore zoomReal negative
        screenDPI = 96;
    }
    dpiFactor = 1.0f * (float)screenDPI / engine->GetFileDPI();
    if (ValidPageNo(newStartPage)) {
        startPage = newStartPage;
    }

    displayMode = newDisplayMode;
    presDisplayMode = newDisplayMode;
    PageLayout layout = engine->preferredLayout;
    if (DisplayMode::Automatic == displayMode) {
        switch (layout.type) {
            case PageLayout::Type::Single:
                displayMode = DisplayMode::Continuous;
                if (layout.nonContinuous) {
                    displayMode = DisplayMode::SinglePage;
                }
                break;
            case PageLayout::Type::Facing:
                displayMode = DisplayMode::ContinuousFacing;
                if (layout.nonContinuous) {
                    displayMode = DisplayMode::Facing;
                }
                break;
            case PageLayout::Type::Book:
                displayMode = DisplayMode::ContinuousBookView;
                if (layout.nonContinuous) {
                    displayMode = DisplayMode::BookView;
                }
                break;
        }
    }
    displayR2L = layout.r2l;
    BuildPagesInfo();
}

void DisplayModel::BuildPagesInfo() {
    ReportIf(pagesInfo);
    int pageCount = PageCount();
    pagesInfo = AllocArray<PageInfo>(pageCount);
    // +1 so we can index by pageNo (1-based)
    auto timeStart = TimeGet();
    defer {
        auto dur = TimeSinceInMs(timeStart);
        logf("DisplayModel::BuildPagesInfo took %.2f ms\n", dur);
    };

    int columns = ColumnsFromDisplayMode(displayMode);
    int newStartPage = startPage;
    if (IsBookView(displayMode) && newStartPage == 1 && columns > 1) {
        newStartPage--;
    }

    bool isCont = IsContinuous(displayMode);
    for (int pageNo = 1; pageNo <= pageCount; pageNo++) {
        PageInfo* pageInfo = &pagesInfo[pageNo - 1];
        pageInfo->visibleRatio = 0.0;
        bool isShown = isCont || (newStartPage <= pageNo && pageNo < newStartPage + columns);
        pagesInfo[pageNo - 1].isShown = isShown;
    }

    if (isCont) {
        // in continuous mode, we need page sizes for all pages upfront for layout
        for (int pageNo = 1; pageNo <= pageCount; pageNo++) {
            GetPageInfo(pageNo); // triggers lazy load of page mediabox
        }
    }
    // in non-continuous mode, GetPageInfo() will lazily load page sizes on demand
}

// TODO: a better name e.g. ShouldShow() to better distinguish between
// before-layout info and after-layout visibility checks
bool DisplayModel::PageShown(int pageNo) const {
    if (!ValidPageNo(pageNo) || !pagesInfo) {
        return false;
    }
    return pagesInfo[pageNo - 1].isShown;
}

bool DisplayModel::PageVisible(int pageNo) const {
    PageInfo* pageInfo = GetPageInfo(pageNo);
    if (!pageInfo) {
        return false;
    }
    return pageInfo->visibleRatio > 0.0;
}

/* Return true if a page is visible or a page in a row below or above is visible */
bool DisplayModel::PageVisibleNearby(int pageNo) const {
    DisplayMode mode = GetDisplayMode();
    int columns = ColumnsFromDisplayMode(mode);

    pageNo = FirstPageInARowNo(pageNo, columns, IsBookView(mode));
    for (int i = pageNo - columns; i < pageNo + (2 * columns); i++) {
        if (ValidPageNo(i) && PageVisible(i)) {
            return true;
        }
    }
    return false;
}

/* Return true if the first page is fully visible and alone on a line in
   show cover mode (i.e. it's not possible to flip to a previous page) */
bool DisplayModel::FirstBookPageVisible() const {
    if (!IsBookView(GetDisplayMode())) {
        return false;
    }
    if (CurrentPageNo() != 1) {
        return false;
    }
    return true;
}

/* Return true if the last page is fully visible and alone on a line in
   facing or show cover mode (i.e. it's not possible to flip to a next page) */
bool DisplayModel::LastBookPageVisible() const {
    int count = PageCount();
    DisplayMode mode = GetDisplayMode();
    if (IsSingle(mode)) {
        return false;
    }
    if (CurrentPageNo() == count) {
        return true;
    }
    if (GetPageInfo(count)->visibleRatio < 1.0) {
        return false;
    }
    if (FirstPageInARowNo(count, ColumnsFromDisplayMode(mode), IsBookView(mode)) < count) {
        return false;
    }
    return true;
}

/* Given a zoom level that can include a "virtual" zoom levels like kZoomFitWidth,
   kZoomFitPage or kZoomFitContent, calculate an absolute zoom level */
float DisplayModel::ZoomRealFromVirtualForPage(float zoomVirtual, int pageNo) const {
    if (kZoomFitByOrientation == zoomVirtual) {
        // pick fit width for a landscape viewport, fit page for portrait, so the
        // most readable zoom is used as the window/screen is rotated (issue #702).
        // Recomputed on every relayout, so it tracks resizes automatically.
        zoomVirtual = (viewPort.dx > viewPort.dy) ? kZoomFitWidth : kZoomFitPage;
    }
    bool isShrinkToFit = (kZoomShrinkToFit == zoomVirtual);
    if (isShrinkToFit) {
        zoomVirtual = kZoomFitPage;
    }
    if (zoomVirtual != kZoomFitWidth && zoomVirtual != kZoomFitHeight && zoomVirtual != kZoomFitPage &&
        zoomVirtual != kZoomFitContent && !IsSmartWidthZoom(zoomVirtual)) {
        return zoomVirtual * 0.01f * dpiFactor;
    }

    SizeF row;
    int columns = ColumnsFromDisplayMode(GetDisplayMode());

    bool fitToContent = kZoomFitContent == zoomVirtual || IsSmartWidthZoom(zoomVirtual);
    if (fitToContent && columns > 1) {
        // Fit the content of all the pages in the same row into the visible area
        // (i.e. don't crop inner margins but just the left-most, right-most, etc.)
        int first = FirstPageInARowNo(pageNo, columns, IsBookView(GetDisplayMode()));
        int last = LastPageInARowNo(pageNo, columns, IsBookView(GetDisplayMode()), PageCount());
        RectF box;
        for (int i = first; i <= last; i++) {
            PageInfo* pageInfo = GetPageInfo(i);
            if (pageInfo->contentBox.IsEmpty()) {
                pageInfo->contentBox = engine->PageContentBox(i);
            }

            RectF mbox = PageMediaBox(i);
            RectF pageBox = engine->Transform(mbox, i, 1.0, rotation);
            RectF contentBox =
                engine->Transform(HasSmartSides() ? SmartWidthBox(i) : pageInfo->contentBox, i, 1.0, rotation);
            if (contentBox.IsEmpty()) {
                contentBox = pageBox;
            }

            contentBox.x += row.dx;
            box = box.Union(contentBox);
            row.dx += pageBox.dx + (float)pageSpacing.dx;
        }
        row = box.Size();
    } else {
        row = PageSizeAfterRotation(pageNo, fitToContent);
        row.dx *= (float)columns;
        row.dx += (float)((double)pageSpacing.dx * (double)(columns - 1));
    }

    if (RectF(PointF(), row).IsEmpty()) {
        return 0;
    }

    int areaForPagesDx = viewPort.dx - windowMargin.left - windowMargin.right;
    int areaForPagesDy = viewPort.dy - windowMargin.top - windowMargin.bottom;
    if (zoomVirtual == kZoomSmartWidthMargin) {
        areaForPagesDx -= 2 * MulDiv(24, uiDpi, 96);
    }
    if (areaForPagesDx <= 0 || areaForPagesDy <= 0) {
        return 0;
    }

    float zoomX = (float)areaForPagesDx / row.dx;
    float zoomY = (float)areaForPagesDy / row.dy;
    float zoom;
    // NOLINTNEXTLINE(bugprone-branch-clone): distinct fit modes that happen to pick the same axis
    if (kZoomFitWidth == zoomVirtual || IsSmartWidthZoom(zoomVirtual)) {
        zoom = zoomX;
    } else if (kZoomFitHeight == zoomVirtual) { // NOLINT(bugprone-branch-clone)
        zoom = zoomY;                           // issue #1714
    } else if (zoomX < zoomY) {
        zoom = zoomX; // Fit Page / Fit Content: fit both axes
    } else {
        zoom = zoomY;
    }
    if (isShrinkToFit) {
        float maxZoom = 1.0f * dpiFactor;
        zoom = std::min(zoom, maxZoom);
    }
    return zoom;
}

int DisplayModel::FirstVisiblePageNo() const {
    ReportIf(!pagesInfo);
    if (!pagesInfo) {
        return kInvalidPageNo;
    }

    for (int pageNo = 1; pageNo <= PageCount(); ++pageNo) {
        PageInfo* pageInfo = GetPageInfo(pageNo);
        if (pageInfo->visibleRatio > 0.0) {
            return pageNo;
        }
    }

    /* If no pages are visible */
    return kInvalidPageNo;
}

// we consider the most visible page the current one
// (in continuous layout, there's no better criteria)
int DisplayModel::CurrentPageNo() const {
    if (!IsContinuous(GetDisplayMode())) {
        return startPage;
    }

    ReportIf(!pagesInfo);
    if (!pagesInfo) {
        return kInvalidPageNo;
    }
    // determine the most visible page
    int mostVisiblePage = kInvalidPageNo;
    float ratio = 0;

    for (int pageNo = 1; pageNo <= PageCount(); pageNo++) {
        PageInfo* pageInfo = GetPageInfo(pageNo);
        if (pageInfo->visibleRatio > ratio) {
            mostVisiblePage = pageNo;
            ratio = pageInfo->visibleRatio;
        }
    }

    /* if no page is visible, default to either the first or the last one */
    if (kInvalidPageNo == mostVisiblePage) {
        PageInfo* pageInfo = GetPageInfo(1);
        if (pageInfo && viewPort.y > pageInfo->pos.y + pageInfo->pos.dy) {
            mostVisiblePage = PageCount();
        } else {
            mostVisiblePage = 1;
        }
    }

    return mostVisiblePage;
}

void DisplayModel::CalcZoomReal(float newZoomVirtual) {
    ReportIf(!IsValidZoom(newZoomVirtual));
    zoomVirtual = newZoomVirtual;
    int nPages = PageCount();
    // more than this is of no use on almost empty pages
    constexpr float kMaxContentZoom = 8.0f;
    if (IsSmartWidthZoom(newZoomVirtual) && len(trimPages) != nPages) {
        StartSmartMarginScan();
    }
    FindSteadyWidth();
    if (HasSmartSides() && IsSingle(GetDisplayMode())) {
        // every page has its own zoom, whichever is in view, so that the text
        // doesn't change size while reading
        zoomReal = (float)HUGE_VAL;
        for (int pageNo = 1; pageNo <= nPages; pageNo++) {
            PageInfo* pi = GetPageInfo(pageNo);
            pi->zoomReal = std::min(ZoomRealFromVirtualForPage(newZoomVirtual, pageNo), kMaxContentZoom);
            if (pi->isShown) {
                zoomReal = std::min(zoomReal, pi->zoomReal);
            }
        }
        if (zoomReal == (float)HUGE_VAL) {
            zoomReal = GetPageInfo(1)->zoomReal;
        }
    } else if ((kZoomFitWidth == newZoomVirtual) || (kZoomFitHeight == newZoomVirtual) ||
               (kZoomFitPage == newZoomVirtual) || (kZoomShrinkToFit == newZoomVirtual) ||
               (kZoomFitByOrientation == newZoomVirtual)) {
        /* we want the same zoom for all pages, so use the smallest zoom
           across the pages so that the largest page fits. In most documents
           all pages are the same size anyway */
        float minZoom = (float)HUGE_VAL;
        for (int pageNo = 1; pageNo <= nPages; pageNo++) {
            PageInfo* pi = GetPageInfo(pageNo);
            if (pi->isShown) {
                float zoom = ZoomRealFromVirtualForPage(newZoomVirtual, pageNo);
                ReportDebugIf(zoom < 0.01f);
                pi->zoomReal = zoom;
                minZoom = std::min(minZoom, zoom);
            }
        }
        ReportIf(minZoom == (float)HUGE_VAL);
        zoomReal = minZoom;
    } else if (kZoomFitContent == newZoomVirtual || IsSmartWidthZoom(newZoomVirtual)) {
        int currentPage = CurrentPageNo();
        float newZoom = ZoomRealFromVirtualForPage(newZoomVirtual, currentPage);
        if (IsSmartWidthZoom(newZoomVirtual)) {
            // Smart Width looks at nearby pages and uses the widest inked area.
            // That keeps ordinary page turns from changing scale because one
            // page happens to have a slightly different crop or margin.
            int firstPage = std::max(1, currentPage - 2);
            int lastPage = std::min(nPages, currentPage + 2);
            for (int pageNo = firstPage; pageNo <= lastPage; pageNo++) {
                float pageZoom = ZoomRealFromVirtualForPage(newZoomVirtual, pageNo);
                if (pageZoom > 0) {
                    newZoom = std::min(newZoom, pageZoom);
                }
            }
        }
        newZoom = std::min(newZoom, kMaxContentZoom);
        if (IsSmartWidthZoom(newZoomVirtual)) {
            zoomReal = newZoom;
        } else {
            // don't zoom in by just a few pixels (throwing away a prerendered page)
            if (newZoom < zoomReal || zoomReal / newZoom < 0.95 ||
                zoomReal < ZoomRealFromVirtualForPage(kZoomFitPage, currentPage)) {
                zoomReal = newZoom;
            }
        }
        ReportIf(zoomReal < 0.01f);
        for (int pageNo = 1; pageNo <= nPages; pageNo++) {
            PageInfo* pageInfo = GetPageInfo(pageNo);
            pageInfo->zoomReal = zoomReal;
        }
    } else {
        zoomReal = zoomVirtual * 0.01f * dpiFactor;
        ReportIf(zoomReal < 0.01f);
        for (int pageNo = 1; pageNo <= nPages; pageNo++) {
            PageInfo* pageInfo = GetPageInfo(pageNo);
            pageInfo->zoomReal = zoomReal;
        }
    }
}

float DisplayModel::GetZoomReal(int pageNo) const {
    DisplayMode mode = GetDisplayMode();
    if (IsContinuous(mode)) {
        PageInfo* pageInfo = GetPageInfo(pageNo);
        return pageInfo->zoomReal;
    }
    if (IsSingle(mode)) {
        return HasSmartSides() ? GetPageInfo(pageNo)->zoomReal : ZoomRealFromVirtualForPage(zoomVirtual, pageNo);
    }
    pageNo = FirstPageInARowNo(pageNo, ColumnsFromDisplayMode(mode), IsBookView(mode));
    if (pageNo == PageCount() || pageNo == 1 && IsBookView(mode)) {
        return ZoomRealFromVirtualForPage(zoomVirtual, pageNo);
    }
    float zoomCurr = ZoomRealFromVirtualForPage(zoomVirtual, pageNo);
    float zoomNext = ZoomRealFromVirtualForPage(zoomVirtual, pageNo + 1);
    return std::min(zoomCurr, zoomNext);
}

/* Given zoom and rotation, calculate the position of each page on a
   large sheet that is continuous view. Needs to be recalculated when:
     * zoom changes
     * rotation changes
     * switching between display modes
     * navigating to another page in non-continuous mode */
void DisplayModel::Relayout(float newZoomVirtual, int newRotation) {
    ReportIf(!pagesInfo);
    if (!pagesInfo) {
        return;
    }

    rotation = NormalizeRotation(newRotation);
    ForgetExpandedMarginsIfPrefsChanged();
    layoutSmartMargins = gGlobalPrefs->smartMargins;
    layoutSmartHeaderFooter = gGlobalPrefs->smartHeaderFooter;
    layoutHideFootnotes = gGlobalPrefs->hideFootnotes;
    layoutSameTextSize = gGlobalPrefs->smartWidthSameTextSize;

    bool needHScroll = false;
    bool needVScroll = false;
    viewPort = Rect(viewPort.TL(), totalViewPortSize);
    bool hideScrollbars = ScrollbarsAreHidden();
    bool useOverlayScrollbar = ScrollbarsUseOverlay();

    DocumentLayout layout;
    for (;;) {
        float currZoomReal = zoomReal;
        CalcZoomReal(newZoomVirtual);

        int newViewPortOffsetX = 0;
        if (0 != currZoomReal && kInvalidZoom != currZoomReal) {
            newViewPortOffsetX = (int)((float)viewPort.x * zoomReal / currZoomReal);
        }
        viewPort.x = newViewPortOffsetX;

        layout.Reset(PageCount());
        for (int pageNo = 1; pageNo <= PageCount(); pageNo++) {
            DocumentLayoutPage* layoutPage = layout.GetPage(pageNo);
            if (!layoutPage || !PageShown(pageNo)) {
                continue;
            }
            // the trimmed box, so the blank band is not laid out at all
            layoutPage->mediaBox = PageDisplayBox(pageNo);
            layoutPage->zoomReal = GetZoomReal(pageNo);
            if (HasSmartSides()) {
                float zoom = layoutPage->zoomReal;
                RectF page = engine->Transform(layoutPage->mediaBox, pageNo, zoom, rotation);
                RectF text = engine->Transform(SmartWidthBox(pageNo), pageNo, zoom, rotation);
                layoutPage->shiftX = (int)roundf((page.x + page.dx / 2) - (text.x + text.dx / 2));
            }
        }

        DocumentLayoutParams params;
        params.displayMode = displayMode;
        params.startPage = startPage;
        params.viewPortSize = viewPort.Size();
        params.viewPortOffset = viewPort.TL();
        params.zoomVirtual = zoomVirtual;
        params.dpiFactor = dpiFactor;
        params.rotation = rotation;
        params.displayR2L = displayR2L;
        params.usePageZooms = true;
        params.windowMargin = ToDocumentLayoutMargin(windowMargin);
        params.pageSpacing = pageSpacing;
        if (gGlobalPrefs->smartMargins) {
            // room for the dots that open a trimmed gap (see MarginGap in Canvas.cpp)
            params.pageSpacing.dy = std::max(pageSpacing.dy, MulDiv(kSmartMarginGapDy, uiDpi, 96));
        }
        params.paddingAfterLastPage = gGlobalPrefs->paddingAfterLastPage;
        layout.Relayout(params);

        if (!hideScrollbars && !useOverlayScrollbar && !needVScroll && layout.canvasSize.dy > layout.viewPort.dy) {
            needVScroll = true;
            viewPort = layout.viewPort;
            viewPort.dx -= DpiGetSystemMetrics(SM_CXVSCROLL, uiDpi);
            continue;
        }
        if (!hideScrollbars && !useOverlayScrollbar && !needHScroll && layout.canvasSize.dx > layout.viewPort.dx) {
            needHScroll = true;
            viewPort = layout.viewPort;
            viewPort.dy -= DpiGetSystemMetrics(SM_CYHSCROLL, uiDpi);
            continue;
        }
        break;
    }

    viewPort = layout.viewPort;
    canvasSize = layout.canvasSize;
    zoomReal = layout.zoomReal;
    CopyDocumentLayoutToPageInfo(this, layout);
    for (int pageNo = 1; pageNo <= PageCount(); pageNo++) {
        DocumentLayoutPage* page = layout.GetPage(pageNo);
        PageInfo* pi = GetPageInfo(pageNo);
        if (page && pi) {
            pi->layoutBox = page->mediaBox;
        }
    }
}

void DisplayModel::ChangeStartPage(int newStartPage) {
    ReportIf(!ValidPageNo(newStartPage));
    ReportIf(IsContinuous(GetDisplayMode()));

    int columns = ColumnsFromDisplayMode(GetDisplayMode());
    startPage = newStartPage;
    if (IsBookView(GetDisplayMode()) && newStartPage == 1 && columns > 1) {
        newStartPage--;
    }
    for (int pageNo = 1; pageNo <= PageCount(); pageNo++) {
        bool isShown = IsContinuous(GetDisplayMode()) || (pageNo >= newStartPage && pageNo < newStartPage + columns);
        pagesInfo[pageNo - 1].isShown = isShown;
        PageInfo* pageInfo = GetPageInfo(pageNo);
        pageInfo->visibleRatio = 0.0;
    }
    Relayout(zoomVirtual, rotation);
}

/* Given positions of each page in a large sheet that is continuous view and
   coordinates of a current view into that large sheet, calculate which
   parts of each page is visible on the screen.
   Needs to be recalucated after scrolling the view. */
void DisplayModel::RecalcVisibleParts() const {
    ReportIf(!pagesInfo);
    if (!pagesInfo) {
        return;
    }

    DocumentLayout layout;
    layout.Reset(PageCount());
    layout.viewPort = viewPort;
    for (int pageNo = 1; pageNo <= PageCount(); ++pageNo) {
        DocumentLayoutPage* layoutPage = layout.GetPage(pageNo);
        PageInfo* pageInfo = GetPageInfo(pageNo);
        if (!layoutPage || !pageInfo) {
            continue;
        }
        layoutPage->pos = pageInfo->pos;
        layoutPage->isShown = pageInfo->isShown;
        layoutPage->zoomReal = pageInfo->zoomReal;
    }
    layout.RecalcVisibleParts();
    CopyDocumentLayoutToPageInfo(this, layout);
}

int DisplayModel::GetPageNoByPoint(Point pt) const {
    // no reasonable answer possible, if zoom hasn't been set yet
    if (zoomReal <= 0) {
        return -1;
    }

    for (int pageNo = 1; pageNo <= PageCount(); ++pageNo) {
        if (!pagesInfo[pageNo - 1].isShown) {
            continue;
        }
        PageInfo* pageInfo = GetPageInfo(pageNo);

        if (pageInfo->pageOnScreen.Contains(pt)) {
            return pageNo;
        }
    }

    return -1;
}

int DisplayModel::GetPageNextToPoint(Point pt) const {
    if (zoomReal <= 0) {
        return startPage;
    }

    unsigned int maxDist = UINT_MAX;
    int closest = startPage;

    for (int pageNo = 1; pageNo <= PageCount(); ++pageNo) {
        if (!pagesInfo[pageNo - 1].isShown) {
            continue;
        }
        PageInfo* pageInfo = GetPageInfo(pageNo);

        if (pageInfo->pageOnScreen.Contains(pt)) {
            return pageNo;
        }

        Rect r = pageInfo->pageOnScreen;
        unsigned int dist = distSq(pt.x - r.x - (r.dx / 2), pt.y - r.y - (r.dy / 2));
        if (dist < maxDist) {
            closest = pageNo;
            maxDist = dist;
        }
    }

    return closest;
}

// TODO: try to track down why sometimes zoom on a page is 0
// like https://github.com/sumatrapdfreader/sumatrapdf/issues/2014
static float getZoomSafe(DisplayModel* dm, int pageNo, const PageInfo* pageInfo) {
    float zoom = pageInfo->zoomReal;
    if (zoom > 0) {
        return zoom;
    }
    Str name = dm->GetFilePath();
    logf(
        "getZoomSafe: invalid zoom in doc: %s\npageNo: %d\npageInfo->zoomReal\n%.2f\ndm->zoomReal: %.2f\n"
        "dm->zoomVirtual: %.2f\n",
        name, pageNo, zoom, pageInfo->zoomReal, dm->zoomReal, dm->zoomVirtual);
    ReportDebugIf(true);

    if (dm->zoomReal > 0) {
        return dm->zoomReal;
    }

    if (dm->zoomVirtual > 0) {
        return dm->zoomVirtual;
    }
    // hail mary, return 100%
    return 1.f;
}

Point DisplayModel::CvtToScreen(int pageNo, PointF pt) {
    PageInfo* pageInfo = GetPageInfo(pageNo);
    if (!pageInfo) {
        Str isValid = ValidPageNo(pageNo) ? "yes" : "no";
        logf("DisplayModel::CvtToScreen: GetPageInfo(%d) failed, is valid page: %s\n", pageNo, isValid);
        ReportIf(!pageInfo);
        return Point();
    }

    float zoom = getZoomSafe(this, pageNo, pageInfo);

    PointF p = engine->Transform(pt, pageNo, zoom, rotation);
    // pageOnScreen is sized from the display box, so page-space coordinates
    // have to lose the trimmed margin too - otherwise selection, links and
    // search highlights all sit one margin away from what is drawn
    PointF crop = PageCropOffset(pageNo, zoom);
    p.x -= crop.x;
    p.y -= crop.y;
    // don't add the full 0.5 for rounding to account for precision errors
    Rect r = pageInfo->pageOnScreen;
    p.x += 0.499f + (float)r.x;
    p.y += 0.499f + (float)r.y;

    return ToPoint(p);
}

Rect DisplayModel::CvtToScreen(int pageNo, RectF r) {
    Point TL = CvtToScreen(pageNo, r.TL());
    Point BR = CvtToScreen(pageNo, r.BR());
    return Rect::FromXY(TL, BR);
}

PointF DisplayModel::CvtFromScreen(Point pt, int pageNo) {
    if (!ValidPageNo(pageNo)) {
        pageNo = GetPageNextToPoint(pt);
    }

    const PageInfo* pageInfo = GetPageInfo(pageNo);
    ReportIf(!pageInfo);
    if (!pageInfo) {
        return PointF();
    }

    // don't add the full 0.5 for rounding to account for precision errors
    Rect r = pageInfo->pageOnScreen;
    PointF p = PointF((float)pt.x - 0.499f - (float)r.x, (float)pt.y - 0.499f - (float)r.y);

    float zoom = getZoomSafe(this, pageNo, pageInfo);
    // inverse of the shift applied in CvtToScreen
    PointF crop = PageCropOffset(pageNo, zoom);
    p.x += crop.x;
    p.y += crop.y;
    return engine->Transform(p, pageNo, zoom, rotation, true);
}

RectF DisplayModel::CvtFromScreen(Rect r, int pageNo) {
    if (!ValidPageNo(pageNo)) {
        pageNo = GetPageNextToPoint(r.TL());
    }

    PointF TL = CvtFromScreen(r.TL(), pageNo);
    PointF BR = CvtFromScreen(r.BR(), pageNo);
    return RectF::FromXY(TL, BR);
}

// Given position 'x'/'y' in the draw area, returns a structure describing
// a link or nullptr if there is no link at this position.
// don't delete the result
IPageElement* DisplayModel::GetElementAtPos(Point pt, int* pageNoOut) {
    int pageNo = GetPageNoByPoint(pt);
    if (!ValidPageNo(pageNo)) {
        return nullptr;
    }
    // only return visible elements (for cursor interaction)
    if (!Rect(Point(), viewPort.Size()).Contains(pt)) {
        return nullptr;
    }
    if (pageNoOut) {
        *pageNoOut = pageNo;
    }
    PointF pos = CvtFromScreen(pt, pageNo);
    return engine->GetElementAtPos(pageNo, pos);
}

Annotation* DisplayModel::GetAnnotationAtPos(Point pt, Annotation* annot) {
    if (AnnotationsAreDisabled()) {
        return nullptr;
    }
    int pageNo = GetPageNoByPoint(pt);
    if (!ValidPageNo(pageNo)) {
        return nullptr;
    }
    // only return visible elements (for cursor interaction)
    if (!Rect(Point(), viewPort.Size()).Contains(pt)) {
        return nullptr;
    }

    PointF pos = CvtFromScreen(pt, pageNo);
    return EngineGetAnnotationAtPos(engine, pageNo, pos, annot);
}

// form fields (widgets) are hit-tested separately from annotations
Annotation* DisplayModel::GetWidgetAtPos(Point pt) {
    if (AnnotationsAreDisabled()) {
        return nullptr;
    }
    int pageNo = GetPageNoByPoint(pt);
    if (!ValidPageNo(pageNo)) {
        return nullptr;
    }
    if (!Rect(Point(), viewPort.Size()).Contains(pt)) {
        return nullptr;
    }
    PointF pos = CvtFromScreen(pt, pageNo);
    return EngineGetWidgetAtPos(engine, pageNo, pos);
}

// note: returns false for pages that haven't been rendered yet
bool DisplayModel::IsOverText(Point pt) {
    int pageNo = GetPageNoByPoint(pt);
    if (!ValidPageNo(pageNo)) {
        return false;
    }
    // only return visible elements (for cursor interaction)
    if (!Rect(Point(), viewPort.Size()).Contains(pt)) {
        return false;
    }
    if (!engine->HasTextForPage(pageNo)) {
        return false;
    }

    PointF pos = CvtFromScreen(pt, pageNo);
    return textSelection->IsOverGlyph(pageNo, pos.x, pos.y);
}

void DisplayModel::RenderVisibleParts() {
    int firstVisiblePage = 0;
    int lastVisiblePage = 0;

    for (int pageNo = 1; pageNo <= PageCount(); ++pageNo) {
        PageInfo* pageInfo = GetPageInfo(pageNo);
        if (pageInfo->visibleRatio > 0.0) {
            ReportIf(!pagesInfo[pageNo - 1].isShown);
            if (0 == firstVisiblePage) {
                firstVisiblePage = pageNo;
            }
            lastVisiblePage = pageNo;
        }
    }
    // no page is visible if e.g. the window is resized
    // vertically until only the title bar remains visible
    if (0 == firstVisiblePage) {
        return;
    }

    // rendering happens LIFO except if the queue is currently
    // empty, so request the visible pages first and last to
    // make sure they're rendered before the predicted pages
    for (int pageNo = firstVisiblePage; pageNo <= lastVisiblePage; pageNo++) {
        cb->RequestRendering(this, pageNo);
    }

    if (gPredictiveRender) {
        // build a chain of pages to prerender (most likely next page first),
        // then render them one at a time so they don't flood the queue.
        // The chain is anchored to lastVisiblePage and stops once it scrolls
        // out of view (see RenderCache::RequestPredictiveRendering).
        int pred[kMaxPredictiveRequests];
        int nPred = 0;
        if (lastVisiblePage < PageCount()) {
            pred[nPred++] = lastVisiblePage + 1;
        }
        if (firstVisiblePage > 1) {
            pred[nPred++] = firstVisiblePage - 1;
        }
        // prerender two more pages in facing and book view modes
        if (!IsSingle(GetDisplayMode())) {
            if (lastVisiblePage + 1 < PageCount()) {
                pred[nPred++] = lastVisiblePage + 2;
            }
            if (firstVisiblePage > 2) {
                pred[nPred++] = firstVisiblePage - 2;
            }
        }
        if (nPred > 0) {
            cb->RequestPredictiveRendering(this, lastVisiblePage, pred, nPred);
        }
    }

    // re-request the visible pages again so:
    // * they get picked first by rendering thread
    // * if queue fills up, the invisible pages from predictive rendering
    //   wont be rendered
    for (int pageNo = lastVisiblePage; pageNo >= firstVisiblePage; pageNo--) {
        cb->RequestRendering(this, pageNo);
    }
}

// Smart Width is a fit mode, and fit modes scroll to where the page's content
// starts when they are applied: right when a document opens, wrong for a tap on
// the button half-way down a page (or the pane opening, or the tablet turning),
// which threw the reader back to the top of the page. The line at the top of the
// view is noted before the zoom changes and put back at the top afterwards; the
// horizontal centring Smart Width does is left alone.
struct ReadingAnchor {
    int page = kInvalidPageNo;
    PointF pt;
};

static ReadingAnchor NoteReadingAnchor(DisplayModel* dm) {
    ReadingAnchor a;
    if (dm->viewPort.dx <= 0 || dm->viewPort.dy <= 0) {
        return a;
    }
    // the middle of the top edge: in a gap between pages this still finds the
    // nearest page, and the point simply lies outside it
    Point topMid{dm->viewPort.dx / 2, 0};
    int page = dm->GetPageNextToPoint(topMid);
    if (!dm->ValidPageNo(page)) {
        return a;
    }
    a.page = page;
    a.pt = dm->CvtFromScreen(topMid, page);
    return a;
}

static void RestoreReadingAnchor(DisplayModel* dm, const ReadingAnchor& a) {
    if (!dm->ValidPageNo(a.page)) {
        return;
    }
    Point now = dm->CvtToScreen(a.page, a.pt);
    if (now.y != 0) {
        dm->ScrollYBy(now.y, false);
    }
}

void DisplayModel::SetViewPortSize(Size newViewPortSize) {
    ScrollState ss;
    ReadingAnchor anchor;

    bool isDocReady = ValidPageNo(startPage) && zoomReal != 0;
    if (isDocReady) {
        ss = GetScrollState();
        if (IsSmartWidthZoom(zoomVirtual)) {
            anchor = NoteReadingAnchor(this);
        }
    }

    totalViewPortSize = newViewPortSize;
    // during document swap in ReplaceDocumentInCurrentTab a WM_PAINT can
    // arrive before a valid zoom is set; relayout would corrupt the state
    if (!IsValidZoom(zoomVirtual)) {
        cb->UpdateScrollbars(canvasSize);
        return;
    }
    Relayout(zoomVirtual, rotation);

    if (isDocReady) {
        // when fitting to content, let GoToPage do the necessary scrolling
        if (zoomVirtual != kZoomFitContent && !IsSmartWidthZoom(zoomVirtual)) {
            SetScrollState(ss);
        } else {
            GoToPage(ss.page, 0);
            // a resize (the pane, the tablet turning) keeps the reader's place
            RestoreReadingAnchor(this, anchor);
        }
    } else {
        RecalcVisibleParts();
        RenderVisibleParts();
        cb->UpdateScrollbars(canvasSize);
    }
}

RectF DisplayModel::GetContentBox(int pageNo) const {
    RectF cbox{};
    // we cache the contentBox
    PageInfo* pageInfo = GetPageInfo(pageNo);
    if (!pageInfo) {
        return cbox;
    }
    if (HasSmartSides()) {
        cbox = SmartWidthBox(pageNo);
    } else {
        if (pageInfo->contentBox.IsEmpty()) {
            pageInfo->contentBox = engine->PageContentBox(pageNo);
        }
        cbox = pageInfo->contentBox;
    }
    float zoom = pageInfo->zoomReal;
    // TODO: must be a better way
    if (zoom == 0) {
        zoom = zoomReal;
    }
    cbox = engine->Transform(cbox, pageNo, zoom, rotation);
    if (cbox.IsEmpty()) {
        return cbox;
    }
    // from the corner of what is shown of the page
    PointF crop = PageCropOffset(pageNo, zoom);
    float x = std::max(cbox.x - crop.x, 0.0f);
    float y = std::max(cbox.y - crop.y, 0.0f);
    return RectF(x, y, cbox.dx, cbox.dy);
}

/* get the (screen) coordinates of the point where a page's actual
   content begins (relative to the page's top left corner) */
Point DisplayModel::GetContentStart(int pageNo) const {
    RectF contentBox = GetContentBox(pageNo);
    if (contentBox.IsEmpty()) {
        return Point(0, 0);
    }
    return ToPoint(contentBox.TL());
}

// TODO: what's GoToPage supposed to do for Facing at 400% zoom?
void DisplayModel::GoToPage(int pageNo, int scrollY, bool addNavPt, int scrollX) {
    if (!ValidPageNo(pageNo)) {
        logf("DisplayModel::GoToPage: invalid pageNo: %d, nPages: %d\n", pageNo, engine->PageCount());
        ReportIf(true);
        return;
    }

    if (addNavPt || ShouldCommitStableNavPointBeforeViewChange(this, GetScrollState())) {
        AddNavPoint();
    }

    /* in facing mode only start at odd pages (odd because page
       numbering starts with 1, so odd is really an even page) */
    bool scrollToNextPage = false;
    if (!IsSingle(GetDisplayMode())) {
        int actualPageNo = pageNo;
        pageNo = FirstPageInARowNo(pageNo, ColumnsFromDisplayMode(GetDisplayMode()), IsBookView(GetDisplayMode()));
        scrollToNextPage = pageNo == actualPageNo - 1;
    }

    if (!IsContinuous(GetDisplayMode())) {
        /* in single page mode going to another page involves recalculating
           the size of canvas */
        ChangeStartPage(pageNo);
    } else if (kZoomFitContent == zoomVirtual || IsSmartWidthZoom(zoomVirtual)) {
        // make sure that CalcZoomReal uses the correct page to calculate
        // the zoom level for (visibility will be recalculated below anyway)
        for (int i = PageCount(); i > 0; i--) {
            GetPageInfo(i)->visibleRatio = (i == pageNo ? 1.0f : 0);
        }
        Relayout(zoomVirtual, rotation);
    }
    // lf("DisplayModel::GoToPage(pageNo=%d, scrollY=%d)", pageNo, scrollY);
    PageInfo* pageInfo = GetPageInfo(pageNo);

    bool fitContent = kZoomFitContent == zoomVirtual;
    bool smartWidth = IsSmartWidthZoom(zoomVirtual);
    // intentionally ignore scrollX and scrollY when fitting to inked content
    if (fitContent || smartWidth) {
        // scroll down to where the actual content starts
        Point start = GetContentStart(pageNo);
        scrollX = start.x;
        scrollY = start.y;
        if (ColumnsFromDisplayMode(GetDisplayMode()) > 1) {
            int nColumns = ColumnsFromDisplayMode(GetDisplayMode());
            bool isBook = IsBookView(GetDisplayMode());
            int nPages = PageCount();
            int lastPageNo = LastPageInARowNo(pageNo, nColumns, isBook, nPages);
            Point second = GetContentStart(lastPageNo);
            scrollY = std::min(scrollY, second.y);
        }
        if (smartWidth) {
            int columns = ColumnsFromDisplayMode(GetDisplayMode());
            int lastPageNo = LastPageInARowNo(pageNo, columns, IsBookView(GetDisplayMode()), PageCount());
            float contentLeft = (float)HUGE_VAL;
            float contentRight = (float)-HUGE_VAL;
            for (int rowPageNo = pageNo; rowPageNo <= lastPageNo; rowPageNo++) {
                PageInfo* rowPageInfo = GetPageInfo(rowPageNo);
                if (!rowPageInfo) {
                    // LastPageInARowNo can name a page past the count in
                    // book/multi-column layouts; GetPageInfo returns null then
                    continue;
                }
                RectF box = GetContentBox(rowPageNo);
                if (box.IsEmpty()) {
                    box = RectF(0, 0, (float)rowPageInfo->pos.dx, (float)rowPageInfo->pos.dy);
                }
                contentLeft = std::min(contentLeft, rowPageInfo->pos.x + box.x);
                contentRight = std::max(contentRight, rowPageInfo->pos.x + box.x + box.dx);
            }
            int areaDx = viewPort.dx - windowMargin.left - windowMargin.right;
            int contentDx = (int)(contentRight - contentLeft + 0.5f);
            int centeredInset = windowMargin.left + std::max(0, areaDx - contentDx) / 2;
            viewPort.x = (int)(contentLeft + 0.5f) - centeredInset;
        } else {
            viewPort.x = scrollX + pageInfo->pos.x - windowMargin.left;
        }
    } else if (-1 != scrollX) {
        viewPort.x = scrollX;
    } else if (1 == pageNo && IsBookView(GetDisplayMode())) {
        // make sure to not display the blank space beside the first page in cover mode
        viewPort.x = pageInfo->pos.x - windowMargin.left;
    } else if (viewPort.x >= pageInfo->pos.x + pageInfo->pos.dx) {
        // make sure that at least part of the page is visible
        viewPort.x = pageInfo->pos.x;
    }
    // make sure to scroll to the correct page
    if (-1 != scrollX && scrollToNextPage && !smartWidth) {
        viewPort.x += pageInfo->pos.dx;
    }

    /* Hack: if an image is smaller in Y axis than the draw area, then we center
       the image by setting pageInfo->currPos.y in RecalcPagesInfo. So we shouldn't
       scroll (adjust viewPort.y) there because it defeats the purpose.
       TODO: is there a better way of y-centering? */
    viewPort.y = scrollY;
    // Move the next page to the top (unless the remaining pages fit onto a single screen)
    if (IsContinuous(GetDisplayMode())) {
        viewPort.y = pageInfo->pos.y - windowMargin.top + scrollY;
    }

    viewPort.x = limitValue(viewPort.x, 0, canvasSize.dx - viewPort.dx);
    viewPort.y = limitValue(viewPort.y, 0, canvasSize.dy - viewPort.dy);

    RecalcVisibleParts();
    RenderVisibleParts();
    cb->UpdateScrollbars(canvasSize);
    cb->PageNoChanged(this, pageNo);
    RepaintDisplay();
    RememberStableNavPointCandidateAfterViewChange(this, GetScrollState());
}

void DisplayModel::SetDisplayMode(DisplayMode newDisplayMode, bool keepContinuous) {
    if (keepContinuous && IsContinuous(displayMode)) {
        switch (newDisplayMode) {
            case DisplayMode::SinglePage:
                newDisplayMode = DisplayMode::Continuous;
                break;
            case DisplayMode::Facing:
                newDisplayMode = DisplayMode::ContinuousFacing;
                break;
            case DisplayMode::BookView:
                newDisplayMode = DisplayMode::ContinuousBookView;
                break;
            default:
                // no-op
                break;
        }
    }
    if (displayMode == newDisplayMode) {
        return;
    }

    int currPageNo = CurrentPageNo();
    if (IsFacing(newDisplayMode) && IsBookView(displayMode) && currPageNo < PageCount()) {
        currPageNo++;
    }
    displayMode = newDisplayMode;
    if (IsContinuous(newDisplayMode)) {
        /* mark all pages as shown but not yet visible. The equivalent code
           for non-continuous mode is in DisplayModel::changeStartPage() called
           from DisplayModel::GoToPage() */
        for (int pageNo = 1; pageNo <= PageCount(); pageNo++) {
            pagesInfo[pageNo - 1].isShown = true;
            PageInfo* pageInfo = &(pagesInfo[pageNo - 1]);
            pageInfo->visibleRatio = 0.0;
        }
        Relayout(zoomVirtual, rotation);
    }
    GoToPage(currPageNo, 0);
}

void DisplayModel::SetInPresentation(bool enable) {
    inPresentation = enable;
    if (inPresentation) {
        presDisplayMode = displayMode;
        presZoomVirtual = zoomVirtual;
        // disable the window margin during presentations
        windowMargin.top = windowMargin.right = windowMargin.bottom = windowMargin.left = 0;
        SetDisplayMode(DisplayMode::SinglePage);
        SetZoomVirtual(kZoomFitPage, nullptr);
        return;
    }
    if (engine && engine->IsImageCollection()) {
        windowMargin = gGlobalPrefs->comicBookUI.windowMargin;
    } else {
        windowMargin = gGlobalPrefs->fixedPageUI.windowMargin;
    }
#ifdef DRAW_PAGE_SHADOWS
    windowMargin.top += 3;
    windowMargin.bottom += 5;
    windowMargin.right += 3;
    windowMargin.left += 1;
#endif
    SetDisplayMode(presDisplayMode);
    if (!IsValidZoom(presZoomVirtual)) {
        presZoomVirtual = zoomVirtual;
    }
    SetZoomVirtual(presZoomVirtual, nullptr);
}

/* In continuous mode just scrolls to the next page. In single page mode
   rebuilds the display model for the next page.
   Returns true if advanced to the next page or false if couldn't advance
   (e.g. because already was at the last page) */
bool DisplayModel::GoToNextPage() {
    int columns = ColumnsFromDisplayMode(GetDisplayMode());
    int currPageNo = CurrentPageNo();
    // Fully display the current page, if the previous page is still visible
    if (ValidPageNo(currPageNo - columns) && PageVisible(currPageNo - columns) &&
        GetPageInfo(currPageNo)->visibleRatio < 1.0) {
        GoToPage(currPageNo, false);
        return true;
    }
    int firstPageInNewRow = FirstPageInARowNo(currPageNo + columns, columns, IsBookView(GetDisplayMode()));
    if (firstPageInNewRow > PageCount()) {
        /* we're on a last row or after it, can't go any further */
        return false;
    }
    GoToPage(firstPageInNewRow, false);
    return true;
}

bool DisplayModel::IsAtDocumentEnd() const {
    if (CanScrollDown()) {
        return false;
    }
    // continuous: one canvas for the whole document
    if (IsContinuous(GetDisplayMode())) {
        return true;
    }
    // non-continuous: also on the last page row (GoToNextPage would fail)
    int columns = ColumnsFromDisplayMode(GetDisplayMode());
    int currPageNo = CurrentPageNo();
    int firstPageInNewRow = FirstPageInARowNo(currPageNo + columns, columns, IsBookView(GetDisplayMode()));
    return firstPageInNewRow > PageCount();
}

bool DisplayModel::GoToPrevPage(int scrollY) {
    int columns = ColumnsFromDisplayMode(GetDisplayMode());
    int currPageNo = CurrentPageNo();

    Point top;
    if ((0 == scrollY || -1 == scrollY) && zoomVirtual == kZoomFitContent) {
        currPageNo = FirstVisiblePageNo();
        top = GetContentStart(currPageNo);
    }

    PageInfo* pageInfo = GetPageInfo(currPageNo);
    if (!pageInfo) {
        return false;
    }
    if (zoomVirtual == kZoomFitContent && -pageInfo->pageOnScreen.y <= top.y) {
        scrollY = 0; // continue, even though the current page isn't fully visible
    } else if (std::max(-pageInfo->pageOnScreen.y, 0) > scrollY && IsContinuous(GetDisplayMode())) {
        /* the current page isn't fully visible, so show it first */
        GoToPage(currPageNo, scrollY);
        return true;
    }
    int firstPageInNewRow = FirstPageInARowNo(currPageNo - columns, columns, IsBookView(GetDisplayMode()));
    if (firstPageInNewRow < 1 || 1 == currPageNo) {
        /* we're on a first page, can't go back */
        return false;
    }

    // scroll to the bottom of the page
    if (-1 == scrollY) {
        scrollY = GetPageInfo(firstPageInNewRow)->pageOnScreen.dy;
    }

    GoToPage(firstPageInNewRow, scrollY);
    return true;
}

bool DisplayModel::GoToLastPage() {
    int columns = ColumnsFromDisplayMode(GetDisplayMode());
    int currPageNo = CurrentPageNo();
    int newPageNo = PageCount();
    int firstPageInLastRow = FirstPageInARowNo(newPageNo, columns, IsBookView(GetDisplayMode()));

    if (currPageNo == firstPageInLastRow) { /* are we on the last page already ? */
        return false;
    }
    GoToPage(firstPageInLastRow, 0, true);
    return true;
}

bool DisplayModel::GoToFirstPage() {
    if (IsContinuous(GetDisplayMode())) {
        if (0 == viewPort.y) {
            return false;
        }
    } else {
        ReportIf(!PageShown(startPage));
        if (1 == startPage) {
            /* we're on a first page already */
            return false;
        }
    }
    GoToPage(1, 0, true);
    return true;
}

bool DisplayModel::HandleLink(IPageDestination* dest, ILinkHandler* lh) {
    return engine->HandleLink(dest, lh);
}

void DisplayModel::ScrollXTo(int xOff) {
    if (ShouldCommitStableNavPointBeforeViewChange(this, GetScrollState())) {
        AddNavPoint();
    }

    int currPageNo = CurrentPageNo();
    viewPort.x = xOff;
    RecalcVisibleParts();
    cb->UpdateScrollbars(canvasSize);

    if (CurrentPageNo() != currPageNo) {
        cb->PageNoChanged(this, CurrentPageNo());
    }
    RepaintDisplay();
    RememberStableNavPointCandidateAfterViewChange(this, GetScrollState());
}

void DisplayModel::ScrollXBy(int dx) {
    int newOffX = limitValue(viewPort.x + dx, 0, canvasSize.dx - viewPort.dx);
    if (newOffX != viewPort.x) {
        ScrollXTo(newOffX);
    }
}

void DisplayModel::ScrollYTo(int yOff) {
    if (ShouldCommitStableNavPointBeforeViewChange(this, GetScrollState())) {
        AddNavPoint();
    }

    int currPageNo = CurrentPageNo();
    viewPort.y = yOff;
    RecalcVisibleParts();
    RenderVisibleParts();
    // Match ScrollXTo: keep scrollbar thumb (and smart overlay reveal) in sync.
    cb->UpdateScrollbars(canvasSize);

    int newPageNo = CurrentPageNo();
    if (newPageNo != currPageNo) {
        cb->PageNoChanged(this, newPageNo);
    }
    RepaintDisplay();
    RememberStableNavPointCandidateAfterViewChange(this, GetScrollState());
}

/* Scroll the doc in y-axis by 'dy'. If 'changePage' is TRUE, automatically
   switch to prev/next page in non-continuous mode if we scroll past the edges
   of current page */
void DisplayModel::ScrollYBy(int dy, bool changePage) {
    PageInfo* pageInfo;
    int currYOff = viewPort.y;
    int newPageNo;
    int currPageNo;

    ReportIf(0 == dy);
    if (0 == dy) {
        return;
    }

    if (ShouldCommitStableNavPointBeforeViewChange(this, GetScrollState())) {
        AddNavPoint();
    }

    int newYOff = currYOff;

    if (!IsContinuous(GetDisplayMode()) && changePage) {
        if ((dy < 0) && (0 == currYOff)) {
            if (startPage > 1) {
                newPageNo = startPage - 1;
                ReportIf(!ValidPageNo(newPageNo));
                pageInfo = GetPageInfo(newPageNo);
                newYOff = pageInfo->pos.dy - viewPort.dy;
                newYOff = std::max(newYOff, 0); /* TODO: center instead? */
                GoToPrevPage(newYOff);
                return;
            }
        }

        /* see if we have to change page when scrolling forward */
        if ((dy > 0) && (startPage < PageCount())) {
            if (viewPort.y + viewPort.dy >= canvasSize.dy) {
                GoToNextPage();
                return;
            }
        }
    }

    newYOff += dy;
    newYOff = limitValue(newYOff, 0, canvasSize.dy - viewPort.dy);
    if (newYOff == currYOff) {
        return;
    }

    currPageNo = CurrentPageNo();
    viewPort.y = newYOff;
    RecalcVisibleParts();
    RenderVisibleParts();
    cb->UpdateScrollbars(canvasSize);
    newPageNo = CurrentPageNo();
    if (newPageNo != currPageNo) {
        cb->PageNoChanged(this, newPageNo);
    }
    RepaintDisplay();
    RememberStableNavPointCandidateAfterViewChange(this, GetScrollState());
}

int DisplayModel::yOffset() {
    return viewPort.y;
}

void DisplayModel::SetZoomVirtual(float zoomLevel, Point* fixPt) {
    if (zoomLevel > 0) {
        zoomLevel = limitValue(zoomLevel, kZoomMin, kZoomMax);
    }
    if (!IsValidZoom(zoomLevel)) {
        return;
    }

    bool scrollToFitPage = kZoomFitPage == zoomLevel || kZoomFitHeight == zoomLevel || kZoomFitContent == zoomLevel ||
                           IsSmartWidthZoom(zoomLevel) || kZoomShrinkToFit == zoomLevel;
    if (zoomVirtual == zoomLevel && (fixPt || !scrollToFitPage)) {
        return;
    }

    ScrollState ss = GetScrollState();

    int centerPage = -1;
    PointF centerPt;
    if (fixPt) {
        centerPage = GetPageNoByPoint(*fixPt);
        if (ValidPageNo(centerPage)) {
            centerPt = CvtFromScreen(*fixPt, centerPage);
        } else {
            fixPt = nullptr;
        }
    }

    // switching into Smart Width, or between its two margins, keeps the line
    // that was at the top of the view at the top (see NoteReadingAnchor)
    ReadingAnchor anchor;
    if (IsSmartWidthZoom(zoomLevel) && !fixPt && ValidPageNo(startPage) && zoomReal != 0) {
        anchor = NoteReadingAnchor(this);
    }

    if (scrollToFitPage) {
        ss.page = CurrentPageNo();
        // SetScrollState's first call to GoToPage will already scroll to fit
        ss.x = ss.y = -1;
    }

    // lf("DisplayModel::SetZoomVirtual() zoomLevel=%.6f", _zoomLevel);
    Relayout(zoomLevel, rotation);
    SetScrollState(ss);
    RestoreReadingAnchor(this, anchor);

    if (fixPt) {
        // scroll so that the fix point remains in the same screen location after zooming
        Point centerI = CvtToScreen(centerPage, centerPt);
        if (centerI.x - fixPt->x != 0) {
            ScrollXBy(centerI.x - fixPt->x);
        }
        if (centerI.y - fixPt->y != 0) {
            ScrollYBy(centerI.y - fixPt->y, false);
        }
    }

    cb->ZoomChanged(this, zoomLevel);
}

float DisplayModel::GetZoomVirtual(bool absolute) const {
    if (absolute) {
        // revert the dpiFactor premultiplication for converting zoomReal back to zoomVirtual
        return zoomReal * 100 / dpiFactor;
    }
    return zoomVirtual;
}

bool MaybeGetNextZoomByIncrement(float* currZoomInOut, float towardsLevel) {
    auto zoomIncrPerc = gGlobalPrefs->zoomIncrement;
    if (zoomIncrPerc <= 0) {
        return false;
    }
    float factor = (zoomIncrPerc / 100) + 1;
    float currZoom = *currZoomInOut;
    float newZoom = currZoom;
    if (currZoom < towardsLevel) {
        newZoom = std::min(currZoom * factor, towardsLevel);
    } else if (currZoom > towardsLevel) {
        newZoom = std::max(currZoom / factor, towardsLevel);
    }
    *currZoomInOut = newZoom;
    return true;
}

// differences to Adobe Reader: starts at 8.33 (instead of 1 and 6.25)
// and has four additional intermediary zoom levels ("added")
// clang-format off
static float defaultZoomLevels[] = {
    8.33f, 12.5f, 18 /* added */, 25, 33.33f, 50, 66.67f, 75,
    100, 125, 150, 200, 300, 400, 600, 800, 1000 /* added */,
    1200, 1600, 2000 /* added */, 2400, 3200, 4800 /* added */, 6400
};
// clang-format on

float* GetDefaultZoomLevels(int* nZoomLevelsOut) {
    float* zoomLevels = defaultZoomLevels;
    int nZoomLevels = dimofi(defaultZoomLevels);

    int nCustomZooms = len(*gGlobalPrefs->zoomLevels);
    if (nCustomZooms > 0) {
        // ReportIf(((*defaultZooms)[0] < kZoomMin || defaultZooms->Last() > kZoomMax));
        // ReportIf((*defaultZooms)[0] > defaultZooms->Last());
        zoomLevels = gGlobalPrefs->zoomLevels->LendData();
        nZoomLevels = nCustomZooms;
    }
    *nZoomLevelsOut = nZoomLevels;
    return zoomLevels;
}

float DisplayModel::GetNextZoomStep(float towardsLevel) const {
    float currZoom = GetZoomVirtual(true);
    if (currZoom == towardsLevel) {
        return towardsLevel;
    }

    if (MaybeGetNextZoomByIncrement(&currZoom, towardsLevel)) {
        return currZoom;
    }

    // ReportIf(defaultZooms[0] != kZoomMin || defaultZooms[dimof(defaultZooms)-1] != kZoomMax);

    int nZoomLevels;
    float* zoomLevels = GetDefaultZoomLevels(&nZoomLevels);

    float pageZoom = (float)HUGE_VAL, widthZoom = (float)HUGE_VAL;
    int nPages = PageCount();
    for (int pageNo = 1; pageNo <= nPages; pageNo++) {
        if (PageShown(pageNo)) {
            float pagePageZoom = ZoomRealFromVirtualForPage(kZoomFitPage, pageNo);
            pageZoom = std::min(pageZoom, pagePageZoom);
            float pageWidthZoom = ZoomRealFromVirtualForPage(kZoomFitWidth, pageNo);
            widthZoom = std::min(widthZoom, pageWidthZoom);
        }
    }
    ReportIf(pageZoom == (float)HUGE_VAL || widthZoom == (float)HUGE_VAL);
    ReportIf(pageZoom > widthZoom);
    pageZoom *= 100 / dpiFactor;
    widthZoom *= 100 / dpiFactor;

    const float FUZZ = 0.01f;
    float newZoom = towardsLevel;
    if (currZoom + FUZZ < towardsLevel) {
        for (int i = 0; i < nZoomLevels; i++) {
            float zoom = zoomLevels[i];
            if (zoom - FUZZ > currZoom) {
                newZoom = zoom;
                break;
            }
        }
        if (currZoom + FUZZ < pageZoom && pageZoom < newZoom - FUZZ) {
            newZoom = kZoomFitPage;
        } else if (currZoom + FUZZ < widthZoom && widthZoom < newZoom - FUZZ) {
            newZoom = kZoomFitWidth;
        }
    } else if (currZoom - FUZZ > towardsLevel) {
        for (int i = nZoomLevels - 1; i >= 0; i--) {
            float zoom = zoomLevels[i];
            if (zoom + FUZZ < currZoom) {
                newZoom = zoom;
                break;
            }
        }
        // skip Fit Width if it results in the same value as Fit Page (same as when zooming in)
        if (newZoom + FUZZ < widthZoom && widthZoom < currZoom - FUZZ && widthZoom != pageZoom) {
            newZoom = kZoomFitWidth;
        } else if (newZoom + FUZZ < pageZoom && pageZoom < currZoom - FUZZ) {
            newZoom = kZoomFitPage;
        }
    }

    // logf("currZoom: %.2f, towardsLevel: %.2f, newZoom: %.2f\n", currZoom, towardsLevel, newZoom);
    return newZoom;
}

void DisplayModel::RotateBy(int newRotation) {
    newRotation = NormalizeRotation(newRotation);
    ReportIf(0 == newRotation);
    if (0 == newRotation) {
        return;
    }
    newRotation = NormalizeRotation(newRotation + rotation);

    int currPageNo = CurrentPageNo();
    Relayout(zoomVirtual, newRotation);
    GoToPage(currPageNo, 0);
}

// True when glyph i's bbox intersects region enough to count as selected.
static bool GlyphInRegion(const Rect* coords, int textLen, int i, Rect regionI) {
    if (i < 0 || i >= textLen || !coords) {
        return false;
    }
    Rect rect = coords[i];
    if (!rect.dx && !rect.dy) {
        return false; // empty box (newline / soft-join space): not a hit by itself
    }
    Rect isect = regionI.Intersect(rect);
    if (isect.IsEmpty()) {
        return false;
    }
    return 1.0 * isect.dx * isect.dy / (rect.dx * rect.dy) >= 0.3;
}

/* Given <region> (in user coordinates) on page <pageNo>, returns text in that region. */
Str DisplayModel::GetTextInRegion(int pageNo, RectF region) const {
    Rect* coords;
    int textLen = 0;
    Str pageText = engine->GetTextForPage(pageNo, &textLen, &coords);
    if (!pageText) {
        return {};
    }

    str::Builder result;
    Rect regionI = region.Round();
    int byteIdx = 0;
    for (int i = 0; i < textLen; i++) {
        int charStart = byteIdx;
        int c = Utf8CodepointNext(pageText, byteIdx);
        if (c == '\n') {
            if (result.LastChar() != '\n') {
                result.Append(StrL("\r\n"));
            }
            continue;
        }
        Rect rect = coords[i];
        // Soft-join spaces from FzTextPageToUtf8 (#5793) use empty rects (like hard
        // newlines). Include them when both neighboring content glyphs are selected
        // so Select-All / rectangular copy keeps spaces at wrap points.
        if (!rect.dx && !rect.dy) {
            if (c != ' ' && c != '\t') {
                continue;
            }
            int prev = i - 1;
            while (prev >= 0 && !coords[prev].dx && !coords[prev].dy) {
                prev--;
            }
            int next = i + 1;
            while (next < textLen && !coords[next].dx && !coords[next].dy) {
                next++;
            }
            if (GlyphInRegion(coords, textLen, prev, regionI) && GlyphInRegion(coords, textLen, next, regionI)) {
                result.Append(Str(pageText.s + charStart, byteIdx - charStart));
            }
            continue;
        }
        if (GlyphInRegion(coords, textLen, i, regionI)) {
            result.Append(Str(pageText.s + charStart, byteIdx - charStart));
        }
    }

    return result.TakeStr();
}

// returns true if it was necessary to scroll the display (horizontally or vertically)
bool DisplayModel::ShowResultRectToScreen(TextSel* res) {
    if (!res->len) {
        return false;
    }

    Rect extremes;
    for (int i = 0; i < res->len; i++) {
        Rect rc = CvtToScreen(res->pages[i], ToRectF(res->rects[i]));
        extremes = extremes.Union(rc);
    }
    return ScrollScreenToRect(res->pages[0], extremes);
}

bool DisplayModel::ScrollScreenToRect(int pageNo, Rect rec) {
    // don't scroll if the whole result is already visible
    if (Rect(Point(), viewPort.Size()).Intersect(rec) == rec) {
        return false;
    }

    PageInfo* pageInfo = GetPageInfo(pageNo);
    int sx = 0, sy = 0;

    // vertically, we try to position the search result between 40%
    // (scrolling up) and 60% (scrolling down) of the screen, so that
    // the search direction remains obvious and we still display some
    // context before and after the found text
    if (rec.y < viewPort.dy * 2 / 5) {
        sy = rec.y - (viewPort.dy * 2 / 5);
    } else if (rec.y + rec.dy > viewPort.dy * 3 / 5) {
        sy = std::min(rec.y + rec.dy - (viewPort.dy * 3 / 5), rec.y + (rec.dy / 2) - (viewPort.dy * 2 / 5));
    }

    // horizontally, we try to position the search result at the
    // center of the screen, but don't scroll further than page
    // boundaries, so that as much context as possible remains visible
    if (rec.x < 0) {
        sx = std::max(rec.x + (rec.dx / 2) - (viewPort.dx / 2), pageInfo->pageOnScreen.x);
    } else if (rec.x + rec.dx >= viewPort.dx) {
        sx = std::min(rec.x + (rec.dx / 2) - (viewPort.dx / 2),
                      pageInfo->pageOnScreen.x + pageInfo->pageOnScreen.dx - viewPort.dx);
    }

    if (sx != 0) {
        ScrollXBy(sx);
    }
    if (sy != 0) {
        ScrollYBy(sy, false);
    }

    return sx != 0 || sy != 0;
}

static bool gLogScrollState = false;

ScrollState DisplayModel::GetScrollState() {
    ScrollState state(FirstVisiblePageNo(), -1, -1);
    if (!ValidPageNo(state.page)) {
        state.page = CurrentPageNo();
        ReportIf(!ValidPageNo(state.page));
    }

    PageInfo* pageInfo = GetPageInfo(state.page);
    // Shortcut: don't calculate precise positions, if the
    // page wasn't scrolled right/down at all
    if (!pageInfo || pageInfo->pageOnScreen.x > 0 && pageInfo->pageOnScreen.y > 0) {
        ReportIf(!ValidPageNo(state.page));
        if (gLogScrollState) {
            logf("GetScrollState: page: %d, pos: %d,%d\n", state.page, (int)state.x, (int)state.y);
        }
        return state;
    }
    if (gLogScrollState) {
        logf("GetScrollState: page: %d, pageOnScreen: %d,%d\n", state.page, pageInfo->pageOnScreen.x,
             pageInfo->pageOnScreen.y);
    }

    Rect screen(Point(), viewPort.Size());
    Rect pageVis = pageInfo->pageOnScreen.Intersect(screen);
    state.page = GetPageNextToPoint(pageVis.TL());
    ReportIf(!ValidPageNo(state.page));
    PointF ptD = CvtFromScreen(pageVis.TL(), state.page);
    if (gLogScrollState) {
        logf("  page: %d, pageVis: %d,%d, ptD: %d,%d\n", state.page, pageVis.x, pageVis.y, (int)ptD.x, (int)ptD.y);
    }
    // Remember to show the margin, if it's currently visible
    if (pageInfo->pageOnScreen.x <= 0) {
        state.x = ptD.x;
    }
    if (pageInfo->pageOnScreen.y <= 0) {
        state.y = ptD.y;
    }
    if (gLogScrollState) {
        logf("  page: %d, state: %d,%d\n", state.page, (int)state.x, (int)state.y);
    }
    return state;
}

void DisplayModel::SetScrollState(const ScrollState& state) {
    if (gLogScrollState) {
        logf("SetScrollState: page: %d, pos: %d,%d\n", state.page, (int)state.x, (int)state.y);
    }
    // this restores a view (session restore, Back / Forward themselves):
    // don't let stable nav point tracking record it as user navigation
    stableNavPoint.suppress = true;
    // must have both GoToPage() calls
    GoToPage(state.page, false);
    // Bail out, if the page wasn't scrolled
    if (state.x < 0 && state.y < 0) {
        if (gLogScrollState) {
            logf("  exit because not scrolled\n");
        }
        stableNavPoint.suppress = false;
        return;
    }

    PointF newPtD((float)std::max(state.x, (double)0), (float)std::max(state.y, (double)0));
    Point newPt = CvtToScreen(state.page, newPtD);
    if (gLogScrollState) {
        logf("  newPtD: %d,%d\n", (int)newPtD.x, (int)newPtD.y);
        logf("  newPt:  %d,%d\n", newPt.x, newPt.y);
    }

    // Also show the margins, if this has been requested
    if (state.x < 0) {
        newPt.x = -1;
    } else {
        if (gLogScrollState) {
            logf("  x += viewPort.x (%d), state.x: %d\n", viewPort.x, (int)state.x);
        }
        newPt.x += viewPort.x;
    }
    if (state.y < 0) {
        newPt.y = 0;
    }
    if (gLogScrollState) {
        logf("  newPt:  %d,%d\n", newPt.x, newPt.y);
    }
    GoToPage(state.page, newPt.y, false, newPt.x);
    stableNavPoint.suppress = false;
}

// For when the pages' crops changed since the last layout. What is read stays
// where it is on the screen: the top of the current page's text, or whatever of
// it is at the top of the window. A header that comes back opens upwards, except
// when the page itself begins at the top of the window: then it stays there.
void DisplayModel::RelayoutKeepingPlace() {
    ForgetExpandedMarginsIfPrefsChanged();
    int pageNo = CurrentPageNo();
    PageInfo* pi = ValidPageNo(pageNo) ? GetPageInfo(pageNo) : nullptr;
    bool keep = pi && pi->isShown && !pi->layoutBox.IsEmpty() && viewPort.dy > 0 && pi->zoomReal > 0;
    PointF place;
    int placeY = keep ? pi->pageOnScreen.y : 0;
    bool atPageTop = keep && std::abs(placeY) <= MulDiv(kSmartMarginGapDy, uiDpi, 96);
    if (keep && !atPageTop) {
        RectF before = pi->layoutBox;
        RectF text = before.Intersect(PageDisplayBox(pageNo));
        if (text.IsEmpty()) {
            text = before;
        }
        RectF beforeDev = engine->Transform(before, pageNo, pi->zoomReal, rotation);
        RectF textDev = engine->Transform(text, pageNo, pi->zoomReal, rotation);
        float top = (float)pi->pageOnScreen.y;
        placeY = std::max((int)roundf(top + textDev.y - beforeDev.y), 0);
        PointF dev{textDev.x + textDev.dx / 2, beforeDev.y + (float)placeY - top};
        place = engine->Transform(dev, pageNo, pi->zoomReal, rotation, true);
    }

    ScrollState state = GetScrollState();
    Relayout(zoomVirtual, rotation);
    if (IsSmartWidthZoom(zoomVirtual)) {
        // puts the text in the middle, and goes to the top of the page
        stableNavPoint.suppress = true;
        GoToPage(state.page, 0, false);
        stableNavPoint.suppress = false;
    } else {
        SetScrollState(state);
    }
    if (!keep || !pi->isShown) {
        return;
    }
    RectF nowDev = engine->Transform(pi->layoutBox, pageNo, pi->zoomReal, rotation);
    PointF dev = engine->Transform(place, pageNo, pi->zoomReal, rotation);
    int nowY = pi->pageOnScreen.y + (atPageTop ? 0 : (int)roundf(dev.y - nowDev.y));
    if (nowY != placeY) {
        stableNavPoint.suppress = true;
        ScrollYBy(nowY - placeY, false);
        stableNavPoint.suppress = false;
    }
}

// don't remember more than "enough" history entries (same number as Firefox uses)
#define MAX_NAV_HISTORY_LEN 50

/* Records the current scroll state for later navigating back to. */
void DisplayModel::AddNavPoint() {
    ScrollState ss = GetScrollState();
    // remove the current and all Forward history entries
    if (navHistoryIdx < len(navHistory)) {
        navHistory.RemoveAt(navHistoryIdx, len(navHistory) - navHistoryIdx);
    }
    // don't add another entry for the exact same position
    if (navHistoryIdx > 0 && ss == navHistory[navHistoryIdx - 1]) {
        return;
    }
    // make sure that the history doesn't grow overly large
    if (navHistoryIdx >= MAX_NAV_HISTORY_LEN) {
        ReportIf(navHistoryIdx > MAX_NAV_HISTORY_LEN);
        navHistory.RemoveAt(0, navHistoryIdx - MAX_NAV_HISTORY_LEN + 1);
        navHistoryIdx = MAX_NAV_HISTORY_LEN - 1;
    }
    // add a new Back history entry
    navHistory.Append(ss);
    navHistoryIdx++;
}

bool DisplayModel::CanNavigate(int dir) const {
    ReportIf(navHistoryIdx > len(navHistory));
    if (dir < 0) {
        return navHistoryIdx >= -dir;
    }
    return navHistoryIdx + dir < len(navHistory);
}

/* Navigates |dir| steps forward or backwards. */
void DisplayModel::Navigate(int dir) {
    if (!CanNavigate(dir)) {
        return;
    }
    // update the current history entry
    ScrollState ss = GetScrollState();
    if (navHistoryIdx < len(navHistory)) {
        navHistory[navHistoryIdx] = ss;
    } else {
        navHistory.Append(ss);
    }
    navHistoryIdx += dir;
    SetScrollState(navHistory[navHistoryIdx]);
}

void DisplayModel::CopyNavHistory(DisplayModel& orig) {
    navHistory = orig.navHistory;
    navHistoryIdx = orig.navHistoryIdx;
    // remove navigation history entries for all no longer valid pages
    for (int i = len(navHistory); i > 0; i--) {
        if (!ValidPageNo(navHistory[i - 1].page)) {
            navHistory.RemoveAt(i - 1);
            if (i - 1 < navHistoryIdx) {
                navHistoryIdx--;
            }
        }
    }
}

bool DisplayModel::ShouldCacheRendering(int /*pageNo*/) const {
    // recommend caching for all documents
    return true;
}

#if 0
void DisplayModel::ScrollToLink(IPageDestination* dest) {
    ReportIf(!dest || dest->GetPageNo() <= 0);
    if (!dest) {
        return;
    }
    int pageNo = dest->GetPageNo();
    RectF rect = dest->GetRect();
    float zoom = dest->GetZoom();
    ScrollTo(pageNo, rect, zoom);
}
#endif

void DisplayModel::ScrollTo(int pageNo, RectF rect, float zoom) {
    Point scroll(-1, 0);

    // zoom: absolute fraction (1.0 = 100%) for /XYZ; virtual Fit* modes
    // (kZoomFitPage / FitWidth / FitContent); 0 = leave zoom (issue #5828).
    // FitContent uses CurrentPageNo() for the content box, so switch page first
    // for virtual modes, then apply zoom, then fine-tune scroll.
    bool isVirtualZoom = zoom == kZoomFitPage || zoom == kZoomFitWidth || zoom == kZoomFitHeight ||
                         zoom == kZoomFitContent || IsSmartWidthZoom(zoom) || zoom == kZoomShrinkToFit ||
                         zoom == kZoomFitByOrientation;
    bool isAbsZoom = zoom > 0;

    if (isVirtualZoom) {
        GoToPage(pageNo, 0, true, -1);
        SetZoomVirtual(zoom, nullptr);
    } else if (isAbsZoom) {
        SetZoomVirtual(100 * zoom, nullptr);
        CalcZoomReal(zoomVirtual);
    }

    // use per-page zoom which may differ from global zoomReal
    // when pages have varying sizes in fit-width/fit-page mode
    float pageZoom = GetZoomReal(pageNo);

    if (rect.IsEmpty() || (rect.dx == kDestUseDefault && rect.dy == kDestUseDefault)) {
        // PDF: /XYZ, /Fit, /FitB — scroll to rect.TL() (defaults = page top)
        PointF scrollD = engine->Transform(rect.TL(), pageNo, pageZoom, rotation);
        scroll = ToPoint(scrollD);

        // Unspecified X: keep horizontal scroll.
        if (kDestUseDefault == rect.x) {
            scroll.x = -1;
        }
        // Unspecified Y (page-level /Fit, /XYZ with null top): land at the top
        // of the *target* page. Reusing the current page's on-screen offset
        // often scrolls continuous view so the next page is most visible
        // ("bookmark lands one page ahead", #2799 / #3310).
        if (kDestUseDefault == rect.y) {
            if (pageNo == CurrentPageNo()) {
                PageInfo* pageInfo = GetPageInfo(pageNo);
                scroll.y = -(pageInfo->pageOnScreen.y - windowMargin.top);
            } else {
                scroll.y = 0;
            }
        }
    } else if (rect.dx != kDestUseDefault && rect.dy != kDestUseDefault) {
        // PDF: /FitR left bottom right top
        RectF rectD = engine->Transform(rect, pageNo, pageZoom, rotation);
        scroll = ToPoint(rectD.TL());
    } else if (rect.y != kDestUseDefault) {
        // PDF: /FitH top  or  /FitBH top
        PointF scrollD = engine->Transform(rect.TL(), pageNo, pageZoom, rotation);
        scroll.y = (int)scrollD.y;
    }
    // TODO: prevent scroll.y from getting too large?
    scroll.y = std::max(scroll.y, 0); // Adobe Reader never shows the previous page
    if (isVirtualZoom) {
        // already on pageNo; only adjust scroll after fit zoom
        if (scroll.y > 0) {
            ScrollYTo(scroll.y);
        }
    } else {
        GoToPage(pageNo, scroll.y, true, -1);
    }
    if (rect.x != kDestUseDefault) {
        float docY = (rect.y != kDestUseDefault) ? rect.y : 0.f;
        Rect destScreen = CvtToScreen(pageNo, RectF(rect.x, docY, 1, 1));
        ScrollScreenToRect(pageNo, destScreen);
    } else if (rect.dx != kDestUseDefault && rect.dy != kDestUseDefault) {
        Rect destScreen = CvtToScreen(pageNo, rect);
        ScrollScreenToRect(pageNo, destScreen);
    }
}
