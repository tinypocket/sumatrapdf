/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

#include "base/Base.h"

#include "PageTrim.h"

// must be last due to assert() over-write
#include "base/UtAssert.h"

// a page a point per pixel, so that rows of the picture are points of the page
constexpr int kDx = 320;
constexpr int kDy = 414;

struct TestPage {
    TrimImage image;
    std::vector<TrimChar> chars;

    explicit TestPage(int paper = 215) {
        image.dx = kDx;
        image.dy = kDy;
        for (int i = 0; i < kDx * kDy; i++) {
            // a little grain, as a real scan has
            image.lum.push_back((uint8_t)(paper + (i * 7919 % 5)));
        }
    }
    void Box(int x, int y, int dx, int dy) {
        for (int j = y; j < y + dy; j++) {
            for (int i = x; i < x + dx; i++) {
                image.lum[j * kDx + i] = 20;
            }
        }
    }
    // words of different widths, repeatable for the same seed
    void Ink(int x, int y, int dx, int dy, int seed) {
        int at = x;
        while (at < x + dx) {
            seed = (seed * 31 + 17) % 97;
            int word = std::min(6 + seed % 22, x + dx - at);
            Box(at, y, word, dy);
            at += word + 4;
        }
    }
    void InkBody(int page, int y = 70) {
        for (int i = 0; i < 13; i++) {
            Ink(40 + (page % 2) * 10, y + i * 22, 220 - (i * page) % 60, 8, page * 13 + i);
        }
    }
    // a line of real text, 8 points high; '^' raises the next character
    void Text(int x, int y, const char* s) {
        bool raised = false;
        for (; *s; s++) {
            if (*s == '^') {
                raised = true;
                continue;
            }
            if (*s != ' ') {
                TrimChar c;
                c.c = *s;
                c.left = (float)x;
                c.top = (float)(raised ? y - 2 : y);
                c.bottom = c.top + (raised ? 5 : 8);
                chars.push_back(c);
                Box(x, (int)c.top, 4, (int)(c.bottom - c.top));
            }
            raised = false;
            x += 5;
        }
    }
    void TextBody(int page, int y = 70, int nLines = 20) {
        for (int i = 0; i < nLines; i++) {
            char s[] = "Words of the body of the page, line a";
            s[36] = (char)('a' + (page * 7 + i) % 26);
            s[0] = (char)('A' + (page * 5 + i * 3) % 26);
            Text(40, y + i * 12, s);
        }
    }
};

static std::vector<TrimPage> Scan(const std::vector<TestPage>& pages, bool isScan) {
    TrimScanner scanner;
    for (const TestPage& p : pages) {
        scanner.AddPage(p.chars, p.image, (float)kDy, isScan);
    }
    return scanner.Finish();
}

static bool Near(float fraction, float points) {
    return fabsf(fraction * kDy - points) <= 1.6f;
}

// the shown part of the page in the middle of a document
static void Shown(const TrimPage& p, bool hideHeaderFooter, bool hideFootnotes, float* top, float* bottom) {
    GetTrim(p, 3, 8, (float)kDy, hideHeaderFooter, hideFootnotes, top, bottom);
}

// --- pages without text

static void TitleAndPageNumber() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        s.Ink(100, 26, 120, 7, 5); // the book's title
        s.InkBody(i);
        s.Ink(155, 385, 8 + i % 3, 7, i); // the page number
        pages.push_back(s);
    }
    // a page with a heading of its own there keeps it
    TestPage odd;
    odd.Ink(45, 22, 200, 14, 40);
    odd.InkBody(3);
    pages.push_back(odd);
    std::vector<TrimPage> res = Scan(pages, true);
    for (int i = 0; i < 8; i++) {
        const TrimPage& p = res[i];
        utassert(p.hasHeader && p.hasFooter);
        utassert(p.limitTop * kDy >= 33 && Near(p.top, 70));
        utassert(p.limitBottom * kDy <= 385 && Near(p.bottom, 342));
    }
    utassert(!res[8].hasHeader && !res[8].hasFooter);
}

static void HeaderWithRule() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        s.Ink(105, 25, 110, 7, 5);
        s.Ink(i % 2 ? 272 : 40, 25, 8, 7, i); // the page number changes sides
        s.Box(40, 37, 240, 1);
        s.InkBody(i, 48); // too close for a header without a rule
        pages.push_back(s);
    }
    for (const TrimPage& p : Scan(pages, true)) {
        utassert(p.hasHeader && !p.hasFooter);
        utassert(p.limitTop * kDy >= 37.5f && Near(p.top, 48));
    }
}

// an old book: chapter names and page numbers that change sides, with dust in
// the space under them and beside them
static void HeadersAtTheSameHeight() {
    auto page = [](int i, bool header, int bodyY) {
        TestPage s;
        if (header) {
            s.Ink(110 + i * 3, 18, 40 + (i * 37) % 80, 7, i * 5);
            s.Ink(i % 2 ? 270 : 40, 18, 14, 7, i);
        }
        s.Box(200, 32, 2, 1);
        s.Box(3, 20 + i, 1, 2);
        s.Box(315, 19, 2, 2);
        s.InkBody(i, bodyY);
        return s;
    };
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        pages.push_back(page(i, true, 48));
    }
    pages.push_back(page(9, true, 35)); // nearer the body, but where the others are
    pages.push_back(page(10, false, 48));
    std::vector<TrimPage> res = Scan(pages, true);
    for (int i = 0; i < 8; i++) {
        utassert(res[i].hasHeader && !res[i].hasFooter && Near(res[i].top, 48));
    }
    utassert(res[8].hasHeader);
    utassert(!res[9].hasHeader);
    // only three pages of eight have one
    pages.resize(8);
    for (int i = 0; i < 5; i++) {
        pages[i] = page(i, false, 48);
    }
    res = Scan(pages, true);
    for (int i = 5; i < 8; i++) {
        utassert(!res[i].hasHeader);
    }
}

// an old book, densely printed: the title is close to the body, whose lines run
// together, and the pages weren't put on the scanner in quite the same way; one
// has the shadow of the book's fold down its side
static void HeadersOnUnevenScans() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 9; i++) {
        TestPage s;
        int y = 18 + (i * 5) % 11;
        s.Ink(110 + i * 3, y, 40 + (i * 37) % 80, 7, i * 5);
        s.Box(150, y + 15, 1, 330); // between two columns
        for (int line = 0; line < 28; line++) {
            s.Ink(40, y + 15 + line * 12, 230 - (i * line) % 60, 8, i * 13 + line);
        }
        if (i == 4) {
            s.Box(0, 0, 9, kDy);
        }
        pages.push_back(s);
    }
    std::vector<TrimPage> res = Scan(pages, true);
    for (int i = 0; i < 9; i++) {
        utassert(res[i].hasHeader && !res[i].hasFooter);
        utassert(i == 4 || Near(res[i].top, (float)(33 + (i * 5) % 11)));
    }
}

static void NothingToCrop() {
    // a music staff under a word is not a header with its rule
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        s.Ink(40, 15, 40, 7, 5);
        for (int line = 0; line < 5; line++) {
            s.Box(40, 28 + line * 4, 240, 1);
        }
        s.InkBody(i);
        pages.push_back(s);
    }
    for (const TrimPage& p : Scan(pages, true)) {
        utassert(!p.hasHeader && !p.hasFooter);
    }
    // two pages can't tell what repeats
    std::vector<TestPage> two;
    for (int i = 0; i < 2; i++) {
        TestPage s;
        s.Ink(100, 26, 120, 7, 5);
        s.InkBody(i);
        two.push_back(s);
    }
    utassert(!Scan(two, true)[0].hasHeader);
    // blank, dark, and fewer pixels than claimed: shown whole
    std::vector<TestPage> odd(3);
    odd[1] = TestPage(40);
    odd[2].image.dy++;
    for (const TrimPage& p : Scan(odd, true)) {
        float top;
        float bottom;
        Shown(p, true, true, &top, &bottom);
        utassert(!p.hasHeader && top == 0 && bottom == 1);
    }
}

// --- pages with text

static void TextHeaderAndFooter() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        char number[] = "10";
        number[1] = (char)('0' + i);
        s.Text(100, 26, "The Title of the Book");
        s.TextBody(i);
        s.Text(155, 385, number);
        pages.push_back(s);
    }
    std::vector<TrimPage> res = Scan(pages, false);
    for (const TrimPage& p : res) {
        utassert(p.hasHeader && p.hasFooter && !p.hasFootnote);
        float top;
        float bottom;
        Shown(p, true, true, &top, &bottom);
        utassert(Near(top, 64) && Near(bottom, 312)); // 6 points around the body
        // the switch is off: only the blank margins go
        Shown(p, false, true, &top, &bottom);
        utassert(Near(top, 20) && Near(bottom, 399));
    }
    // the document's own top and bottom stay
    float top;
    float bottom;
    GetTrim(res[0], 0, 8, (float)kDy, true, true, &top, &bottom);
    utassert(top == 0 && Near(bottom, 312));
    GetTrim(res[7], 7, 8, (float)kDy, true, true, &top, &bottom);
    utassert(Near(top, 64) && bottom == 1);
    GetTrim(res[0], 0, 1, (float)kDy, true, true, &top, &bottom);
    utassert(top == 0 && bottom == 1);
}

// notes written by hand between the lines, one row of them beside the page number
static void HandwritingBesideThePageNumber() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        s.Text(40, 26, "12");
        s.TextBody(i, 60);
        if (i == 3) {
            s.Box(80, 24, 120, 22);
        }
        pages.push_back(s);
    }
    std::vector<TrimPage> res = Scan(pages, false);
    utassert(res[2].hasHeader && !res[3].hasHeader);
}

// a small page number right over a line that every page has
static void PageNumberOverTheFooter() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        s.TextBody(i);
        s.Text(150, 376, "- 6 -");
        s.Text(60, 386, "Translated by the monastery");
        pages.push_back(s);
    }
    for (const TrimPage& p : Scan(pages, false)) {
        utassert(p.hasFooter && Near(p.bottom, 306));
    }
}

static void Footnote() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        s.TextBody(i);
        if (i == 3) {
            s.Text(40, 370, "^4 Where the words of this page are from");
        }
        pages.push_back(s);
    }
    TrimPage p = Scan(pages, false)[3];
    utassert(p.hasFooter && p.hasFootnote && !p.noteHasFooter);
    float top;
    float bottom;
    Shown(p, true, true, &top, &bottom);
    utassert(Near(bottom, 312));
    Shown(p, true, false, &top, &bottom);
    utassert(Near(bottom, 384));
}

// a first line that stands apart on a few pages is a heading or the end of a
// paragraph, wherever other pages have their body's first line
static void FirstLineOfTheBody() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 12; i++) {
        TestPage s;
        if (i % 3 == 0) {
            s.Text(40, 30, i % 2 ? "the end of a paragraph" : "And a heading here");
            s.TextBody(i, 60);
        } else {
            s.TextBody(i, 30);
        }
        pages.push_back(s);
    }
    for (const TrimPage& p : Scan(pages, false)) {
        utassert(!p.hasHeader && !p.hasFooter);
    }
    // a page number is one even on a single page
    pages[1] = TestPage();
    pages[1].Text(150, 30, "- 12 -");
    pages[1].TextBody(1, 60);
    utassert(Scan(pages, false)[1].hasHeader);
}

// --- frames, dirt and Smart width

static void SidesOf(const TrimPage& p, float* left, float* right) {
    GetSides(p, 3, 8, true, true, left, right);
    *left *= kDx;
    *right *= kDx;
}

static bool NearX(float x, float expected) {
    return fabsf(x - expected) <= 2.6f;
}

static void DrawFrame(TestPage& s, int x, int y, int dx, int dy) {
    s.Box(x, y, dx, 2);
    s.Box(x, y + dy - 2, dx, 2);
    s.Box(x, y, 2, dy);
    s.Box(x + dx - 2, y, 2, dy);
}

static void FrameAroundTheText() {
    for (bool isScan : {false, true}) {
        std::vector<TestPage> pages;
        for (int i = 0; i < 8; i++) {
            TestPage s(isScan ? 215 : 250);
            if (!isScan) {
                std::fill(s.image.lum.begin(), s.image.lum.end(), (uint8_t)255);
            }
            DrawFrame(s, 20, 30, 280, 360);
            if (isScan) {
                s.Ink(100, 14, 120, 7, 5); // a title over the frame
                for (int j = 0; j < 12; j++) {
                    s.Box(50, 70 + j * 22, 200, 8);
                }
            } else {
                s.Text(100, 12, "The title of the book");
                s.TextBody(i);
            }
            pages.push_back(s);
        }
        for (const TrimPage& p : Scan(pages, isScan)) {
            utassert(p.hasHeader && !p.hasFooter);
            utassert(Near(p.top, 70));
            float left;
            float right;
            SidesOf(p, &left, &right);
            utassert(NearX(left, isScan ? 50.0f : 40.0f));
            utassert(right < 260);
            float top;
            float bottom;
            Shown(p, true, true, &top, &bottom);
            utassert(top * kDy > 32 && bottom * kDy < 388); // none of the frame
        }
    }
}

// the music is a picture, only the page number is text
static void PageNumberUnderAPicture() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 12; i++) {
        TestPage s;
        std::fill(s.image.lum.begin(), s.image.lum.end(), (uint8_t)255);
        if (i % 2) {
            s.TextBody(i);
        } else {
            for (int j = 0; j < 12; j++) {
                s.Box(50, 70 + j * 24, 200, 8);
            }
        }
        char no[] = "10";
        no[1] = (char)('0' + i % 10);
        s.Text(155, 385, no);
        pages.push_back(s);
    }
    for (const TrimPage& p : Scan(pages, false)) {
        utassert(p.hasFooter && !p.hasHeader && p.bottom * kDy < 350);
    }
}

// a table's outline belongs to the text
static void TableOnOnePage() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        std::fill(s.image.lum.begin(), s.image.lum.end(), (uint8_t)255);
        if (i == 3) {
            DrawFrame(s, 20, 60, 280, 320);
        }
        s.TextBody(i);
        pages.push_back(s);
    }
    std::vector<TrimPage> res = Scan(pages, false);
    float left;
    float right;
    SidesOf(res[3], &left, &right);
    utassert(NearX(left, 20) && NearX(right, 300));
    utassert(Near(res[3].contentTop, 60) && Near(res[3].contentBottom, 380));
    SidesOf(res[2], &left, &right);
    utassert(NearX(left, 40));
}

static void DirtyEdgesAndStamps() {
    std::vector<TestPage> pages;
    for (int i = 0; i < 8; i++) {
        TestPage s;
        for (int j = 0; j < 13; j++) {
            s.Box(50, 60 + j * 20, 200, 8);
        }
        s.Box(0, 0, 9, kDy); // the scanner's dark edge
        s.Box(0, kDy - 5, kDx, 5);
        // a library's faint stamp
        for (int y = 350; y < 395; y += 5) {
            for (int x = 262; x < 310; x++) {
                s.image.lum[y * kDx + x] = 165;
                s.image.lum[(y + 1) * kDx + x] = 165;
            }
        }
        pages.push_back(s);
    }
    for (const TrimPage& p : Scan(pages, true)) {
        float left;
        float right;
        SidesOf(p, &left, &right);
        utassert(NearX(left, 50) && NearX(right, 250));
        utassert(Near(p.contentBottom, 308));
    }
    // on one page only it can be a note
    for (size_t i = 0; i < pages.size(); i++) {
        for (int y = 340; y < 400 && i != 4; y++) {
            for (int x = 255; x < 315; x++) {
                pages[i].image.lum[y * kDx + x] = 215;
            }
        }
    }
    float left;
    float right;
    SidesOf(Scan(pages, true)[4], &left, &right);
    utassert(right > 300);
}

// a page-filling drawing that touches the edge isn't dirt
static void DrawingAtTheEdge() {
    TestPage s;
    for (int i = 0; i < 8; i++) {
        s.Box(0, 40 + i * 45, 300, 2);
        s.Box(10 + i * 40, 40, 2, 330);
    }
    TrimPage p = Scan({s, s, s}, true)[1];
    float left;
    float right;
    SidesOf(p, &left, &right);
    utassert(left < 3 && right > 288);
}

static void SteadyWidth() {
    std::vector<TrimPage> pages(20);
    std::vector<float> dx(20, 600.0f);
    for (size_t i = 0; i < pages.size(); i++) {
        TrimPage& p = pages[i];
        p.hasContent = 1;
        p.left = p.bodyLeft = p.noteLeft = 0.1f;
        p.right = p.bodyRight = p.noteRight = 0.8f;
    }
    pages[4].bodyRight = 0.4f;  // a narrow page
    pages[5].bodyRight = 0.97f; // a wide picture
    pages[6].bodyRight = 0.81f;
    float dxText = GetSteadyWidth(pages, dx, true, true);
    utassert(dxText > 419 && dxText < 430);
    pages[7].hasContent = 0;
    utassert(fabsf(GetSteadyWidth(pages, dx, false, true) - 420) < 1);
    utassert(GetSteadyWidth({}, {}, true, true) == 0);
    // a few words on an empty page are not blown up
    TrimPage few;
    few.hasContent = 1;
    few.left = few.bodyLeft = 0.9f;
    few.right = few.bodyRight = 0.95f;
    float left;
    float right;
    GetSides(few, 3, 8, true, true, &left, &right);
    utassert(right - left > 0.29f && right <= 1.001f && left <= 0.9f);
}

void PageTrim_UnitTests() {
    FrameAroundTheText();
    PageNumberUnderAPicture();
    TableOnOnePage();
    DirtyEdgesAndStamps();
    DrawingAtTheEdge();
    SteadyWidth();
    TitleAndPageNumber();
    HeaderWithRule();
    HeadersAtTheSameHeight();
    HeadersOnUnevenScans();
    NothingToCrop();
    FirstLineOfTheBody();
    TextHeaderAndFooter();
    HandwritingBesideThePageNumber();
    PageNumberOverTheFooter();
    Footnote();
}
