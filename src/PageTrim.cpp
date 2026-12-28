/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

// SHARED with the Android reader, see PageTrim.h.
//
// A page with text is judged by its text alone. A header (footer) is
//  - a line set apart at the same height on most sampled pages, or
//  - the same wording at the same height on a quarter of the pages, or
//  - a line set apart at the same place on a quarter of the pages, or
//  - one page's lone small line at its very edge.
// A page without text (a scan) is judged by its look: a small line of ink set
// apart at the edge, alike and in the same place on many pages.

#include "PageTrim.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdlib>

constexpr uint32_t kPageNumberKey = 0x9e3779b9u;
constexpr int kMaxEdgeLines = 3;
constexpr int kMaxNoteLines = 8;
constexpr float kSameHeight = 3.0f; // points

template <typename T>
static T Median(std::vector<T> v, T ifEmpty) {
    if (v.empty()) {
        return ifEmpty;
    }
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

// --- text ---------------------------------------------------------------------

// Not the system's idea of these: it differs between Windows and Android.
static bool IsBlank(int c) {
    return c <= 0x20 || c == 0x85 || c == 0xa0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200f) || c == 0x2028 ||
           c == 0x2029 || c == 0x202f || c == 0x205f || c == 0x3000 || c == 0xfeff;
}

static bool IsLetter(int c) {
    if (c < 0x80) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    }
    if (c < 0xc0) {
        return c == 0xaa || c == 0xb5 || c == 0xba;
    }
    bool isMark = c == 0xd7 || c == 0xf7 || (c >= 0x2b0 && c <= 0x36f) || (c >= 0x2000 && c <= 0x2bff) ||
                  (c >= 0x3000 && c <= 0x303f) || (c >= 0xd800 && c <= 0xf8ff) || (c >= 0xfe00 && c <= 0xfe6f) ||
                  (c >= 0xff00 && c <= 0xff20) || (c >= 0xfff0 && c <= 0xffff) || c >= 0x1d000;
    return !isMark;
}

static int ToLower(int c) {
    if ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde) || (c >= 0x391 && c <= 0x3a9) ||
        (c >= 0x410 && c <= 0x42f)) {
        return c + 32;
    }
    return c;
}

static bool IsDigit(int c) {
    return c >= '0' && c <= '9';
}

// How a line starts, if that is how footnotes start.
static TrimMark FindMark(std::vector<const TrimChar*> chars) {
    std::stable_sort(chars.begin(), chars.end(),
                     [](const TrimChar* a, const TrimChar* b) { return a->left < b->left; });
    size_t i = 0;
    size_t n = chars.size();
    if (i < n && (chars[i]->c == '(' || chars[i]->c == '[')) {
        i++;
    }
    if (i >= n) {
        return TrimMark::None;
    }
    int c = chars[i]->c;
    if (c == 0xb9 || c == 0xb2 || c == 0xb3 || c == 0x2070 || (c >= 0x2074 && c <= 0x2079)) {
        return TrimMark::Raised;
    }
    if (c == '*' || c == 0x2020 || c == 0x2021 || c == 0xa7 || c == 0xb6 || c == 0x2217) {
        return TrimMark::Symbol;
    }
    size_t nDigits = 0;
    while (i + nDigits < n && IsDigit(chars[i + nDigits]->c)) {
        nDigits++;
    }
    if (nDigits < 1 || nDigits > 3) {
        return TrimMark::None;
    }
    // where the letters stand; the middle one, as some hang below the line
    std::vector<float> bottoms;
    std::vector<float> heights;
    for (const TrimChar* ch : chars) {
        if (IsLetter(ch->c)) {
            bottoms.push_back(ch->bottom);
            heights.push_back(ch->bottom - ch->top);
        }
    }
    if (bottoms.size() < 2) {
        return TrimMark::None;
    }
    bool raised = chars[i]->bottom + Median(heights, 0.0f) * 0.15f <= Median(bottoms, 0.0f);
    return raised ? TrimMark::Raised : TrimMark::Number;
}

// Characters that overlap vertically share a line; the lines go top-down.
static std::vector<TrimLine> CollectLines(const std::vector<TrimChar>& chars, float pageDy) {
    struct Line {
        float top;
        float bottom;
        std::vector<const TrimChar*> chars;
    };
    std::vector<Line> found;
    for (const TrimChar& ch : chars) {
        // some documents have stray spaces in a tiny font below the footer
        if (IsBlank(ch.c) || !(ch.bottom > ch.top) || ch.bottom <= 0 || ch.top >= pageDy) {
            continue;
        }
        Line* into = nullptr;
        for (Line& l : found) {
            if (ch.top < l.bottom && ch.bottom > l.top) {
                into = &l;
                break;
            }
        }
        if (!into) {
            found.push_back({ch.top, ch.bottom, {}});
            into = &found.back();
        }
        into->top = std::min(into->top, ch.top);
        into->bottom = std::max(into->bottom, ch.bottom);
        into->chars.push_back(&ch);
    }
    std::stable_sort(found.begin(), found.end(), [](const Line& a, const Line& b) { return a.top < b.top; });
    // a line grows after it was made, so two can end up overlapping
    std::vector<Line> joined;
    for (Line& l : found) {
        if (!joined.empty() && l.top < joined.back().bottom) {
            Line& into = joined.back();
            into.bottom = std::max(into.bottom, l.bottom);
            into.chars.insert(into.chars.end(), l.chars.begin(), l.chars.end());
        } else {
            joined.push_back(std::move(l));
        }
    }
    std::vector<TrimLine> res;
    for (size_t i = 0; i < joined.size(); i++) {
        TrimLine line;
        line.top = joined[i].top;
        line.bottom = joined[i].bottom;
        uint32_t hash = 2166136261u; // FNV-1a
        int nLetters = 0;
        bool hasDigit = false;
        for (const TrimChar* ch : joined[i].chars) {
            hasDigit = hasDigit || IsDigit(ch->c);
            if (IsLetter(ch->c)) {
                hash = (hash ^ (uint32_t)ToLower(ch->c)) * 16777619u;
                nLetters++;
            }
        }
        if (nLetters >= 2) {
            line.key = hash ? hash : 1;
        } else if (nLetters == 0 && hasDigit && joined[i].chars.size() <= 12) {
            line.key = kPageNumberKey;
        }
        if (i + kMaxNoteLines >= joined.size()) {
            line.mark = FindMark(joined[i].chars);
        }
        res.push_back(line);
    }
    return res;
}

// the usual space between the body's lines; the two ends don't count
static float BodyLineGap(const std::vector<TrimLine>& lines) {
    std::vector<float> gaps;
    for (size_t i = 2; i + 1 < lines.size(); i++) {
        gaps.push_back(lines[i].top - lines[i - 1].bottom);
    }
    return Median(gaps, 0.0f);
}

void TrimScanner::RunningBands(float* headerDy, float* footerDy) const {
    *headerDy = 0;
    *footerDy = 0;
    int n = PageCount();
    if (n < 3) {
        return;
    }
    // a band as distances from its own edge of the page, which pages of
    // different heights share
    struct Band {
        float outer;
        float inner;
    };
    std::vector<Band> headers;
    std::vector<Band> footers;
    constexpr int kSamples = 6;
    int step = std::max(1, n / kSamples);
    int sampled = 0;
    for (int i = 0; i < n && sampled < kSamples; i += step) {
        const std::vector<TrimLine>& lines = pages[i].lines;
        float dy = pages[i].dy;
        if (lines.size() < 4) {
            continue; // a title page or a plate: not enough body to judge
        }
        sampled++;
        float minGap = std::max(BodyLineGap(lines) * 1.8f, 6.0f);
        const TrimLine& first = lines.front();
        if (lines[1].top - first.bottom >= minGap && first.top < dy * 0.14f && first.bottom - first.top <= dy * 0.06f) {
            headers.push_back({first.top, first.bottom});
        }
        const TrimLine& last = lines.back();
        if (last.top - lines[lines.size() - 2].bottom >= minGap && dy - last.bottom < dy * 0.14f &&
            last.bottom - last.top <= dy * 0.06f) {
            footers.push_back({dy - last.bottom, dy - last.top});
        }
    }
    if (sampled < 2) {
        return;
    }
    // The band most pages agree on. Its wording may differ: a book's running
    // header can carry the section's name.
    auto shared = [sampled](const std::vector<Band>& bands) -> float {
        int best = 0;
        float res = 0;
        for (const Band& a : bands) {
            int same = 0;
            for (const Band& b : bands) {
                same += fabsf(a.outer - b.outer) <= kSameHeight && fabsf(a.inner - b.inner) <= kSameHeight ? 1 : 0;
            }
            if (same > best) {
                best = same;
                res = a.inner;
            }
        }
        return best * 2 > sampled ? res : 0;
    };
    *headerDy = shared(headers);
    *footerDy = shared(footers);
}

// The places where a quarter of the pages have a small line set apart: the
// headers (footers) of a document whose parts are laid out differently. Where
// other pages have just a line of their body, it is the body that starts there.
std::vector<TrimScanner::Place> TrimScanner::CommonPlaces(bool atBottom) const {
    std::vector<Place> all;
    std::vector<float> edges; // of the outermost lines that aren't set apart
    int nWithText = 0;
    for (const Page& p : pages) {
        size_t n = p.lines.size();
        if (n < 4) {
            continue;
        }
        nWithText++;
        const TrimLine& l = atBottom ? p.lines[n - 1] : p.lines[0];
        float gap = atBottom ? l.top - p.lines[n - 2].bottom : p.lines[1].top - l.bottom;
        float edge = atBottom ? p.dy - l.bottom : l.top;
        // less space is enough than for one page on its own
        if (gap >= std::max(BodyLineGap(p.lines) * 1.4f, 4.0f) && edge < p.dy * (atBottom ? 0.14f : 0.16f) &&
            l.bottom - l.top <= p.dy * 0.06f) {
            all.push_back({edge, l.bottom - l.top});
        } else {
            edges.push_back(edge);
        }
    }
    size_t needed = (size_t)std::max(4, (nWithText + 3) / 4);
    if (all.size() < needed) {
        return {};
    }
    // sorted, a place's neighbors are next to it: fast on a long book too
    std::sort(all.begin(), all.end(), [](const Place& a, const Place& b) { return a.edge < b.edge; });
    std::sort(edges.begin(), edges.end());
    std::vector<Place> res;
    size_t from = 0;
    for (size_t i = 0; i < all.size(); i++) {
        while (all[i].edge - all[from].edge > kSameHeight) {
            from++;
        }
        size_t same = 0;
        size_t apart = 0; // of any height
        for (size_t k = from; k < all.size() && all[k].edge - all[i].edge <= kSameHeight; k++) {
            same += fabsf(all[k].dy - all[i].dy) <= kSameHeight ? 1 : 0;
            apart++;
        }
        bool isNew = res.empty() || all[i].edge - res.back().edge > 1.0f || fabsf(all[i].dy - res.back().dy) > 1.0f;
        auto lo = std::lower_bound(edges.begin(), edges.end(), all[i].edge - kSameHeight);
        auto hi = std::upper_bound(edges.begin(), edges.end(), all[i].edge + kSameHeight);
        if (same >= needed && isNew && apart * 2 > (size_t)(hi - lo)) {
            res.push_back(all[i]);
        }
    }
    return res;
}

bool TrimScanner::IsAtPlace(const TrimLine& line, bool atBottom, float pageDy, const std::vector<Place>& places) {
    float edge = atBottom ? pageDy - line.bottom : line.top;
    float dy = line.bottom - line.top;
    return std::any_of(places.begin(), places.end(), [&](const Place& k) {
        return fabsf(k.edge - edge) <= kSameHeight && fabsf(k.dy - dy) <= kSameHeight;
    });
}

void TrimScanner::FindRepeated(bool atBottom, std::vector<Repeated>& out) const {
    struct Cand {
        uint32_t key;
        float top;
        int count;
    };
    std::vector<Cand> cands;
    int nWithText = 0;
    for (const Page& p : pages) {
        int n = (int)p.lines.size();
        if (n < 2) {
            continue;
        }
        nWithText++;
        for (int k = 0; k < std::min(kMaxEdgeLines, n - 1); k++) {
            const TrimLine& l = atBottom ? p.lines[n - 1 - k] : p.lines[k];
            if (l.key == 0) {
                continue;
            }
            auto it = std::find_if(cands.begin(), cands.end(), [&l](const Cand& c) {
                return c.key == l.key && fabsf(c.top - l.top) <= kSameHeight;
            });
            if (it != cands.end()) {
                it->count++;
            } else {
                cands.push_back({l.key, l.top, 1});
            }
        }
    }
    // a quarter is enough: a footer can be on odd pages only
    int needed = std::max(2, (nWithText + 3) / 4);
    for (const Cand& c : cands) {
        if (c.count >= needed) {
            out.push_back({c.key, c.top});
        }
    }
}

// A line set apart at the edge of the page
static bool IsLoneEdgeLine(const std::vector<TrimLine>& lines, bool atBottom, float pageDy) {
    size_t n = lines.size();
    if (n < 3) {
        return false;
    }
    const TrimLine& line = atBottom ? lines[n - 1] : lines[0];
    float gap = atBottom ? line.top - lines[n - 2].bottom : lines[1].top - line.bottom;
    float edge = atBottom ? pageDy - line.bottom : line.top;
    return gap >= std::max(BodyLineGap(lines) * 2.0f, 8.0f) && edge < pageDy * 0.12f &&
           line.bottom - line.top <= pageDy * 0.05f;
}

bool TrimScanner::IsOnAnotherPage(const TrimLine& line, int page) const {
    for (int p = 0; p < PageCount(); p++) {
        if (p == page) {
            continue;
        }
        const std::vector<TrimLine>& lines = pages[p].lines;
        for (size_t i = lines.size() - std::min(lines.size(), (size_t)kMaxEdgeLines); i < lines.size(); i++) {
            if (lines[i].key == line.key && fabsf(lines[i].top - line.top) <= kSameHeight) {
                return true;
            }
        }
    }
    return false;
}

// the last footnote line among those taken for a footer, or -1
int TrimScanner::FindFootnote(int page, int firstFooter, float footerTop) const {
    const std::vector<TrimLine>& lines = pages[page].lines;
    int found = -1;
    for (int i = firstFooter; i < (int)lines.size(); i++) {
        const TrimLine& line = lines[i];
        if (line.key == 0 || line.key == kPageNumberKey) {
            continue; // no words: a page number, however it is written
        }
        // the lines above it that follow closely are the same note
        int start = i;
        while (start > 0 && start > i - kMaxNoteLines && lines[start].mark == TrimMark::None &&
               lines[start].top - lines[start - 1].bottom < (lines[start].bottom - lines[start].top) * 0.9f) {
            start--;
        }
        TrimMark mark = lines[start].mark;
        if (mark == TrimMark::None || (mark == TrimMark::Number && lines[start].top >= footerTop)) {
            continue;
        }
        // "12 The Title" is a footer when the title is on other pages too; a
        // raised number is a note even if it says "Ibid." like the last one
        if ((mark == TrimMark::Raised && start == i) || !IsOnAnotherPage(line, page)) {
            found = i;
        }
    }
    return found;
}

// --- what the page shows --------------------------------------------------------

// The first and last inked row that lies at least partly between two heights
// (in points). False: there is none.
static bool InkBetween(const std::vector<uint8_t>& rows, float pageDy, float from, float to, float* top,
                       float* bottom) {
    int n = (int)rows.size();
    if (n == 0 || to <= from) {
        return false;
    }
    float scale = (float)n / pageDy;
    int y0 = std::max(0, (int)ceilf(from * scale - 0.001f));
    int y1 = std::min(n, (int)floorf(to * scale + 0.001f));
    while (y0 < y1 && !rows[y0]) {
        y0++;
    }
    while (y1 > y0 && !rows[y1 - 1]) {
        y1--;
    }
    if (y0 >= y1) {
        return false;
    }
    *top = (float)y0 / scale;
    *bottom = (float)y1 / scale;
    return true;
}

constexpr uint8_t kInkRow = 1;
constexpr uint8_t kRuleRow = 2; // inked, with an unbroken line in it
constexpr float kMaxRuleDy = 4.0f;

// If a ruled line starts at row y: the first row past it, going by step.
static int RuleEnd(const std::vector<uint8_t>& rows, int y, int step, int maxRows) {
    bool isRule = false;
    int end = y;
    while (end >= 0 && end < (int)rows.size() && rows[end]) {
        isRule = isRule || rows[end] == kRuleRow;
        end += step;
        if (std::abs(end - y) > maxRows) {
            return y;
        }
    }
    return isRule ? end : y;
}

// If what is drawn at the edge of a line goes on well past it, without reaching
// the next line. Step is 1 for downwards, -1 for upwards.
static bool IsInkedAcross(const std::vector<uint8_t>& rows, float pageDy, float edge, float nextLine, int step) {
    constexpr float kMaxPast = 4.0f; // an accent, or text recognized a bit off
    float scale = (float)rows.size() / pageDy;
    int from = (int)(edge * scale);
    int y = from;
    while (y >= 0 && y < (int)rows.size() && rows[y]) {
        y += step;
    }
    float end = (float)y / scale;
    return (float)std::abs(y - from) / scale > kMaxPast && (nextLine - end) * (float)step > 0;
}

void TrimScanner::FindBody(int page, const Common& common, bool keepFootnotes, TrimPage& out) const {
    const Page& p = pages[page];
    const std::vector<TrimLine>& lines = p.lines;
    int n = (int)lines.size();
    if (n < 2 || !out.hasContent) {
        return;
    }
    constexpr float kSlack = 2.0f;
    float headerBottom = common.headerDy > 0 ? common.headerDy + kSlack : -FLT_MAX;
    float footerTop = common.footerDy > 0 ? p.dy - common.footerDy - kSlack : FLT_MAX;
    int first = 0;
    int last = n - 1;
    while (first < n && lines[first].bottom <= headerBottom) {
        first++;
    }
    while (last >= 0 && lines[last].top >= footerTop) {
        last--;
    }
    if (last < first) {
        return; // all of it looked like header or footer
    }
    auto isRepeated = [](const TrimLine& l, const std::vector<Repeated>& known) {
        return std::any_of(known.begin(), known.end(),
                           [&l](const Repeated& r) { return r.key == l.key && fabsf(r.top - l.top) <= kSameHeight; });
    };
    if (first == 0) {
        while (first < kMaxEdgeLines && first < last && isRepeated(lines[first], common.repeatedTop)) {
            first++;
        }
    }
    if (last == n - 1) {
        while (n - 1 - last < kMaxEdgeLines && last > first && isRepeated(lines[last], common.repeatedBottom)) {
            last--;
        }
    }
    if (first == 0 && last > first && IsAtPlace(lines[0], false, p.dy, common.top)) {
        first++;
    }
    if (last == n - 1 && last > first && IsAtPlace(lines[last], true, p.dy, common.bottom)) {
        last--;
    }
    // Where only a few pages have a line set apart, it can be the end of a
    // paragraph or a heading: there it must be a page number or a note.
    auto isLone = [&](const TrimLine& l, bool atBottom) {
        bool isSure = (atBottom ? common.loneBottom : common.loneTop) || l.key == kPageNumberKey ||
                      (atBottom && l.key != 0 && l.mark == TrimMark::Raised);
        return isSure && IsLoneEdgeLine(lines, atBottom, p.dy);
    };
    if (first == 0 && last > first && isLone(lines[0], false)) {
        first++;
    }
    if (last == n - 1 && last > first && isLone(lines[last], true)) {
        last--;
    }
    // a page number right over the footer
    if (last < n - 1 && last > first && lines[last].key == kPageNumberKey &&
        lines[last + 1].top - lines[last].bottom < (lines[last].bottom - lines[last].top) * 0.5f &&
        p.dy - lines[last].bottom < p.dy * 0.14f) {
        last--;
    }
    bool hasFootnote = false;
    if (last < n - 1) {
        int note = FindFootnote(page, last + 1, footerTop);
        hasFootnote = note >= 0;
        if (hasFootnote && keepFootnotes) {
            last = note;
        }
    }
    bool hasHeader = first > 0;
    bool hasFooter = last < n - 1;
    // handwriting beside a page number: hiding one would cut through the other
    if (hasHeader && lines[first - 1].key == kPageNumberKey &&
        IsInkedAcross(p.inkRows, p.dy, lines[first - 1].bottom, lines[first].top, 1)) {
        hasHeader = false;
        first = 0;
    }
    if (hasFooter && lines[last + 1].key == kPageNumberKey &&
        IsInkedAcross(p.inkRows, p.dy, lines[last + 1].top, lines[last].bottom, -1)) {
        hasFooter = false;
        hasFootnote = false;
        last = n - 1;
    }

    float limitTop = 0;
    float limitBottom = p.dy;
    for (int i = 0; i < first; i++) {
        limitTop = std::max(limitTop, lines[i].bottom + 0.5f);
    }
    for (int i = last + 1; i < n; i++) {
        limitBottom = std::min(limitBottom, lines[i].top - 0.5f);
    }
    float top;
    float bottom;
    if (!InkBetween(p.inkRows, p.dy, limitTop, limitBottom, &top, &bottom)) {
        return;
    }
    // a rule under a header (over a footer) goes with it
    float scale = (float)p.inkRows.size() / p.dy;
    float t;
    float b;
    if (hasHeader) {
        float ruleBottom =
            (float)RuleEnd(p.inkRows, (int)roundf(top * scale), 1, (int)ceilf(kMaxRuleDy * scale)) / scale;
        if (ruleBottom > top && lines[first].top >= ruleBottom &&
            InkBetween(p.inkRows, p.dy, ruleBottom, bottom, &t, &b)) {
            limitTop = ruleBottom;
            top = t;
        }
    }
    if (hasFooter) {
        int y = (int)roundf(bottom * scale) - 1;
        float ruleTop = (float)(RuleEnd(p.inkRows, y, -1, (int)ceilf(kMaxRuleDy * scale)) + 1) / scale;
        if (ruleTop < bottom && lines[last].bottom <= ruleTop && InkBetween(p.inkRows, p.dy, top, ruleTop, &t, &b)) {
            limitBottom = ruleTop;
            bottom = b;
        }
    }
    out.hasHeader = hasHeader;
    out.hasFooter = hasFooter;
    out.hasFootnote = hasFootnote;
    out.top = top / p.dy;
    out.bottom = bottom / p.dy;
    out.limitTop = limitTop / p.dy;
    out.limitBottom = limitBottom / p.dy;
}

// --- pages without text -----------------------------------------------------------

struct InkRun {
    int first;
    int last;
};

struct Ink {
    int dx = 0;
    int dy = 0;
    std::vector<uint8_t> mask;
    std::vector<int> left;  // per row: first inked pixel (dx: none)
    std::vector<int> right; // per row: last inked pixel (-1: none)
};

// a thin line across much of the page
static bool IsRule(const Ink& ink, const InkRun& run) {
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
            n += ink.mask[y * ink.dx + x];
        }
        if (n >= span * 0.8f) {
            return true;
        }
    }
    return false;
}

// `runs` go inwards from the page's edge
static void FindBand(const Ink& ink, const std::vector<InkRun>& runs, bool atTop, int bodyLineDy, int bodyGap,
                     InkBand& out) {
    if (runs.size() < 2) {
        return;
    }
    auto gap = [atTop](const InkRun& outer, const InkRun& inner) {
        return atTop ? inner.first - outer.last : outer.first - inner.last;
    };
    int dx = ink.dx;
    int dy = ink.dy;
    const InkRun& text = runs[0];
    // a rule between them sets the header apart more clearly than space does; two
    // are a music staff
    bool ruled = runs.size() > 2 && IsRule(ink, runs[1]) && !IsRule(ink, text) && !IsRule(ink, runs[2]) &&
                 gap(text, runs[1]) <= dy * 0.025f;
    InkRun run = text;
    if (ruled) {
        run.first = std::min(text.first, runs[1].first);
        run.last = std::max(text.last, runs[1].last);
    }
    int textDy = text.last - text.first + 1;
    int space = ruled ? gap(runs[1], runs[2]) : gap(text, runs[1]);
    bool clear = ruled || space >= dy * 0.035f;
    // in a densely printed body the lines run together: their gaps are smaller
    // than any between two runs
    bool apart = ruled || space > std::max(bodyGap * 1.35f, dy * 0.0105f);
    bool isTall = textDy > dy * 0.04f || (bodyLineDy > 0 && textDy > bodyLineDy * 1.35f);
    if (isTall || (!clear && !apart && space < dy * 0.015f) || (!atTop && !clear && !apart)) {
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
    if (right - left < dx * 0.01f || (!ruled && right - left > dx * 0.9f)) {
        return;
    }
    for (int y = run.first; y <= run.last; y++) {
        for (int x = left; x <= right; x++) {
            if (ink.mask[y * dx + x]) {
                int bx = (x - left) * 8 / (right - left + 1);
                int by = (y - run.first) * 4 / (run.last - run.first + 1);
                out.shape[by * 8 + bx] += 1.0f;
            }
        }
    }
    out.found = true;
    out.clear = clear;
    out.apart = apart;
    out.space = (float)space / dy;
    out.top = (float)run.first / dy;
    out.bottom = (float)(run.last + 1) / dy;
    out.left = (float)left / dx;
    out.right = (float)(right + 1) / dx;
}

// Clears specks: spots of at most kMaxSpeck touching pixels. Dust beside a header
// makes it look as wide as the page, and under it hides the space that sets it
// apart. A digit is several times larger; a dot or an accent isn't missed.
static void RemoveSpecks(std::vector<uint8_t>& mask, int dx, int dy) {
    constexpr size_t kMaxSpeck = 5;
    std::vector<uint8_t> seen(mask.size());
    std::vector<int> spot;
    for (int start = 0; start < (int)mask.size(); start++) {
        if (!mask[start] || seen[start]) {
            continue;
        }
        spot.assign(1, start);
        seen[start] = 1;
        for (size_t i = 0; i < spot.size(); i++) {
            int x = spot[i] % dx;
            int y = spot[i] / dx;
            for (int yy = std::max(0, y - 1); yy <= std::min(dy - 1, y + 1); yy++) {
                for (int xx = std::max(0, x - 1); xx <= std::min(dx - 1, x + 1); xx++) {
                    int at = yy * dx + xx;
                    if (mask[at] && !seen[at]) {
                        seen[at] = 1;
                        spot.push_back(at);
                    }
                }
            }
        }
        if (spot.size() <= kMaxSpeck) {
            for (int at : spot) {
                mask[at] = 0;
            }
        }
    }
}

// Clears what touches the page's edge: the scanner's dark border, the shadow
// between two pages, a neighboring page.
static void RemoveBorders(std::vector<uint8_t>& mask, int dx, int dy) {
    std::vector<int> spot;
    auto add = [&](int x, int y) {
        int at = y * dx + x;
        if (mask[at]) {
            mask[at] = 0;
            spot.push_back(at);
        }
    };
    for (int x = 0; x < dx; x++) {
        add(x, 0);
        add(x, dy - 1);
    }
    for (int y = 0; y < dy; y++) {
        add(0, y);
        add(dx - 1, y);
    }
    while (!spot.empty()) {
        int at = spot.back();
        spot.pop_back();
        int x = at % dx;
        int y = at / dx;
        for (int yy = std::max(0, y - 1); yy <= std::min(dy - 1, y + 1); yy++) {
            for (int xx = std::max(0, x - 1); xx <= std::min(dx - 1, x + 1); xx++) {
                add(xx, yy);
            }
        }
    }
}

// False if the page can't be judged: blank, dark paper, or mostly a picture.
static bool FindEdgeBands(const TrimImage& image, std::vector<uint8_t>& rows, InkBand& header, InkBand& footer) {
    int dx = image.dx;
    int dy = image.dy;
    if (dx < 64 || dy < 64) {
        return false;
    }
    int nPixels = dx * dy;
    int histogram[256] = {};
    for (uint8_t l : image.lum) {
        histogram[l]++;
    }
    // the paper's own shade, so a yellowed scan is not all ink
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
    Ink ink;
    ink.dx = dx;
    ink.dy = dy;
    ink.mask.resize(nPixels);
    ink.left.assign(dy, dx);
    ink.right.assign(dy, -1);
    std::vector<uint8_t> inked(dy);
    int nInk = 0;
    for (int y = 0; y < dy; y++) {
        for (int x = 0; x < dx; x++) {
            if (image.lum[y * dx + x] < threshold) {
                ink.mask[y * dx + x] = 1;
                nInk++;
            }
        }
    }
    if (paper < 145 || nInk < 12 || nInk >= nPixels * 0.55f) {
        return false;
    }
    RemoveSpecks(ink.mask, dx, dy);
    rows.assign(dy, 0);
    for (int i = 0; i < nPixels; i++) {
        rows[i / dx] |= ink.mask[i];
    }
    RemoveBorders(ink.mask, dx, dy);
    for (int y = 0; y < dy; y++) {
        for (int x = 0; x < dx; x++) {
            if (ink.mask[y * dx + x]) {
                ink.left[y] = std::min(ink.left[y], x);
                ink.right[y] = x;
                inked[y] = 1;
            }
        }
    }
    std::vector<InkRun> runs;
    int maxHole = std::max(2, (int)(dy * 0.007f));
    for (int y = 0; y < dy; y++) {
        if (!inked[y]) {
            continue;
        }
        if (runs.empty() || y - runs.back().last > maxHole) {
            runs.push_back({y, y});
        } else {
            runs.back().last = y;
        }
    }
    std::vector<int> heights;
    std::vector<int> gaps;
    for (size_t i = 0; i < runs.size(); i++) {
        if (runs[i].first > dy * 0.2f && runs[i].last < dy * 0.8f) {
            heights.push_back(runs[i].last - runs[i].first + 1);
        }
        if (i > 0 && runs[i - 1].first > dy * 0.2f && runs[i].last < dy * 0.8f) {
            gaps.push_back(runs[i].first - runs[i - 1].last);
        }
    }
    int bodyLineDy = Median(heights, 0);
    int bodyGap = Median(gaps, 0);
    size_t nEdge = std::min((size_t)3, runs.size());
    FindBand(ink, std::vector<InkRun>(runs.begin(), runs.begin() + nEdge), true, bodyLineDy, bodyGap, header);
    FindBand(ink, std::vector<InkRun>(runs.rbegin(), runs.rbegin() + nEdge), false, bodyLineDy, bodyGap, footer);
    return true;
}

static bool SameRows(const InkBand& a, const InkBand& b) {
    return fabsf(a.top - b.top) <= 0.018f && fabsf(a.bottom - b.bottom) <= 0.018f;
}

static bool SameSpace(const InkBand& a, const InkBand& b) {
    return fabsf(a.top - b.top) <= 0.035f && fabsf(a.space - b.space) <= 0.012f &&
           fabsf((a.bottom - a.top) - (b.bottom - b.top)) <= 0.012f;
}

static bool SameLook(const InkBand& a, const InkBand& b) {
    if (!SameRows(a, b) || fabsf(a.left - b.left) > 0.07f || fabsf(a.right - b.right) > 0.07f) {
        return false;
    }
    if (a.right - a.left < 0.12f && b.right - b.left < 0.12f) {
        return true; // a page number: its digits change on every page
    }
    float dot = 0;
    float aa = 0;
    float bb = 0;
    for (int i = 0; i < 32; i++) {
        dot += a.shape[i] * b.shape[i];
        aa += a.shape[i] * a.shape[i];
        bb += b.shape[i] * b.shape[i];
    }
    return aa > 0 && bb > 0 && dot / sqrtf(aa * bb) > 0.90f;
}

using SameFn = bool (*)(const InkBand&, const InkBand&);

static std::vector<InkBand> KeepCommon(const std::vector<InkBand>& bands, SameFn same, int needed) {
    std::vector<InkBand> res;
    for (const InkBand& a : bands) {
        auto n = std::count_if(bands.begin(), bands.end(), [&](const InkBand& b) { return same(a, b); });
        if (n >= needed) {
            res.push_back(a);
        }
    }
    return res;
}

static bool IsKnown(const InkBand& band, SameFn same, const std::vector<InkBand>& known) {
    return band.found && std::any_of(known.begin(), known.end(), [&](const InkBand& k) { return same(band, k); });
}

void TrimScanner::FindLooks(std::vector<TrimPage>& out) const {
    std::vector<int> looked;
    for (int i = 0; i < PageCount(); i++) {
        if (pages[i].looked) {
            looked.push_back(i);
        }
    }
    // a sample of a long book is enough, and keeps the comparing short
    int nSamples = std::min(96, (int)looked.size());
    std::vector<InkBand> heads;
    std::vector<InkBand> apart;
    std::vector<InkBand> foots;
    std::vector<InkBand> footsApart;
    for (int i = 0; i < nSamples; i++) {
        const Page& p = pages[looked[(size_t)i * looked.size() / nSamples]];
        if (p.header.found) {
            if (p.header.clear) {
                heads.push_back(p.header);
            }
            if (p.header.apart) {
                apart.push_back(p.header);
            }
        }
        if (p.footer.found) {
            if (p.footer.clear) {
                foots.push_back(p.footer);
            }
            if (p.footer.apart) {
                footsApart.push_back(p.footer);
            }
        }
    }
    int needed = std::max(3, (int)ceilf(nSamples * 0.35f));
    std::vector<InkBand> headers = KeepCommon(heads, SameLook, needed);
    std::vector<InkBand> footers = KeepCommon(foots, SameLook, needed);
    // most headers' place, whatever they say (chapter names)
    int most = std::max(4, (nSamples + 1) / 2);
    std::vector<InkBand> places = KeepCommon(apart, SameRows, most);
    // and most lines' distance from the body, on pages that weren't put on the
    // scanner in quite the same way
    std::vector<InkBand> spacedTop = KeepCommon(apart, SameSpace, most);
    std::vector<InkBand> spacedBottom = KeepCommon(footsApart, SameSpace, most);
    for (int i : looked) {
        const Page& p = pages[i];
        bool hasHeader = (p.header.clear && IsKnown(p.header, SameLook, headers)) ||
                         IsKnown(p.header, SameRows, places) ||
                         (p.header.apart && IsKnown(p.header, SameSpace, spacedTop));
        bool hasFooter = (p.footer.clear && IsKnown(p.footer, SameLook, footers)) ||
                         (p.footer.apart && IsKnown(p.footer, SameSpace, spacedBottom));
        float top;
        float bottom;
        float limitTop = hasHeader ? p.header.bottom : 0;
        float limitBottom = hasFooter ? p.footer.top : 1;
        if ((!hasHeader && !hasFooter) || !InkBetween(p.inkRows, 1.0f, limitTop, limitBottom, &top, &bottom)) {
            continue;
        }
        TrimPage& o = out[i];
        o.hasHeader = hasHeader;
        o.hasFooter = hasFooter;
        o.top = top;
        o.bottom = bottom;
        o.limitTop = limitTop;
        o.limitBottom = limitBottom;
    }
}

// --- the scan ------------------------------------------------------------------------

// averages blocks of pixels, down to at most the size scans are looked at
static TrimImage Shrink(const TrimImage& image) {
    float scale = std::min((float)kTrimScanDx / image.dx, (float)kTrimScanDy / image.dy);
    if (scale >= 1.0f) {
        return image;
    }
    TrimImage res;
    res.dx = std::max(1, (int)(image.dx * scale));
    res.dy = std::max(1, (int)(image.dy * scale));
    res.lum.resize((size_t)res.dx * res.dy);
    for (int y = 0; y < res.dy; y++) {
        int y0 = (int)((int64_t)y * image.dy / res.dy);
        int y1 = (int)((int64_t)(y + 1) * image.dy / res.dy);
        for (int x = 0; x < res.dx; x++) {
            int x0 = (int)((int64_t)x * image.dx / res.dx);
            int x1 = (int)((int64_t)(x + 1) * image.dx / res.dx);
            int sum = 0;
            for (int yy = y0; yy < y1; yy++) {
                for (int xx = x0; xx < x1; xx++) {
                    sum += image.lum[(size_t)yy * image.dx + xx];
                }
            }
            res.lum[(size_t)y * res.dx + x] = (uint8_t)(sum / ((y1 - y0) * (x1 - x0)));
        }
    }
    return res;
}

// Where the page differs from its paper. minInk: a row with fewer such pixels
// doesn't count (dust). darker: only what is darker by that much.
static bool FindContent(const TrimImage& image, int paper, int contrast, bool darker, int minInk, TrimPage& out,
                        std::vector<uint8_t>& rows) {
    int dx = image.dx;
    int dy = image.dy;
    rows.assign(dy, 0);
    int left = dx;
    int right = -1;
    int top = -1;
    int bottom = -1;
    for (int y = 0; y < dy; y++) {
        const uint8_t* row = &image.lum[(size_t)y * dx];
        int n = 0;
        int rowLeft = dx;
        int rowRight = -1;
        int run = 0;
        int longest = 0;
        for (int x = 0; x < dx; x++) {
            int diff = paper - row[x];
            bool isInk = darker ? diff > contrast : std::abs(diff) > contrast;
            run = isInk ? run + 1 : 0;
            if (isInk) {
                longest = std::max(longest, run);
                n++;
                rowLeft = std::min(rowLeft, x);
                rowRight = x;
            }
        }
        if (n < minInk) {
            continue;
        }
        rows[y] = longest >= dx * 0.1f ? kRuleRow : kInkRow;
        top = top < 0 ? y : top;
        bottom = y;
        left = std::min(left, rowLeft);
        right = std::max(right, rowRight);
    }
    out.hasContent = top >= 0;
    if (out.hasContent) {
        out.left = (float)left / dx;
        out.right = (float)(right + 1) / dx;
        out.contentTop = (float)top / dy;
        out.contentBottom = (float)(bottom + 1) / dy;
    }
    return out.hasContent;
}

void TrimScanner::AddPage(const std::vector<TrimChar>& chars, const TrimImage& image, float pageDy, bool isScan) {
    pages.emplace_back();
    Page& p = pages.back();
    p.dy = std::max(1.0f, pageDy);
    if (image.dx < 8 || image.dy < 8 || image.lum.size() < (size_t)image.dx * image.dy) {
        return;
    }
    p.lines = CollectLines(chars, p.dy);
    if (!isScan) {
        int histogram[256] = {};
        for (uint8_t l : image.lum) {
            histogram[l]++;
        }
        int paper = (int)(std::max_element(histogram, histogram + 256) - histogram);
        FindContent(image, paper, 8, false, 1, p.found, p.inkRows);
        // content from edge to edge says nothing: a background, or a picture
        isScan = p.found.hasContent && p.found.contentBottom - p.found.contentTop >= 0.97f;
    }
    bool noText = p.lines.size() < 2;
    if (!isScan && !noText) {
        return;
    }
    TrimImage small = Shrink(image);
    if (isScan) {
        std::vector<uint8_t> sorted = small.lum;
        auto nth = sorted.begin() + (size_t)(sorted.size() * 0.9);
        std::nth_element(sorted.begin(), nth, sorted.end());
        int paper = *nth;
        int contrast = std::min(48, paper - 24);
        TrimPage ink;
        std::vector<uint8_t> rows;
        int minInk = std::max(2, (int)(small.dx * 0.01f));
        if (FindContent(small, paper, contrast, true, minInk, ink, rows) &&
            ink.contentBottom - ink.contentTop < 0.97f) {
            // a pixel of slack, so a stroke's faint edge is not clipped
            float sx = 1.0f / small.dx;
            float sy = 1.0f / small.dy;
            ink.left = std::max(0.0f, ink.left - sx);
            ink.right = std::min(1.0f, ink.right + sx);
            ink.contentTop = std::max(0.0f, ink.contentTop - sy);
            ink.contentBottom = std::min(1.0f, ink.contentBottom + sy);
            p.found = ink;
            p.inkRows = rows;
        } else {
            // all picture, or blank: leave it alone
            p.found = TrimPage();
            p.found.hasContent = 1;
            p.inkRows.assign(small.dy, 1);
        }
    }
    if (noText) {
        std::vector<uint8_t> rows;
        p.looked = FindEdgeBands(small, rows, p.header, p.footer);
        if (p.looked) {
            p.inkRows = rows;
        }
    }
}

std::vector<TrimPage> TrimScanner::Finish() const {
    std::vector<TrimPage> res;
    Common common;
    RunningBands(&common.headerDy, &common.footerDy);
    FindRepeated(false, common.repeatedTop);
    FindRepeated(true, common.repeatedBottom);
    common.top = CommonPlaces(false);
    common.bottom = CommonPlaces(true);
    int nWithText = 0;
    int nLoneTop = 0;
    int nLoneBottom = 0;
    for (const Page& p : pages) {
        if (p.lines.size() < 3) {
            continue;
        }
        nWithText++;
        bool top = IsAtPlace(p.lines.front(), false, p.dy, common.top) || IsLoneEdgeLine(p.lines, false, p.dy);
        bool bottom = IsAtPlace(p.lines.back(), true, p.dy, common.bottom) || IsLoneEdgeLine(p.lines, true, p.dy);
        nLoneTop += top ? 1 : 0;
        nLoneBottom += bottom ? 1 : 0;
    }
    common.loneTop = nLoneTop >= 4 && nLoneTop * 5 > nWithText * 3;
    common.loneBottom = nLoneBottom >= 4 && nLoneBottom * 5 > nWithText * 3;
    for (int i = 0; i < PageCount(); i++) {
        TrimPage page = pages[i].found;
        FindBody(i, common, false, page);
        page.noteHasFooter = page.hasFooter;
        page.noteBottom = page.bottom;
        page.noteLimitBottom = page.limitBottom;
        if (page.hasFootnote) {
            TrimPage noted = pages[i].found;
            FindBody(i, common, true, noted);
            page.noteHasFooter = noted.hasFooter;
            page.noteBottom = noted.bottom;
            page.noteLimitBottom = noted.limitBottom;
        }
        res.push_back(page);
    }
    FindLooks(res);
    return res;
}

void GetTrim(const TrimPage& page, int pageIdx, int pageCount, float pageDy, bool hideHeaderFooter, bool hideFootnotes,
             float* topOut, float* bottomOut) {
    *topOut = 0;
    *bottomOut = 1;
    if (!page.hasContent || pageDy <= 0) {
        return;
    }
    float pad = 6.0f / pageDy;
    float top = std::max(0.0f, page.contentTop - pad);
    float bottom = std::min(1.0f, page.contentBottom + pad);
    if (hideHeaderFooter) {
        bool keepNote = page.hasFootnote && !hideFootnotes;
        // the padding stops short of the header / footer it leaves out
        if (page.hasHeader) {
            top = std::max(top, std::max(page.top - pad, std::min(page.limitTop, page.top)));
        }
        if (keepNote ? page.noteHasFooter : page.hasFooter) {
            float b = keepNote ? page.noteBottom : page.bottom;
            float limit = keepNote ? page.noteLimitBottom : page.limitBottom;
            bottom = std::min(bottom, std::min(b + pad, std::max(limit, b)));
        }
    }
    // a document opens on the top of its first page and ends at the bottom of
    // its last
    if (pageIdx <= 0) {
        top = 0;
    }
    if (pageIdx >= pageCount - 1) {
        bottom = 1;
    }
    if (bottom > top) {
        *topOut = top;
        *bottomOut = bottom;
    }
}
