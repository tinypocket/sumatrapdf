/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

// SHARED with the Android reader, see PageTrim.h.

#include "PdfiumPages.h"

#include "fpdf_annot.h"
#include "fpdf_edit.h"
#include "fpdf_sysfontinfo.h"
#include "fpdf_text.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

static FPDF_SYSFONTINFO* gSystemFonts = nullptr;

static void* MapFont(FPDF_SYSFONTINFO*, int weight, FPDF_BOOL italic, int charset, int pitch, const char* face,
                     FPDF_BOOL* exact) {
    if (charset == FXFONT_ANSI_CHARSET || charset == FXFONT_DEFAULT_CHARSET || charset == FXFONT_SYMBOL_CHARSET) {
        return nullptr; // PDFium has these itself
    }
    return gSystemFonts->MapFont ? gSystemFonts->MapFont(gSystemFonts, weight, italic, charset, pitch, face, exact)
                                 : nullptr;
}

static void* GetFont(FPDF_SYSFONTINFO*, const char*) {
    return nullptr;
}

static unsigned long GetFontData(FPDF_SYSFONTINFO*, void* font, unsigned int table, unsigned char* buf,
                                 unsigned long size) {
    return gSystemFonts->GetFontData(gSystemFonts, font, table, buf, size);
}

static unsigned long GetFaceName(FPDF_SYSFONTINFO*, void* font, char* buf, unsigned long size) {
    return gSystemFonts->GetFaceName(gSystemFonts, font, buf, size);
}

static int GetFontCharset(FPDF_SYSFONTINFO*, void* font) {
    return gSystemFonts->GetFontCharset(gSystemFonts, font);
}

static void DeleteFont(FPDF_SYSFONTINFO*, void* font) {
    gSystemFonts->DeleteFont(gSystemFonts, font);
}

void InitPdfium() {
    FPDF_InitLibrary();
    gSystemFonts = FPDF_GetDefaultSystemFontInfo();
    if (!gSystemFonts) {
        return;
    }
    static FPDF_SYSFONTINFO fonts; // PDFium keeps the address
    fonts.version = 1;
    fonts.MapFont = MapFont;
    fonts.GetFont = GetFont;
    fonts.GetFontData = GetFontData;
    fonts.GetFaceName = GetFaceName;
    fonts.GetFontCharset = GetFontCharset;
    fonts.DeleteFont = DeleteFont;
    FPDF_SetSystemFontInfo(&fonts);
}

struct PagePicture {
    FPDF_PAGEOBJECT obj = nullptr; // the picture most of the page is, if any
    bool isAll = false;            // the page shows nothing else
};

static PagePicture FindPagePicture(FPDF_PAGE page, const FS_RECTF& box) {
    PagePicture res;
    float area = (box.right - box.left) * (box.top - box.bottom);
    int n = FPDFPage_CountObjects(page);
    int nShown = 0;
    for (int i = 0; i < n; i++) {
        FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
        int type = FPDFPageObj_GetType(obj);
        bool isHidden =
            type == FPDF_PAGEOBJ_TEXT && FPDFTextObj_GetTextRenderMode(obj) == FPDF_TEXTRENDERMODE_INVISIBLE;
        nShown += isHidden ? 0 : 1; // the text of a scan that was read
        float l;
        float b;
        float r;
        float t;
        if (res.obj || type != FPDF_PAGEOBJ_IMAGE || !FPDFPageObj_GetBounds(obj, &l, &b, &r, &t)) {
            continue;
        }
        float dx = std::min(r, box.right) - std::max(l, box.left);
        float dy = std::min(t, box.top) - std::max(b, box.bottom);
        if (dx > 0 && dy > 0 && dx * dy >= area * 0.9f) {
            res.obj = obj;
        }
    }
    res.isAll = res.obj && nShown == 1 && FPDFPage_GetAnnotCount(page) == 0;
    return res;
}

// by quarter turns, clockwise
static void Turn(TrimImage& image, int turns) {
    if (turns == 2 || turns == 3) {
        std::reverse(image.lum.begin(), image.lum.end());
    }
    if (turns != 1 && turns != 3) {
        return;
    }
    TrimImage res;
    res.dx = image.dy;
    res.dy = image.dx;
    res.lum.resize(image.lum.size());
    for (int y = 0; y < res.dy; y++) {
        for (int x = 0; x < res.dx; x++) {
            res.lum[(size_t)y * res.dx + x] = image.lum[(size_t)(image.dy - 1 - x) * image.dx + y];
        }
    }
    image = res;
}

// The scanned page from its picture alone, which takes half the time of
// drawing it and leaves no pixel out. False: it has to be drawn.
static bool ReadPicture(FPDF_PAGE page, FPDF_PAGEOBJECT obj, const FS_RECTF& box, TrimImage& out) {
    FS_MATRIX m = {};
    bool isUpright = FPDFPageObj_GetMatrix(obj, &m) && m.b == 0 && m.c == 0 && m.a > 0 && m.d > 0;
    if (!isUpright || FPDFPageObj_HasTransparency(obj)) {
        return false;
    }
    // not a picture that would need more memory than a phone has
    FPDF_IMAGEOBJ_METADATA meta = {};
    constexpr float kMaxBytes = 100e6f;
    if (!FPDFImageObj_GetImageMetadata(obj, page, &meta) ||
        (float)meta.width * (float)meta.height * (meta.bits_per_pixel <= 8 ? 1 : 4) > kMaxBytes) {
        return false;
    }
    FPDF_BITMAP bmp = FPDFImageObj_GetBitmap(obj);
    if (!bmp) {
        return false;
    }
    int format = FPDFBitmap_GetFormat(bmp);
    int step = format == FPDFBitmap_Gray ? 1 : (format == FPDFBitmap_BGR ? 3 : (format == FPDFBitmap_BGRx ? 4 : 0));
    int dx = FPDFBitmap_GetWidth(bmp);
    int dy = FPDFBitmap_GetHeight(bmp);
    float pageDx = box.right - box.left;
    float pageDy = box.top - box.bottom;
    int rotation = FPDFPage_GetRotation(page); // how the page is turned to show it
    bool isSideways = rotation == 1 || rotation == 3;
    float scale = std::min(kTrimScanDx / (isSideways ? pageDy : pageDx), kTrimScanDy / (isSideways ? pageDx : pageDy));
    out.dx = std::max(8, (int)roundf(pageDx * scale));
    out.dy = std::max(8, (int)roundf(pageDy * scale));
    // which pixels fall in each column of the small picture: from[x] to from[x + 1]
    std::vector<int> from(out.dx + 1);
    for (int x = 0; x <= out.dx; x++) {
        float at = ((float)x / out.dx * pageDx + box.left - m.e) / m.a * dx;
        from[x] = std::clamp((int)ceilf(at - 0.5f), 0, dx);
    }
    // and which of its rows in each row of it
    auto firstRow = [&](int outY) {
        float at = (m.f + m.d - box.top + (float)outY / out.dy * pageDy) / m.d * dy;
        return std::clamp((int)ceilf(at - 0.5f), 0, dy);
    };
    out.lum.assign((size_t)out.dx * out.dy, 255);
    std::vector<uint8_t> grey(dx);
    std::vector<uint32_t> sums(dx);
    const uint8_t* pixels = (const uint8_t*)FPDFBitmap_GetBuffer(bmp);
    int stride = FPDFBitmap_GetStride(bmp);
    bool ok = step != 0 && pixels && dx >= out.dx && dy >= out.dy;
    for (int outY = 0; ok && outY < out.dy; outY++) {
        int y0 = firstRow(outY);
        int y1 = firstRow(outY + 1);
        // whole rows first, which is much faster than block by block
        std::fill(sums.begin(), sums.end(), 0);
        for (int y = y0; y < y1; y++) {
            const uint8_t* p = pixels + (size_t)y * stride;
            if (step > 1) {
                for (int x = 0; x < dx; x++, p += step) {
                    grey[x] = (uint8_t)((p[2] * 3u + p[1] * 6u + p[0]) / 10u);
                }
                p = grey.data();
            }
            uint32_t* to = sums.data();
            for (int x = 0; x < dx; x++) {
                to[x] += p[x];
            }
        }
        for (int x = 0; x < out.dx; x++) {
            uint32_t n = (uint32_t)(y1 - y0) * (from[x + 1] - from[x]);
            uint32_t sum = 0;
            for (int i = from[x]; i < from[x + 1]; i++) {
                sum += sums[i];
            }
            if (n > 0) {
                out.lum[(size_t)outY * out.dx + x] = (uint8_t)(sum / n);
            }
        }
    }
    FPDFBitmap_Destroy(bmp);
    if (!ok) {
        return false;
    }
    uint64_t total = 0;
    for (uint8_t l : out.lum) {
        total += l;
    }
    Turn(out, rotation);
    // a dark page can be one whose picture is stored inverted
    return total / out.lum.size() >= 128;
}

static void ReadText(FPDF_PAGE page, const FS_RECTF& box, int rotation, std::vector<TrimChar>& out) {
    FPDF_TEXTPAGE text = FPDFText_LoadPage(page);
    if (!text) {
        return;
    }
    int n = FPDFText_CountChars(text);
    for (int i = 0; i < n; i++) {
        FS_RECTF r;
        int c = (int)FPDFText_GetUnicode(text, i);
        if (c <= ' ' || FPDFText_IsGenerated(text, i) == 1 || !FPDFText_GetLooseCharBox(text, i, &r)) {
            continue;
        }
        float x0 = std::min(r.left, r.right) - box.left;
        float x1 = std::max(r.left, r.right) - box.left;
        float y0 = box.top - std::max(r.top, r.bottom);
        float y1 = box.top - std::min(r.top, r.bottom);
        float dx = box.right - box.left;
        float dy = box.top - box.bottom;
        TrimChar ch;
        ch.c = c;
        bool onPage = x1 > 0 && x0 < dx && y1 > 0 && y0 < dy;
        switch (rotation) {
            case 1:
                ch.left = dy - y1;
                ch.top = x0;
                ch.bottom = x1;
                break;
            case 2:
                ch.left = dx - x1;
                ch.top = dy - y1;
                ch.bottom = dy - y0;
                break;
            case 3:
                ch.left = y0;
                ch.top = dx - x1;
                ch.bottom = dx - x0;
                break;
            default:
                ch.left = x0;
                ch.top = y0;
                ch.bottom = y1;
        }
        if (onPage) {
            out.push_back(ch);
        }
    }
    FPDFText_ClosePage(text);
}

static void DrawPage(FPDF_PAGE page, float dx, float dy, bool isScan, TrimImage& out) {
    // PDFium shrinks a picture roughly: a scan is drawn larger than it is
    // looked at, and the scanner averages the rest
    float scale = isScan ? 3 * std::min(kTrimScanDx / dx, kTrimScanDy / dy) : std::min(1.0f, 1600 / std::max(dx, dy));
    out.dx = std::max(8, (int)roundf(dx * scale));
    out.dy = std::max(8, (int)roundf(dy * scale));
    out.lum.assign((size_t)out.dx * out.dy, 255);
    FPDF_BITMAP bmp = FPDFBitmap_CreateEx(out.dx, out.dy, FPDFBitmap_Gray, out.lum.data(), out.dx);
    if (!bmp) {
        out = TrimImage();
        return;
    }
    int flags = FPDF_ANNOT | (isScan ? 0 : FPDF_RENDER_NO_SMOOTHIMAGE);
    FPDF_RenderPageBitmap(bmp, page, 0, 0, out.dx, out.dy, 0, flags);
    FPDFBitmap_Destroy(bmp);
}

static void Add(std::string& s, const char* fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    s += buf;
}

// Draws what PDFium leaves out when it comes without a picture of its own.
static void DrawMissingPicture(FPDF_ANNOTATION annot) {
    constexpr int kHiddenOrNoView = 2 | 32;
    FPDF_ANNOTATION_SUBTYPE type = FPDFAnnot_GetSubtype(annot);
    bool isMissing = type == FPDF_ANNOT_FILEATTACHMENT || type == FPDF_ANNOT_LINE || type == FPDF_ANNOT_POLYGON ||
                     type == FPDF_ANNOT_POLYLINE || type == FPDF_ANNOT_STAMP || type == FPDF_ANNOT_CARET ||
                     type == FPDF_ANNOT_REDACT;
    FS_RECTF r;
    if (!isMissing || FPDFAnnot_HasKey(annot, "AP") || (FPDFAnnot_GetFlags(annot) & kHiddenOrNoView) ||
        !FPDFAnnot_GetRect(annot, &r)) {
        return;
    }
    float x = std::min(r.left, r.right);
    float y = std::min(r.top, r.bottom);
    float dx = fabsf(r.right - r.left);
    float dy = fabsf(r.top - r.bottom);
    // black, but red for what is to stand out, as in MuPDF
    unsigned red = type == FPDF_ANNOT_STAMP || type == FPDF_ANNOT_REDACT ? 255 : 0;
    unsigned green = 0;
    unsigned blue = 0;
    unsigned alpha = 0;
    if (FPDFAnnot_HasKey(annot, "C")) {
        FPDFAnnot_GetColor(annot, FPDFANNOT_COLORTYPE_Color, &red, &green, &blue, &alpha);
    }
    float unused;
    float width = 1;
    if (!FPDFAnnot_GetBorder(annot, &unused, &unused, &width) || width <= 0) {
        width = 1;
    }
    std::string s;
    Add(s, "q %.3f %.3f %.3f RG %.2f w 1 J 1 j ", red / 255.f, green / 255.f, blue / 255.f, width);
    if (type == FPDF_ANNOT_LINE) {
        FS_POINTF a;
        FS_POINTF b;
        if (!FPDFAnnot_GetLine(annot, &a, &b)) {
            return;
        }
        Add(s, "%.2f %.2f m %.2f %.2f l S Q", a.x, a.y, b.x, b.y);
    } else if (type == FPDF_ANNOT_POLYGON || type == FPDF_ANNOT_POLYLINE) {
        std::vector<FS_POINTF> pts(FPDFAnnot_GetVertices(annot, nullptr, 0));
        if (pts.size() < 2) {
            return;
        }
        FPDFAnnot_GetVertices(annot, pts.data(), (unsigned long)pts.size());
        for (size_t i = 0; i < pts.size(); i++) {
            Add(s, "%.2f %.2f %s ", pts[i].x, pts[i].y, i == 0 ? "m" : "l");
        }
        s += type == FPDF_ANNOT_POLYGON ? "s Q" : "S Q";
    } else if (dx < 1 || dy < 1) {
        return;
    } else if (type == FPDF_ANNOT_FILEATTACHMENT) {
        // a paperclip, its wire laid out in a box of 10 by 20
        float scale = std::min(dx / 10, dy / 20);
        Add(s, "%.4f 0 0 %.4f %.3f %.3f cm 1.2 w ", scale, scale, x + (dx - 10 * scale) / 2, y + (dy - 20 * scale) / 2);
        s += "3.5 13 m 3.5 6 l 3.5 4 6.5 4 6.5 6 c 6.5 15.5 l 6.5 19.5 1.2 19.5 1.2 15.5 c "
             "1.2 5 l 1.2 -0.4 8.8 -0.4 8.8 5 c 8.8 14 l S Q";
    } else if (type == FPDF_ANNOT_CARET) {
        Add(s, "%.2f %.2f m %.2f %.2f l %.2f %.2f l S Q", x + 1, y + 1, x + dx / 2, y + dy - 1, x + dx - 1, y + 1);
    } else {
        // the frame only: a stamp's words would need a font
        Add(s, "%.2f %.2f %.2f %.2f re S Q", x + width / 2, y + width / 2, std::max(0.f, dx - width),
            std::max(0.f, dy - width));
    }
    std::vector<FPDF_WCHAR> ws(s.begin(), s.end());
    ws.push_back(0);
    // only in memory: the file stays as it is
    FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, ws.data());
}

FPDF_PAGE LoadPdfiumPage(FPDF_DOCUMENT doc, int pageIdx) {
    FPDF_PAGE page = FPDF_LoadPage(doc, pageIdx);
    int n = page ? FPDFPage_GetAnnotCount(page) : 0;
    for (int i = 0; i < n; i++) {
        if (FPDF_ANNOTATION annot = FPDFPage_GetAnnot(page, i)) {
            DrawMissingPicture(annot);
            FPDFPage_CloseAnnot(annot);
        }
    }
    return page;
}

void AddPdfiumPage(FPDF_DOCUMENT doc, int pageIdx, TrimScanner& scanner) {
    std::vector<TrimChar> chars;
    TrimImage image;
    float dx = 0;
    float dy = 0;
    PagePicture picture;
    FPDF_PAGE page = LoadPdfiumPage(doc, pageIdx);
    if (page) {
        dx = FPDF_GetPageWidthF(page);
        dy = FPDF_GetPageHeightF(page);
        FS_RECTF box;
        if (dx > 0 && dy > 0 && FPDF_GetPageBoundingBox(page, &box)) {
            picture = FindPagePicture(page, box);
            ReadText(page, box, FPDFPage_GetRotation(page), chars);
            if (!picture.isAll || !ReadPicture(page, picture.obj, box, image)) {
                DrawPage(page, dx, dy, picture.obj != nullptr, image);
            }
        }
        FPDF_ClosePage(page);
    }
    scanner.AddPage(chars, image, dy, picture.obj != nullptr);
}
