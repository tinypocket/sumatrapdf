/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

// the size (at most) a scanned page is rendered at to look at it
constexpr int kScanPageDx = 320;
constexpr int kScanPageDy = 720;

// a line of ink at the top or bottom edge of a scanned page; all in fractions
// of the page, `shape` is how the ink is spread over an 8 x 4 grid of the band
struct ScanBand {
    bool found = false;
    // well apart from the body; one that is not counts only where clear ones
    // on other pages show the header is
    bool clear = false;
    // and by more than the body's own lines are, which double spacing is not
    bool apart = false;
    float top = 0.0f;
    float bottom = 0.0f;
    float left = 0.0f;
    float right = 0.0f;
    float shape[32]{};
};

// plain data: kept in a Vec, which copies its elements bytewise
struct ScanPage {
    ScanBand header;
    ScanBand footer;
    int dy = 0;
    bool inkRows[kScanPageDy]{}; // per pixel row: is there ink
};

// where the body of a scanned page starts / ends, in fractions of the page
struct ScanBody {
    bool hasHeader = false;
    bool hasFooter = false;
    float headerBottom = 0.0f;
    float footerTop = 1.0f;
    float top = 0.0f;
    float bottom = 1.0f;
};

// what repeats across the pages
struct ScanBands {
    Vec<ScanBand> headers;
    Vec<ScanBand> footers;
    // where on the page most headers are, whatever they say (chapter names,
    // page numbers that change sides)
    Vec<ScanBand> headerRows;
};

bool AnalyzeScanPage(const Vec<u8>& lum, int dx, int dy, ScanPage& out);
void FindScanBands(const Vec<ScanPage>& pages, ScanBands& out);
bool FindScanBody(const ScanPage& page, const ScanBands& bands, ScanBody& out);
