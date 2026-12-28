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
#include "DisplayModel.h"
#include "ScanMargins.h"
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

// A running header or footer is a line of text that sits by itself at the top
// or bottom of most pages - a page number, a chapter title, a book title. The
// engine's content box counts it as content, so smart margins keeps the whole
// band even though it carries nothing the reader is reading. Detecting it needs
// more than one page: a single page cannot tell a header apart from the first
// line of a paragraph.

// How a line starts, if that is how footnotes start.
enum class NoteMark : u8 {
    None,
    Number, // a plain number and then words: could be a page number and a title
    Symbol, // an asterisk or a dagger
    Raised, // a raised number: nothing else starts like that
};

// One horizontal band of text on a page, in page (unrotated, unzoomed) space.
struct TextLine {
    float top = 0.0f;
    float bottom = 0.0f;
    // The line's wording, reduced to its letters (lower case) and hashed, so
    // the same footer on another page gets the same key whatever its page
    // number or punctuation. A line of digits alone - a page number - gets
    // kPageNumberKey. 0: nothing to compare (a stray mark, punctuation).
    u32 key = 0;
    // while the key is being built
    u32 hash = 2166136261u;
    int nLetters = 0;
    bool hasDigit = false;
    // the line starts as a footnote does; only looked for near the page's end
    NoteMark mark = NoteMark::None;
};

constexpr u32 kPageNumberKey = 0x9e3779b9u;

static void AddToLineKey(TextLine& line, int c) {
    if (c <= 0) {
        return;
    }
    if (c >= '0' && c <= '9') {
        line.hasDigit = true;
        return;
    }
    if (c >= 0x10000 || !IsCharAlphaW((WCHAR)c)) {
        return;
    }
    WCHAR lower = (WCHAR)(uintptr_t)CharLowerW((LPWSTR)(uintptr_t)(WCHAR)c);
    line.hash = (line.hash ^ (u32)lower) * 16777619u; // FNV-1a
    line.nLetters++;
}

static void FinishLineKey(TextLine& line) {
    if (line.nLetters >= 2) {
        line.key = line.hash ? line.hash : 1;
    } else if (line.nLetters == 0 && line.hasDigit) {
        line.key = kPageNumberKey;
    }
}

// Two candidate bands are "the same header" when they sit at the same height.
// Wording is deliberately NOT compared: in a book divided into sections the
// running header carries the section's name, so it reads differently on every
// sampled page while being the same header throughout.
static bool SameBand(const TextLine& a, const TextLine& b) {
    constexpr float kBandTol = 3.0f;
    return fabsf(a.top - b.top) <= kBandTol && fabsf(a.bottom - b.bottom) <= kBandTol;
}

struct LineChar {
    int c = 0;
    Rect r;
};

static bool IsRaisedDigit(int c) {
    return c == 0xb9 || c == 0xb2 || c == 0xb3 || c == 0x2070 || (c >= 0x2074 && c <= 0x2079);
}

static bool IsNoteSymbol(int c) {
    return c == '*' || c == 0x2020 || c == 0x2021 || c == 0xa7 || c == 0xb6 || c == 0x2217;
}

// `chars` are the line's characters. The Android reader (RunningText.kt,
// noteMark) has the same rules.
static NoteMark FindNoteMark(Vec<LineChar>& chars) {
    VecSort(chars, [](const LineChar* a, const LineChar* b) -> int { return a->r.x - b->r.x; });
    int n = len(chars);
    int i = 0;
    if (i < n && (chars[i].c == '(' || chars[i].c == '[')) {
        i++;
    }
    if (i >= n) {
        return NoteMark::None;
    }
    if (IsRaisedDigit(chars[i].c)) {
        return NoteMark::Raised;
    }
    if (IsNoteSymbol(chars[i].c)) {
        return NoteMark::Symbol;
    }
    int nDigits = 0;
    while (i + nDigits < n && chars[i + nDigits].c >= '0' && chars[i + nDigits].c <= '9') {
        nDigits++;
    }
    if (nDigits == 0 || nDigits > 3) {
        return NoteMark::None;
    }
    // where the letters stand; the middle one, as some hang below the line
    Vec<float> bottoms;
    Vec<float> heights;
    for (const LineChar& lc : chars) {
        if (lc.c < 0x10000 && IsCharAlphaW((WCHAR)lc.c)) {
            bottoms.Append((float)(lc.r.y + lc.r.dy));
            heights.Append((float)lc.r.dy);
        }
    }
    if (len(bottoms) < 2) {
        return NoteMark::None;
    }
    auto cmp = [](const float* a, const float* b) -> int { return *a < *b ? -1 : (*a > *b ? 1 : 0); };
    VecSort(bottoms, cmp);
    VecSort(heights, cmp);
    float baseline = bottoms[len(bottoms) / 2];
    float height = heights[len(heights) / 2];
    const Rect& digit = chars[i].r;
    bool raised = (float)(digit.y + digit.dy) + height * 0.15f <= baseline;
    return raised ? NoteMark::Raised : NoteMark::Number;
}

constexpr int kMaxNoteLines = 8; // from the page's end up

// Group a page's per-codepoint boxes into lines. Boxes whose vertical spans
// overlap belong to the same line; anything smaller than a hair is dropped so
// stray marks do not become a line of their own.
static void CollectTextLines(EngineBase* engine, int pageNo, Vec<TextLine>& out) {
    // the engine caches this, so re-laying out a page does not re-extract it
    int nCodepoints = 0; // GetTextForPage reports codepoints, one per coords entry
    Rect* coords = nullptr;
    Str text = engine->GetTextForPage(pageNo, &nCodepoints, &coords);
    if (!coords || !text) {
        return;
    }
    int byteIdx = 0; // the text is UTF-8, walked in step with the boxes
    for (int i = 0; i < nCodepoints; i++) {
        int c = byteIdx < text.len ? Utf8CodepointNext(text, byteIdx) : 0;
        Rect r = coords[i];
        if (r.dy <= 0 || r.dx <= 0) {
            continue; // spaces and newlines usually carry an empty box
        }
        // but not always: some documents set stray spaces in a tiny font below
        // the footer, which then became the page's "last line"
        if (c > 0 && c < 0x10000 && iswspace((wint_t)c)) {
            continue;
        }
        float top = (float)r.y;
        float bottom = (float)(r.y + r.dy);
        TextLine* into = nullptr;
        for (TextLine& line : out) {
            // any vertical overlap at all: superscripts and accents ride along
            if (top < line.bottom && bottom > line.top) {
                line.top = std::min(line.top, top);
                line.bottom = std::max(line.bottom, bottom);
                into = &line;
                break;
            }
        }
        if (!into) {
            TextLine line;
            line.top = top;
            line.bottom = bottom;
            out.Append(line);
            into = &out.Last();
        }
        AddToLineKey(*into, c);
    }
    // sorted top-down, so the first and last entries are the candidate bands
    VecSort(out, [](const TextLine* a, const TextLine* b) -> int {
        float d = a->top - b->top;
        return d < 0 ? -1 : (d > 0 ? 1 : 0);
    });
    // A line only grows after it was created, so two lines that end up
    // overlapping are never joined above: a footer with a short line beside a
    // taller one (a URL next to a two-line copyright notice) came out as two
    // overlapping lines, the "gap" before the last one was negative, and the
    // footer was never found. Join them now.
    int n = 0;
    for (int i = 0; i < len(out); i++) {
        if (n > 0 && out[i].top < out[n - 1].bottom) {
            TextLine& into = out[n - 1];
            into.bottom = std::max(into.bottom, out[i].bottom);
            into.hash = (into.hash * 16777619u) ^ out[i].hash;
            into.nLetters += out[i].nLetters;
            into.hasDigit = into.hasDigit || out[i].hasDigit;
            continue;
        }
        out[n++] = out[i];
    }
    if (n < len(out)) {
        out.RemoveAt(n, len(out) - n);
    }
    for (TextLine& line : out) {
        FinishLineKey(line);
    }
    int firstMarked = std::max(0, len(out) - kMaxNoteLines);
    if (firstMarked >= len(out)) {
        return;
    }
    Vec<Vec<LineChar>*> lineChars;
    for (int i = firstMarked; i < len(out); i++) {
        lineChars.Append(new Vec<LineChar>());
    }
    byteIdx = 0;
    for (int i = 0; i < nCodepoints; i++) {
        int c = byteIdx < text.len ? Utf8CodepointNext(text, byteIdx) : 0;
        Rect r = coords[i];
        if (c <= 0 || r.dy <= 0 || r.dx <= 0 || (c < 0x10000 && iswspace((wint_t)c))) {
            continue;
        }
        for (int k = 0; k < len(lineChars); k++) {
            const TextLine& line = out[firstMarked + k];
            if ((float)r.y >= line.top && (float)(r.y + r.dy) <= line.bottom) {
                lineChars[k]->Append({c, r});
                break;
            }
        }
    }
    for (int k = 0; k < len(lineChars); k++) {
        out[firstMarked + k].mark = FindNoteMark(*lineChars[k]);
        delete lineChars[k];
    }
}

// A candidate band has to be separated from the body by a gap noticeably larger
// than the line spacing in the body itself, or every first line of every
// paragraph would qualify.
static float BodyLineGap(const Vec<TextLine>& lines) {
    if (len(lines) < 3) {
        return 0.0f;
    }
    // the median gap between consecutive body lines, ignoring the two ends
    Vec<float> gaps;
    for (int i = 2; i < len(lines) - 1; i++) {
        gaps.Append(lines[i].top - lines[i - 1].bottom);
    }
    if (len(gaps) == 0) {
        return 0.0f;
    }
    VecSort(gaps, [](const float* a, const float* b) -> int {
        float d = *a - *b;
        return d < 0 ? -1 : (d > 0 ? 1 : 0);
    });
    return gaps[len(gaps) / 2];
}

// Engine-only, so the background scan can run it off the UI thread.
static void DetectRunningHeaderFooterIn(EngineBase* engine, float* topOut, float* bottomOut) {
    *topOut = 0.0f;
    *bottomOut = 0.0f;
    int nPages = engine ? engine->PageCount() : 0;
    if (nPages < 3) {
        return; // nothing to compare against
    }

    // sample rather than read every page: text extraction is not cheap
    constexpr int kMaxSamples = 6;
    int step = std::max(1, nPages / kMaxSamples);
    // every page's candidate band, or an empty one where the page had none
    Vec<TextLine> headerCands;
    Vec<TextLine> footerCands;
    int sampled = 0;
    for (int pageNo = 1; pageNo <= nPages && sampled < kMaxSamples; pageNo += step) {
        RectF media = engine->PageMediabox(pageNo);
        if (media.IsEmpty()) {
            continue;
        }
        Vec<TextLine> lines;
        CollectTextLines(engine, pageNo, lines);
        if (len(lines) < 4) {
            continue; // a title page or a plate: not enough body to judge
        }
        sampled++;
        float bodyGap = BodyLineGap(lines);
        // a header has to stand off by more than one blank body line
        float minGap = std::max(bodyGap * 1.8f, 6.0f);

        const TextLine& first = lines[0];
        float firstGap = lines[1].top - first.bottom;
        // near the top edge, not a heading halfway down the page
        bool nearTop = (first.top - media.y) < media.dy * 0.14f;
        // and running-header sized: a section title or a slide heading is set
        // large, a running header is one small line
        bool thinTop = (first.bottom - first.top) <= media.dy * 0.06f;
        if (firstGap >= minGap && nearTop && thinTop) {
            headerCands.Append(first);
        }

        const TextLine& last = lines[len(lines) - 1];
        float lastGap = last.top - lines[len(lines) - 2].bottom;
        bool nearBottom = (media.y + media.dy - last.bottom) < media.dy * 0.14f;
        bool thinBottom = (last.bottom - last.top) <= media.dy * 0.06f;
        if (lastGap >= minGap && nearBottom && thinBottom) {
            footerCands.Append(last);
        }
    }
    if (sampled < 2) {
        return;
    }

    // The band the most pages agree on wins, rather than whichever page
    // happened to be sampled first - one odd page must not lock out the real
    // header. "Most pages", not "some", so a lone pull quote or a single
    // chapter title never crops the whole book.
    auto modalBand = [](const Vec<TextLine>& cands, int nSampled, TextLine* out) -> bool {
        int best = 0;
        for (const TextLine& a : cands) {
            int n = 0;
            for (const TextLine& b : cands) {
                if (SameBand(a, b)) {
                    n++;
                }
            }
            if (n > best) {
                best = n;
                *out = a;
            }
        }
        return best * 2 > nSampled;
    };

    TextLine band;
    if (modalBand(headerCands, sampled, &band)) {
        *topOut = band.bottom - engine->PageMediabox(1).y;
    }
    if (modalBand(footerCands, sampled, &band)) {
        RectF media = engine->PageMediabox(1);
        *bottomOut = media.y + media.dy - band.top;
    }
}

// The synchronous form, for the manual trim dialog's suggestion; layout gets
// the same result from the background scan instead.
void DisplayModel::DetectRunningHeaderFooter() const {
    if (smartHfChecked) {
        return;
    }
    smartHfChecked = true;
    DetectRunningHeaderFooterIn(engine, &smartHfTopPt, &smartHfBottomPt);
}

int DisplayModel::PageMarginExpandedEdges(int pageNo) const {
    for (const MarginExpansion& e : marginExpanded) {
        if (e.pageNo == pageNo) {
            return e.edges;
        }
    }
    return 0;
}

void DisplayModel::SetPageMarginExpanded(int pageNo, int edges, bool expanded) {
    for (int i = 0; i < len(marginExpanded); i++) {
        MarginExpansion& e = marginExpanded[i];
        if (e.pageNo != pageNo) {
            continue;
        }
        e.edges = expanded ? (e.edges | edges) : (e.edges & ~edges);
        if (e.edges == 0) {
            marginExpanded.RemoveAt(i);
        }
        return;
    }
    if (expanded && edges != 0) {
        marginExpanded.Append({pageNo, edges});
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

// The body of one page: the text between a running header and a running footer.
// Detection says whether this document has them at all; this says whether THIS
// page carries one, and where its real text starts and ends. Both halves
// matter: trimming only to the header band would leave the whole gap between
// the last body line and the footer, and trimming a page that has no header
// would eat whatever sits above its first line - a plate, a title ornament.
// A lone line at the very edge of one page, standing off from the rest by a
// gap no body spacing produces: a source URL under a hymn, a page number, a
// date line. The document-wide pass needs most sampled pages to agree on a
// band, and a book whose pages vary in layout (a Menaion, where one page ends
// with a URL and the next with nothing) never reaches that agreement - so each
// page is also judged on its own, with stricter thresholds since there is no
// second page to confirm it against.
static bool IsLoneEdgeLine(const Vec<TextLine>& lines, int idx, bool atBottom, const RectF& media) {
    int n = len(lines);
    if (n < 3 || idx < 0 || idx >= n) {
        return false;
    }
    const TextLine& line = lines[idx];
    const TextLine& neighbor = atBottom ? lines[idx - 1] : lines[idx + 1];
    if (atBottom ? idx != n - 1 : idx != 0) {
        return false;
    }
    float gap = atBottom ? line.top - neighbor.bottom : neighbor.top - line.bottom;
    float bodyGap = BodyLineGap(lines);
    float minGap = std::max(bodyGap * 2.0f, 8.0f);
    float edgeDist = atBottom ? (media.y + media.dy - line.bottom) : (line.top - media.y);
    bool nearEdge = edgeDist < media.dy * 0.12f;
    bool thin = (line.bottom - line.top) <= media.dy * 0.05f;
    return gap >= minGap && nearEdge && thin;
}

// A line that repeats - the same wording at the same height - as the first (or
// last) line of many pages is a running header (footer), however little it
// stands off from the body. The band detection above wants a gap wider than
// the body's line spacing, which a page of music never shows: its text is
// lyrics, with whole staves between the lines, so a copyright footer 30pt
// under the last line looked like one more line of lyrics. Wording is compared
// here, so the pages need not all agree: a quarter of them is enough (and at
// least two), which also covers footers only on odd or on even pages, and a
// URL under some hymns of a Menaion but not others.
struct RepeatedLine {
    u32 key = 0;
    float top = 0.0f;
};

constexpr int kMaxRepeatedEdgeLines = 3;

// `lines` holds every page's lines back to back; page i's run from
// starts[i] to starts[i + 1]
static void FindRepeatedEdgeLines(const Vec<TextLine>& lines, const Vec<int>& starts, bool atBottom,
                                  Vec<RepeatedLine>& out) {
    struct Cand {
        u32 key;
        float top;
        int count;
    };
    Vec<Cand> cands;
    int nPagesWithText = 0;
    for (int p = 0; p + 1 < len(starts); p++) {
        int b = starts[p];
        int e = starts[p + 1];
        if (e - b < 2) {
            continue;
        }
        nPagesWithText++;
        // a footer can be more than one line (a URL above a copyright
        // notice), so the few lines nearest the edge are all candidates;
        // ComputePageBody only strips them from the edge inwards
        int nEdge = std::min(kMaxRepeatedEdgeLines, e - b - 1);
        for (int k = 0; k < nEdge; k++) {
            const TextLine& l = atBottom ? lines[e - 1 - k] : lines[b + k];
            if (l.key == 0) {
                continue;
            }
            bool found = false;
            for (Cand& c : cands) {
                if (c.key == l.key && fabsf(c.top - l.top) <= 3.0f) {
                    c.count++;
                    found = true;
                    break;
                }
            }
            if (!found) {
                cands.Append({l.key, l.top, 1});
            }
        }
    }
    int minPages = std::max(2, (nPagesWithText + 3) / 4);
    for (const Cand& c : cands) {
        if (c.count >= minPages) {
            out.Append({c.key, c.top});
        }
    }
}

static bool IsRepeatedLine(const TextLine& line, const Vec<RepeatedLine>& repeated) {
    for (const RepeatedLine& r : repeated) {
        if (r.key == line.key && fabsf(r.top - line.top) <= 3.0f) {
            return true;
        }
    }
    return false;
}

// Is the wording of `line`, on page `page`, also at that height near the end of
// another page? `lines` and `starts` as in FindRepeatedEdgeLines.
static bool IsOnAnotherPage(const TextLine& line, int page, const Vec<TextLine>& lines, const Vec<int>& starts) {
    for (int p = 0; p + 1 < len(starts); p++) {
        if (p == page) {
            continue;
        }
        for (int i = std::max(starts[p], starts[p + 1] - kMaxRepeatedEdgeLines); i < starts[p + 1]; i++) {
            if (lines[i].key == line.key && fabsf(lines[i].top - line.top) <= 3.0f) {
                return true;
            }
        }
    }
    return false;
}

// The last footnote line among those of page `page` taken for a footer (from
// firstFooter to the page's end), or -1. footerTop: where the document-wide
// footer band starts.
static int FindFootnote(const Vec<TextLine>& lines, int firstFooter, float footerTop, int page,
                        const Vec<TextLine>& allLines, const Vec<int>& starts) {
    int found = -1;
    for (int i = firstFooter; i < len(lines); i++) {
        const TextLine& line = lines[i];
        if (line.key == 0 || line.key == kPageNumberKey) {
            continue; // no words: a page number, however it is written
        }
        // the lines above it that follow each other closely are the same note,
        // which can start further up
        int start = i;
        while (start > 0 && start > i - kMaxNoteLines && lines[start].mark == NoteMark::None &&
               lines[start].top - lines[start - 1].bottom < (lines[start].bottom - lines[start].top) * 0.9f) {
            start--;
        }
        NoteMark mark = lines[start].mark;
        if (mark == NoteMark::None || (mark == NoteMark::Number && lines[start].top >= footerTop)) {
            continue;
        }
        // "12 The Title" is a footer when the title is on other pages too; a
        // raised number is a note even if it says "Ibid." like the last one
        bool sure = mark == NoteMark::Raised && start == i;
        if (sure || !IsOnAnotherPage(line, page, allLines, starts)) {
            found = i;
        }
    }
    return found;
}

// Engine-only, so the background scan can run it off the UI thread. hfTopPt /
// hfBottomPt are the document-wide running bands (0 when there are none);
// repeatedTop / repeatedBottom the lines that repeat word for word at the top /
// bottom of many pages (FindRepeatedEdgeLines). allLines / starts are every
// page's lines, which tell a footnote from a footer; with keepFootnotes one is
// part of the body.
static bool ComputePageBody(EngineBase* engine, int pageNo, const Vec<TextLine>& lines, float hfTopPt, float hfBottomPt,
                            const Vec<RepeatedLine>& repeatedTop, const Vec<RepeatedLine>& repeatedBottom,
                            const Vec<TextLine>& allLines, const Vec<int>& starts, bool keepFootnotes,
                            DisplayModel::PageBody* out) {
    *out = DisplayModel::PageBody();
    RectF media = engine->PageMediabox(pageNo);
    if (media.IsEmpty()) {
        return false;
    }
    if (len(lines) < 2) {
        return false; // no body to speak of: leave this page alone
    }
    // a little slack, so a header that sits a point lower on one page than on
    // the sampled ones is still recognised as the header
    constexpr float kBandSlack = 2.0f;
    float headerBottom = media.y + hfTopPt + kBandSlack;
    float footerTop = media.y + media.dy - hfBottomPt - kBandSlack;
    int first = -1;
    int last = -1;
    for (int i = 0; i < len(lines); i++) {
        bool isHeader = hfTopPt > 0.0f && lines[i].bottom <= headerBottom;
        bool isFooter = hfBottomPt > 0.0f && lines[i].top >= footerTop;
        if (isHeader) {
            out->hasHeader = true;
            continue;
        }
        if (isFooter) {
            out->hasFooter = true;
            continue;
        }
        if (first < 0) {
            first = i;
        }
        last = i;
    }
    // the lines repeated word for word at the top / bottom of many pages
    if (!out->hasHeader && first == 0) {
        while (first < kMaxRepeatedEdgeLines && first < last && IsRepeatedLine(lines[first], repeatedTop)) {
            out->hasHeader = true;
            first++;
        }
    }
    int n = len(lines);
    if (!out->hasFooter && last == n - 1) {
        while (n - 1 - last < kMaxRepeatedEdgeLines && last > first && IsRepeatedLine(lines[last], repeatedBottom)) {
            out->hasFooter = true;
            last--;
        }
    }
    // this page's own lone edge lines, where the document-wide bands did not
    // account for them (or the document has none)
    if (!out->hasHeader && first >= 0 && IsLoneEdgeLine(lines, first, false, media)) {
        out->hasHeader = true;
        first++;
    }
    if (!out->hasFooter && last > first && IsLoneEdgeLine(lines, last, true, media)) {
        out->hasFooter = true;
        last--;
    }
    if (out->hasFooter && last >= 0) {
        float bandTop = hfBottomPt > 0.0f ? footerTop : FLT_MAX;
        int note = FindFootnote(lines, last + 1, bandTop, pageNo - 1, allLines, starts);
        out->hasFootnote = note >= 0;
        if (out->hasFootnote && keepFootnotes) {
            last = note;
            out->hasFooter = last < n - 1;
        }
    }
    if (first < 0 || last < first) {
        return false; // the whole page looked like header/footer: do not crop it
    }
    // The body is what the page draws between the header and the footer -
    // drawings as well as text. Cropping to the text lines alone cut the
    // staff off the top of a page of music, whose first text is the lyrics
    // under it.
    float regionTop = media.y;
    float regionBottom = media.y + media.dy;
    for (int i = 0; i < first; i++) {
        regionTop = std::max(regionTop, lines[i].bottom + 0.5f);
    }
    for (int i = last + 1; i < n; i++) {
        regionBottom = std::min(regionBottom, lines[i].top - 0.5f);
    }
    if (regionBottom <= regionTop) {
        return false;
    }
    RectF region{media.x, regionTop, media.dx, regionBottom - regionTop};
    RectF body = engine->PageContentBoxWithin(pageNo, region);
    if (body.IsEmpty()) {
        return false;
    }
    float limitTop = regionTop;
    float limitBottom = regionBottom;
    // A rule under a header (over a footer) goes with it: a thin drawing on
    // its own at the edge of the body, with a clear gap before what follows.
    // Kept as body it held the crop at the rule, and the padding around the
    // body brought half the header's text back into view.
    // The strip is generous because a stroked line's box is padded for its
    // joins; it only counts if no text line falls in it, so a small first line
    // of text is never taken for a rule.
    constexpr float kRuleDy = 8.0f;
    // enough to tell that nothing crosses the strip's end; a handwritten note
    // can start right under it
    constexpr float kRuleGap = 0.5f;
    if (out->hasHeader) {
        float ruleBottom = body.y + kRuleDy;
        float bodyBottom = body.y + body.dy;
        bool noText = lines[first].top >= ruleBottom;
        RectF rest =
            engine->PageContentBoxWithin(pageNo, RectF{media.x, ruleBottom, media.dx, bodyBottom - ruleBottom});
        if (noText && !rest.IsEmpty() && rest.y >= ruleBottom + kRuleGap) {
            limitTop = ruleBottom;
            body = RectF{body.x, rest.y, body.dx, bodyBottom - rest.y};
        }
    }
    if (out->hasFooter) {
        float ruleTop = body.y + body.dy - kRuleDy;
        bool noText = lines[last].bottom <= ruleTop;
        RectF rest = engine->PageContentBoxWithin(pageNo, RectF{media.x, body.y, media.dx, ruleTop - body.y});
        if (noText && !rest.IsEmpty() && rest.y + rest.dy <= ruleTop - kRuleGap) {
            limitBottom = ruleTop;
            body.dy = rest.y + rest.dy - body.y;
        }
    }
    out->top = body.y;
    out->bottom = body.y + body.dy;
    out->limitTop = limitTop;
    out->limitBottom = limitBottom;
    return true;
}

// --- scanned pages ----------------------------------------------------------
// A scanned book is one image per page, and the image covers the whole page:
// what the page draws says nothing about where its margins end, and there is
// no text to read either. The page is rendered small (a few milliseconds) and
// the ink is found in the pixels instead.

// a row counts as inked when this much of its width is darker than the paper
constexpr float kInkRowFraction = 0.01f;

// The brightness of every pixel of the page, rendered small: enough to see a
// line of text, small enough to be cheap on a book of hundreds of pages.
static bool RenderPageBrightness(EngineBase* engine, int pageNo, const RectF& media, Vec<u8>& lum, int* dx, int* dy) {
    if (media.IsEmpty()) {
        return false;
    }
    // a pixel less than the limit, as the renderer may round up
    float zoom = std::min((float)kScanPageDx / media.dx, (float)(kScanPageDy - 1) / media.dy);
    RenderPageArgs args(pageNo, zoom, 0);
    Pixmap* pix = engine->RenderPage(args);
    if (!pix || !pix->data || pix->width < 8 || pix->height < 8) {
        FreePixmap(pix);
        return false;
    }
    *dx = pix->width;
    *dy = pix->height;
    bool ok = PixmapBrightness(pix, lum);
    FreePixmap(pix);
    return ok;
}

static bool ComputeInkBox(const Vec<u8>& lum, int w, int h, const RectF& media, RectF* out) {
    // the paper's own shade, so a grey or yellowed scan is not all "ink":
    // the brightness nine tenths of the pixels are below
    Vec<u8> sorted = lum;
    VecSort(sorted, [](const u8* a, const u8* b) -> int { return (int)*a - (int)*b; });
    int paper = sorted[(int)(len(sorted) * 0.9)];
    int threshold = std::max(24, paper - 48);
    int minDark = std::max(2, (int)(w * kInkRowFraction));

    int top = -1;
    int bottom = -1;
    int left = w;
    int right = -1;
    for (int y = 0; y < h; y++) {
        int dark = 0;
        int rowLeft = w;
        int rowRight = -1;
        for (int x = 0; x < w; x++) {
            if (lum[y * w + x] < threshold) {
                dark++;
                rowLeft = std::min(rowLeft, x);
                rowRight = std::max(rowRight, x);
            }
        }
        if (dark >= minDark) {
            if (top < 0) {
                top = y;
            }
            bottom = y;
            left = std::min(left, rowLeft);
            right = std::max(right, rowRight);
        }
    }
    if (top < 0 || bottom <= top) {
        return false; // a blank page: leave it alone
    }
    // one pixel of slack, so a stroke's faint edge is not clipped
    float sx = media.dx / (float)w;
    float sy = media.dy / (float)h;
    float y0 = media.y + std::max(0, top - 1) * sy;
    float y1 = media.y + std::min(h, bottom + 2) * sy;
    float x0 = media.x + std::max(0, left - 1) * sx;
    float x1 = media.x + std::min(w, right + 2) * sx;
    *out = RectF{x0, y0, std::max(1.0f, x1 - x0), std::max(1.0f, y1 - y0)};
    return true;
}

// --- background smart-margin scan ------------------------------------------
// Text extraction for every page of a long book takes many seconds, which used
// to happen inside the first layout, on the UI thread. The scan does it on a
// worker: the document-wide bands first (when enabled), then each page's body.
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
    bool detectRunningBands = false;
    int nPages = 0;
    float hfTopPt = 0.0f;
    float hfBottomPt = 0.0f;
    Vec<DisplayModel::PageBodyCache> results;
};

struct SmartMarginProgress {
    DisplayModel* dm = nullptr;
    int gen = 0;
    int done = 0;
    int total = 0;
};

// Reading every page of a 600-page scan takes tens of seconds, and nothing
// about the result changes until the file does - so the scan's output is kept
// next to the settings, keyed by the document's path, size and timestamp. A
// stale or foreign file simply misses and the scan runs as before. The ⋯ menu's
// "Rescan margins" deletes the entry (ForgetSmartMarginCache).
constexpr u32 kSmartCacheMagic = 0x314d5343; // "CSM1"
// 2: overlapping text lines are joined and stray spaces ignored, which finds
// footers version 1 missed
// 3: headers and footers of scanned pages are found by their look
// 5: blank text no longer counts as content
// 6: footnotes are told from footers
constexpr u32 kSmartCacheVersion = 6;

struct SmartMarginCacheHeader {
    u32 magic;
    u32 version;
    u32 entrySize; // sizeof(PageBodyCache): a layout change invalidates the file
    i32 nPages;
    u32 flags; // bit 0: the running-header/footer pass was part of the scan
    u32 pathHash;
    i64 fileSize;
    u64 fileTime;
    float hfTopPt;
    float hfBottomPt;
};

static u64 SmartCachePathHash(Str path) {
    u64 h = 1469598103934665603ull;
    for (int i = 0; i < path.len; i++) {
        // the path is matched case-insensitively, as the filesystem does
        char c = path.s[i];
        if (c >= 'A' && c <= 'Z') {
            c = (char)(c - 'A' + 'a');
        }
        h = (h ^ (u8)c) * 1099511628211ull;
    }
    return h;
}

static TempStr SmartCachePathTemp(Str docPath) {
    if (docPath.len == 0) {
        return {};
    }
    TempStr dir = GetPathInAppDataDirTemp(StrL("smartmargins"));
    if (!dir) {
        return {};
    }
    if (!dir::Exists(dir) && !dir::Create(dir)) {
        return {};
    }
    TempStr name = fmt("%016llx.bin", (unsigned long long)SmartCachePathHash(docPath));
    return path::JoinTemp(dir, name);
}

static void SmartCacheFileKey(Str docPath, i64* sizeOut, u64* timeOut) {
    *sizeOut = file::GetSize(docPath);
    FILETIME ft = file::GetModificationTime(docPath);
    *timeOut = ((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

static bool LoadSmartMarginCache(SmartMarginScan* s) {
    Str docPath = s->engine->FilePath();
    TempStr cachePath = SmartCachePathTemp(docPath);
    if (!cachePath) {
        return false;
    }
    Str data = file::ReadFile(cachePath);
    if (!data.s) {
        return false;
    }
    defer {
        str::Free(data);
    };
    SmartMarginCacheHeader h;
    int entries = s->nPages;
    i64 want = (i64)sizeof(h) + (i64)entries * (i64)sizeof(DisplayModel::PageBodyCache);
    if (data.len != want) {
        return false;
    }
    memcpy(&h, data.s, sizeof(h));
    i64 fileSize = 0;
    u64 fileTime = 0;
    SmartCacheFileKey(docPath, &fileSize, &fileTime);
    u32 flags = s->detectRunningBands ? 1 : 0;
    bool ok = h.magic == kSmartCacheMagic && h.version == kSmartCacheVersion &&
              h.entrySize == (u32)sizeof(DisplayModel::PageBodyCache) && h.nPages == entries && h.flags == flags &&
              h.pathHash == (u32)SmartCachePathHash(docPath) && h.fileSize == fileSize && h.fileTime == fileTime;
    if (!ok) {
        return false;
    }
    s->hfTopPt = h.hfTopPt;
    s->hfBottomPt = h.hfBottomPt;
    const u8* p = (const u8*)data.s + sizeof(h);
    for (int i = 0; i < entries; i++) {
        DisplayModel::PageBodyCache e;
        memcpy(&e, p + (size_t)i * sizeof(e), sizeof(e));
        s->results.Append(e);
    }
    return true;
}

static void SaveSmartMarginCache(SmartMarginScan* s) {
    Str docPath = s->engine->FilePath();
    TempStr cachePath = SmartCachePathTemp(docPath);
    if (!cachePath || len(s->results) != s->nPages) {
        return;
    }
    SmartMarginCacheHeader h{};
    h.magic = kSmartCacheMagic;
    h.version = kSmartCacheVersion;
    h.entrySize = (u32)sizeof(DisplayModel::PageBodyCache);
    h.nPages = s->nPages;
    h.flags = s->detectRunningBands ? 1 : 0;
    h.pathHash = (u32)SmartCachePathHash(docPath);
    SmartCacheFileKey(docPath, &h.fileSize, &h.fileTime);
    h.hfTopPt = s->hfTopPt;
    h.hfBottomPt = s->hfBottomPt;
    size_t entryBytes = (size_t)s->nPages * sizeof(DisplayModel::PageBodyCache);
    size_t total = sizeof(h) + entryBytes;
    u8* buf = AllocArray<u8>((int)total);
    if (!buf) {
        return;
    }
    memcpy(buf, &h, sizeof(h));
    for (int i = 0; i < s->nPages; i++) {
        memcpy(buf + sizeof(h) + (size_t)i * sizeof(DisplayModel::PageBodyCache), &s->results[i],
               sizeof(DisplayModel::PageBodyCache));
    }
    file::WriteFile(cachePath, Str((char*)buf, (int)total));
    free(buf);
}

// the ⋯ menu's "Rescan margins": drop what was remembered for this document
void ForgetSmartMarginCache(Str docPath) {
    TempStr cachePath = SmartCachePathTemp(docPath);
    if (cachePath) {
        file::Delete(cachePath);
    }
}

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
        // a scan run with header detection off never looked for the bands:
        // its zeros mean "not looked", not "none found", and marking them
        // checked made the Trim dialog's suggestion (DetectRunningHeaderFooter)
        // skip its own look and propose nothing
        if (s->detectRunningBands) {
            dm->smartHfChecked = true;
            dm->smartHfTopPt = s->hfTopPt;
            dm->smartHfBottomPt = s->hfBottomPt;
        }
        dm->pageBodies.Reset();
        for (int i = 0; i < len(s->results); i++) {
            const DisplayModel::PageBodyCache& r = s->results[i];
            dm->pageBodies.Append(r);
            PageInfo* pi = dm->GetPageInfo(i + 1);
            if (pi && pi->contentBox.IsEmpty()) {
                pi->contentBox = r.contentBox;
            }
        }
        // bitmaps rendered before the crop was known are of the untrimmed
        // page and would be blitted as-is into the trimmed slots
        gRenderCache->FreeForDisplayModel(dm);
        ScrollState state = dm->GetScrollState();
        dm->Relayout(dm->GetZoomVirtual(), dm->GetRotation());
        dm->SetScrollState(state);
        if (dm->cb) {
            dm->cb->SmartMarginScanProgress(dm, s->nPages, s->nPages);
            dm->cb->Repaint();
        }
    }
    s->engine->Release();
    delete s;
}

static void PostSmartMarginProgress(SmartMarginScan* s, int done, int total) {
    auto* p = new SmartMarginProgress();
    p->dm = s->dm;
    p->gen = s->gen;
    p->done = done;
    p->total = total;
    uitask::Post(MkFunc0<SmartMarginProgress>(SmartMarginScanProgressUi, p), "SmartMarginScanProgress");
}

// A scanned page's header and footer, where its text (from OCR, if it has any)
// did not already give them away.
static void AddScanBodies(SmartMarginScan* s, const Vec<ScanPage>& pages, const Vec<int>& pageNos) {
    ScanBands bands;
    FindScanBands(pages, bands);
    for (int i = 0; i < len(pages); i++) {
        ScanBody body;
        if (!FindScanBody(pages[i], bands, body)) {
            continue;
        }
        RectF media = s->engine->PageMediabox(pageNos[i]);
        DisplayModel::PageBodyCache& e = s->results[pageNos[i] - 1];
        if (body.hasHeader && !e.hasHeader) {
            e.hasHeader = true;
            e.top = media.y + body.top * media.dy;
            e.limitTop = media.y + body.headerBottom * media.dy;
            e.state = 2;
        }
        if (body.hasFooter && !e.hasFooter) {
            e.hasFooter = true;
            e.bottom = media.y + body.bottom * media.dy;
            e.limitBottom = media.y + body.footerTop * media.dy;
            e.state = 2;
        }
        // a footer under a footnote that stays; not one the footnote is in
        float footerTop = media.y + body.footerTop * media.dy;
        if (body.hasFooter && e.hasFootnote && !e.noteHasFooter && footerTop >= e.noteLimitBottom) {
            e.noteHasFooter = true;
            e.noteBottom = media.y + body.bottom * media.dy;
            e.noteLimitBottom = footerTop;
        }
    }
}

static void SmartMarginScanThread(SmartMarginScan* s) {
    auto timer = TimeGet();
    if (LoadSmartMarginCache(s)) {
        logf("smart margins: %d pages from the cache in %.0f ms\n", s->nPages, TimeSinceInMs(timer));
        PostSmartMarginProgress(s, s->nPages, s->nPages);
        uitask::Post(MkFunc0<SmartMarginScan>(SmartMarginScanFinishedUi, s), "SmartMarginScanFinished");
        return;
    }
    if (s->detectRunningBands) {
        DetectRunningHeaderFooterIn(s->engine, &s->hfTopPt, &s->hfBottomPt);
    }
    constexpr int kProgressEvery = 20;
    int total = 2 * s->nPages; // the text of every page, then every page's body
    // Every page's text lines first: the repeated header / footer lines can
    // only be told once all of them are known.
    Vec<TextLine> allLines;
    Vec<int> starts;
    for (int pageNo = 1; pageNo <= s->nPages; pageNo++) {
        starts.Append(len(allLines));
        Vec<TextLine> lines;
        CollectTextLines(s->engine, pageNo, lines);
        for (const TextLine& l : lines) {
            allLines.Append(l);
        }
        if (pageNo % kProgressEvery == 0) {
            PostSmartMarginProgress(s, pageNo, total);
        }
    }
    starts.Append(len(allLines));
    Vec<RepeatedLine> repeatedTop;
    Vec<RepeatedLine> repeatedBottom;
    if (s->detectRunningBands) {
        FindRepeatedEdgeLines(allLines, starts, false, repeatedTop);
        FindRepeatedEdgeLines(allLines, starts, true, repeatedBottom);
    }
    // scanned pages, whose headers and footers are found by how they look
    Vec<ScanPage> scanPages;
    Vec<int> scanPageNos;
    for (int pageNo = 1; pageNo <= s->nPages; pageNo++) {
        Vec<TextLine> lines;
        for (int i = starts[pageNo - 1]; i < starts[pageNo]; i++) {
            lines.Append(allLines[i]);
        }
        DisplayModel::PageBody body;
        DisplayModel::PageBodyCache entry;
        entry.contentBox = s->engine->PageContentBox(pageNo);
        // A page whose content fills it (a scan: one image, edge to edge) has
        // told us nothing. Read its pixels instead.
        RectF media = s->engine->PageMediabox(pageNo);
        bool fullBleed = !media.IsEmpty() && entry.contentBox.dy >= media.dy * 0.97f;
        if (fullBleed) {
            Vec<u8> lum;
            int dx = 0;
            int dy = 0;
            RectF ink;
            if (RenderPageBrightness(s->engine, pageNo, media, lum, &dx, &dy)) {
                if (ComputeInkBox(lum, dx, dy, media, &ink) && ink.dy < media.dy * 0.97f) {
                    entry.contentBox = ink;
                }
                ScanPage look;
                if (s->detectRunningBands && AnalyzeScanPage(lum, dx, dy, look)) {
                    scanPages.Append(look);
                    scanPageNos.Append(pageNo);
                }
            }
        }
        if (ComputePageBody(s->engine, pageNo, lines, s->hfTopPt, s->hfBottomPt, repeatedTop, repeatedBottom, allLines,
                            starts, false, &body)) {
            entry.state = 2;
            entry.hasHeader = body.hasHeader;
            entry.hasFooter = body.hasFooter;
            entry.top = body.top;
            entry.bottom = body.bottom;
            entry.limitTop = body.limitTop;
            entry.limitBottom = body.limitBottom;
            DisplayModel::PageBody noted;
            entry.hasFootnote = body.hasFootnote;
            if (body.hasFootnote && ComputePageBody(s->engine, pageNo, lines, s->hfTopPt, s->hfBottomPt, repeatedTop,
                                                    repeatedBottom, allLines, starts, true, &noted)) {
                entry.noteHasFooter = noted.hasFooter;
                entry.noteBottom = noted.bottom;
                entry.noteLimitBottom = noted.limitBottom;
            }
        } else {
            entry.state = 1;
        }
        s->results.Append(entry);
        if (pageNo % kProgressEvery == 0) {
            PostSmartMarginProgress(s, s->nPages + pageNo, total);
        }
    }
    AddScanBodies(s, scanPages, scanPageNos);
    int nHeaders = 0;
    int nFooters = 0;
    int nFootnotes = 0;
    for (const DisplayModel::PageBodyCache& e : s->results) {
        nHeaders += e.hasHeader ? 1 : 0;
        nFooters += e.hasFooter ? 1 : 0;
        nFootnotes += e.hasFootnote ? 1 : 0;
    }
    logf("smart margins: scanned %d pages in %.0f ms, %d with a header, %d with a footer, %d with a footnote\n",
         s->nPages, TimeSinceInMs(timer), nHeaders, nFooters, nFootnotes);
    SaveSmartMarginCache(s);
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
    s->detectRunningBands = gGlobalPrefs->smartHeaderFooter;
    s->nPages = PageCount();
    RunAsync(MkFunc0<SmartMarginScan>(SmartMarginScanThread, s), "SmartMarginScan");
}

void DisplayModel::InvalidateSmartMargins(bool rescan) {
    if (rescan) {
        smartScanGen++;
        smartScanRunning = false;
        smartHfChecked = false;
        pageBodies.Reset();
    }
    // tiles rendered for the old crop don't fit the new page slots: the page
    // came out scaled and clipped until a zoom change re-rendered it
    gRenderCache->FreeForDisplayModel(this);
}

// From the scan's cache; a page not scanned yet reads as "no band" and kicks
// the scan off.
bool DisplayModel::PageBodyBand(int pageNo, PageBody* out) const {
    *out = PageBody();
    if (pageNo < 1 || pageNo > len(pageBodies)) {
        StartSmartMarginScan();
        return false;
    }
    const PageBodyCache& c = pageBodies[pageNo - 1];
    if (c.state != 2) {
        return false;
    }
    out->top = c.top;
    out->bottom = c.bottom;
    out->hasHeader = c.hasHeader;
    out->hasFooter = c.hasFooter;
    out->limitTop = c.limitTop;
    out->limitBottom = c.limitBottom;
    out->hasFootnote = c.hasFootnote;
    if (c.hasFootnote && !gGlobalPrefs->hideFootnotes) {
        out->hasFooter = c.noteHasFooter;
        out->bottom = c.noteBottom;
        out->limitBottom = c.noteLimitBottom;
    }
    return true;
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
    PageInfo* pageInfo = GetPageInfo(pageNo);
    if (!pageInfo) {
        return ApplyManualTrim(media, media);
    }
    // The content box comes from the background scan along with the text
    // bands (asking the engine here, for every page of a long book inside one
    // layout, is what froze the window for many seconds). Until it lands the
    // page is shown untrimmed; PageBodyBand starts the scan.
    PageBody body;
    bool hasBand = PageBodyBand(pageNo, &body);
    RectF content = pageInfo->contentBox;
    if (content.IsEmpty()) {
        return ApplyManualTrim(media, media); // not scanned yet, a blank page, or the engine can't tell
    }
    // Trim vertically only. The width is what the zoom is computed from, so
    // touching it would change how large the text renders - the user asked for
    // less scrolling, not a different zoom.
    float top = std::max(media.y, content.y - kSmartMarginPadPt);
    float bottom = std::min(media.y + media.dy, content.y + content.dy + kSmartMarginPadPt);
    // The page's own lone edge lines (a source URL, a page number) are part of
    // plain smart margins; "smart header & footer" adds the document-wide
    // running bands on top. Both come from the background scan's cache.
    if (hasBand) {
        // only crop the side this page actually has a header/footer on:
        // a page without one may open with a plate or an ornament, and
        // there is no text line to tell us it is there
        // the padding stops short of the header / footer it trimmed off
        if (body.hasHeader) {
            top = std::max(top, body.top - kSmartMarginPadPt);
            top = std::max(top, std::min(body.limitTop, body.top));
        }
        if (body.hasFooter) {
            bottom = std::min(bottom, body.bottom + kSmartMarginPadPt);
            bottom = std::min(bottom, std::max(body.limitBottom, body.bottom));
        }
    }
    // The outer edges of the document are left where they are: the top of the
    // first page and the bottom of the last. A document opens on its title and
    // ends part-way down a page, and cropping those two edges to the text blows
    // what little is there up to the height of a whole page. A single page is
    // both the first and the last, so it keeps both. The manual trim, asked for
    // by hand, still applies below.
    if (pageNo <= 1) {
        top = media.y;
    }
    if (pageNo >= PageCount()) {
        bottom = media.y + media.dy;
    }
    if (bottom <= top) {
        return ApplyManualTrim(media, media);
    }
    RectF box = media;
    box.y = top;
    box.dy = bottom - top;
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

SizeF DisplayModel::PageSizeAfterRotation(int pageNo, bool fitToContent) const {
    PageInfo* pageInfo = GetPageInfo(pageNo);
    ReportIf(!pageInfo);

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
            RectF contentBox = engine->Transform(pageInfo->contentBox, i, 1.0, rotation);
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
    if ((kZoomFitWidth == newZoomVirtual) || (kZoomFitHeight == newZoomVirtual) || (kZoomFitPage == newZoomVirtual) ||
        (kZoomShrinkToFit == newZoomVirtual) || (kZoomFitByOrientation == newZoomVirtual)) {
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
        // limit zooming in to 800% on almost empty pages
        newZoom = std::min(newZoom, 8.0f);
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
        return ZoomRealFromVirtualForPage(zoomVirtual, pageNo);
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
    layoutSmartMargins = gGlobalPrefs->smartMargins;
    layoutSmartHeaderFooter = gGlobalPrefs->smartHeaderFooter;
    layoutHideFootnotes = gGlobalPrefs->hideFootnotes;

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
    if (pageInfo->contentBox.IsEmpty()) {
        pageInfo->contentBox = engine->PageContentBox(pageNo);
    }
    cbox = pageInfo->contentBox;
    float zoom = pageInfo->zoomReal;
    // TODO: must be a better way
    if (zoom == 0) {
        zoom = zoomReal;
    }
    return engine->Transform(cbox, pageNo, zoom, rotation);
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
