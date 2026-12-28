/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// by value below (Library scroll momentum); self-contained, no dependencies
#include "KineticScroll.h"

struct DoubleBuffer;
struct DrawModeState;
struct ContentEditState;
struct Edit;
struct WebviewWnd;
struct LinkHandler;
struct StressTest;
class SumatraUIAutomationProvider;
struct FrameRateWnd;
struct ReadAloudPlaybackBar;
struct LabelWithCloseWnd;
struct Splitter;
struct Tooltip;
struct TreeView;
struct SelectionToolbar;
struct RailWnd;
struct TouchBrowser;
struct TopBarWnd;
struct ILayout;
struct Spacer;
struct DropDown;
struct Checkbox;
struct Button;
struct TabsCtrl;
struct TocTree;
struct TocItem;
struct FindBarWnd;
struct FindWindowWnd;
struct DisplayModel;

// one link numbered by keyboard link following (CmdToggleKeyboardLinkFollowing).
// stored in page coordinates so the badges stay glued to their links while
// scrolling, between the debounced recomputes
struct KeyboardLinkTarget {
    int pageNo = 0;
    RectF rect;
};

// one search match with a text snippet around it, for the floating results list
struct FindMatch {
    int startPage = 0;
    int startGlyph = 0;
    int endPage = 0;
    int endGlyph = 0;
    Str snippet; // UTF-8, owned (freed when findMatches is rebuilt)
};

// factor by how large the non-maximized caption should be in relation to the tabbar
#define kCaptionTabBarDyFactor 1.0f

// gap in pixels between top of caption and tabs; this area allows dragging the window
#define kCaptionTopPadding 8

enum CaptionButtons {
    CB_BTN_FIRST = 0,
    CB_MINIMIZE = CB_BTN_FIRST,
    CB_MAXIMIZE,
    CB_RESTORE,
    CB_CLOSE,
    CB_MENU,
    CB_UPDATE,
    CB_SYSTEM_MENU,
    CB_NAV_BACK,
    CB_NAV_FORWARD,
    // the document name beside Back / Forward, a drop-down that opens the
    // open-documents switcher (touch chrome with tabs off)
    CB_DOC_SWITCH,
    CB_BTN_COUNT
};

struct ButtonInfo {
    int id = -1; // CaptionButtons value
    Rect rect{};
    bool highlighted = false;
    bool pressed = false;
    bool inactive = false;
    bool visible = true;
    bool navEnabled = false; // CB_NAV_BACK / CB_NAV_FORWARD: history has somewhere to go
    ButtonInfo() = default;
};

struct IPageElement;
struct PageDestination;
struct TocItem;
struct DocController;
struct DocControllerCallback;
struct ChmModel;
struct MarkdownModel;
struct DisplayModel;
struct WindowTab;

struct Annotation;
class EngineBase;
struct Pixmap;
struct ILinkHandler;
struct RefHoverState;

// Current action being performed with a mouse
enum class MouseAction {
    None = 0,
    Dragging,
    Selecting,
    Scrolling,
    SelectingText
};

// Edge / corner / interior of a rectangular selection for move/resize
// (mirrors crop handles in the save-crop-resize image dialog).
enum class SelectionDragEdge {
    None = 0,
    Left,
    Right,
    Top,
    Bottom,
    TopLeft,
    TopRight,
    BottomLeft,
    BottomRight,
    Move,
};

enum PresentationMode {
    PM_DISABLED = 0,
    PM_ENABLED,
    PM_BLACK_SCREEN,
    PM_WHITE_SCREEN
};

// WM_GESTURE handling
struct TouchState {
    bool panStarted = false;
    POINTS panPos{};
    int panScrollOrigX = 0;
    float zoomIntermediate = 0;
};

enum class TouchPanelMode {
    Bookmarks = 0,
    Thumbnails,
    Search,
    Annotations,
    Attachments,
    // "PDF favorites": saved pages across every document, grouped by file
    Favorites,
};

enum class TouchView {
    Doc = 0,
    // deprecated: the Recent surface is now the Library's first sidebar row.
    // Nothing navigates here any more (SetTouchView maps it to Library)
    Home,
    Library,
    Web,
};

/* Describes position, the target (URL or file path) and infotip of a "hyperlink" */
struct StaticLink {
    Rect rect;
    Str target;
    Str tooltip;

    explicit StaticLink(Rect rect, Str target, Str infotip = nullptr);
    StaticLink() = default;
    ~StaticLink();
};

/* Describes information related to one window with (optional) a document
   on the screen */
struct MainWindow {
    explicit MainWindow(HWND hwnd);
    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;
    ~MainWindow();

    // TODO: error windows currently have
    //       !IsAboutWindow() && !IsDocLoaded()
    //       which doesn't allow distinction between PDF, XPS, etc. errors
    bool IsCurrentTabAbout() const;
    bool IsDocLoaded() const;
    bool HasDocsLoaded() const;

    DisplayModel* AsFixed() const;
    ChmModel* AsChm() const;
    MarkdownModel* AsMarkdown() const;

    // TODO: use CurrentTab()->ctrl instead
    DocController* ctrl = nullptr; // owned by CurrentTab()

    WindowTab* currentTabTemp = nullptr; // points into tabs
    WindowTab* CurrentTab() const;
    int TabCount() const;
    Vec<WindowTab*> Tabs() const;
    WindowTab* GetTab(int idx) const;
    int GetTabIdx(WindowTab*) const;

    HWND hwndFrame = nullptr;
    HWND hwndCanvas = nullptr;

    HWND hwndReBar = nullptr;
    HWND hwndToolbar = nullptr;
    HWND hwndMenuReBar = nullptr;
    HWND hwndMenuToolbar = nullptr;
    // hwndFindEdit is the search input; it lives inside the floating findBar
    // (Chrome-style), not in the toolbar
    HWND hwndFindEdit = nullptr;
    FindBarWnd* findBar = nullptr;       // compact toolbar overlay
    FindWindowWnd* findWindow = nullptr; // floating window variant (SearchUIFloating)
    HWND hwndPageLabel = nullptr;
    HWND hwndPageEdit = nullptr;
    HWND hwndPageBg = nullptr;
    HWND hwndPageTotal = nullptr;

    // the icon rail along the left edge, left of the sidebar (see Rail.cpp)
    RailWnd* railWnd = nullptr;
    HWND hwndRail = nullptr;
    TouchView touchView = TouchView::Doc;
    TouchPanelMode touchPanelMode = TouchPanelMode::Bookmarks;
    bool touchSidebarCollapsed = false;
    HWND hwndTouchSidebarCollapse = nullptr;

    // the in-product web browser shown for TouchView::Web (see SimpleBrowserWindow.cpp)
    TouchBrowser* touchBrowser = nullptr;
    // Back / Forward across places, not just within one document: a browser
    // tab, the Library, a document tab. See NoteNavPlace in SumatraPDF.cpp.
    // Tabs are remembered by serial, never by pointer: a closed tab's entry
    // then simply finds nothing (and is skipped) instead of pointing at freed
    // memory or at a new tab allocated at the same address.
    struct NavPlace {
        TouchView view = TouchView::Library;
        int tabSerial = 0;    // TouchView::Doc: WindowTab::serial
        int webTabSerial = 0; // TouchView::Web: the browser tab's serial; 0 = browser had no tab yet
        int enterNavIdx = -1; // the document's navHistoryIdx when we arrived
        int leaveNavIdx = -1; // ... and when we last left it
    };
    Vec<NavPlace> navPlaces;
    int navPlaceIdx = -1; // -1 only while navPlaces is empty
    // set while Back / Forward switch places, so the switch isn't recorded as a new one
    bool navPlaceMoving = false;
    // the last non-document view the user was in (Library / Web), so
    // closing the last document returns to where they came from
    TouchView lastNonDocView = TouchView::Library;

    // custom-drawn top bar; replaces the rebar toolbar with the rail chrome
    TopBarWnd* topBarWnd = nullptr;
    HWND hwndTopBar = nullptr;

    // state related to table of contents (PDF bookmarks etc.)
    HWND hwndTocBox = nullptr;
    HWND hwndTocSticky = nullptr;
    Str tocStickyText;
    UINT_PTR tocBoxSubclassId = 0;

    LabelWithCloseWnd* tocLabelWithClose = nullptr;
    Edit* tocFilterEdit = nullptr;
    TreeView* tocTreeView = nullptr;
    Str touchBookmarkSearchQuery;
    Str touchDocumentSearchQuery;
    TocTree* tocFilteredTree = nullptr;
    // VBox(label, filter edit, tree); owns those three controls and lays them
    // out in hwndTocBox
    ILayout* tocLayout = nullptr;

    // whether the current tab's ToC has been loaded into the tree
    bool tocLoaded = false;
    // A query typed into the touch Search pane before the document had
    // finished opening: kept here and run as soon as it has (see
    // TouchSearchRunPending), instead of coming back with no matches.
    Str touchSearchPending;
    // the bookmarks tree is in its smaller font (the pane is narrow, see
    // TouchSidebarCompactDx)
    bool tocCompact = false;
    // whether the ToC sidebar is currently visible
    // set to temporarily disable UpdateTocSelection
    bool tocKeepSelection = false;
    // Non-owning TOC items that match the current page (same page as best match
    // plus ancestors). Used when gShowAllMatchingTOC to multi-highlight; the
    // tree still has a single selection (the best match). Cleared with the TOC.
    Vec<TocItem*> tocMatchingItems;
    // width of the toc/favorites sidebar; the source of truth for layout
    // (the toc box window can be hidden and its rect stale, e.g. when only
    // favorites are showing). 0 = not laid out yet
    int sidebarDx = 0;

    // state related to favorites
    HWND hwndFavBox = nullptr;
    LabelWithCloseWnd* favLabelWithClose = nullptr;
    Edit* favFilterEdit = nullptr;
    TreeView* favTreeView = nullptr;
    // VBox(label, filter edit, tree); owns those controls and lays them out in hwndFavBox
    ILayout* favLayout = nullptr;
    Vec<FileState*> expandedFavorites;

    // AI chat sidebar (right side); a single set of controls shared by all
    // providers (Claude Code, Grok Build, OpenAI Codex), see AIChatPanel.cpp
    HWND hwndAiChatBox = nullptr;
    UINT_PTR aiChatBoxSubclassId = 0;
    LabelWithCloseWnd* aiChatLabel = nullptr;
    DropDown* aiChatSessionCombo = nullptr;
    DropDown* aiChatModelCombo = nullptr;
    DropDown* aiChatOptionCombo = nullptr; // effort / sandbox
    Checkbox* aiChatCheckbox = nullptr;    // skip permissions / always approve / skip sandbox
    Button* aiChatStopBtn = nullptr;
    Edit* aiChatInput = nullptr;
    WebviewWnd* aiChatWebView = nullptr;
    bool aiChatWebViewReady = false;
    Splitter* aiChatSplitter = nullptr;
    // VBox(label, session combo, webview slot, input row, options row);
    // owns those controls and lays them out in hwndAiChatBox
    ILayout* aiChatLayout = nullptr;
    // the webview is created lazily; this spacer reserves its area in the layout
    Spacer* aiChatWebViewSlot = nullptr;
    // provider (AIChatBackend value) the panel content is configured for; -1 = none
    int aiChatProvider = -1;

    // width of the AI chat sidebar
    int aiChatDx = 0;

    // vertical splitter for resizing left side panel
    Splitter* sidebarSplitter = nullptr;

    // horizontal splitter for resizing favorites and bookmars parts
    Splitter* favSplitter = nullptr;

    TabsCtrl* tabsCtrl = nullptr;
    bool tabsVisible = false;
    bool tabsInTitlebar = false;

    // per-monitor DPI of hwndFrame (from WM_DPICHANGED wParam). Used so UI
    // chrome can refresh at the destination scale even while GetDpiForWindow
    // still lags during a cross-monitor drag.
    int frameDpi = 0;
    // defer expensive chrome rebuild while the user is dragging/resizing;
    // finish on WM_EXITSIZEMOVE via a posted settle message
    bool deferDpiChromeRefresh = false;
    bool dpiChromeRefreshPending = false;
    // keeps the sequence of tab selection. This is needed for restoration
    // of the previous tab when the current one is closed. (Points into tabs.)
    Vec<WindowTab*>* tabSelectionHistory = nullptr;

    ButtonInfo captionBtn[CB_BTN_COUNT];
    bool isMenuOpen = false;
    Rect captionRect{};
    // where the document name is drawn in the slim caption (empty otherwise)
    Rect titleRect{};

    Tooltip* infotip = nullptr;

    HMENU menu = nullptr;

    DoubleBuffer* buffer = nullptr;

    MouseAction mouseAction = MouseAction::None;
    bool dragRightClick = false; // if true, drag was initiated with right mouse click
    bool dragStartPending = false;
    bool textDragPending = false;  // true when mouse down on selected text, waiting for drag
    bool imageDragPending = false; // true when mouse down on image, waiting for drag
    IPageElement* imageDragElement = nullptr;
    int imageDragPageNo = -1; // page of imageDragElement for screen-rect / hotspot

    /* when dragging the document around, this is previous position of the
       cursor. A delta between previous and current is by how much we
       moved */
    Point dragPrevPos;
    /* when dragging, mouse x/y position when dragging was started */
    Point dragStart;

    Size annotationBeingMovedSize;
    Point annotationBeingMovedOffset;
    HBITMAP bmpMovePattern = nullptr;
    HBRUSH brMovePattern = nullptr;
    Annotation* annotationBeingDragged = nullptr;

    // Vars for resizing annotations
    int resizeHandle = 0; // ResizeHandle enum casted to int
    bool annotationBeingResized = false;
    RectF annotationOriginalRect;

    /* when moving the document by middle-click auto-scroll, this keeps track of
       the speed (in pixels per 20ms) at which we should scroll, which depends on
       the distance of the mouse from the point where the user middle clicked.
       xScrollAccum/yScrollAccum carry the fractional pixels between timer ticks
       so the movement is smooth (issue #2693). */
    float xScrollSpeed = 0;
    float yScrollSpeed = 0;
    float xScrollAccum = 0;
    float yScrollAccum = 0;

    // true while selecting and when CurrentTab()->selectionOnPage != nullptr
    bool showSelection = false;
    // true while a text selection started by double-clicking a word is being
    // dragged, so the selection extends a word at a time instead of a glyph
    bool selectingByWord = false;
    // selection rectangle in screen coordinates (only needed while selecting)
    Rect selectionRect;
    // size of the current rectangular selection in document units
    SizeF selectionMeasure;
    // move/resize of an existing rectangular selection (Ctrl+drag region)
    SelectionDragEdge selectionDragEdge = SelectionDragEdge::None;
    // screen rect when the move/resize started (normalized)
    Rect selectionEditOrig;

    // a list of static links (mainly used for About and Frequently Read pages)
    Vec<StaticLink*> staticLinks;

    // home page thumbnail scrolling
    int homePageScrollY = 0;
    int homeOpenScrollX = 0;
    int homeOpenScrollMaxX = 0;
    Rect homeOpenCarouselRect;
    // keyboard-selected home page entry (index into the filtered list),
    // -1 when there's nothing to select. Enter opens it (issue #1136)
    int homePageSelIdx = 0;
    // grid column remembered when Up moves focus from the first thumbnail row
    // into the search box; Down restores it (clamped to the current column count)
    int homePageSearchReturnCol = 0;

    // home page search filter
    HWND hwndHomeSearch = nullptr;
    // remembers the search query while the edit control is destroyed
    // (e.g. when a document tab is active)
    Str homeSearchQuery;
    // set while that saved query is being put back into a newly created edit:
    // the EN_CHANGE it sends is not the user typing, and must not reset the
    // view (see EnsureHomeSearchCreated)
    bool homeSearchRestoring = false;
    // the view the live search box belongs to, so its text is saved back into
    // that view's slot even if the view has already changed
    TouchView homeSearchOwner = TouchView::Library;
    // a pinch in progress on the Library: the finger distance it started at and
    // the card zoom at that moment, so the gesture scales against its own start
    float libraryPinchStart = 0.0f;
    float libraryPinchZoom = 100.0f;
    int librarySelectedFolder = 0;
    Str librarySelectedFolderPath;
    // the Library sidebar's "Recent" row is selected: the content pane shows
    // the recently opened / pinned / currently open files instead of a folder.
    // It's the default so opening the Library lands on something useful.
    bool libraryRecentSelected = true;
    // the sidebar's search-results "N Files" row is selected: the content
    // pane shows every file the current query matches instead of a folder.
    // Cleared whenever a folder or Recent is chosen, or the query changes.
    bool librarySearchFilesSelected = false;
    // "Show in Library folder" from a search result: the file's card is
    // outlined in its folder and scrolled into view once (the pending flag)
    Str libraryHighlightFilePath;
    bool libraryHighlightScrollPending = false;
    StrVec libraryExpandedFolderPaths;
    Str librarySearchQuery;
    // Folders search is restricted to, chosen from the picker opened off the
    // search box's filter button. Empty means unrestricted (search
    // everywhere), which is the default and how most searches are meant to
    // work - this exists for the rare case of a broad query inside a library
    // with folders the reader knows are irrelevant to it.
    StrVec librarySearchFolderScope;
    bool librarySearchScopePickerOpen = false;
    // the picker's tree starts collapsed to the roots; these are opened
    StrVec librarySearchScopeExpanded;
    int librarySearchScopeScrollY = 0;
    int librarySearchScopeScrollMaxY = 0;
    Str libraryRowMenuPath;
    // Which of a folder's two possible rows opened the menu: pinned
    // folders are drawn once in PINNED and again at their ordinary place in
    // the tree, both sharing the same path, so the path alone can't say
    // which row's "..." to anchor the popup to.
    bool libraryRowMenuFromPinned = false;
    bool libraryManageFoldersOpen = false;
    bool libraryListView = false;
    int libraryTreeScrollY = 0;
    int libraryTreeScrollMaxY = 0;
    int libraryFilesScrollY = 0;
    int libraryFilesScrollMaxY = 0;
    // Momentum for the two Library columns. The ScrollY fields above stay the
    // value everything paints from; these drive them (see HomePageKineticTick).
    KineticScroll libraryTreeKs;
    KineticScroll libraryFilesKs;
    // Library back/forward history. Each entry is a folder path, or
    // kLibraryNavRecent for the Recent surface. libraryNavPos indexes the
    // current spot; going back moves it down rather than truncating, so
    // forward stays available until a new destination is chosen.
    StrVec libraryNavStack;
    int libraryNavPos = -1;
    // Library hover/press feedback lives in HomePage.cpp rather than here: the
    // AnimVal/AnimTimer types would drag wingui/Anim.h into this header, and
    // these headers have no include guards (they rely on a fixed include
    // order), so anything including both would double-define its constants.
    // set while replaying an entry, so applying it doesn't push it again
    bool libraryNavReplaying = false;
    int librarySidebarDx = 0;
    bool librarySidebarResizing = false;
    int librarySidebarResizeStartX = 0;
    int librarySidebarResizeStartDx = 0;

    // Direct-pointer panning for the touch Home/Library surfaces.
    UINT32 touchAboutPointerId = 0;
    UINT32 touchAboutSecondPointerId = 0;
    Point touchAboutPointerPos;
    Point touchAboutSecondPointerPos;
    // a press on the dots between two pages: a tap opens that gap, a hold all
    bool marginPressOn = false;
    bool marginPressIsTouch = false;
    bool marginPressByFinger = false; // also the click Windows makes of a tap
    bool marginHoldDone = false;      // the hold did its work; what Windows makes of the release is not for the page
    Point marginPressPt;
    int touchAboutPanArea = 0;
    int touchAboutPanAxis = 0;
    Point touchAboutPanStart;
    int touchAboutPanStartX = 0;
    int touchAboutPanStartY = 0;
    bool touchAboutPanMoved = false;
    bool touchAboutSuppressMouseUp = false;

    bool isToolbarVisible = false;
    // overlay toolbar mode: the toolbar floats over the page (doesn't reserve
    // space) and is only revealed when the mouse is near the top
    bool isToolbarOverlay = false;
    bool toolbarOverlayShown = false;
    // a hide of the overlay toolbar is scheduled (after kDelayToolbarHide)
    bool toolbarOverlayHidePending = false;
    bool isFullScreen = false;
    PresentationMode presentation = PM_DISABLED;
    int windowStateBeforePresentation = 0;
    bool suppressFrameRedraw = false;
    // whether BeginFrameRedrawSuppression sent WM_SETREDRAW FALSE (it doesn't
    // for a hidden frame: WM_SETREDRAW TRUE would show the window)
    bool frameRedrawSuppressSent = false;

    long nonFullScreenWindowStyle = 0;
    Rect nonFullScreenFrameRect;

    Rect canvasRc; // size of the canvas (excluding any scroll bars)

    // deferred, coalesced UI update (WM_UPDATE_UI; see ScheduleUiUpdate):
    // multiple relayout/repaint requests before the message pump runs are
    // handled in one pass. `layout` is a snapshot of everything that affects
    // frame layout; RelayoutFrame skips when it's unchanged (force a relayout
    // by resetting it to {})
    struct UIState {
        struct Layout {
            Rect rc;
            int dpi = 0;
            int presentation = 0;
            int touchView = 0;
            bool tabsInTitlebar = false;
            bool isFullScreen = false;
            bool tabsVisible = false;
            bool isToolbarVisible = false;
            bool tocVisible = false;
            bool showFavorites = false;
            // full-window Favorites tab vs. sidebar panel: different geometry
            bool favoritesAsTab = false;
            bool showMenuBarRebar = false;
            bool railVisible = false;
            bool phoneLayout = false;
            bool touchSidebarCollapsed = false;
            bool aiChatVisible = false;
            int aiChatDx = 0;
        };
        Layout layout; // last applied layout state
        // desired visibility of the sidebar / AI chat panels; applied
        // (HwndSetVisible) by RelayoutFrame
        bool tocVisible = false;
        bool favVisible = false;
        bool aiChatVisible = false;
        bool updatePending = false; // a WM_UPDATE_UI is queued
        bool toolbarDirty = false;  // repaint the toolbar on the next update
        bool tabsDirty = false;     // repaint the tab bar on the next update
        bool sidebarDirty = false;  // repaint toc/favorites boxes on the next update
        // RelayoutFrame args for the pending update: updateToolbars is the OR
        // of all pending requests, sidebarDx is last-request-wins (-1 = keep
        // the current sidebar width)
        bool updateToolbars = false;
        int sidebarDx = -1;
    };
    UIState uiState;

    int currPageNo = 0; // cached value, needed to determine when to auto-update the ToC selection

    // User wants the page-info tip (I key / CmdTogglePageInfo). Survives tab
    // switches and visits to Home/About where the notification cannot show
    // (issue #4454); restored when a document tab is active again.
    bool pageInfoWanted = false;

    // overlay scrollbars (used when scrollbars mode is "smart" or "overlay")
    struct OverlayScrollbar* overlayScrollV = nullptr;
    struct OverlayScrollbar* overlayScrollH = nullptr;

    int wheelAccumDelta = 0;
    UINT_PTR delayedRepaintTimer = 0;

    ThreadHandle printThread = nullptr;
    bool printCanceled = false;

    ThreadHandle findThread = nullptr;
    bool findCancelled = false;
    bool findMatchCase = false;
    bool findMatchWholeWord = false;
    // find-as-you-type is debounced: a WM_TIMER on hwndFrame fires the actual
    // search a short while after the last keystroke (see SearchAndDDE.cpp).
    // true while that timer is armed and hasn't fired yet.
    bool findDebouncePending = false;

    // find bar "n / m" match counter (see SearchAndDDE.cpp). The positions of all
    // matches for findCountText are cached so prev/next is instant; a background
    // thread (re)builds the cache when the search term or match-case changes.
    ThreadHandle findCountThread = nullptr;
    AtomicInt findCountEpoch = 0;
    Str findCountText;
    bool findCountMatchCase = false;
    bool findCountMatchWholeWord = false;
    bool findCountValid = false;
    // the scan stopped at kMaxFindCount matches; the real total is higher
    // (shown as "n / m+")
    bool findCountCapped = false;
    void* findCountEngine = nullptr; // engine the cache was built for (compared, never deref'd)
    // (page<<32 | startOffset) of each match, in scan order (the scan starts
    // at the page current at the time and wraps around)
    Vec<u64> findCountPositions;
    // a newer count request that arrived while a scan was running; the running
    // worker picks it up when it finishes (coalesces rapid typing to one scan)
    Str findCountPendingText;
    bool findCountPendingMatchCase = false;
    bool findCountPendingMatchWholeWord = false;
    // per-match positions (and optional snippets for the floating results list);
    // also used by PaintAllFindMatches to highlight every find hit (see SearchAndDDE.cpp)
    Vec<FindMatch> findMatches;
    bool findCountHasSnippets = false;

    // Render state for the touch thumbnail panel. The bitset is reset when
    // the active display model changes, so each visible page is queued once.
    DisplayModel* touchThumbnailDm = nullptr;
    // The Pages panel's own thumbnails. They used to live in the shared render
    // cache, which the document view evicts as soon as it renders anything
    // else - so after a few taps every card went blank. These are rendered
    // once and owned here until the document changes.
    struct TouchThumb {
        int pageNo = 0;
        Pixmap* bmp = nullptr; // owned; freed with FreePixmap
    };
    Vec<TouchThumb> touchThumbs;
    Vec<int> touchThumbQueue; // pages waiting to be rendered, in request order
    bool touchThumbRendering = false;
    int touchPanelScrollY = 0;
    // momentum for the panel list (thumbnails, search results, annotations);
    // drives touchPanelScrollY, which is what the paint code reads
    KineticScroll touchPanelKs;
    UINT32 touchPanelPointerId = 0;
    Point touchPanelPointerStart;
    int touchPanelPointerStartScrollY = 0;
    bool touchPanelPointerMoved = false;
    // the finger landed on a list that was still coasting from a flick, so
    // this touch is catching the list rather than tapping a row
    bool touchPanelCaughtCoast = false;

    // state of in-page find in a browser-hosted (chm / markdown) webview (see
    // SearchAndDDE.cpp BrowserFind* functions); findMatches then holds (page,
    // in-page match index, snippet) built from the webview's all-pages sweep
    int browserFindGen = 0;         // generation; JS echoes it so stale async results are dropped
    int browserFindPageCurrent = 0; // 1-based current match on the current page (0: none)
    int browserFindCurrent = -1;    // index into findMatches of the current match (-1: none)
    // the touch Search panel's current match (index into findMatches, -1:
    // none); it walks the list itself, see TouchSearchGoTo
    int touchFindCurrent = -1;
    // search suggestions: the document's words, indexed in the background the
    // first time it is searched, and the completions offered for the word
    // being typed (see UpdateTouchSuggestions)
    struct DocWordIndex* touchWordIndex = nullptr;
    EngineBase* touchWordIndexEngine = nullptr; // identity only, never dereferenced
    bool touchWordIndexBuilding = false;
    StrVec touchSuggestions;
    int browserFindTotal = -1; // total matches across all pages (-1: sweep not done)
    Str browserFindTerm;       // owned; the term the current md find ran with

    // The Annotations panel's list. Gathering it loads every page, which on a
    // long document took seconds on the UI thread - and did it again on every
    // paint - so it runs on a worker thread and the result is cached here.
    // The pointers belong to the engine's page info, so the cache is keyed by
    // the engine it was gathered from and dropped when that changes.
    enum class TouchAnnotsState {
        NotLoaded,
        Loading,
        Loaded
    };
    TouchAnnotsState touchAnnotsState = TouchAnnotsState::NotLoaded;
    Vec<Annotation*> touchAnnots;
    EngineBase* touchAnnotsEngine = nullptr; // not owned; identity only, never dereferenced
    int touchAnnotsGen = 0;                  // a late result from a previous document is dropped
    u64 touchAnnotsStartedMs = 0;            // drives the waiting spinner's phase

    ILinkHandler* linkHandler = nullptr;
    // keyboard link following: when on, visible links are numbered 1..9 and
    // pressing a digit follows that link (see LinkFollow.cpp)
    bool linkFollowActive = false;
    Vec<KeyboardLinkTarget> linkFollowTargets;

    // keyboard text selection: a caret you move with the arrow keys to select
    // text without the mouse (see SelectTextKeyboard.cpp)
    bool textSelectModeActive = false;
    // in visual mode plain movement extends the selection (like Shift+arrows)
    bool textSelectModeVisual = false;
    bool textSelectCaretVisible = true; // toggled by the blink timer
    int textSelectPage = 0;             // caret position, 0 if not set yet
    int textSelectGlyph = 0;
    int textSelectAnchorPage = 0; // where the selection started
    int textSelectAnchorGlyph = 0;

    IPageElement* linkOnLastButtonDown = nullptr;
    Str urlOnLastButtonDown;
    Annotation* annotationUnderCursor = nullptr;
    RefHoverState* refHover = nullptr;
    // highlight rectangle for element under cursor during context menu (in page coordinates)
    RectF contextMenuHighlightRect{};
    int contextMenuHighlightPageNo = 0;
    Point contextMenuPt{};
    bool contextMenuPtValid = false;
    HBRUSH brControlBgColor = nullptr;
    HBRUSH brHomeSearchBg = nullptr;
    COLORREF homeSearchBgColor = CLR_INVALID;

    DocControllerCallback* cbHandler = nullptr;

    // Smooth mouse-wheel scrolling: exponential chase of scrollTargetY.
    // scrollAnimY is sub-pixel; only integer steps are applied to the view.
    int scrollTargetY = 0;
    double scrollAnimY = 0;
    LARGE_INTEGER scrollAnimLastTime{};
    bool scrollAnimActive = false;
    bool scrollAnimHiResTimer = false; // timeBeginPeriod(1) while animating

    // suppress Read Aloud user-scroll detection during programmatic follow scrolling
    mutable bool readAloudScrollFromCode = false;

    /* when doing a forward search, the result location is highlighted with
     * rectangular marks in the document. These variables indicate the position of the markers
     * and whether they should be shown. */
    struct {
        bool show = false; // are the markers visible?
        Vec<Rect> rects;   // location of the markers in user coordinates
        int page = 0;
        int hideStep = 0; // value used to gradually hide the markers
    } fwdSearchMark;

    StressTest* stressTest = nullptr;

    TouchState touchState;

    FrameRateWnd* frameRateWnd = nullptr;

    ReadAloudPlaybackBar* readAloudPlaybackBar = nullptr;

    // small floating toolbar shown after a text selection in fixed-page
    // floating selection actions bar (controlled by the SelectionToolbar setting)
    SelectionToolbar* selectionToolbar = nullptr;
    // a debounced show of the selection toolbar is waiting on its timer
    bool selectionToolbarShowPending = false;
    // draw mode (DrawMode.cpp): tools, the stroke in progress, undo
    DrawModeState* drawMode = nullptr;
    // "Edit page content" mode (ContentEdit.cpp)
    ContentEditState* contentEdit = nullptr;

    // set at the beginning of CloseWindow() to prevent
    // processing commands while closing (e.g. reentrancy
    // via modal dialogs pumping messages)
    bool isBeingClosed = false;

    SumatraUIAutomationProvider* uiaProvider = nullptr;

    void UpdateCanvasSize();
    Size GetViewPortSize() const;
    void RedrawAll(bool update = false) const;
    void RedrawAllIncludingNonClient() const;

    void ChangePresentationMode(PresentationMode mode);
    bool InPresentation() const;

    void Focus() const;

    void ToggleZoom() const;
    void MoveDocBy(int dx, int dy) const;

    void ShowToolTip(Str text, Rect& rc, bool multiline = false) const;
    // Track-mode tip at a fixed screen position (keyboard home-page selection).
    // maxRightScreen > 0 clamps the bubble so it does not extend past that x.
    void ShowToolTipAt(Str text, const Rect& rc, Point screenPos, bool multiline = false, int maxRightScreen = 0) const;
    void DeleteToolTip() const;

    bool CreateUIAProvider();
};

bool HasOpenedDocuments(MainWindow*);
void UpdateControlsColors(MainWindow*);
void ScheduleRepaint(MainWindow*, int delay);
void CreateMovePatternLazy(MainWindow*);
void ClearMouseState(MainWindow*);
bool IsRightDragging(MainWindow*);
MainWindow* FindMainWindowByTab(WindowTab*);
MainWindow* FindMainWindowByHwnd(HWND);
bool IsMainWindowValid(MainWindow*);
bool IsWindowTabValid(WindowTab*);
extern Vec<MainWindow*> gWindows;
void HighlightTab(MainWindow*, WindowTab*);
HWND GetHwndForNotification();

void RelayoutCaption(MainWindow* win);
void OpenSystemMenu(MainWindow* win);

// strips mupdf's "nameddest=" prefix from a remote link's destination name
// so it can be passed to GetNamedDest (issue #5642)
Str CleanRemoteDestName(Str destName);
