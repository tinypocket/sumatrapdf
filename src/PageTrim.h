/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

// Smart margins: where each page's content, header, footer and footnotes are.
// SHARED: src/PageTrim.* and src/PdfiumPages.* are the same files in the
// Android reader (core/pdf/src/main/cpp), so that both trim every page alike.
// Change them here, then copy them there. Standard C++ only.

#pragma once

#include <cstdint>
#include <vector>

// a character of the page's text; in points from the top left of the page as shown
struct TrimChar {
    int c = 0;
    float left = 0;
    float top = 0;
    float bottom = 0;
};

// the page's brightness, a byte per pixel, rows back to back
struct TrimImage {
    std::vector<uint8_t> lum;
    int dx = 0;
    int dy = 0;
};

// What the scan found on one page, in fractions of its width and height. Plain
// data: both apps keep it on disk as it is (kTrimVersion).
struct TrimPage {
    int32_t hasContent = 0; // 0: a blank page
    int32_t hasHeader = 0;
    int32_t hasFooter = 0;
    int32_t hasFootnote = 0;
    int32_t noteHasFooter = 0; // for when footnotes stay visible, as the note* below
    float left = 0;
    float right = 1;
    float contentTop = 0;
    float contentBottom = 1;
    float top = 0; // of the text and drawings between header and footer
    float bottom = 1;
    float limitTop = 0; // where the header ends: padding must not go past it
    float limitBottom = 1;
    float noteBottom = 1;
    float noteLimitBottom = 1;
};

// raise it when the rules change, so that remembered scans are redone
constexpr int kTrimVersion = 2;

// the size (at most) at which a scanned page is looked at
constexpr int kTrimScanDx = 320;
constexpr int kTrimScanDy = 719;

enum class TrimMark : uint8_t {
    None,
    Number, // a plain number and then words: could be a page number and a title
    Symbol, // an asterisk or a dagger
    Raised, // a raised number: nothing else starts like that
};

struct TrimLine {
    float top = 0;
    float bottom = 0;
    uint32_t key = 0; // of its wording, without digits and punctuation; 0: none
    TrimMark mark = TrimMark::None;
};

// a line of ink at the edge of a page without text; in fractions of the page
struct InkBand {
    bool found = false;
    bool clear = false; // well apart from the body
    bool apart = false; // by more than the body's own lines are
    float space = 0;    // to the body
    float top = 0;
    float bottom = 0;
    float left = 0;
    float right = 0;
    float shape[32] = {}; // how the ink is spread over an 8 x 4 grid
};

class TrimScanner {
  public:
    // One page, in order. isScan: a picture covers the page. The image is about
    // a pixel per point; for a scan, a few times kTrimScanDx x kTrimScanDy.
    void AddPage(const std::vector<TrimChar>& chars, const TrimImage& image, float pageDy, bool isScan);
    // after the last page
    std::vector<TrimPage> Finish() const;
    // the document-wide header's bottom and footer's top, as distances in
    // points from the page's top and bottom edge; 0: none
    void RunningBands(float* headerDy, float* footerDy) const;
    int PageCount() const { return (int)pages.size(); }

  private:
    struct Page {
        float dy = 0;
        std::vector<TrimLine> lines;
        std::vector<uint8_t> inkRows;
        TrimPage found; // only its content box
        bool looked = false;
        InkBand header;
        InkBand footer;
    };
    struct Repeated {
        uint32_t key;
        float top;
    };
    struct Place {
        float edge; // distance from the page's edge
        float dy;
    };
    struct Common { // what the document's pages share
        float headerDy = 0;
        float footerDy = 0;
        // most pages have a line set apart there, whatever it says
        bool loneTop = false;
        bool loneBottom = false;
        std::vector<Repeated> repeatedTop;
        std::vector<Repeated> repeatedBottom;
        std::vector<Place> top;
        std::vector<Place> bottom;
    };
    std::vector<Page> pages;

    void FindRepeated(bool atBottom, std::vector<Repeated>& out) const;
    int FindFootnote(int page, int firstFooter, float footerTop) const;
    bool IsOnAnotherPage(const TrimLine& line, int page) const;
    std::vector<Place> CommonPlaces(bool atBottom) const;
    static bool IsAtPlace(const TrimLine& line, bool atBottom, float pageDy, const std::vector<Place>& places);
    void FindBody(int page, const Common& common, bool keepFootnotes, TrimPage& out) const;
    void FindLooks(std::vector<TrimPage>& out) const;
};

// The part of a page to show, in fractions of its height.
void GetTrim(const TrimPage& page, int pageIdx, int pageCount, float pageDy, bool hideHeaderFooter, bool hideFootnotes,
             float* top, float* bottom);
