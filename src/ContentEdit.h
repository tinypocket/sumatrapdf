/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// "Edit page content" mode: select the text lines, pictures and shapes on a
// PDF page, then move, resize or delete them or change the text
// (PdfContentEdit.cpp does the editing).

struct ContentEditState;

constexpr UINT_PTR kContentEditPendingTimerID = 19;

bool IsContentEditOn(MainWindow*);
bool CanEditContent(MainWindow*);
void ToggleContentEdit(MainWindow*);
void ExitContentEdit(MainWindow*);
void DeleteContentEdit(MainWindow*);

bool ContentEditOnMouseDown(MainWindow*, int x, int y);
bool ContentEditOnMouseMove(MainWindow*, int x, int y);
bool ContentEditOnMouseUp(MainWindow*, int x, int y);
bool ContentEditOnDoubleClick(MainWindow*, int x, int y);
bool ContentEditSetCursor(MainWindow*, int x, int y);
bool ContentEditOnKeyDown(MainWindow*, WPARAM key);
// keys that must reach ContentEditOnKeyDown instead of the shortcut table
bool ContentEditWantsKey(MainWindow*, WPARAM key);
void ContentEditOnTimer(MainWindow*, UINT_PTR timerId);
void PaintContentEditOverlay(MainWindow*, HDC);
