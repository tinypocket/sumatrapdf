/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

// Reads a PDF's pages with PDFium for the smart margins scan.
// SHARED with the Android reader, see PageTrim.h.

#pragma once

#include "PageTrim.h"

#if defined(_WIN32) && !defined(NOMINMAX)
#define NOMINMAX // fpdfview.h includes windows.h
#endif
#include "fpdfview.h"

// PDFium is not thread safe: the caller must keep every other PDFium call out
// while this runs. One page a call, so that others get their turn.
void AddPdfiumPage(FPDF_DOCUMENT doc, int pageIdx, TrimScanner& scanner);
