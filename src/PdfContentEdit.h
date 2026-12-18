/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// Editing what is drawn on a PDF page: the text lines, images and shapes in
// its content stream (as opposed to annotations, which sit on top of it).
// See PdfContentEdit.cpp for how elements are found and rewritten.

enum class PdfElemKind {
    Text,
    Image,
    Path,
    Shading,
    Form,
};

struct PdfElem {
    PdfElemKind kind = PdfElemKind::Path;
    // in page coordinates (the same space as annotation bounds)
    RectF bbox;
    // text elements: the line's text (utf8, owned) and its look
    Str text;
    float fontSize = 0; // in page units
    COLORREF color = 0;
    // a shape or picture covering most of the page (a background); not
    // picked by clicking, so a click on an empty spot still scrolls
    bool background = false;
    // which parts (see PdfContentEdit.cpp) make this element
    int firstPart = 0;
    int nParts = 0;
};

// an affine transform in page coordinates:
// x' = a*x + c*y + e, y' = b*x + d*y + f
struct PdfEditMatrix {
    float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
};

struct PdfPageContent;

PdfPageContent* PdfContentLoad(EngineBase* engine, int pageNo);
void PdfContentFree(PdfPageContent*);
int PdfContentPageNo(PdfPageContent*);
int PdfContentCount(PdfPageContent*);
PdfElem* PdfContentElem(PdfPageContent*, int idx);
// the smallest element at pt (page coordinates), -1 if none
int PdfContentHitTest(PdfPageContent*, PointF pt, float slack);

// Each edit rewrites the page's content. On success the page's content as it
// was before goes to undoOut (caller frees with str::Free) and can be put back
// with PdfContentRestore. The PdfPageContent no longer matches the page
// afterwards: load it again.
bool PdfContentTransformElem(EngineBase*, PdfPageContent*, int idx, PdfEditMatrix m, Str* undoOut);
bool PdfContentDeleteElem(EngineBase*, PdfPageContent*, int idx, Str* undoOut);
// errOut (optional, static string) says why the text couldn't be set
bool PdfContentSetText(EngineBase*, PdfPageContent*, int idx, Str utf8, Str* undoOut, const char** errOut);
bool PdfContentRestore(EngineBase*, int pageNo, Str content, Str* undoOut);
