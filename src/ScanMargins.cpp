/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

// Running headers and footers of scanned pages, which have no text to read:
// a small line of ink set apart at the edge of the page that looks alike, in
// the same place, on many pages. The Android reader's RasterPageAnalysis.kt
// uses the same rules; keep the two in step. No Windows or engine
// dependencies, so test_util covers it.

#include "base/Base.h"

#include "ScanMargins.h"

struct InkRun {
    int first = 0;
    int last = 0;
};

struct ScanInk {
    int dx = 0;
    int dy = 0;
    Vec<bool> mask;
    Vec<int> left;  // per row: first inked pixel (dx: none)
    Vec<int> right; // per row: last inked pixel (-1: none)
};

// a thin line across much of the page
static bool IsRule(const ScanInk& ink, const InkRun& run) {
    if (run.last - run.first + 1 > std::max(3, (int)(ink.dy * 0.008f))) {
        return false;
    }
    for (int y = run.first; y <= run.last; y++) {
        int span = ink.right[y] - ink.left[y] + 1;
        if (span < ink.dx * 0.4f) {
            continue;
        }
        int n = 0;
        for (int x = ink.left[y]; x <= ink.right[y]; x++) {
            n += ink.mask[y * ink.dx + x] ? 1 : 0;
        }
        if (n >= span * 0.8f) {
            return true;
        }
    }
    return false;
}

// `runs` go inwards: the one at the page's edge, the one before the body, ...
static void FindBand(const ScanInk& ink, const InkRun* runs, int nRuns, bool atTop, int bodyLineDy, int bodyGap,
                     ScanBand& out) {
    if (nRuns < 2 || bodyLineDy == 0) {
        return;
    }
    auto gap = [atTop](const InkRun& outer, const InkRun& inner) {
        return atTop ? inner.first - outer.last : outer.first - inner.last;
    };
    int dx = ink.dx;
    int dy = ink.dy;
    const InkRun& text = runs[0];
    // A rule between the header (footer) and the body belongs to it, and sets
    // it apart more clearly than space does, so less space is needed.
    bool ruled = nRuns > 2 && IsRule(ink, runs[1]) && !IsRule(ink, text) && gap(text, runs[1]) <= dy * 0.025f;
    InkRun run = text;
    if (ruled) {
        run.first = std::min(text.first, runs[1].first);
        run.last = std::max(text.last, runs[1].last);
    }
    int textDy = text.last - text.first + 1;
    if (textDy > dy * 0.04f || textDy > bodyLineDy * 1.35f) {
        return;
    }
    int space = ruled ? gap(runs[1], runs[2]) : gap(text, runs[1]);
    bool clear = ruled || space >= dy * 0.035f;
    if (space < dy * 0.015f || (!atTop && !clear)) {
        return;
    }
    if (atTop ? run.last > dy * 0.16f : run.first < dy * 0.84f) {
        return;
    }
    int left = dx;
    int right = -1;
    for (int y = run.first; y <= run.last; y++) {
        left = std::min(left, ink.left[y]);
        right = std::max(right, ink.right[y]);
    }
    int runDx = right - left + 1;
    int runDy = run.last - run.first + 1;
    if (right - left < dx * 0.01f || (!ruled && right - left > dx * 0.9f)) {
        return;
    }
    for (int y = run.first; y <= run.last; y++) {
        for (int x = left; x <= right; x++) {
            if (ink.mask[y * dx + x]) {
                int bx = std::clamp((x - left) * 8 / runDx, 0, 7);
                int by = std::clamp((y - run.first) * 4 / runDy, 0, 3);
                out.shape[by * 8 + bx] += 1.0f;
            }
        }
    }
    out.found = true;
    out.clear = clear;
    out.apart = clear && (ruled || space > bodyGap * 1.35f);
    out.top = (float)run.first / dy;
    out.bottom = (float)(run.last + 1) / dy;
    out.left = (float)left / dx;
    out.right = (float)(right + 1) / dx;
}

// `lum` is the page's brightness, one byte per pixel. False if the page can't
// be judged: blank, dark paper, or mostly a picture.
bool AnalyzeScanPage(const Vec<u8>& lum, int dx, int dy, ScanPage& out) {
    out = ScanPage();
    if (dx < 64 || dy < 64 || dy > kScanPageDy || len(lum) < dx * dy) {
        return false;
    }
    int nPixels = dx * dy;
    int histogram[256]{};
    for (int i = 0; i < nPixels; i++) {
        histogram[lum[i]]++;
    }
    // the paper's own shade, so a grey or yellowed scan is not all "ink"
    int paper = 255;
    int sum = 0;
    for (int i = 0; i < 256; i++) {
        sum += histogram[i];
        if (sum >= nPixels * 0.85f) {
            paper = i;
            break;
        }
    }
    int threshold = std::min(225, paper - 28);
    ScanInk ink;
    ink.dx = dx;
    ink.dy = dy;
    VecReserve(ink.mask, nPixels);
    int nInk = 0;
    for (int y = 0; y < dy; y++) {
        int left = dx;
        int right = -1;
        for (int x = 0; x < dx; x++) {
            bool dark = lum[y * dx + x] < threshold;
            ink.mask.Append(dark);
            if (dark) {
                nInk++;
                left = std::min(left, x);
                right = x;
            }
        }
        ink.left.Append(left);
        ink.right.Append(right);
        out.inkRows[y] = right >= left;
    }
    out.dy = dy;
    if (paper < 145 || nInk < 12 || nInk >= nPixels * 0.55f) {
        return false;
    }

    // rows of ink with no more than a hair of space inside
    Vec<InkRun> allRuns;
    int maxHole = std::max(2, (int)(dy * 0.007f));
    for (int y = 0; y < dy; y++) {
        if (!out.inkRows[y]) {
            continue;
        }
        if (len(allRuns) == 0 || y - allRuns.Last().last > maxHole) {
            allRuns.Append(InkRun{y, y});
        } else {
            allRuns.Last().last = y;
        }
    }
    // a speck of dust is not content, and hides the space that sets a header apart
    Vec<InkRun> runs;
    for (const InkRun& r : allRuns) {
        int n = 0;
        for (int i = r.first * dx; i < (r.last + 1) * dx; i++) {
            n += ink.mask[i] ? 1 : 0;
        }
        if (r.last - r.first < 2 && n <= 4) {
            for (int y = r.first; y <= r.last; y++) {
                out.inkRows[y] = false;
            }
            continue;
        }
        runs.Append(r);
    }
    Vec<int> heights;
    for (const InkRun& r : runs) {
        if (r.first > dy * 0.2f && r.last < dy * 0.8f) {
            heights.Append(r.last - r.first + 1);
        }
    }
    VecSort(heights, [](const int* a, const int* b) -> int { return *a - *b; });
    int bodyLineDy = len(heights) > 0 ? heights[len(heights) / 2] : 0;
    Vec<int> gaps;
    for (int i = 1; i < len(runs); i++) {
        if (runs[i - 1].first > dy * 0.2f && runs[i].last < dy * 0.8f) {
            gaps.Append(runs[i].first - runs[i - 1].last);
        }
    }
    VecSort(gaps, [](const int* a, const int* b) -> int { return *a - *b; });
    int bodyGap = len(gaps) > 0 ? gaps[len(gaps) / 2] : 0;
    int nRuns = len(runs);
    int nEdge = std::min(3, nRuns);
    InkRun edge[3];
    for (int i = 0; i < nEdge; i++) {
        edge[i] = runs[i];
    }
    FindBand(ink, edge, nEdge, true, bodyLineDy, bodyGap, out.header);
    for (int i = 0; i < nEdge; i++) {
        edge[i] = runs[nRuns - 1 - i];
    }
    FindBand(ink, edge, nEdge, false, bodyLineDy, bodyGap, out.footer);
    return true;
}

static bool SameScanRows(const ScanBand& a, const ScanBand& b) {
    return fabsf(a.top - b.top) <= 0.018f && fabsf(a.bottom - b.bottom) <= 0.018f;
}

static bool SameScanBand(const ScanBand& a, const ScanBand& b) {
    if (!SameScanRows(a, b) || fabsf(a.left - b.left) > 0.07f || fabsf(a.right - b.right) > 0.07f) {
        return false;
    }
    if (a.right - a.left < 0.12f && b.right - b.left < 0.12f) {
        return true; // a page number: its digits change on every page
    }
    float dot = 0.0f;
    float aa = 0.0f;
    float bb = 0.0f;
    for (int i = 0; i < 32; i++) {
        dot += a.shape[i] * b.shape[i];
        aa += a.shape[i] * a.shape[i];
        bb += b.shape[i] * b.shape[i];
    }
    return aa > 0.0f && bb > 0.0f && dot / sqrtf(aa * bb) > 0.90f;
}

using SameBandFn = bool (*)(const ScanBand&, const ScanBand&);

static void KeepRepeated(const Vec<ScanBand>& bands, SameBandFn same, int needed, Vec<ScanBand>& out) {
    for (const ScanBand& a : bands) {
        int n = 0;
        for (const ScanBand& b : bands) {
            n += same(a, b) ? 1 : 0;
        }
        if (n >= needed) {
            out.Append(a);
        }
    }
}

// The bands that look alike on about a third of the pages (at least three), and
// the headers at the same height on half of them (at least four).
// A sample of a long book is enough, and keeps the comparing short.
void FindScanBands(const Vec<ScanPage>& pages, ScanBands& out) {
    out = ScanBands();
    constexpr int kMaxSamples = 96;
    Vec<ScanBand> heads;
    Vec<ScanBand> apart;
    Vec<ScanBand> foots;
    int nPages = len(pages);
    int nSamples = std::min(kMaxSamples, nPages);
    for (int i = 0; i < nSamples; i++) {
        const ScanPage& p = pages[(int)((i64)i * nPages / nSamples)];
        if (p.header.found && p.header.clear) {
            heads.Append(p.header);
            if (p.header.apart) {
                apart.Append(p.header);
            }
        }
        if (p.footer.found) {
            foots.Append(p.footer);
        }
    }
    int needed = std::max(3, (int)ceilf(nSamples * 0.35f));
    KeepRepeated(heads, SameScanBand, needed, out.headers);
    KeepRepeated(foots, SameScanBand, needed, out.footers);
    KeepRepeated(apart, SameScanRows, std::max(4, (nSamples + 1) / 2), out.headerRows);
}

static bool IsKnownBand(const ScanBand& band, SameBandFn same, const Vec<ScanBand>& known) {
    if (!band.found) {
        return false;
    }
    for (const ScanBand& k : known) {
        if (same(band, k)) {
            return true;
        }
    }
    return false;
}

bool FindScanBody(const ScanPage& page, const ScanBands& bands, ScanBody& out) {
    out = ScanBody();
    out.hasHeader = (page.header.clear && IsKnownBand(page.header, SameScanBand, bands.headers)) ||
                    IsKnownBand(page.header, SameScanRows, bands.headerRows);
    out.hasFooter = IsKnownBand(page.footer, SameScanBand, bands.footers);
    if (!out.hasHeader && !out.hasFooter) {
        return false;
    }
    int dy = page.dy;
    int from = 0;
    int to = dy;
    if (out.hasHeader) {
        out.headerBottom = page.header.bottom;
        from = (int)(page.header.bottom * dy + 0.5f);
    }
    if (out.hasFooter) {
        out.footerTop = page.footer.top;
        to = (int)(page.footer.top * dy + 0.5f);
    }
    int first = -1;
    int last = -1;
    for (int y = from; y < to; y++) {
        if (page.inkRows[y]) {
            first = first < 0 ? y : first;
            last = y;
        }
    }
    if (first < 0 || last <= first) {
        return false; // nothing but header and footer: do not crop it
    }
    out.top = (float)first / dy;
    out.bottom = (float)(last + 1) / dy;
    return true;
}
