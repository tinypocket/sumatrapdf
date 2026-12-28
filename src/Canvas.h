/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

void UpdateDeltaPerLine();

LRESULT CALLBACK WndProcCanvas(HWND, UINT, WPARAM, LPARAM);
LRESULT WndProcCanvasAbout(MainWindow*, HWND, UINT, WPARAM, LPARAM);
bool IsDragDistance(int x1, int x2, int y1, int y2);
void CancelDrag(MainWindow*);
void StartAutoScrollAtCursor(MainWindow*);
// CmdToggleImages: outline images the way showLinks outlines links (debug aid)
bool ShowImageOutlines();
void ToggleShowImageOutlines();
// Draw a keyboard-focus ring on the canvas when document focus is on the frame
// (AdvanceFocus tab target). Call after painting the canvas client area (#4644).
void DrawCanvasKeyboardFocusIfNeeded(MainWindow* win, HDC hdc);
// Invalidate the canvas so the focus ring is shown/hidden after focus changes.
void InvalidateCanvasKeyboardFocus(MainWindow* win);

extern Kind kNotifAnnotation;

void RegisterCanvasDropTarget(HWND hwndCanvas);
void RevokeCanvasDropTarget(HWND hwndCanvas);
void DisconnectLastDragDataObject();

// Timer for mouse wheel smooth scrolling
constexpr UINT_PTR kSmoothScrollTimerID = 6;
// Timer for smooth middle-click auto-scroll (issue #2693)
constexpr UINT_PTR kAutoScrollTimerID = 7;
// Debounce for re-numbering keyboard link targets after scrolling (issue #2629)
constexpr UINT_PTR kLinkFollowTimerID = 11;
constexpr uint kLinkFollowRecomputeDelayInMs = 300;
// Blink for the keyboard text selection caret (issues #4684, #4116)
constexpr UINT_PTR kTextSelectCaretTimerID = 12;
// Debounce for popping up the floating selection toolbar after a selection
constexpr UINT_PTR kSelectionToolbarShowTimerID = 13;
// drives Library scroll easing / fling while it is moving
constexpr UINT_PTR kLibraryScrollTimerID = 14;
// tap-and-hold on a Recent/Library card opens the same context menu as a
// right-click (there is no right button on a touchscreen)
constexpr UINT_PTR kAboutHoldTimerID = 15;
// drives the Library's hover / press feedback while it is easing
constexpr UINT_PTR kLibraryFeedbackTimerID = 16;
// a press held on the dots between two pages (see MarginGap in Canvas.cpp)
constexpr UINT_PTR kMarginHoldTimerID = 20;
constexpr uint kSelectionToolbarShowDelayInMs = 500;
