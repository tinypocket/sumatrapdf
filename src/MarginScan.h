/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

// Smart margins on Windows: reads every page of a document for the shared rules
// (PageTrim.h) and remembers the result next to the settings.

#include "PageTrim.h"

class EngineBase;

struct MarginScanResult {
    Vec<TrimPage> pages; // of all pages
    // the document-wide header and footer, as distances in points from the
    // page's top and bottom edge; 0: none
    float headerDy = 0.0f;
    float footerDy = 0.0f;
};

// Slow; for a background thread. onProgress gets the number of pages done.
void ScanDocumentMargins(EngineBase* engine, const Func1<int>& onProgress, MarginScanResult& res);
// only the document-wide header and footer, from a few pages: quick
void ScanRunningBands(EngineBase* engine, float* headerDy, float* footerDy);
void ForgetSmartMarginCache(Str docPath);
