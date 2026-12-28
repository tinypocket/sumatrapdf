/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

#include "base/Base.h"
#include "base/File.h"
#include "base/GuessFileType.h"
#include "base/LzmaSimpleArchive.h"
#include "base/Pixmap.h"
#include "base/Timer.h"
#include "base/Win.h"

#include "wingui/UIModels.h"

#include "Settings.h"
#include "DocController.h"
#include "EngineBase.h"
#include "EngineAll.h"
#include "AppTools.h"
#include "SumatraPDF.h"
#include "resource.h"
#include "MarginScan.h"

// not built for 32-bit Windows
#if defined(_M_X64) || defined(_M_ARM64)
#define HAS_PDFIUM 1
#include "PdfiumPages.h"
#else
#define HAS_PDFIUM 0
#endif

#if HAS_PDFIUM

// --- PDFium -------------------------------------------------------------------
// PDFs are read with the library the Android reader uses, so that both trim
// every page alike. It is a resource of the exe, unpacked once.

#if defined(_M_ARM64)
#define kPdfiumDir StrL("pdfium-7920-arm64")
#else
#define kPdfiumDir StrL("pdfium-7920-x64")
#endif

// around every PDFium call: it is not thread safe
static Mutex gPdfiumMutex;

static bool UnpackPdfium(Str dir, Str path) {
    LoadedDataResource res;
    lzma::SimpleArchive archive{};
    if (!LockDataResource(IDR_PDFIUM_PAK, &res) || !lzma::ParseSimpleArchive(res.data, res.dataSize, &archive)) {
        return false;
    }
    int idx = lzma::GetIdxFromName(&archive, StrL("pdfium.dll"));
    if (idx < 0) {
        return false;
    }
    int size = (int)archive.files[idx].uncompressedSize;
    if (file::GetSize(path) == size) {
        return true;
    }
    u8* data = lzma::GetFileDataByIdx(&archive, idx, nullptr);
    if (!data) {
        return false;
    }
    // under another name first, so that it is never seen half written
    TempStr tmp = fmt("%s.%d.tmp", path, (int)GetCurrentProcessId());
    bool ok = dir::CreateAll(dir) && file::WriteFile(tmp, Str((char*)data, size));
    free(data);
    ok = ok && MoveFileExW(CWStrTemp(tmp), CWStrTemp(path), MOVEFILE_REPLACE_EXISTING);
    if (!ok) {
        file::Delete(tmp);
    }
    // another window may have been quicker
    return ok || file::GetSize(path) == size;
}

// With gPdfiumMutex held. The calls are delay-loaded, and find the library that
// was loaded here by its full path.
static bool LoadPdfium() {
    static int state = 0; // 1: loaded, -1: can't be
    if (state == 0) {
        state = -1;
        TempStr dir = GetSumatraDataDirTemp();
        if (dir) {
            dir = path::JoinTemp(dir, kPdfiumDir);
            TempStr path = path::JoinTemp(dir, StrL("pdfium.dll"));
            if (UnpackPdfium(dir, path) && LoadLibraryExW(CWStrTemp(path), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH)) {
                FPDF_InitLibrary();
                state = 1;
            }
        }
        if (state < 0) {
            logf("smart margins: can't load PDFium, err=%d\n", (int)GetLastError());
        }
    }
    return state > 0;
}

// The file is opened here, not by PDFium, which would keep others from saving it.
struct PdfiumDoc {
    HANDLE file = INVALID_HANDLE_VALUE;
    FPDF_FILEACCESS access{};
    FPDF_DOCUMENT doc = nullptr;

    ~PdfiumDoc() {
        if (doc) {
            gPdfiumMutex.Lock();
            FPDF_CloseDocument(doc);
            gPdfiumMutex.Unlock();
        }
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
    }
};

static int ReadPdfBlock(void* param, unsigned long pos, unsigned char* buf, unsigned long size) {
    OVERLAPPED at{};
    at.Offset = pos;
    DWORD nRead = 0;
    return ReadFile((HANDLE)param, buf, size, &nRead, &at) && nRead == size;
}

// false: not a PDF file that PDFium can read
static bool OpenWithPdfium(EngineBase* engine, PdfiumDoc& pdf) {
    if (!IsOfKind(engine, kindEngineMupdf) || !str::EqI(engine->defaultExt, StrL(".pdf"))) {
        return false;
    }
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    pdf.file = CreateFileW(CWStrTemp(engine->FilePath()), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER size{};
    if (pdf.file == INVALID_HANDLE_VALUE || !GetFileSizeEx(pdf.file, &size) || size.QuadPart > INT_MAX) {
        return false;
    }
    pdf.access.m_FileLen = (unsigned long)size.QuadPart;
    pdf.access.m_GetBlock = ReadPdfBlock;
    pdf.access.m_Param = pdf.file;
    TempStr password = str::DupTemp(EngineMupdfGetPassword(engine));
    ScopedMutex lock(&gPdfiumMutex);
    if (!LoadPdfium()) {
        return false;
    }
    pdf.doc = FPDF_LoadCustomDocument(&pdf.access, password.s);
    return pdf.doc && FPDF_GetPageCount(pdf.doc) == engine->PageCount();
}

#endif

// --- other documents ----------------------------------------------------------

static void AddEnginePage(EngineBase* engine, int pageNo, TrimScanner& scanner) {
    std::vector<TrimChar> chars;
    TrimImage image;
    RectF media = engine->PageMediabox(pageNo);
    if (media.IsEmpty()) {
        scanner.AddPage(chars, image, 0, false);
        return;
    }
    int n = 0;
    Rect* coords = nullptr;
    Str text = engine->GetTextForPage(pageNo, &n, &coords);
    int byteIdx = 0; // the text is UTF-8, walked in step with the boxes
    for (int i = 0; coords && i < n; i++) {
        TrimChar ch;
        ch.c = byteIdx < text.len ? Utf8CodepointNext(text, byteIdx) : 0;
        Rect r = coords[i];
        if (ch.c > ' ' && r.dx > 0 && r.dy > 0) {
            ch.left = (float)r.x - media.x;
            ch.top = (float)r.y - media.y;
            ch.bottom = ch.top + (float)r.dy;
            chars.push_back(ch);
        }
    }
    // content from edge to edge is a picture of the page
    bool isScan = engine->PageContentBox(pageNo).dy >= media.dy * 0.97f;
    float zoom = std::min(1.0f, 1600 / std::max(media.dx, media.dy));
    if (isScan) {
        // a pixel less than the limit, as the renderer may round up
        zoom = std::min((float)kTrimScanDx / media.dx, (float)(kTrimScanDy - 1) / media.dy);
    }
    RenderPageArgs args(pageNo, zoom, 0);
    Pixmap* pix = engine->RenderPage(args);
    Vec<u8> lum;
    if (pix && pix->data && PixmapBrightness(pix, lum)) {
        image.dx = pix->width;
        image.dy = pix->height;
        image.lum.assign(lum.begin(), lum.end());
    }
    FreePixmap(pix);
    scanner.AddPage(chars, image, media.dy, isScan);
}

// --- all of them --------------------------------------------------------------

struct PageReader {
    EngineBase* engine;
    TrimScanner scanner;
#if HAS_PDFIUM
    PdfiumDoc pdf;
    bool isPdfium = false;
#endif

    explicit PageReader(EngineBase* engine) : engine(engine) {
#if HAS_PDFIUM
        isPdfium = OpenWithPdfium(engine, pdf);
#endif
    }
    void Add(int pageNo) {
#if HAS_PDFIUM
        if (isPdfium) {
            ScopedMutex lock(&gPdfiumMutex);
            AddPdfiumPage(pdf.doc, pageNo - 1, scanner);
            return;
        }
#endif
        AddEnginePage(engine, pageNo, scanner);
    }
};

void ScanRunningBands(EngineBase* engine, float* headerDy, float* footerDy) {
    *headerDy = 0;
    *footerDy = 0;
    int nPages = engine ? engine->PageCount() : 0;
    if (nPages < 3) {
        return;
    }
    PageReader reader(engine);
    // the pages RunningBands() looks at, or a few more
    int step = std::max(1, nPages / 6);
    for (int pageNo = 1; pageNo <= nPages; pageNo += step) {
        reader.Add(pageNo);
    }
    reader.scanner.RunningBands(headerDy, footerDy);
}

// Reading a long book takes seconds, and nothing about the result changes until
// the file does: it is kept next to the settings, by the document's path, size
// and time.
constexpr u32 kCacheMagic = 0x324d5343; // "CSM2"

struct CacheHeader {
    u32 magic;
    u32 version;
    u32 entrySize; // a layout change invalidates the file
    i32 nPages;
    u64 pathHash;
    i64 fileSize;
    u64 fileTime;
    float headerDy;
    float footerDy;
};

static u64 PathHash(Str path) {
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

static TempStr CachePathTemp(Str docPath) {
    TempStr dir = docPath.len > 0 ? GetPathInAppDataDirTemp(StrL("smartmargins")) : TempStr{};
    if (!dir || (!dir::Exists(dir) && !dir::Create(dir))) {
        return {};
    }
    return path::JoinTemp(dir, fmt("%016llx.bin", (unsigned long long)PathHash(docPath)));
}

// for the document as it is now
static CacheHeader MakeCacheHeader(Str docPath, int nPages) {
    CacheHeader h{};
    h.magic = kCacheMagic;
    h.version = kTrimVersion;
    h.entrySize = (u32)sizeof(TrimPage);
    h.nPages = nPages;
    h.pathHash = PathHash(docPath);
    h.fileSize = file::GetSize(docPath);
    FILETIME ft = file::GetModificationTime(docPath);
    h.fileTime = ((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return h;
}

static bool LoadCache(Str docPath, int nPages, MarginScanResult& res) {
    TempStr path = CachePathTemp(docPath);
    Str data = path ? file::ReadFile(path) : Str{};
    CacheHeader want = MakeCacheHeader(docPath, nPages);
    CacheHeader h;
    size_t pagesSize = (size_t)nPages * sizeof(TrimPage);
    bool ok = data.s && (size_t)data.len == sizeof(h) + pagesSize;
    if (ok) {
        memcpy(&h, data.s, sizeof(h));
        ok = memcmp(&h, &want, offsetof(CacheHeader, headerDy)) == 0;
    }
    if (ok) {
        res.headerDy = h.headerDy;
        res.footerDy = h.footerDy;
        for (int i = 0; i < nPages; i++) {
            TrimPage page;
            memcpy(&page, data.s + sizeof(h) + (size_t)i * sizeof(page), sizeof(page));
            res.pages.Append(page);
        }
    }
    str::Free(data);
    return ok;
}

// `h`: from before the scan, so that a file changed meanwhile is read again
static void SaveCache(Str docPath, CacheHeader h, const MarginScanResult& res) {
    TempStr path = CachePathTemp(docPath);
    if (!path || len(res.pages) == 0) {
        return;
    }
    h.headerDy = res.headerDy;
    h.footerDy = res.footerDy;
    std::vector<char> buf(sizeof(h) + (size_t)len(res.pages) * sizeof(TrimPage));
    memcpy(buf.data(), &h, sizeof(h));
    memcpy(buf.data() + sizeof(h), &res.pages[0], buf.size() - sizeof(h));
    file::WriteFile(path, Str(buf.data(), (int)buf.size()));
}

// the ⋯ menu's "Rescan margins": drop what was remembered for this document
void ForgetSmartMarginCache(Str docPath) {
    TempStr path = CachePathTemp(docPath);
    if (path) {
        file::Delete(path);
    }
}

void ScanDocumentMargins(EngineBase* engine, const Func1<int>& onProgress, MarginScanResult& res) {
    auto timer = TimeGet();
    int nPages = engine->PageCount();
    Str docPath = engine->FilePath();
    if (LoadCache(docPath, nPages, res)) {
        logf("smart margins: %d pages from the cache in %.0f ms\n", nPages, TimeSinceInMs(timer));
        return;
    }
    CacheHeader header = MakeCacheHeader(docPath, nPages);
    PageReader reader(engine);
    for (int pageNo = 1; pageNo <= nPages; pageNo++) {
        reader.Add(pageNo);
        if (pageNo % 20 == 0) {
            onProgress.Call(pageNo);
        }
    }
    int nHeaders = 0;
    int nFooters = 0;
    int nFootnotes = 0;
    for (const TrimPage& page : reader.scanner.Finish()) {
        nHeaders += page.hasHeader;
        nFooters += page.hasFooter;
        nFootnotes += page.hasFootnote;
        res.pages.Append(page);
    }
    reader.scanner.RunningBands(&res.headerDy, &res.footerDy);
    Str how = StrL("the document's engine");
#if HAS_PDFIUM
    if (reader.isPdfium) {
        how = StrL("PDFium");
    }
#endif
    logf("smart margins: scanned %d pages in %.0f ms, %d with a header, %d with a footer, %d with a footnote, by %s\n",
         nPages, TimeSinceInMs(timer), nHeaders, nFooters, nFootnotes, how);
    SaveCache(docPath, header, res);
}
