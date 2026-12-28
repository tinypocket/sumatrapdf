/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// define the following if you want shadows drawn around the pages
// #define DRAW_PAGE_SHADOWS

constexpr int kInvalidPageNo = -1;

struct Annotation;
struct PageRenderRequest;
enum class AnnotationType;

/* Describes many attributes of one page in one, convenient place */
struct PageInfo {
    /* data that is constant for a given page. page size in document units */
    RectF _mediaBox{};
    PageInfoState state = PageInfoState::Unknown;

    /* data that is calculated when needed. actual content size within a page (View target) */
    RectF contentBox{};

    /* data that changes when zoom and rotation changes */
    /* position and size within total area after applying zoom and rotation.
       Represents display rectangle for a given page.
       Calculated in DisplayModel::Relayout() */
    Rect pos{};

    /* data that changes due to scrolling. Calculated in DisplayModel::RecalcVisibleParts() */
    float visibleRatio; /* (0.0 = invisible, 1.0 = fully visible) */
    /* position of page relative to visible view port: pos.Offset(-viewPort.x, -viewPort.y) */
    Rect pageOnScreen{};

    // when zoomVirtual in DisplayMode is kZoomFitPage, kZoomFitWidth
    // or kZoomFitContent, this is per-page zoom level
    float zoomReal;

    bool isShown = false;

    // set to true if rendering this page failed (e.g. corrupt image data)
    bool failedToRender = false;
};

// the two edges of a page that smart margins trim, in page space
constexpr int kPageEdgeTop = 1;
constexpr int kPageEdgeBottom = 2;
constexpr int kPageEdgesAll = kPageEdgeTop | kPageEdgeBottom;

/* The current scroll state (needed for saving/restoring the scroll position) */
/* coordinates are in user space units (per page) */
struct ScrollState {
    ScrollState() = default;
    ~ScrollState() = default;
    ScrollState(int page, double x, double y);
    bool operator==(const ScrollState& other) const;

    double x = 0;
    double y = 0;
    int page = 0;
};

struct TextSelection;
struct TextSearch;
struct TextSel;
struct Synchronizer;

// TODO: in hindsight, zoomVirtual is not a good name since it's either
// virtual zoom level OR physical zoom level. Would be good to find
// better naming scheme (call it zoomLevel?)

/* Information needed to drive the display of a given document on a screen.
   You can think of it as a model in the MVC pardigm.
   All the display changes should be done through changing this model via
   API and re-displaying things based on new display information */
struct DisplayModel : DocController {
    DisplayModel(EngineBase* engine, DocControllerCallback* cb);
    DisplayModel(DisplayModel const&) = delete;
    DisplayModel& operator=(DisplayModel const&) = delete;

    ~DisplayModel() override;

    // meta data
    Str GetFilePath() const override;
    Str GetDefaultFileExt() const override;
    int PageCount() const override;
    TempStr GetPropertyTemp(DocProp prop) override;

    // page navigation (stateful)
    int CurrentPageNo() const override;
    void GoToPage(int pageNo, bool addNavPoint) override;
    bool CanNavigate(int dir) const override;
    void Navigate(int dir) override;

    // view settings
    void SetDisplayMode(DisplayMode mode, bool keepContinuous = false) override;
    DisplayMode GetDisplayMode() const override;
    void SetInPresentation(bool enable) override;
    void SetZoomVirtual(float zoom, Point* fixPt) override;
    float GetZoomVirtual(bool absolute = false) const override;
    float GetNextZoomStep(float towards) const override;
    void SetViewPortSize(Size size) override;

    // table of contents
    TocTree* GetToc() override;
    void ScrollTo(int pageNo, RectF rect, float zoom) override;
    bool HandleLink(IPageDestination*, ILinkHandler*) override;
    IPageDestination* GetNamedDest(Str name) override;

    void GetDisplayState(FileState* fs) override;
    // asynchronously calls saveThumbnail (fails silently)
    void CreateThumbnail(Size size, const OnBitmapRendered* saveThumbnail) override;

    // page labels (optional)
    bool HasPageLabels() const override;
    TempStr GetPageLabeTemp(int pageNo) const override;
    int GetPageByLabel(Str label) const override;

    // common shortcuts
    bool ValidPageNo(int pageNo) const override;
    bool GoToNextPage() override;
    bool GoToPrevPage(bool toBottom = false) override;
    bool GoToFirstPage() override;
    bool GoToLastPage() override;

    // for quick type determination and type-safe casting
    DisplayModel* AsFixed() override;

    // the following is specific to DisplayModel

    EngineBase* GetEngine() const;
    Kind GetEngineType() const;

    // controller-specific data (easier to save here than on MainWindow)
    Kind engineType = nullptr;

    Synchronizer* pdfSync = nullptr;

    TextSelection* textSelection = nullptr;
    // access only from Search thread
    TextSearch* textSearch = nullptr;

    PageInfo* GetPageInfo(int pageNo) const;
    RectF PageMediaBox(int pageNo) const;
    // The part of a page actually shown. Equals the media box unless "smart
    // margins" is on, which trims the blank band above and below the content so
    // less scrolling is needed to reach the next page. Layout, rendering and
    // coordinate mapping must ALL use this, or the page renders at one size
    // into a rect of another and every hit-tested thing (selection, links,
    // annotations, search highlights) shifts by the trimmed margin.
    RectF PageDisplayBox(int pageNo) const;
    // what the trims alone make of the page, before any edge the user expanded
    // back is restored
    RectF PageTrimmedBox(int pageNo, RectF media) const;
    // Smart margins can only be as good as the engine's content box, and on
    // some documents that under-reports and clips real content. So a trimmed
    // edge can be given back individually, and the rest stay trimmed. Top and
    // bottom are separate: the footer of one page and the header of the next
    // are one gap on screen, and are opened together (see Canvas.cpp).
    // Edges are in page space, as kPageEdgeTop | kPageEdgeBottom masks.
    int PageMarginTrimmedEdges(int pageNo) const;
    int PageMarginExpandedEdges(int pageNo) const;
    void SetPageMarginExpanded(int pageNo, int edges, bool expanded);
    // device-space offset of the display box within the media box at this
    // zoom/rotation; zero unless smart margins trimmed something
    PointF PageCropOffset(int pageNo, float zoom) const;

    /* current rotation selected by user */
    int GetRotation() const;
    float GetZoomReal(int pageNo) const;
    void Relayout(float zoomVirtual, int rotation);
    // edges the user un-trimmed by hand (see PageDisplayBox)
    struct MarginExpansion {
        int pageNo = 0;
        int edges = 0;
    };
    Vec<MarginExpansion> marginExpanded;
    // the smart-margin prefs the current layout was computed with; a tab
    // whose layout predates a toggle is relaid out when it is shown again
    bool layoutSmartMargins = false;
    // the zoom the reader had before the Smart Width button's first tap, which
    // its third tap goes back to (0 when there is none to go back to)
    float zoomBeforeSmartWidth = 0.0f;
    bool layoutSmartHeaderFooter = false;
    bool layoutHideFootnotes = true;
    // Manual header/footer trim, as a fraction of each page's height. Set in
    // the "Trim headers & footers" dialog and remembered per document. Unlike
    // the automatic trim this needs nothing from the page - no text, no content
    // box - so it works on scans and on dense notation where nothing can be
    // read. 0 means no trim.
    float manualTrimTop = 0.0f;
    float manualTrimBottom = 0.0f;
    void SetManualTrim(float top, float bottom);
    // What the automatic pass would trim, as fractions of page height, for the
    // manual dialog to open on. False when it found nothing to propose.
    bool SuggestHeaderFooterTrim(float* topOut, float* bottomOut) const;
    RectF ApplyManualTrim(RectF box, RectF media) const;
    // Running header/footer bands, in points measured down from the top of the
    // media box and up from its bottom. Detected once per document from a
    // sample of pages; 0 means "none found". smartHfChecked means only "the
    // bands were looked for" - a margin scan with header detection off leaves
    // it false. See DetectRunningHeaderFooter.
    mutable bool smartHfChecked = false;
    mutable float smartHfTopPt = 0.0f;
    mutable float smartHfBottomPt = 0.0f;
    void DetectRunningHeaderFooter() const;
    // where one page's real text sits, and whether that page actually carries
    // the running header/footer the document was found to have
    struct PageBody {
        float top = 0.0f;
        float bottom = 0.0f;
        bool hasHeader = false;
        bool hasFooter = false;
        // where the header / footer (with a rule that goes with it) ends: the
        // blank padding kept around the body must not reach back into it
        float limitTop = 0.0f;
        float limitBottom = 0.0f;
        // what was taken for a footer is, or has in it, a footnote
        bool hasFootnote = false;
    };
    bool PageBodyBand(int pageNo, PageBody* out) const;
    // Per-page bands are found by extracting each page's text, which is far
    // too slow to do for every page inside a layout. A background scan
    // (StartSmartMarginScan) fills this in; until a page's entry is in, it is
    // trimmed to its content box only, and the layout is redone once when the
    // scan lands.
    struct PageBodyCache {
        u8 state = 0; // 0 pending, 1 no band (leave the page alone), 2 band
        bool hasHeader = false;
        bool hasFooter = false;
        float top = 0.0f;
        float bottom = 0.0f;
        float limitTop = 0.0f;
        float limitBottom = 0.0f;
        // the engine's content box, which is as slow to get as the text and
        // so comes from the same scan (PageInfo::contentBox is set from it)
        RectF contentBox{};
        // With hasFootnote, the same for when footnotes are to stay visible:
        // whether a footer is left under the footnote, and where the body, now
        // with the footnote, ends. Both are kept so the switch needs no scan.
        bool hasFootnote = false;
        bool noteHasFooter = false;
        float noteBottom = 0.0f;
        float noteLimitBottom = 0.0f;
    };
    mutable Vec<PageBodyCache> pageBodies;
    mutable int smartScanGen = 0;
    mutable bool smartScanRunning = false;
    void StartSmartMarginScan() const;
    // prefs changed: forget the bands; the next layout starts a fresh scan.
    // Without rescan only what was rendered for the old crop is dropped.
    void InvalidateSmartMargins(bool rescan = true);

    Rect GetViewPort() const;
    bool IsHScrollbarVisible() const;
    bool IsVScrollbarVisible() const;
    bool NeedHScroll() const;
    bool NeedVScroll() const;
    bool CanScrollRight() const;
    bool CanScrollLeft() const;
    bool CanScrollDown() const;
    bool CanScrollUp() const;
    // true when the view is at the bottom and GoToNextPage would fail
    bool IsAtDocumentEnd() const;
    Size GetCanvasSize() const;

    bool PageShown(int pageNo) const;
    bool PageVisible(int pageNo) const;
    bool PageVisibleNearby(int pageNo) const;
    int FirstVisiblePageNo() const;
    bool FirstBookPageVisible() const;
    bool LastBookPageVisible() const;

    void ScrollXTo(int xOff);
    void ScrollXBy(int dx);
    void ScrollYTo(int yOff);
    void ScrollYBy(int dy, bool changePage);

    int yOffset();

    /* a "virtual" zoom level. Can be either a real zoom level in percent
       (i.e. 100.0 is original size) or one of virtual values kZoomFitPage,
       kZoomFitWidth or kZoomFitContent, whose real value depends on draw area size */
    void RotateBy(int rotation);

    Str GetTextInRegion(int pageNo, RectF region) const;
    bool IsOverText(Point pt);
    IPageElement* GetElementAtPos(Point pt, int* pageNoOut);
    Annotation* GetAnnotationAtPos(Point pt, Annotation*);
    Annotation* GetWidgetAtPos(Point pt);

    int GetPageNoByPoint(Point pt) const;
    Point CvtToScreen(int pageNo, PointF pt);
    Rect CvtToScreen(int pageNo, RectF r);
    PointF CvtFromScreen(Point pt, int pageNo = kInvalidPageNo);
    RectF CvtFromScreen(Rect r, int pageNo = kInvalidPageNo);

    bool ShowResultRectToScreen(TextSel* res);
    bool ScrollScreenToRect(int pageNo, Rect rec);

    ScrollState GetScrollState();
    void SetScrollState(const ScrollState& state);

    void CopyNavHistory(DisplayModel& orig);

    void SetInitialViewSettings(DisplayMode displayMode, int newStartPage, Size viewPort, int screenDPI);
    void SetUiDpi(int dpi);
    void SetDisplayR2L(bool r2l);
    bool GetDisplayR2L() const;
    bool GoToPageHorizontal(bool toRight);

    bool ShouldCacheRendering(int pageNo) const;
    // called when we decide that the display needs to be redrawn
    void RepaintDisplay();

    bool InPresentation() const;

    void BuildPagesInfo();
    float ZoomRealFromVirtualForPage(float zoomVirtual, int pageNo) const;
    SizeF PageSizeAfterRotation(int pageNo, bool fitToContent = false) const;
    void ChangeStartPage(int startPage);
    Point GetContentStart(int pageNo) const;
    void RecalcVisibleParts() const;
    void RenderVisibleParts();
    void AddNavPoint();
    RectF GetContentBox(int pageNo) const;
    void CalcZoomReal(float zoomVirtual);
    void GoToPage(int pageNo, int scrollY, bool addNavPt = false, int scrollX = -1);
    bool GoToPrevPage(int scrollY);
    int GetPageNextToPoint(Point pt) const;

    EngineBase* engine = nullptr;

    /* an array of PageInfo, len of array is pageCount */
    PageInfo* pagesInfo = nullptr;

    DisplayMode displayMode{DisplayMode::Automatic};
    /* In non-continuous mode is the first page from a file that we're
       displaying.
       No meaning in continuous mode. */
    int startPage = 1;

    /* size of virtual canvas containing all rendered pages. */
    Size canvasSize;
    /* size and position of the viewport on the canvas (resp size of the visible
       part of the canvase available for content (totalViewPortSize minus scroll bars)
       (canvasSize is always at least as big as viewPort.Size()) */
    Rect viewPort;
    /* total size of view port (draw area), including scroll bars */
    Size totalViewPortSize;

    // WindowMargin / PageSpacing settings scaled to uiDpi (see SetUiDpi)
    WindowMargin windowMargin;
    Size pageSpacing;
    int uiDpi = 96;

    /* real zoom value calculated from zoomVirtual. Same as
       zoomVirtual * 0.01 * dpiFactor
       except for kZoomFitPage, kZoomFitWidth and kZoomFitContent */
    float zoomReal{kInvalidZoom};
    float zoomVirtual{kInvalidZoom};
    int rotation = 0;
    /* dpi correction factor by which _zoomVirtual has to be multiplied in
       order to get _zoomReal */
    float dpiFactor{1.0f};
    float presZoomVirtual{kInvalidZoom};
    DisplayMode presDisplayMode{DisplayMode::Automatic};

    Vec<ScrollState> navHistory;
    /* index of the "current" history entry (to be updated on navigation),
       resp. number of Back history entries */
    int navHistoryIdx = 0;

    /* Stable-view nav point tracking (see DisplayModel.cpp): a view the user
       dwelled on is committed into navHistory by the next view change, so
       Back / Forward also work for plain scrolling and page turns, not just
       for ToC / link / bookmark jumps (which call AddNavPoint() directly) */
    struct StableNavPointState {
        ScrollState pending;
        ScrollState lastCommitted;
        DWORD64 pendingTick = 0;
        bool hasPending = false;
        bool hasLastCommitted = false;
        /* set while SetScrollState() restores a view (session restore,
           Back / Forward themselves) so the restore isn't recorded */
        bool suppress = false;
    } stableNavPoint;

    /* whether to display pages Left-to-Right or Right-to-Left.
       this value is extracted from the PDF document */
    bool displayR2L = false;

    /* when we're in presentation mode, _pres* contains the pre-presentation values */
    bool inPresentation = false;

    /* allow resizing a window without triggering a new rendering (needed for window destruction) */
    bool pauseRendering = false;

    void RenderFinished(PageRenderRequest* req);
    void RenderFinishedAsync(PageRenderRequest* req);
};

extern bool gPredictiveRender;

// The smart-margin scan's result is remembered on disk, keyed by the document's
// path, size and timestamp, so a long book is read once rather than on every
// open. Drops that entry, for the ⋯ menu's "Rescan margins".
void ForgetSmartMarginCache(Str docPath);
