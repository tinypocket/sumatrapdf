/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// The Settings window. Settings used to be spread over the Options dialog, the
// View and Theme menus, the night light pop-up and the advanced settings file.
// This puts the ones people change in one place, in a few groups (as the
// Android app does): a list of groups on the left, each with a line saying
// what it is set to, and the chosen group's settings on the right. Changes
// apply as soon as they are made and are saved; there is no OK / Cancel.
// Anything not here is still in Advanced settings, which is the last group's
// last row.
//
// Everything is drawn by hand, like the rest of the touch chrome: a row is a
// title, a one-line description and a control (a switch, a value that opens
// a menu of choices, a - / + stepper, or a chevron for an action).

#include "base/Base.h"
#include "base/Win.h"
#include "base/Dpi.h"
#include "base/UITask.h"
#include "base/GdiPlusUtil.h"

#include "wingui/UIModels.h"
#include "wingui/Layout.h"
#include "wingui/WinGui.h"
#include "wingui/Anim.h"

#include "Settings.h"
#include "AppSettings.h"
#include "GlobalPrefs.h"
#include "DisplayMode.h"
#include "DocController.h"
#include "EngineBase.h"
#include "DisplayModel.h"
#include "FileHistory.h"
#include "FileThumbnails.h"
#include "MainWindow.h"
#include "WindowTab.h"
#include "Menu.h"
#include "Commands.h"
#include "PdfDarkMode.h"
#include "Rail.h"
#include "Tabs.h"
#include "Theme.h"
#include "TopBar.h"
#include "SumatraConfig.h"
#include "SumatraPDF.h"
#include "Translations.h"
#include "DarkModeSubclass.h"
#include "SettingsWindow.h"

#ifndef WM_POINTERUPDATE
#define WM_POINTERUPDATE 0x0245
#define WM_POINTERDOWN 0x0246
#define WM_POINTERUP 0x0247
#endif

#ifndef WM_POINTERCAPTURECHANGED
#define WM_POINTERCAPTURECHANGED 0x024C
#endif

extern void MaybeRedrawHomePage();

namespace {

enum class RowKind {
    Toggle,  // a switch
    Choice,  // a value; clicking opens a menu of the choices
    Stepper, // - value +
    Action,  // a chevron; runs a command (usually opens a dialog)
};

// One setting. Plain function pointers (captureless lambdas below), so the
// table is static data and always reads the live preference.
struct SettingRow {
    RowKind kind = RowKind::Toggle;
    const char* title = nullptr;
    const char* detail = nullptr;
    // Toggle
    bool (*getBool)() = nullptr;
    void (*setBool)(bool) = nullptr;
    // Choice: the options, which one is current, and choosing one
    void (*options)(StrVec&) = nullptr;
    int (*getChoice)() = nullptr;
    void (*setChoice)(int) = nullptr;
    // Stepper
    int (*getInt)() = nullptr;
    void (*setInt)(int) = nullptr;
    int minV = 0;
    int maxV = 100;
    int step = 10;
    const char* valueFmt = "%d";
    // Action: a command sent to the main window
    int cmdId = 0;
    // optional: greyed out / left out
    bool (*enabled)() = nullptr;
    bool (*visible)() = nullptr;
    // optional: a different description depending on state
    const char* (*detailFn)() = nullptr;
};

struct SettingGroup {
    const char* title = nullptr;
    TempStr (*summary)() = nullptr;
    const SettingRow* rows = nullptr;
    int nRows = 0;
};

// --- applying changes

// the touch / classic chrome is chosen when a window is created; changing it
// takes a restart (see AppSettings.cpp, LoadSettings)
bool gChromeChangedNeedsRestart = false;

void SaveAndRefresh() {
    SaveSettings();
    MaybeRedrawHomePage();
}

// every page's laid-out size changes (smart margins and the like): relayout
// and put each view back where it was, as the top bar's toggles do
void RelayoutAllDocuments() {
    for (MainWindow* w : gWindows) {
        DisplayModel* dm = w->AsFixed();
        if (!dm) {
            continue;
        }
        dm->InvalidateSmartMargins(false);
        dm->RelayoutKeepingPlace();
        w->RedrawAll(true);
    }
}

void SendToMainWindow(int cmdId) {
    if (len(gWindows) > 0) {
        HwndSendCommand(gWindows[0]->hwndFrame, cmdId);
    }
}

void AddOptions(StrVec& v, const char* const* names, int n) {
    for (int i = 0; i < n; i++) {
        v.Append(names[i]);
    }
}

// --- Appearance

void ThemeOptions(StrVec& v) {
    int n = ThemeGetCount();
    for (int i = 0; i < n; i++) {
        v.Append(ThemeGetNameAt(i));
    }
}

const char* const kChromeChoices[] = {"Touch", "Touch, icon rail", "Classic toolbar"};

int GetChrome() {
    if (!gGlobalPrefs->touchChrome) {
        return 2;
    }
    return gGlobalPrefs->showRail ? 1 : 0;
}

void SetChrome(int idx) {
    if (idx == GetChrome()) {
        return;
    }
    gGlobalPrefs->touchChrome = idx != 2;
    gGlobalPrefs->showRail = idx == 1;
    gChromeChangedNeedsRestart = true;
    SaveAndRefresh();
}

const char* ChromeDetail() {
    if (gChromeChangedNeedsRestart) {
        return "Takes effect when NektarPDF is started again";
    }
    return "How the toolbar and side panels look";
}

const SettingRow kAppearanceRows[] = {
    {
        .kind = RowKind::Choice,
        .title = "Theme",
        .detail = "Colors of the toolbars, menus and panels",
        .options = ThemeOptions,
        .getChoice = []() { return ThemeGetCurrentIndex(); },
        .setChoice =
            [](int idx) {
                SetThemeByIndex(idx);
                UpdateDocumentColors();
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Choice,
        .title = "Style",
        .options = [](StrVec& v) { AddOptions(v, kChromeChoices, dimof(kChromeChoices)); },
        .getChoice = GetChrome,
        .setChoice = SetChrome,
        .detailFn = ChromeDetail,
    },
    {
        .kind = RowKind::Toggle,
        .title = "Phone layout",
        .detail = "A bar along the bottom instead of the side rail, for small touch screens",
        .getBool = []() { return gGlobalPrefs->phoneLayout; },
        .setBool =
            [](bool) {
                TogglePhoneLayout();
                SaveAndRefresh();
            },
        .visible = []() { return (bool)gGlobalPrefs->touchChrome; },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Tabs",
        .detail = "Open documents as tabs above the page",
        .getBool = []() { return gGlobalPrefs->useTabs; },
        .setBool = [](bool) { SendToMainWindow(CmdToggleTabs); },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Animations",
        .detail = "Buttons and panels move when used",
        .getBool = []() { return gGlobalPrefs->animateUI; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->animateUI = on;
                AnimSetAppEnabled(on);
                SaveAndRefresh();
            },
    },
};

TempStr AppearanceSummary() {
    Str theme = ThemeGetNameAt(ThemeGetCurrentIndex());
    return str::FormatTemp("%s · %s", theme, Str(gGlobalPrefs->useTabs ? "Tabs" : "No tabs"));
}

// --- Reading

const char* const kLayoutChoices[] = {"Automatic",         "Single page",         "Facing", "Book view", "Continuous",
                                      "Continuous facing", "Continuous book view"};

const DisplayMode kLayoutModes[] = {
    DisplayMode::Automatic,         DisplayMode::SinglePage, DisplayMode::Facing,
    DisplayMode::BookView,          DisplayMode::Continuous, DisplayMode::ContinuousFacing,
    DisplayMode::ContinuousBookView};

const char* const kZoomChoices[] = {"Fit width", "Smart width", "Fit page", "Fit content", "Actual size",
                                    "50%",       "75%",         "125%",     "150%",        "200%"};
const float kZoomValues[] = {
    kZoomFitWidth, kZoomSmartWidthMargin, kZoomFitPage, kZoomFitContent, kZoomActualSize, 50.f, 75.f, 125.f, 150.f,
    200.f};

int GetDefaultLayout() {
    for (int i = 0; i < (int)dimof(kLayoutModes); i++) {
        if (kLayoutModes[i] == gGlobalPrefs->defaultDisplayModeEnum) {
            return i;
        }
    }
    return 0;
}

int GetDefaultZoom() {
    if (gGlobalPrefs->defaultZoomFloat == kZoomSmartWidth) {
        return 1; // smart width too: how tight it is has its own row
    }
    for (int i = 0; i < (int)dimof(kZoomValues); i++) {
        if (kZoomValues[i] == gGlobalPrefs->defaultZoomFloat) {
            return i;
        }
    }
    return -1; // a value set elsewhere (Advanced settings): shown as is
}

const char* const kSmartWidthChoices[] = {"Normal", "Tight"};
const char* const kDirectionChoices[] = {"Left to right", "Right to left"};

// every document, open or remembered, as in the Android reader
void SetRightToLeft(bool on) {
    gGlobalPrefs->rightToLeft = on;
    for (FileState* fs : *gFileHistory.states) {
        fs->displayR2L = on;
    }
    SaveSettings();
    for (MainWindow* w : gWindows) {
        for (WindowTab* tab : w->Tabs()) {
            DisplayModel* dm = tab->AsFixed();
            if (!dm || dm->GetDisplayR2L() == on) {
                continue;
            }
            dm->SetDisplayR2L(on);
            ScrollState state = dm->GetScrollState();
            dm->Relayout(dm->GetZoomVirtual(), dm->GetRotation());
            dm->SetScrollState(state);
        }
        w->RedrawAll(true);
    }
}

// The order, names and descriptions of what both have are those of the Android
// reader's Settings (LibraryScreens.kt, SettingsPage).
const SettingRow kReadingRows[] = {
    {
        .kind = RowKind::Choice,
        .title = "Page layout",
        .detail = "How new documents lay out their pages",
        .options = [](StrVec& v) { AddOptions(v, kLayoutChoices, dimof(kLayoutChoices)); },
        .getChoice = GetDefaultLayout,
        .setChoice =
            [](int idx) {
                gGlobalPrefs->defaultDisplayModeEnum = kLayoutModes[idx];
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Choice,
        .title = "Page fit",
        .detail = "How new documents are sized",
        .options = [](StrVec& v) { AddOptions(v, kZoomChoices, dimof(kZoomChoices)); },
        .getChoice = GetDefaultZoom,
        .setChoice =
            [](int idx) {
                gGlobalPrefs->defaultZoomFloat = kZoomValues[idx];
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Choice,
        .title = "Smart width",
        .detail = "Tight crops to the text",
        .options = [](StrVec& v) { AddOptions(v, kSmartWidthChoices, dimof(kSmartWidthChoices)); },
        .getChoice = []() { return gGlobalPrefs->defaultZoomFloat == kZoomSmartWidth ? 1 : 0; },
        .setChoice =
            [](int idx) {
                gGlobalPrefs->defaultZoomFloat = idx == 1 ? kZoomSmartWidth : kZoomSmartWidthMargin;
                SaveAndRefresh();
            },
        .enabled = []() { return IsSmartWidthZoom(gGlobalPrefs->defaultZoomFloat); },
    },
    {
        .kind = RowKind::Choice,
        .title = "Reading direction",
        .detail = "Right to left is for manga",
        .options = [](StrVec& v) { AddOptions(v, kDirectionChoices, dimof(kDirectionChoices)); },
        .getChoice = []() { return gGlobalPrefs->rightToLeft ? 1 : 0; },
        .setChoice = [](int idx) { SetRightToLeft(idx == 1); },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Smart margins",
        .detail = "Trim the empty space above and below each page",
        .getBool = []() { return gGlobalPrefs->smartMargins; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->smartMargins = on;
                SaveSettings();
                RelayoutAllDocuments();
            },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Smart header & footer",
        .detail = "Also hide repeated titles, footers and page numbers",
        .getBool = []() { return gGlobalPrefs->smartHeaderFooter; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->smartHeaderFooter = on;
                SaveSettings();
                RelayoutAllDocuments();
            },
        .enabled = []() { return (bool)gGlobalPrefs->smartMargins; },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Hide footnotes too",
        .detail = "Turn off to keep footnotes at the bottom of a page visible",
        .getBool = []() { return gGlobalPrefs->hideFootnotes; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->hideFootnotes = on;
                SaveSettings();
                RelayoutAllDocuments();
            },
        .enabled = []() { return (bool)gGlobalPrefs->smartMargins; },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Same text size on every page",
        .detail = "Smart width: narrow pages keep the scale of the rest",
        .getBool = []() { return gGlobalPrefs->smartWidthSameTextSize; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->smartWidthSameTextSize = on;
                SaveSettings();
                RelayoutAllDocuments();
            },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Remember each document's view",
        .detail = "Reopen documents at their own page, zoom and layout",
        .getBool = []() { return gGlobalPrefs->rememberStatePerDocument; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->rememberStatePerDocument = on;
                SaveAndRefresh();
            },
        .enabled = []() { return (bool)gGlobalPrefs->rememberOpenedFiles; },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Show bookmarks",
        .detail = "Open the bookmarks panel when a document has them",
        .getBool = []() { return gGlobalPrefs->showToc; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->showToc = on;
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Smooth scrolling",
        .detail = "Scroll gradually instead of jumping",
        .getBool = []() { return gGlobalPrefs->smoothScroll; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->smoothScroll = on;
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Selection toolbar",
        .detail = "Show copy, highlight and search buttons over selected text",
        .getBool = []() { return gGlobalPrefs->selectionToolbar; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->selectionToolbar = on;
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Read Aloud button",
        .detail = "A toolbar button that reads the document aloud",
        .getBool = []() { return gGlobalPrefs->toolbarShowReadAloud; },
        .setBool = [](bool) { SendToMainWindow(CmdToggleToolbarShowReadAloud); },
    },
};

TempStr ReadingSummary() {
    int zoom = GetDefaultZoom();
    Str zoomName = zoom >= 0 ? Str(kZoomChoices[zoom]) : StrL("Custom zoom");
    return str::FormatTemp("%s · %s", Str(kLayoutChoices[GetDefaultLayout()]), zoomName);
}

// --- Page colors

const char* const kPageColorChoices[] = {"Normal", "Theme colors, photos kept", "Theme colors, everything"};

int GetPageColors() {
    switch (GetDocumentColorsFollowTheme()) {
        case DocumentColorsFollowTheme::Smart:
            return 1;
        case DocumentColorsFollowTheme::Legacy:
            return 2;
        default:
            return 0;
    }
}

void SetPageColors(int idx) {
    DocumentColorsFollowTheme modes[] = {DocumentColorsFollowTheme::Off, DocumentColorsFollowTheme::Smart,
                                         DocumentColorsFollowTheme::Legacy};
    SetDocumentColorsFollowTheme(modes[idx]);
    UpdateDocumentColors();
    SaveAndRefresh();
}

const char* PageColorsDetail() {
    switch (GetPageColors()) {
        case 1:
            return "Pages take the theme's colors; photos and pictures keep theirs";
        case 2:
            return "Pages take the theme's colors, pictures included";
        default:
            return "Pages keep the document's own colors";
    }
}

const SettingRow kPageColorRows[] = {
    {
        .kind = RowKind::Choice,
        .title = "Pages",
        .options = [](StrVec& v) { AddOptions(v, kPageColorChoices, dimof(kPageColorChoices)); },
        .getChoice = GetPageColors,
        .setChoice = SetPageColors,
        .detailFn = PageColorsDetail,
    },
    {
        .kind = RowKind::Toggle,
        .title = "Night light",
        .detail = "Warmer page colors, easier on the eyes at night",
        .getBool = []() { return gGlobalPrefs->nightLight; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->nightLight = on;
                UpdateDocumentColors();
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Stepper,
        .title = "Warmth",
        .detail = "How warm night light makes the pages",
        .getInt = []() { return std::clamp(gGlobalPrefs->nightLightStrength, 0, 100); },
        .setInt =
            [](int v) {
                gGlobalPrefs->nightLightStrength = v;
                UpdateDocumentColors();
                SaveSettings();
            },
        .minV = 10,
        .maxV = 100,
        .step = 10,
        .valueFmt = "%d%%",
        .enabled = []() { return (bool)gGlobalPrefs->nightLight; },
    },
};

TempStr PageColorsSummary() {
    Str colors = GetPageColors() == 0 ? StrL("Normal") : StrL("Theme colors");
    if (gGlobalPrefs->nightLight) {
        return str::FormatTemp("%s · Night light", colors);
    }
    return str::DupTemp(colors);
}

// --- Library & files

const SettingRow kLibraryRows[] = {
    {
        .kind = RowKind::Toggle,
        .title = "Remember opened files",
        .getBool = []() { return gGlobalPrefs->rememberOpenedFiles; },
        .setBool =
            [](bool on) {
                if (!on) {
                    // one click would otherwise wipe the list: the old dialog
                    // at least had Cancel
                    uint mb = MB_OKCANCEL | MB_ICONWARNING | MbRtlReadingMaybe();
                    int res = MessageBoxW(GetActiveWindow(),
                                          L"Turning this off clears the list of recent files and their pictures.",
                                          L"Remember opened files", mb);
                    if (res != IDOK) {
                        return;
                    }
                }
                gGlobalPrefs->rememberOpenedFiles = on;
                if (!on) {
                    // as the Options dialog did: the list and its pictures go
                    gFileHistory.Clear(true);
                    EmptyThumbnailCacheDirectory();
                }
                SaveAndRefresh();
            },
        .detailFn =
            []() {
                return gGlobalPrefs->rememberOpenedFiles ? "Keep a list of recent files. Turning this off clears it"
                                                         : "Recent files aren't kept";
            },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Reopen last session",
        .detail = "Start with the documents that were open when NektarPDF closed",
        .getBool = []() { return gGlobalPrefs->restoreSession; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->restoreSession = on;
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Reload changed files",
        .detail = "Show the new version when a file changes on disk",
        .getBool = []() { return gGlobalPrefs->reloadModifiedDocuments; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->reloadModifiedDocuments = on;
                SaveAndRefresh();
            },
    },
    {
        .kind = RowKind::Toggle,
        .title = "Check for updates",
        .detail = "Look for a new version once a day",
        .getBool = []() { return gGlobalPrefs->checkForUpdates; },
        .setBool =
            [](bool on) {
                gGlobalPrefs->checkForUpdates = on;
                SaveAndRefresh();
            },
        .enabled = []() { return HasPermission(Perm::InternetAccess); },
    },
};

TempStr LibrarySummary() {
    if (!gGlobalPrefs->rememberOpenedFiles) {
        return str::DupTemp("Recent files off");
    }
    return str::DupTemp(gGlobalPrefs->restoreSession ? "Recent files · Reopen session" : "Recent files");
}

// --- More

const SettingRow kMoreRows[] = {
    {
        .kind = RowKind::Action,
        .title = "Language",
        .detail = "The language of menus and messages",
        .cmdId = CmdChangeLanguage,
    },
    {
        .kind = RowKind::Action,
        .title = "Inverse search",
        .detail = "The command run when you double-click a page (for LaTeX)",
        .cmdId = CmdSetInverseSearch,
        .visible = []() { return gGlobalPrefs->enableTeXEnhancements && CanAccessDisk(); },
    },
    {
        .kind = RowKind::Action,
        .title = "Advanced settings",
        .detail = "Every setting, including the ones not shown here",
        .cmdId = CmdAdvancedSettings,
    },
};

TempStr MoreSummary() {
    Str code = trans::GetCurrentLangCode();
    int n = trans::GetLangsCount();
    for (int i = 0; i < n; i++) {
        if (str::Eq(trans::GetLangCodeByIdxTemp(i), code)) {
            return str::FormatTemp("%s · Advanced", trans::GetLangNameByIdxTemp(i));
        }
    }
    return str::DupTemp("Language · Advanced");
}

const SettingGroup kGroups[] = {
    {"Appearance", AppearanceSummary, kAppearanceRows, (int)dimof(kAppearanceRows)},
    {"Reading", ReadingSummary, kReadingRows, (int)dimof(kReadingRows)},
    {"Page colors", PageColorsSummary, kPageColorRows, (int)dimof(kPageColorRows)},
    {"Library & files", LibrarySummary, kLibraryRows, (int)dimof(kLibraryRows)},
    {"More", MoreSummary, kMoreRows, (int)dimof(kMoreRows)},
};

bool RowVisible(const SettingRow& r) {
    return !r.visible || r.visible();
}

bool RowEnabled(const SettingRow& r) {
    return !r.enabled || r.enabled();
}

Str RowDetail(const SettingRow& r) {
    return Str(r.detailFn ? r.detailFn() : r.detail);
}

// what a click landed on
enum class HitKind {
    None,
    Group, // a group in the left list
    Row,   // a whole row (switch, choice, action)
    Minus, // a stepper's -
    Plus,  // a stepper's +
};

struct Hit {
    Rect rc;
    HitKind kind = HitKind::None;
    int idx = 0; // group or row index
};

// logical sizes (DpiScale'd at use)
constexpr int kNavDx = 240;
constexpr int kPad = 24;
constexpr int kRowDy = 72;
constexpr int kNavRowDy = 60;
constexpr int kWindowDx = 860;
constexpr int kWindowDy = 600;
// the scroll bar sits in the right padding, so its touch area (wider than what
// is drawn) doesn't cover any control
constexpr int kScrollHitDx = 22;
constexpr int kScrollThumbDx = 6;
constexpr int kScrollThumbMinDy = 40;
// a finger has to move this far before a tap becomes a drag
constexpr int kTouchSlop = 8;

constexpr UINT_PTR kScrollTimerID = 1;

#if defined(DEBUG)
// tests/touch-settings-scroll.ts: Windows doesn't let another process send
// WM_POINTER messages, so + 0 / 1 / 2 stand for down / update / up
constexpr UINT WM_TEST_POINTER = WM_APP + 0x340;
#endif

} // namespace

struct SettingsWnd : Wnd {
    MainWindow* win = nullptr;
    int group = 0;
    KineticScroll scroll;
    int scrollMaxY = 0;
    int listTop = 0;        // where the rows start, below the heading
    Rect scrollTrack;       // empty when everything fits
    Rect scrollThumb;       // inside scrollTrack
    bool thumbDrag = false; // the thumb is being dragged (mouse or finger)
    int thumbGrabY = 0;     // where in the thumb it was grabbed
    UINT32 pointerId = 0;   // the finger or pen on the window, 0 if none
    Point pointerStart;
    bool pointerMoved = false; // it isn't a tap any more
    Vec<Hit> hits;
    Hit hot; // under the mouse
    bool tracking = false;

    bool Create(MainWindow* win);
    void ScheduleDelete();
    LRESULT WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) override;
    bool PreTranslateMessage(MSG& msg) override;
    void Paint(HDC hdc);
    Hit HitTest(Point pt) const;
    void Click(const Hit& h);
    void ShowChoices(const SettingRow& row, const Rect& anchor);
    void Changed();
    void SelectGroup(int idx);
    void ScrollBy(int dy);
    void UpdateScrollTimer();
    bool ThumbDragBegin(Point pt);
    void ThumbDragTo(int y);
    bool OnPointer(UINT msg, WPARAM wparam, LPARAM lparam);
};

static SettingsWnd* gSettingsWnd = nullptr;

void SafeDeleteSettingsWindow() {
    if (!gSettingsWnd) {
        return;
    }
    auto* tmp = gSettingsWnd;
    gSettingsWnd = nullptr;
    delete tmp;
}

void SettingsWnd::ScheduleDelete() {
    if (gSettingsWnd != this) {
        return;
    }
    auto fn = MkFunc0Void(SafeDeleteSettingsWindow);
    uitask::Post(fn, "SafeDeleteSettingsWindow");
}

// a setting changed: repaint (a theme change recolors this window too)
void SettingsWnd::Changed() {
    if (UseDarkModeLib()) {
        DarkMode::setDarkWndSafe(hwnd);
    }
    HwndInvalidate(hwnd, false);
}

void SettingsWnd::SelectGroup(int idx) {
    if (group != idx) {
        group = idx;
        KsStop(scroll);
        KsSetPos(scroll, 0);
        UpdateScrollTimer();
    }
    Changed();
}

void SettingsWnd::UpdateScrollTimer() {
    if (KsIsMoving(scroll)) {
        SetTimer(hwnd, kScrollTimerID, kAnimTickMs, nullptr);
    } else {
        KillTimer(hwnd, kScrollTimerID);
    }
}

void SettingsWnd::ScrollBy(int dy) {
    KsScrollBy(scroll, dy);
    UpdateScrollTimer();
    HwndInvalidate(hwnd, false);
}

// pt is on the scroll bar: grab the thumb. Pressing beside it brings it there
bool SettingsWnd::ThumbDragBegin(Point pt) {
    if (scrollTrack.IsEmpty() || !scrollTrack.Contains(pt)) {
        return false;
    }
    KsStop(scroll);
    UpdateScrollTimer();
    thumbDrag = true;
    bool onThumb = pt.y >= scrollThumb.y && pt.y < scrollThumb.y + scrollThumb.dy;
    thumbGrabY = onThumb ? pt.y - scrollThumb.y : scrollThumb.dy / 2;
    ThumbDragTo(pt.y);
    return true;
}

void SettingsWnd::ThumbDragTo(int y) {
    int range = scrollTrack.dy - scrollThumb.dy;
    if (range > 0) {
        int pos = std::clamp(y - thumbGrabY - scrollTrack.y, 0, range);
        KsSetPos(scroll, MulDiv(pos, scrollMaxY, range));
    }
    HwndInvalidate(hwnd, false);
}

// Fingers and pens: dragging the rows scrolls them (and a flick keeps going),
// dragging the scroll bar moves it, and a tap is a click. Handling these means
// Windows doesn't turn them into mouse messages.
bool SettingsWnd::OnPointer(UINT msg, WPARAM wparam, LPARAM lparam) {
    UINT32 id = LOWORD(wparam);
    if (msg == WM_POINTERCAPTURECHANGED) {
        if (pointerId == 0 || id != pointerId) {
            return false;
        }
        pointerId = 0;
        thumbDrag = false;
        KsStop(scroll);
        UpdateScrollTimer();
        return true;
    }
    Point pt = HwndScreenToClient(hwnd, Point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
    if (msg == WM_POINTERDOWN) {
        if (pointerId != 0) {
            return true; // a second finger does nothing
        }
        HwndSetFocus(hwnd);
        pointerId = id;
        pointerStart = pt;
        // touching a list that is still coasting stops it, without also
        // changing the setting that happens to be under the finger
        pointerMoved = KsIsMoving(scroll);
        if (ThumbDragBegin(pt)) {
            return true;
        }
        if (pt.x > DpiScale(hwnd, kNavDx) && pt.y >= listTop) {
            KsDragBegin(scroll, pt.y);
            UpdateScrollTimer();
        }
        return true;
    }
    if (pointerId == 0) {
        return false;
    }
    if (id != pointerId) {
        return true;
    }
    if (msg == WM_POINTERUPDATE) {
        if (thumbDrag) {
            ThumbDragTo(pt.y);
            return true;
        }
        int slop = DpiScale(hwnd, kTouchSlop);
        if (abs(pt.x - pointerStart.x) >= slop || abs(pt.y - pointerStart.y) >= slop) {
            pointerMoved = true;
        }
        if (pointerMoved && KsIsDragging(scroll)) {
            KsDragUpdate(scroll, pt.y);
            HwndInvalidate(hwnd, false);
        }
        return true;
    }
    // WM_POINTERUP
    bool tap = !pointerMoved && !thumbDrag;
    pointerId = 0;
    thumbDrag = false;
    if (KsIsDragging(scroll)) {
        KsDragEnd(scroll);
        UpdateScrollTimer();
    }
    if (tap) {
        // posted: a tap can open a menu, which must not run inside this message
        PostMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(pt.x, pt.y));
    }
    return true;
}

static void DrawSwitch(HDC hdc, HWND hwnd, Rect r, bool on, bool enabled, COLORREF panel) {
    COLORREF accent = ThemeWindowLinkColor();
    COLORREF bg = on ? accent : AccentColor(panel, 40);
    if (!enabled) {
        bg = AccentColor(panel, 25);
    }
    FillRoundRectAA(hdc, r, r.dy / 2, bg);
    int inset = DpiScale(hwnd, 3);
    int knob = r.dy - 2 * inset;
    int x = on ? r.x + r.dx - inset - knob : r.x + inset;
    FillEllipseAA(hdc, Rect{x, r.y + inset, knob, knob}, enabled ? RGB(255, 255, 255) : AccentColor(panel, 10));
}

void SettingsWnd::Paint(HDC hdcWin) {
    Rect rc = HwndClientRect(hwnd);
    // drawn off-screen and copied, so a repaint doesn't flicker
    HDC hdc = CreateCompatibleDC(hdcWin);
    HBITMAP bmp = CreateCompatibleBitmap(hdcWin, rc.dx, rc.dy);
    HGDIOBJ oldBmp = SelectObject(hdc, bmp);
    hits.Reset();

    COLORREF panel = ThemeControlBackgroundColor();
    COLORREF navBg = ThemeTouchSurfaceColor();
    COLORREF text = ThemeWindowTextColor();
    COLORREF muted = ThemeWindowDarkerTextColor();
    COLORREF selBg = 0;
    COLORREF selFg = 0;
    ThemeAccentSurfaceColors(&selBg, &selFg);
    SetBkMode(hdc, TRANSPARENT);

    int pad = DpiScale(hwnd, kPad);
    int navDx = DpiScale(hwnd, kNavDx);
    HdcFillRect(hdc, Rect{0, 0, navDx, rc.dy}, navBg);
    HdcFillRect(hdc, Rect{navDx, 0, rc.dx - navDx, rc.dy}, panel);
    HdcFillRect(hdc, Rect{navDx, 0, 1, rc.dy}, ThemeEdgeColor());

    // the groups, each with what it's set to
    int y = DpiScale(hwnd, 16);
    int navRowDy = DpiScale(hwnd, kNavRowDy);
    int gap = DpiScale(hwnd, 4);
    for (int i = 0; i < (int)dimof(kGroups); i++) {
        Rect row{DpiScale(hwnd, 10), y, navDx - DpiScale(hwnd, 20), navRowDy};
        bool sel = i == group;
        bool isHot = hot.kind == HitKind::Group && hot.idx == i;
        if (sel) {
            FillRoundRectAA(hdc, row, DpiScale(hwnd, 10), selBg);
        } else if (isHot) {
            FillRoundRectAA(hdc, row, DpiScale(hwnd, 10), ThemeHotBackgroundColor());
        }
        Rect title{row.x + DpiScale(hwnd, 14), row.y + DpiScale(hwnd, 9), row.dx - DpiScale(hwnd, 24),
                   DpiScale(hwnd, 22)};
        SetTextColor(hdc, sel ? selFg : text);
        HdcDrawText(hdc, Str(kGroups[i].title), title, DT_SINGLELINE | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS,
                    HdcGetUiFont(hdc, 15, FW_SEMIBOLD));
        Rect sub{title.x, title.y + title.dy, title.dx, DpiScale(hwnd, 20)};
        SetTextColor(hdc, sel ? selFg : muted);
        HdcDrawText(hdc, kGroups[i].summary(), sub, DT_SINGLELINE | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS,
                    HdcGetUiFont(hdc, 12));
        hits.Append(Hit{row, HitKind::Group, i});
        y += navRowDy + gap;
    }

    // the chosen group's settings
    const SettingGroup& g = kGroups[group];
    int x = navDx + pad;
    int dx = rc.dx - x - pad;
    int top = DpiScale(hwnd, 16);
    Rect heading{x, top, dx, DpiScale(hwnd, 36)};
    SetTextColor(hdc, text);
    HdcDrawText(hdc, Str(g.title), heading, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX,
                HdcGetUiFont(hdc, 22, FW_SEMIBOLD));
    listTop = heading.y + heading.dy + DpiScale(hwnd, 8);
    int rowDy = DpiScale(hwnd, kRowDy);
    int nVisible = 0;
    for (int i = 0; i < g.nRows; i++) {
        nVisible += RowVisible(g.rows[i]) ? 1 : 0;
    }
    scrollMaxY = std::max(0, nVisible * rowDy + pad - (rc.dy - listTop));
    KsSetBounds(scroll, 0, scrollMaxY);
    int scrollY = KsPos(scroll);

    int saved = SaveDC(hdc);
    IntersectClipRect(hdc, navDx + 1, listTop, rc.dx, rc.dy);
    y = listTop - scrollY;
    HFONT titleFont = HdcGetUiFont(hdc, 15, FW_SEMIBOLD);
    HFONT detailFont = HdcGetUiFont(hdc, 13);
    HFONT valueFont = HdcGetUiFont(hdc, 14);
    for (int i = 0; i < g.nRows; i++) {
        const SettingRow& r = g.rows[i];
        if (!RowVisible(r)) {
            continue;
        }
        bool enabled = RowEnabled(r);
        Rect row{x - DpiScale(hwnd, 12), y, dx + DpiScale(hwnd, 24), rowDy};
        bool rowHot = hot.kind == HitKind::Row && hot.idx == i && enabled;
        if (rowHot) {
            FillRoundRectAA(hdc, row, DpiScale(hwnd, 10), ThemeHotBackgroundColor());
        }

        // the control on the right, sized first so the text gets what's left
        int ctrlDx = 0;
        int cy = y + rowDy / 2;
        if (r.kind == RowKind::Toggle) {
            Rect sw{x + dx - DpiScale(hwnd, 44), cy - DpiScale(hwnd, 12), DpiScale(hwnd, 44), DpiScale(hwnd, 24)};
            DrawSwitch(hdc, hwnd, sw, r.getBool(), enabled, panel);
            ctrlDx = sw.dx;
        } else if (r.kind == RowKind::Choice) {
            StrVec opts;
            r.options(opts);
            int cur = r.getChoice();
            Str value = cur >= 0 && cur < len(opts) ? opts[cur] : StrL("Custom");
            Size sz = HdcMeasureText(hdc, value, valueFont);
            int pillDx = std::min(sz.dx + DpiScale(hwnd, 44), dx / 2);
            Rect pill{x + dx - pillDx, cy - DpiScale(hwnd, 18), pillDx, DpiScale(hwnd, 36)};
            FillRoundRectAA(hdc, pill, DpiScale(hwnd, 8), ThemeTouchSurfaceColor(), ThemeEdgeColor(), 1);
            Rect vr{pill.x + DpiScale(hwnd, 12), pill.y, pill.dx - DpiScale(hwnd, 36), pill.dy};
            SetTextColor(hdc, enabled ? text : muted);
            HdcDrawText(hdc, value, vr, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS,
                        valueFont);
            // a drawn chevron: no font has a dependable one
            {
                int cx = pill.x + pill.dx - DpiScale(hwnd, 18);
                int w = DpiScale(hwnd, 4);
                int cyc = pill.y + pill.dy / 2;
                HPEN pen = CreatePen(PS_SOLID, std::max(1, DpiScale(hwnd, 2)), enabled ? text : muted);
                HGDIOBJ oldPen = SelectObject(hdc, pen);
                POINT pts[3] = {{cx - w, cyc - w / 2}, {cx, cyc + w / 2}, {cx + w, cyc - w / 2}};
                Polyline(hdc, pts, 3);
                SelectObject(hdc, oldPen);
                DeleteObject(pen);
            }
            ctrlDx = pill.dx;
        } else if (r.kind == RowKind::Stepper) {
            int b = DpiScale(hwnd, 36);
            int valDx = DpiScale(hwnd, 56);
            Rect plus{x + dx - b, cy - b / 2, b, b};
            Rect val{plus.x - valDx, plus.y, valDx, b};
            Rect minus{val.x - b, plus.y, b, b};
            int v = r.getInt();
            bool canMinus = enabled && v > r.minV;
            bool canPlus = enabled && v < r.maxV;
            auto button = [&](Rect br, Str label, bool can, HitKind kind) {
                bool h = can && hot.kind == kind && hot.idx == i;
                FillRoundRectAA(hdc, br, b / 2, h ? ThemeHotBackgroundColor() : ThemeTouchSurfaceColor(),
                                ThemeEdgeColor(), 1);
                SetTextColor(hdc, can ? text : muted);
                HdcDrawText(hdc, label, br, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX,
                            HdcGetUiFont(hdc, 18, FW_SEMIBOLD));
                Rect visible = br.Intersect(Rect{navDx, listTop, rc.dx - navDx, rc.dy - listTop});
                if (can && !visible.IsEmpty()) {
                    hits.Append(Hit{visible, kind, i});
                }
            };
            button(minus, StrL("\xE2\x88\x92"), canMinus, HitKind::Minus); // −
            button(plus, StrL("+"), canPlus, HitKind::Plus);
            SetTextColor(hdc, enabled ? text : muted);
            HdcDrawText(hdc, str::FormatTemp(r.valueFmt, v), val, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX,
                        valueFont);
            ctrlDx = plus.x + plus.dx - minus.x;
        } else if (r.kind == RowKind::Action) {
            Rect chev{x + dx - DpiScale(hwnd, 20), y, DpiScale(hwnd, 20), rowDy};
            SetTextColor(hdc, muted);
            HdcDrawText(hdc, StrL("\xE2\x80\xBA"), chev, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX,
                        HdcGetUiFont(hdc, 22)); // ›
            ctrlDx = chev.dx;
        }

        int textDx = dx - ctrlDx - DpiScale(hwnd, 20);
        Rect title{x, y + DpiScale(hwnd, 14), textDx, DpiScale(hwnd, 22)};
        SetTextColor(hdc, enabled ? text : muted);
        HdcDrawText(hdc, Str(r.title), title, DT_SINGLELINE | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS, titleFont);
        Rect detail{x, title.y + title.dy + DpiScale(hwnd, 2), textDx, DpiScale(hwnd, 20)};
        SetTextColor(hdc, muted);
        HdcDrawText(hdc, RowDetail(r), detail, DT_SINGLELINE | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS, detailFont);
        if (i < g.nRows - 1) {
            HdcFillRect(hdc, Rect{x, y + rowDy - 1, dx, 1}, ThemeEdgeColor());
        }
        // steppers take their clicks on - and +; every other row is one target
        if (r.kind != RowKind::Stepper && enabled) {
            Rect visible = row.Intersect(Rect{navDx, listTop, rc.dx - navDx, rc.dy - listTop});
            if (!visible.IsEmpty()) {
                hits.Append(Hit{visible, HitKind::Row, i});
            }
        }
        y += rowDy;
    }
    RestoreDC(hdc, saved);

    // the scroll bar, always there when some of the rows don't fit
    scrollTrack = Rect{};
    scrollThumb = Rect{};
    if (scrollMaxY > 0) {
        int m = DpiScale(hwnd, 4);
        int hitDx = DpiScale(hwnd, kScrollHitDx);
        scrollTrack = Rect{rc.dx - hitDx, listTop, hitDx, std::max(0, rc.dy - listTop - m)};
        int viewDy = rc.dy - listTop;
        int thumbDy = MulDiv(scrollTrack.dy, viewDy, viewDy + scrollMaxY);
        thumbDy = std::min(std::max(thumbDy, DpiScale(hwnd, kScrollThumbMinDy)), scrollTrack.dy);
        int thumbDx = DpiScale(hwnd, kScrollThumbDx);
        int thumbY = scrollTrack.y + MulDiv(scrollTrack.dy - thumbDy, scrollY, scrollMaxY);
        scrollThumb = Rect{rc.dx - m - thumbDx, thumbY, thumbDx, thumbDy};
        FillRoundRectAA(hdc, scrollThumb, thumbDx / 2, thumbDrag ? muted : AccentColor(panel, 70));
    }

    BitBlt(hdcWin, 0, 0, rc.dx, rc.dy, hdc, 0, 0, SRCCOPY);
    SelectObject(hdc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(hdc);
}

Hit SettingsWnd::HitTest(Point pt) const {
    if (scrollTrack.Contains(pt)) {
        return Hit{};
    }
    for (const Hit& h : hits) {
        if (h.rc.Contains(pt)) {
            return h;
        }
    }
    return Hit{};
}

void SettingsWnd::ShowChoices(const SettingRow& row, const Rect& anchor) {
    StrVec opts;
    row.options(opts);
    int cur = row.getChoice();
    HMENU popup = CreatePopupMenu();
    for (int i = 0; i < len(opts); i++) {
        uint flags = MF_STRING | (i == cur ? MF_CHECKED : MF_UNCHECKED);
        AppendMenuW(popup, flags, (UINT_PTR)(i + 1), ToWStrTemp(opts[i]).s);
    }
    MarkMenuOwnerDraw(popup);
    Rect rc = HwndClientRect(hwnd);
    int x = rc.dx - DpiScale(hwnd, kPad) - DpiScale(hwnd, 180);
    Point pt = HwndClientToScreen(hwnd, Point{std::max(anchor.x, x), anchor.y + anchor.dy - DpiScale(hwnd, 14)});
    int cmd = TrackPopupMenu(popup, TPM_RETURNCMD | TPM_LEFTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    FreeMenuOwnerDrawInfoData(popup);
    DestroyMenu(popup);
    if (cmd > 0 && cmd - 1 != cur) {
        row.setChoice(cmd - 1);
    }
}

void SettingsWnd::Click(const Hit& h) {
    if (h.kind == HitKind::Group) {
        SelectGroup(h.idx);
        return;
    }
    if (h.kind == HitKind::None) {
        return;
    }
    const SettingRow& r = kGroups[group].rows[h.idx];
    if (!RowEnabled(r)) {
        return;
    }
    switch (r.kind) {
        case RowKind::Toggle:
            r.setBool(!r.getBool());
            break;
        case RowKind::Choice:
            ShowChoices(r, h.rc);
            break;
        case RowKind::Stepper: {
            // step to the next round value (a value set by the night light
            // slider, say 47, goes to 50 or 40)
            int v = r.getInt();
            int next = h.kind == HitKind::Plus ? (v / r.step + 1) * r.step : ((v + r.step - 1) / r.step - 1) * r.step;
            r.setInt(std::clamp(next, r.minV, r.maxV));
            break;
        }
        case RowKind::Action:
            SendToMainWindow(r.cmdId);
            break;
    }
    // the window may have gone (a command can close it)
    if (gSettingsWnd == this) {
        Changed();
    }
}

bool SettingsWnd::PreTranslateMessage(MSG& msg) {
    if (msg.message != WM_KEYDOWN) {
        return false;
    }
    if (msg.wParam == VK_ESCAPE) {
        ScheduleDelete();
        return true;
    }
    // Up / Down move between the groups
    if (msg.wParam == VK_UP || msg.wParam == VK_DOWN) {
        int n = (int)dimof(kGroups);
        SelectGroup((group + (msg.wParam == VK_DOWN ? 1 : n - 1)) % n);
        return true;
    }
    if (msg.wParam == VK_PRIOR || msg.wParam == VK_NEXT) {
        int page = std::max(DpiScale(hwnd, kRowDy), HwndClientRect(hwnd).dy - listTop - DpiScale(hwnd, kRowDy));
        ScrollBy(msg.wParam == VK_NEXT ? page : -page);
        return true;
    }
    return false;
}

LRESULT SettingsWnd::WndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_ERASEBKGND:
            return TRUE;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            Paint(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SIZE:
            HwndInvalidate(hwnd, false);
            break;
#if defined(DEBUG)
        case WM_TEST_POINTER:
        case WM_TEST_POINTER + 1:
        case WM_TEST_POINTER + 2: {
            UINT msgs[3] = {WM_POINTERDOWN, WM_POINTERUPDATE, WM_POINTERUP};
            OnPointer(msgs[msg - WM_TEST_POINTER], wparam, lparam);
            return 0;
        }
#endif
        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP:
        case WM_POINTERCAPTURECHANGED:
            if (OnPointer(msg, wparam, lparam)) {
                return 0;
            }
            break;
        case WM_TIMER:
            if (wparam == kScrollTimerID) {
                KsTick(scroll);
                UpdateScrollTimer();
                HwndInvalidate(hwnd, false);
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            if (ThumbDragBegin(Point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)})) {
                SetCapture(hwnd);
                return 0;
            }
            break;
        case WM_CAPTURECHANGED:
            if (thumbDrag && pointerId == 0) {
                thumbDrag = false;
                HwndInvalidate(hwnd, false);
            }
            break;
        case WM_MOUSEMOVE: {
            if (thumbDrag) {
                ThumbDragTo(GET_Y_LPARAM(lparam));
                return 0;
            }
            if (!tracking) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                tracking = true;
            }
            Hit h = HitTest(Point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            if (h.kind != hot.kind || h.idx != hot.idx) {
                hot = h;
                HwndInvalidate(hwnd, false);
            }
            SetCursorCached(h.kind == HitKind::None ? IDC_ARROW : IDC_HAND);
            return 0;
        }
        case WM_MOUSELEAVE:
            tracking = false;
            hot = Hit{};
            HwndInvalidate(hwnd, false);
            return 0;
        case WM_LBUTTONUP: {
            if (thumbDrag) {
                ReleaseCapture(); // ends the drag, in WM_CAPTURECHANGED
                return 0;
            }
            Hit h = HitTest(Point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            Click(h);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wparam);
            ScrollBy(-delta * DpiScale(hwnd, kRowDy) / WHEEL_DELTA);
            return 0;
        }
    }
    return Wnd::WndProc(hwnd, msg, wparam, lparam);
}

static void OnSettingsClose(Wnd::CloseEvent* /*ev*/) {
    if (gSettingsWnd) {
        gSettingsWnd->ScheduleDelete();
    }
}

static void OnSettingsDestroy(Wnd::DestroyEvent* /*ev*/) {
    if (gSettingsWnd) {
        gSettingsWnd->ScheduleDelete();
    }
}

bool SettingsWnd::Create(MainWindow* mainWin) {
    win = mainWin;
    CreateCustomArgs args;
    args.title = StrL("Settings");
    args.visible = false;
    args.style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX;
    args.icon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(GetAppIconID()));
    args.isRtl = IsUIRtl();
    CreateCustom(args);
    if (!hwnd) {
        return false;
    }
    if (UseDarkModeLib()) {
        DarkMode::setDarkWndSafe(hwnd);
    }
    // the client area at the design size, centred on the main window
    RECT r{0, 0, DpiScale(win->hwndFrame, kWindowDx), DpiScale(win->hwndFrame, kWindowDy)};
    AdjustWindowRectEx(&r, (DWORD)GetWindowLongPtr(hwnd, GWL_STYLE), FALSE, 0);
    Rect frame = HwndWindowRect(win->hwndFrame);
    int wdx = r.right - r.left;
    int wdy = r.bottom - r.top;
    Rect pos{frame.x + (frame.dx - wdx) / 2, frame.y + (frame.dy - wdy) / 2, wdx, wdy};
    pos = ShiftRectToWorkArea(pos, win->hwndFrame, true);
    SetWindowPos(hwnd, nullptr, pos.x, pos.y, pos.dx, pos.dy, SWP_NOZORDER | SWP_NOACTIVATE);
    SetIsVisible(true);
    HwndSetFocus(hwnd);
    return true;
}

void ShowSettingsWindow(MainWindow* win) {
    if (!HasPermission(Perm::SavePreferences)) {
        return;
    }
    if (gSettingsWnd) {
        HwndSetFocus(gSettingsWnd->hwnd);
        return;
    }
    auto* wnd = new SettingsWnd();
    wnd->onClose = MkFunc1Void<Wnd::CloseEvent*>(OnSettingsClose);
    wnd->onDestroy = MkFunc1Void<Wnd::DestroyEvent*>(OnSettingsDestroy);
    if (!wnd->Create(win)) {
        delete wnd;
        return;
    }
    gSettingsWnd = wnd;
}
