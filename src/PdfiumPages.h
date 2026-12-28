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

// FPDF_InitLibrary, with PDFium's own fonts for Western text whose font isn't in
// the document: the system's are not the same size on Windows and Android, which
// moves the edges of the lines.
void InitPdfium();

// FPDF_LoadPage, with a picture for each paperclip, line, polygon, stamp, caret
// and redaction that came without one: PDFium makes one up only for other notes.
FPDF_PAGE LoadPdfiumPage(FPDF_DOCUMENT doc, int pageIdx);

// PDFium is not thread safe: the caller must keep every other PDFium call out
// while this runs. One page a call, so that others get their turn.
void AddPdfiumPage(FPDF_DOCUMENT doc, int pageIdx, TrimScanner& scanner);
