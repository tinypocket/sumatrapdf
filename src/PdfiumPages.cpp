/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

// SHARED with the Android reader, see PageTrim.h.

#include "PdfiumPages.h"

#include "fpdf_annot.h"
#include "fpdf_edit.h"
#include "fpdf_text.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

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

static void DrawPaperclip(FPDF_ANNOTATION annot) {
    constexpr int kHiddenOrNoView = 2 | 32;
    FS_RECTF r;
    if (FPDFAnnot_GetSubtype(annot) != FPDF_ANNOT_FILEATTACHMENT || FPDFAnnot_HasKey(annot, "AP") ||
        (FPDFAnnot_GetFlags(annot) & kHiddenOrNoView) || !FPDFAnnot_GetRect(annot, &r)) {
        return;
    }
    float dx = fabsf(r.right - r.left);
    float dy = fabsf(r.top - r.bottom);
    if (dx < 1 || dy < 1) {
        return;
    }
    unsigned red = 0;
    unsigned green = 0;
    unsigned blue = 0;
    unsigned alpha = 0;
    if (!FPDFAnnot_HasKey(annot, "C") ||
        !FPDFAnnot_GetColor(annot, FPDFANNOT_COLORTYPE_Color, &red, &green, &blue, &alpha)) {
        red = green = blue = 0;
    }
    // the wire is laid out in a box of 10 by 20
    float scale = std::min(dx / 10, dy / 20);
    float x = std::min(r.left, r.right) + (dx - 10 * scale) / 2;
    float y = std::min(r.top, r.bottom) + (dy - 20 * scale) / 2;
    char s[512];
    int n = snprintf(s, sizeof(s),
                     "q %.3f %.3f %.3f RG %.4f 0 0 %.4f %.3f %.3f cm 1.2 w 1 J 1 j "
                     "3.5 13 m 3.5 6 l 3.5 4 6.5 4 6.5 6 c 6.5 15.5 l 6.5 19.5 1.2 19.5 1.2 15.5 c "
                     "1.2 5 l 1.2 -0.4 8.8 -0.4 8.8 5 c 8.8 14 l S Q",
                     red / 255.f, green / 255.f, blue / 255.f, scale, scale, x, y);
    std::vector<FPDF_WCHAR> ws(s, s + n);
    ws.push_back(0);
    // only in memory: the file stays as it is
    FPDFAnnot_SetAP(annot, FPDF_ANNOT_APPEARANCEMODE_NORMAL, ws.data());
}

FPDF_PAGE LoadPdfiumPage(FPDF_DOCUMENT doc, int pageIdx) {
    FPDF_PAGE page = FPDF_LoadPage(doc, pageIdx);
    int n = page ? FPDFPage_GetAnnotCount(page) : 0;
    for (int i = 0; i < n; i++) {
        if (FPDF_ANNOTATION annot = FPDFPage_GetAnnot(page, i)) {
            DrawPaperclip(annot);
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
