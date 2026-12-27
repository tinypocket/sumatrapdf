/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

#include "base/Base.h"

#include "ScanMargins.h"

// must be last due to assert() over-write
#include "base/UtAssert.h"

constexpr int kDx = 320;
constexpr int kDy = 414;

struct TestScan {
    Vec<u8> lum;
    explicit TestScan(u8 paper = 215) {
        for (int i = 0; i < kDx * kDy; i++) {
            // a little grain, as a real scan has
            lum.Append((u8)(paper + (i * 7919 % 5)));
        }
    }
    void Box(int x, int y, int dx, int dy) {
        for (int j = y; j < y + dy; j++) {
            for (int i = x; i < x + dx; i++) {
                lum[j * kDx + i] = 20;
            }
        }
    }
    // words of different widths, repeatable for the same seed
    void Text(int x, int y, int dx, int dy, int seed) {
        int at = x;
        while (at < x + dx) {
            seed = (seed * 31 + 17) % 97;
            int word = std::min(6 + seed % 22, x + dx - at);
            Box(at, y, word, dy);
            at += word + 4;
        }
    }
    void Body(int page, int y = 70) {
        for (int i = 0; i < 13; i++) {
            Text(40 + (page % 2) * 10, y + i * 22, 220 - (i * page) % 60, 8, page * 13 + i);
        }
    }
};

static ScanPage Analyze(const TestScan& s) {
    ScanPage p;
    utassert(AnalyzeScanPage(s.lum, kDx, kDy, p));
    return p;
}

static void TitleAndPageNumber() {
    Vec<ScanPage> pages;
    for (int i = 0; i < 8; i++) {
        TestScan s;
        s.Text(100, 26, 120, 7, 5); // the book's title
        s.Body(i);
        s.Text(155, 385, 8 + i % 3, 7, i); // the page number
        pages.Append(Analyze(s));
    }
    ScanBands bands;
    FindScanBands(pages, bands);
    for (const ScanPage& p : pages) {
        ScanBody b;
        utassert(FindScanBody(p, bands, b));
        utassert(b.hasHeader && b.hasFooter);
        utassert(b.headerBottom * kDy >= 33 && b.top * kDy >= 69 && b.top * kDy <= 71);
        utassert(b.footerTop * kDy <= 385 && b.bottom * kDy >= 341 && b.bottom * kDy <= 343);
    }
    // a page with a heading of its own there keeps it
    TestScan odd;
    odd.Text(45, 22, 200, 14, 40);
    odd.Body(3);
    ScanBody b;
    utassert(!FindScanBody(Analyze(odd), bands, b));
}

static void HeaderWithRule() {
    Vec<ScanPage> pages;
    for (int i = 0; i < 8; i++) {
        TestScan s;
        s.Text(105, 25, 110, 7, 5);
        s.Text(i % 2 ? 272 : 40, 25, 8, 7, i); // the page number changes sides
        s.Box(40, 37, 240, 1);
        s.Body(i, 48); // too close for a header without a rule
        pages.Append(Analyze(s));
    }
    ScanBands bands;
    FindScanBands(pages, bands);
    utassert(len(bands.footers) == 0);
    for (const ScanPage& p : pages) {
        ScanBody b;
        utassert(FindScanBody(p, bands, b));
        utassert(b.hasHeader && !b.hasFooter);
        utassert(b.headerBottom * kDy >= 37.5f && b.top * kDy >= 47 && b.top * kDy <= 49);
    }
}

// an old book: chapter names and page numbers that change sides, with dust in
// the space under them
static void HeadersAtTheSameHeight() {
    auto page = [](int i, bool header, int bodyY) {
        TestScan s;
        if (header) {
            s.Text(110 + i * 3, 18, 40 + (i * 37) % 80, 7, i * 5);
            s.Text(i % 2 ? 270 : 40, 18, 14, 7, i);
        }
        s.Box(200, 32, 2, 1);
        s.Body(i, bodyY);
        return Analyze(s);
    };
    Vec<ScanPage> pages;
    for (int i = 0; i < 8; i++) {
        pages.Append(page(i, true, 48));
    }
    ScanBands bands;
    FindScanBands(pages, bands);
    ScanBody b;
    for (const ScanPage& p : pages) {
        utassert(FindScanBody(p, bands, b) && b.hasHeader && !b.hasFooter);
        utassert(b.top * kDy >= 47 && b.top * kDy <= 49);
    }
    // nearer the body, but where the others are
    utassert(FindScanBody(page(9, true, 35), bands, b) && b.hasHeader);
    utassert(!FindScanBody(page(10, false, 48), bands, b));
    // only three pages of eight have one
    for (int i = 0; i < 5; i++) {
        pages[i] = page(i, false, 48);
    }
    FindScanBands(pages, bands);
    utassert(len(bands.headerRows) == 0);
}

static void NothingToCrop() {
    // a music staff under a word is not a header with its rule
    Vec<ScanPage> pages;
    for (int i = 0; i < 8; i++) {
        TestScan s;
        s.Text(40, 15, 40, 7, 5);
        for (int line = 0; line < 5; line++) {
            s.Box(40, 28 + line * 4, 240, 1);
        }
        s.Body(i);
        pages.Append(Analyze(s));
    }
    ScanBands bands;
    FindScanBands(pages, bands);
    utassert(len(bands.headers) == 0 && len(bands.footers) == 0);

    // two pages can't tell what repeats
    Vec<ScanPage> two;
    for (int i = 0; i < 2; i++) {
        TestScan s;
        s.Text(100, 26, 120, 7, 5);
        s.Body(i);
        two.Append(Analyze(s));
    }
    FindScanBands(two, bands);
    utassert(len(bands.headers) == 0);

    ScanPage p;
    TestScan blank;
    utassert(!AnalyzeScanPage(blank.lum, kDx, kDy, p));
    TestScan dark(40);
    utassert(!AnalyzeScanPage(dark.lum, kDx, kDy, p));
    utassert(!AnalyzeScanPage(blank.lum, kDx, kDy + 1, p)); // fewer pixels than claimed
}

void ScanMargins_UnitTests() {
    TitleAndPageNumber();
    HeaderWithRule();
    HeadersAtTheSameHeight();
    NothingToCrop();
}
