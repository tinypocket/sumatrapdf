/* Copyright 2024 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "base/WinDynCalls.h"
#include "base/DbgHelpDyn.h"
#include "base/File.h"
#include "base/DirScan.h"
#include "base/Win.h"
#include "base/Crypto.h"

#include "wingui/UIModels.h"
#include "wingui/Layout.h"
#include "wingui/WinGui.h"

#include "SumatraConfig.h"
#include "Translations.h"
#include "Version.h"
#include "AppTools.h"

bool NeedsWindowEmbeddingHacks();

/* Returns true, if a Registry entry indicates that this executable has been
   created by an installer (and should be updated through an installer) */
static bool HasBeenInstalled() {
    // see GetDefaultInstallationDir() in Installer.cpp
    TempStr regPathUninst =
        str::JoinTemp(StrL("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"), kAppRegistryName);
    TempStr installedPath = LoggedReadRegStr2Temp(regPathUninst, "InstallLocation");
    if (!installedPath) {
        return false;
    }

    TempStr exePath = GetSelfExePathTemp();
    if (!str::EndsWithI(installedPath, StrL(".exe"))) {
        installedPath = path::JoinTemp(installedPath.s, path::GetBaseNameTemp(exePath).s);
    }
    return path::IsSame(installedPath, exePath);
}

static bool PathStripBaseNameInPlace(Str& path) {
    if (!path.s) {
        return false;
    }
    TempStr base = path::GetBaseNameTemp(path);
    if (base.s > path.s) {
        base.s[-1] = 0;
        path.len = (int)(base.s - path.s - 1);
        return true;
    }
    return false;
}

// return true if path is in a given dir, even if dir is a junction etc.
static bool IsPathInDirSmart(Str path, Str dir) {
    TempStr work = str::DupTemp(path);
    Str p = work;
    while (p) {
        if (path::IsSame(dir, p)) {
            return true;
        }
        if (!PathStripBaseNameInPlace(p)) {
            break;
        }
    }
    return false;
}

static bool IsExeInProgramFiles() {
    TempStr exePath = GetSelfExePathTemp();
    TempStr dir = GetSpecialFolderTemp(CSIDL_PROGRAM_FILES);
    if (IsPathInDirSmart(exePath, dir)) {
        return true;
    }
    dir = GetSpecialFolderTemp(CSIDL_PROGRAM_FILESX86);
    if (IsPathInDirSmart(exePath, dir)) {
        return true;
    }
    return false;
}

/* Return false if this program has been started from "Program Files" directory
   (which is an indicator that it has been installed) or from the last known
   location of a SumatraPDF installation: */
bool IsRunningInPortableMode() {
    // cache the result so that it will be consistent during the lifetime of the process
    static int sCacheIsPortable = -1; // -1 == uninitialized, 0 == installed, 1 == portable
    if (sCacheIsPortable != -1) {
        return sCacheIsPortable != 0;
    }

    sCacheIsPortable = 0;
    if (gIsStoreBuild) {
        return false;
    }

    if (HasBeenInstalled()) {
        return false;
    }

    if (!IsExeInProgramFiles()) {
        sCacheIsPortable = 1;
    }
    return sCacheIsPortable != 0;
}

bool IsDllBuild() {
    HRSRC resSrc = FindResourceW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), RT_RCDATA);
    return resSrc != nullptr;
}

// true if the executable name indicates installer or uninstaller mode
// (e.g. SumatraPDF-prerel-64-install.exe)
bool IsInstallerOrUninstallerExe() {
    TempStr exeName = path::GetBaseNameTemp(GetSelfExePathTemp());
    return str::ContainsI(exeName, StrL("uninstall")) || str::ContainsI(exeName, StrL("install"));
}

static Str gAppDataDir;
static bool gAppDataDirFromCmdLine = false;

void DeleteAppTools() {
    // gAppDataDir is allocated from gPermArena (freed wholesale on exit)
    gAppDataDir = {};
}

void SetAppDataDir(Str dir, bool fromCmdLine) {
    if (fromCmdLine) {
        gAppDataDirFromCmdLine = true;
    }
    dir = path::NormalizeTemp(dir);
    // don't try to create root directories like d:\ (CreateAll would fail)
    bool isRootDir = len(dir) == 3 && dir.s[1] == ':' && dir.s[2] == '\\';
    if (!isRootDir) {
        bool ok = dir::CreateAll(dir);
        if (!ok) {
            logf("SetAppDataDir: failed to create directory '%s'\n", dir);
            LogLastError();
            ReportIf(true);
        }
    }
    // lives for the whole program: allocate from the perm arena. SetAppDataDir
    // is called at most a couple of times (default + a -appdata override), so the
    // (rare) replaced value being retained until exit is negligible.
    gAppDataDir = str::Dup(GetPermArena(), dir);
}

TempStr GetAppDataDirTemp() {
    if (gAppDataDir) {
        return gAppDataDir.s;
    }
    bool isPortable = IsRunningInPortableMode();
    TempStr dir = nullptr;
    if (isPortable) {
        dir = GetSelfExeDirTemp();
        // sometimes people put executable in directory like c:\windows
        // and we can't write to it. in that case we'll fall back to %APPDATA%
        if (!dir::HasWriteAccess(dir)) {
            logf("GetAppDataDirTemp: no write access to '%s'\n", dir);
            dir = nullptr;
        }
    }
    if (!dir) {
        dir = GetSpecialFolderTemp(CSIDL_LOCAL_APPDATA, true);
        if (!dir) {
            LogLastError();
            ReportIf(true);
            dir = GetTempDirTemp(); // shouldn't happen, last chance thing
        }
        dir = path::JoinTemp(dir, kAppName);
    }
    logf("GetAppDataDirTemp(): '%s'%s\n", dir, Str(isPortable ? " (portable)" : "(installed)"));
    SetAppDataDir(dir);
    return gAppDataDir.s;
}

static bool SameFileContent(Str path1, Str path2) {
    if (file::GetSize(path1) != file::GetSize(path2)) {
        return false;
    }
    Str d1 = file::ReadFile(path1);
    Str d2 = file::ReadFile(path2);
    bool same = len(d1) == len(d2) && (len(d1) == 0 || memcmp(d1.s, d2.s, len(d1)) == 0);
    str::Free(d1);
    str::Free(d2);
    return same;
}

static bool HasProgramFileExt(Str path) {
    for (Str ext : {StrL(".exe"), StrL(".dll"), StrL(".copy"), StrL(".tmp")}) {
        if (str::EndsWithI(path, ext)) {
            return true;
        }
    }
    return false;
}

// Bring everything the app keeps about the user - settings with their favorites,
// history and library, thumbnails, unsaved changes - from oldDir to newDir.
//
// The settings file goes last: that newDir has one means that all is there, so
// a move that was cut short starts over. An old file is deleted only when its
// copy reads back the same, and not before the settings are safe. The old
// settings are never deleted, only renamed: they can't be made again.
static TempStr ReadMovedSettingsTemp(Str path, Str oldDir, Str newDir) {
    Str d = file::ReadFile(path);
    // our own copy: ReplaceTemp() returns its argument when there is nothing to
    // replace, and that is about to be freed
    TempStr s = str::DupTemp(d);
    str::Free(d);
    if (len(s) == 0) {
        return {};
    }
    // a file the user opened from inside the old folder is remembered with its
    // path: let that follow along
    return str::ReplaceTemp(s, str::JoinTemp(oldDir, StrL("\\")), str::JoinTemp(newDir, StrL("\\")));
}

bool MoveAppData(Str oldDir, Str newDir, bool deleteOld) {
    TempStr settingsName = StrL("SumatraPDF-settings.txt");
    TempStr oldSettings = path::JoinTemp(oldDir, settingsName);
    TempStr newSettings = path::JoinTemp(newDir, settingsName);
    if (!file::Exists(oldSettings) || file::Exists(newSettings)) {
        return false;
    }
    logf("MoveAppData: '%s' -> '%s', deleteOld: %d\n", oldDir, newDir, (int)deleteOld);

    StrVec files;
    StrVec dirs;
    DirIter di{oldDir};
    di.recurse = true;
    di.includeDirs = true;
    int prefixLen = len(oldDir) + 1;
    for (DirIterEntry* de : di) {
        if (len(de->filePath) <= prefixLen) {
            continue;
        }
        Str rel = Str(de->filePath.s + prefixLen, len(de->filePath) - prefixLen);
        // the profiles of AI chat panes, one for each process that ever had one
        if (str::ContainsI(rel, StrL("WebView_"))) {
            continue;
        }
        if (de->isDir) {
            dirs.Append(rel);
            continue;
        }
        bool isTopLevel = !str::ContainsI(rel, StrL("\\"));
        if ((isTopLevel && HasProgramFileExt(rel)) || str::EqI(rel, settingsName)) {
            continue;
        }
        files.Append(rel);
    }

    StrVec copied;
    int nFailed = 0;
    for (Str rel : files) {
        TempStr src = path::JoinTemp(oldDir, rel);
        TempStr dst = path::JoinTemp(newDir, rel);
        dir::CreateForFile(dst);
        if (file::Copy(dst, src, false) && SameFileContent(dst, src)) {
            copied.Append(rel);
        } else {
            nFailed++;
            logf("MoveAppData: couldn't copy '%s'\n", src);
        }
    }

    TempStr moved = ReadMovedSettingsTemp(oldSettings, oldDir, newDir);
    if (len(moved) == 0) {
        log("MoveAppData: couldn't read the old settings\n");
        return false;
    }
    TempStr tmp = str::JoinTemp(newSettings, StrL(".moving"));
    bool ok = file::WriteFile(tmp, moved);
    if (ok) {
        // compare with the original read once more, not with what we wrote
        Str back = file::ReadFile(tmp);
        ok = len(back) > 0 && str::Eq(back, ReadMovedSettingsTemp(oldSettings, oldDir, newDir));
        str::Free(back);
    }
    ok = ok && MoveFileExW(CWStrTemp(tmp), CWStrTemp(newSettings), MOVEFILE_WRITE_THROUGH);
    if (!ok) {
        log("MoveAppData: couldn't write the settings, keeping the old ones\n");
        LogLastError();
        file::Delete(tmp);
        return false;
    }
    logf("MoveAppData: copied %d files, %d failed\n", len(copied) + 1, nFailed);
    if (!deleteOld) {
        return true;
    }
    for (Str rel : copied) {
        file::Delete(path::JoinTemp(oldDir, rel));
    }
    TempStr backup = path::JoinTemp(oldDir, StrL("SumatraPDF-settings.before-NektarPDF.txt"));
    if (!MoveFileExW(CWStrTemp(oldSettings), CWStrTemp(backup), 0)) {
        LogLastError(); // stays under its old name then
    }
    // a folder goes only when it is empty; the ones inside others come later
    for (int i = len(dirs) - 1; i >= 0; i--) {
        RemoveDirectoryW(CWStrTemp(path::JoinTemp(oldDir, dirs[i])));
    }
    return true;
}

// The app was called SumatraPDF+ before, and so was its folder. The first start
// under the new name takes over what is in it.
void MoveDataFromOldName() {
    if (gAppDataDirFromCmdLine) {
        return;
    }
    TempStr local = GetSpecialFolderTemp(CSIDL_LOCAL_APPDATA, false);
    if (!local) {
        return;
    }
    TempStr newDir = path::JoinTemp(local, StrL(kAppName));
    TempStr oldDir = path::JoinTemp(local, StrL(kOldAppName));
    // a portable copy keeps its data next to itself
    if (!str::EqI(GetAppDataDirTemp(), newDir) || !dir::Exists(oldDir)) {
        return;
    }
    // two windows started at once must not both do it
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\NektarPDF-move-data");
    if (mutex) {
        WaitForSingleObject(mutex, 60 * 1000);
    }
    // while the old program is still there it needs its settings
    TempStr regPath =
        str::JoinTemp(StrL("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\"), kAppRegistryName);
    TempStr installDir = LoggedReadRegStr2Temp(regPath, "InstallLocation");
    bool oldIsInstalled = file::Exists(path::JoinTemp(oldDir, StrL(kOldExeName))) ||
                          (installDir && file::Exists(path::JoinTemp(installDir, StrL(kOldExeName))));
    MoveAppData(oldDir, newDir, !oldIsInstalled);
    if (mutex) {
        ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
}

// Generate full path for a file or directory for storing data
TempStr GetPathInAppDataDirTemp(Str name) {
    if (!name) {
        return {};
    }
    TempStr dir = GetAppDataDirTemp();
    return path::JoinTemp(dir, name);
}

// List of rules used to detect TeX editors.

#define kRegCurrentVer "Software\\Microsoft\\Windows\\CurrentVersion"

// clang-format off
static TextEditor editorRules[] = {
    {
        "Code.exe",
        R"(--goto "%f:%l")",
        RegType::BinaryPath,
        kRegCurrentVer "\\Uninstall\\{771FD6B0-FA20-440A-A002-3B3BAC16DC50}_is1",
        // TODO: change back to Code.exe
        // the way vscode saves a file seems to break
        // our reloading of settings
        "DisplayIcon"
    },
    {
        "WinEdt.exe",
         "\"[Open(|%f|);SelPar(%l,8)]\"",
        RegType::BinaryPath,
        kRegCurrentVer "\\App Paths\\WinEdt.exe",
        nullptr
    },
    {
        "WinEdt.exe",
        "\"[Open(|%f|);SelPar(%l,8)]\"",
        RegType::BinaryDir,
        "Software\\WinEdt",
        "Install Root"
    },
    {
        "notepad++.exe",
        "-n%l \"%f\"",
        RegType::BinaryPath,
        kRegCurrentVer "\\App Paths\\notepad++.exe",
        nullptr
    },
    {
        "notepad++.exe",
        "-n%l \"%f\"",
        RegType::BinaryDir,
        "Software\\Notepad++",
        nullptr
    },
    {
        "notepad++.exe",
        "-n%l \"%f\"",
        RegType::BinaryPath,
        kRegCurrentVer "\\Uninstall\\Notepad++",
        "DisplayIcon"
    },
    {
        "sublime_text.exe",
        "\"%f:%l:%c\"",
       RegType:: BinaryDir,
        kRegCurrentVer "\\Uninstall\\Sublime Text 3_is1",
        "InstallLocation"
    },
    {
        "sublime_text.exe",
        "\"%f:%l:%c\"",
        RegType::BinaryPath,
        kRegCurrentVer "\\Uninstall\\Sublime Text 3_is1",
        "DisplayIcon"
    },
    {
        "sublime_text.exe",
        "\"%f:%l:%c\"",
        RegType::BinaryDir,
        kRegCurrentVer "\\Uninstall\\Sublime Text 2_is1",
         "InstallLocation"
    },
    {
        "sublime_text.exe",
        "\"%f:%l:%c\"",
        RegType::BinaryPath,
        kRegCurrentVer "\\Uninstall\\Sublime Text 2_is1",
        "DisplayIcon"
    },
    {
        "sublime_text.exe",
        "\"%f:%l:%c\"",
        RegType::BinaryPath,
        kRegCurrentVer "\\Uninstall\\Sublime Text_is1",
        "DisplayIcon"
    },
    {
        "TeXnicCenter.exe",
        "/ddecmd \"[goto('%f', '%l')]\"",
        RegType::BinaryDir,
        "Software\\ToolsCenter\\TeXnicCenterNT",
        "AppPath"
    },
    {
        "TeXnicCenter.exe",
        "/ddecmd \"[goto('%f', '%l')]\"",
        RegType::BinaryDir,
        kRegCurrentVer "\\Uninstall\\TeXnicCenter_is1",
        "InstallLocation"
    },
    {
        "TeXnicCenter.exe",
        "/ddecmd \"[goto('%f', '%l')]\"",
        RegType::BinaryDir,
        kRegCurrentVer "\\Uninstall\\TeXnicCenter Alpha_is1",
        "InstallLocation"
    },
    {
        "TEXCNTR.exe",
        "/ddecmd \"[goto('%f', '%l')]\"",
        RegType::BinaryDir,
        "Software\\ToolsCenter\\TeXnicCenter",
        "AppPath"
    },
    {
        "TEXCNTR.exe",
        "/ddecmd \"[goto('%f', '%l')]\"",
        RegType::BinaryDir,
        kRegCurrentVer "\\Uninstall\\TeXnicCenter_is1",
        "InstallLocation"
    },
    {
        "WinShell.exe",
        "-c \"%f\" -l %l",
        RegType::BinaryDir,
        kRegCurrentVer "\\Uninstall\\WinShell_is1",
        "InstallLocation"
    },
    {
        "gvim.exe",
        "\"%f\" +%l",
        RegType::BinaryPath,
        "Software\\Vim\\Gvim",
        "path"
    },
    {
        // TODO: add this rule only if the latex-suite for ViM is installed
        // (http://vim-latex.sourceforge.net/documentation/latex-suite.txt)
        "gvim.exe",
        "-c \":RemoteOpen +%l %f\"",
        RegType::BinaryPath,
        "Software\\Vim\\Gvim",
        "path"
    },
    {
        "texmaker.exe",
        "\"%f\" -line %l",
        RegType::SiblingPath,
        kRegCurrentVer "\\Uninstall\\Texmaker",
        "UninstallString"
    },
    {
        "TeXworks.exe",
        "-p=%l \"%f\"",
        RegType::BinaryDir,
        kRegCurrentVer "\\Uninstall\\{41DA4817-4D2A-4D83-AD02-6A2D95DC8DCB}_is1",
        "InstallLocation",
        // TODO: find a way to detect where emacs is installed
        // "emacsclientw.exe","+%l \"%f\"", BinaryPath, "???", "???",
    },
    {
        "notepad.exe",
        "\"%f\"",
        RegType::BinaryDir,
        "Software\\Microsoft\\Windows NT\\CurrentVersion",
        "SystemRoot",
    }
};

// clang-format on

static bool didFindTextEditors = false;
static void FindTextEditors() {
    if (didFindTextEditors) {
        return;
    }
    StrVec found;
    // all but last entry, which is notepad.exe
    int n = dimofi(editorRules) - 1;
    for (int i = 0; i < n; i++) {
        auto& rule = editorRules[i];
        Str regKey = rule.regKey;
        Str regValue = rule.regValue;
        TempStr path = LoggedReadRegStr2Temp(regKey, regValue);
        if (!path) {
            continue;
        }

        TempStr exePath;
        Str binaryFileName = rule.binaryFilename;
        Str inverseSearchArgs = rule.inverseSearchArgs;
        if (rule.type == RegType::SiblingPath) {
            // remove file part
            TempStr dir = path::GetDirTemp(path);
            exePath = path::JoinTemp(dir, binaryFileName);
        } else if (rule.type == RegType::BinaryDir) {
            exePath = path::JoinTemp(path, binaryFileName);
        } else { // if (editor_rules[i].Type == BinaryPath)
            exePath = path;
        }
        // don't show duplicate entries
        if (found.FindI(exePath) != -1) {
            continue;
        }
        // don't show inexistent paths (and don't try again for them)
        if (!file::Exists(exePath)) {
            found.Append(exePath);
            continue;
        }

        rule.fullPath = str::Dup(exePath);
        rule.openFileCmd = str::Dup(fmt("\"%s\" %s", exePath, inverseSearchArgs));
        found.Append(exePath);
    }
    didFindTextEditors = true;
}

// Detect TeX editors installed on the system and construct the
// corresponding inverse search commands.
void DetectTextEditors(Vec<TextEditor*>& res) {
    FindTextEditors();
    int n = dimofi(editorRules);
    for (int i = 0; i < n; i++) {
        TextEditor* e = &editorRules[i];
        if (!e->openFileCmd) {
            continue;
        }
        res.Append(e);
    }
}

#define UWM_DELAYED_SET_FOCUS (WM_APP + 1)

// selects all text in an edit box if it's selected either
// through a keyboard shortcut or a non-selecting mouse click
// (or responds to Ctrl+Backspace as nowadays expected)
bool ExtendedEditWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM /*lp*/) {
    static bool delayFocus = false;

    switch (msg) {
        case WM_LBUTTONDOWN:
            delayFocus = !HwndIsFocused(hwnd);
            if (delayFocus && NeedsWindowEmbeddingHacks()) {
                HWND hwndFg = GetForegroundWindow();
                ThreadId fgTid = hwndFg ? GetWindowThreadProcessId(hwndFg, nullptr) : 0;
                ThreadId ourTid = GetCurrentThreadId();
                bool attached = false;
                if (fgTid && fgTid != ourTid) {
                    attached = AttachThreadInput(ourTid, fgTid, TRUE) != 0;
                }
                SetFocus(hwnd);
                if (attached) {
                    AttachThreadInput(ourTid, fgTid, FALSE);
                }
            }
            return true;

        case WM_LBUTTONUP: {
            if (delayFocus) {
                DWORD sel = Edit_GetSel(hwnd);
                if (LOWORD(sel) == HIWORD(sel)) {
                    PostMessageW(hwnd, UWM_DELAYED_SET_FOCUS, 0, 0);
                }
                delayFocus = false;
            }
            return true;
        }

        case WM_KILLFOCUS:
            return false; // for easier debugging (make setting a breakpoint possible)

        case WM_SETFOCUS: {
            if (!delayFocus) {
                PostMessageW(hwnd, UWM_DELAYED_SET_FOCUS, 0, 0);
            }
            return true;
        }

        case UWM_DELAYED_SET_FOCUS: {
            EditSelectAll(hwnd);
            return true;
        }

        case WM_KEYDOWN: {
            bool isCtrlBack = (VK_BACK == wp) && IsCtrlPressed() && !IsShiftPressed() && !IsAltPressed();
            if (isCtrlBack) {
                PostMessageW(hwnd, UWM_DELAYED_CTRL_BACK, 0, 0);
                return true;
            }
            return false;
        }

        case UWM_DELAYED_CTRL_BACK: {
            EditImplementCtrlBack(hwnd);
            return true;
        }

        default:
            return false;
    }
}

/* Default size for the window, happens to be american A4 size (I think) */
#define DEF_PAGE_RATIO (612.0 / 792.0)

#define MIN_WIN_DX 50
#define MIN_WIN_DY 50

void EnsureAreaVisibility(Rect& r) {
    // adjust to the work-area of the current monitor (not necessarily the primary one)
    Rect work = GetWorkAreaRect(r, nullptr);

    // make sure that the window is neither too small nor bigger than the monitor
    if (r.dx < MIN_WIN_DX || r.dx > work.dx) {
        r.dx = std::min((int)((double)work.dy * DEF_PAGE_RATIO), work.dx);
    }
    if (r.dy < MIN_WIN_DY || r.dy > work.dy) {
        r.dy = work.dy;
    }

    // check whether the lower half of the window's title bar is
    // inside a visible working area
    int captionDy = GetSystemMetrics(SM_CYCAPTION);
    Rect halfCaption(r.x, r.y + (captionDy / 2), r.dx, captionDy / 2);
    if (halfCaption.Intersect(work).IsEmpty()) {
        r = Rect(work.TL(), r.Size());
    }
}

Rect GetDefaultWindowPos() {
    RECT workArea;
    SystemParametersInfo(SPI_GETWORKAREA, 0, &workArea, 0);
    Rect work = ToRect(workArea);

    Rect r = work;
    r.dx = std::min((int)((double)r.dy * DEF_PAGE_RATIO), work.dx);
    r.x = (work.dx - r.dx) / 2;

    return r;
}

void SaveCallstackLogs() {
    Str s = dbghelp::GetCallstacks();
    if (len(s) == 0) {
        return;
    }
    TempStr filePath = GetPathInAppDataDirTemp("callstacks.txt");
    file::WriteFile(filePath, s);
    str::Free(s);
}

// TODO: this can be used for extracting other data
// cache because calculating sha1 of the whole executable
// might be relatively expensive
// sha1 is 20 bytes => 40 hex chars + null terminator
static char gAppSha1[41];

// return hex version of sha1 of app's executable (pointer to cached value)
// nullptr if there was an error
Str Sha1OfAppExe() {
    if (gAppSha1[0]) {
        return Str(gAppSha1);
    }

    TempStr appPath = GetSelfExePathTemp();
    if (!appPath) {
        return nullptr;
    }
    Str d = file::ReadFile(appPath);
    if (len(d) == 0) {
        return nullptr;
    }

    u8 sha1[20]{};
    CalcSHA1Digest(d, sha1);
    str::Free(d);

    for (size_t i = 0; i < 20; i++) {
        sprintf_s(&gAppSha1[2 * i], 3, "%02x", sha1[i]);
    }
    return Str(gAppSha1);
}

// Profiles used to live in SumatraPDF-data\<first 6 hex digits of the exe's
// SHA1>\webview. The newest of them - by when its cookies last changed - is the
// one the user was signed in with.
static TempStr NewestHashedWebViewProfileTemp(Str base) {
    TempStr pattern = path::JoinTemp(base, StrL("*"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(pattern), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    TempStr best = {};
    FILETIME bestTime{};
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            continue;
        }
        TempStr name = ToUtf8Temp(fd.cFileName);
        bool isHash = len(name) == 6;
        for (int i = 0; isHash && i < 6; i++) {
            isHash = isxdigit((u8)name.s[i]) != 0;
        }
        if (!isHash) {
            continue;
        }
        TempStr profile = path::JoinTemp(path::JoinTemp(base, name), StrL("webview"));
        TempStr cookies = path::JoinTemp(profile, StrL("EBWebView\\Default\\Network\\Cookies"));
        if (!file::Exists(cookies)) {
            continue;
        }
        FILETIME t = file::GetModificationTime(cookies);
        if (!best || CompareFileTime(&t, &bestTime) > 0) {
            best = profile;
            bestTime = t;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best;
}

// The in-app browser's profile: its cookies - the sites you are signed in to -
// and its saved passwords. It was named after a hash of the exe, so every new
// version started an empty one and signed you out of everything; now it is one
// folder that every version uses, and the first run of this version moves the
// newest of the old ones into it, so the sign-ins made before the update stay.
TempStr GetWebViewDataDirTemp() {
    if (gAppDataDirFromCmdLine) {
        // -appdata (the tests): the browser stays inside it, away from the
        // user's own profile
        return path::JoinTemp(GetAppDataDirTemp(), StrL("browser"));
    }
    TempStr base = GetSpecialFolderTemp(CSIDL_LOCAL_APPDATA, false);
    if (!base) {
        return {};
    }
    base = path::JoinTemp(base, StrL("SumatraPDF-data"));
#if defined(DEBUG)
    // a debug build starts WebView2 with a DevTools port, and a profile can
    // only be shared by processes that start WebView2 the same way
    TempStr dir = path::JoinTemp(base, StrL("browser-dbg"));
#else
    TempStr dir = path::JoinTemp(base, StrL("browser"));
#endif
    // decided once per run: every webview of this run must use the same one
    static Str chosen;
    if (chosen) {
        return str::DupTemp(chosen);
    }
    TempStr use = dir;
    if (!dir::Exists(dir)) {
        TempStr old = NewestHashedWebViewProfileTemp(base);
        // a rename: the old profile is on the same volume, and the version
        // that used it is no longer running
        if (old && !MoveFileExW(CWStrTemp(old), CWStrTemp(dir), 0)) {
            // Something still holds it - a WebView2 process of the old version
            // that has not exited yet. Use it where it is this time, rather
            // than let WebView2 start the new folder empty, and move it on the
            // next run.
            logf("GetWebViewDataDirTemp: couldn't move '%s' to '%s', using it in place\n", old, dir);
            LogLastError();
            use = old;
        }
    }
    chosen = str::Dup(GetPermArena(), use);
    return str::DupTemp(chosen);
}

// Format the file size in a short form that rounds to the largest size unit
// e.g. "3.48 GB", "12.38 MB", "23 KB"
static TempStr FormatSizeShortTransTemp(i64 size) {
    Str units[3] = {_TRA("GB"), _TRA("MB"), _TRA("KB")};
    return str::FormatSizeShortTemp(size, units);
}

// format file size in a readable way e.g. 1348258 is shown
// as "1.29 MB (1,348,258 Bytes)"
TempStr FormatFileSizeTransTemp(i64 size) {
    if (size <= 0) {
        return fmt("%d", size);
    }
    TempStr n1 = FormatSizeShortTransTemp(size);
    TempStr n2 = str::FormatNumWithThousandSepTemp(size);
    return fmt("%s (%s %s)", n1, n2, _TRA("Bytes"));
}

// returns true if file exists
bool LaunchFileIfExists(Str path) {
    if (!path) {
        return false;
    }
    if (!file::Exists(path)) {
        logf("LaunchFileIfExists: !file::Exists('%s')\n", path);
        return false;
    }
    if (gIsStoreBuild) {
        path = path::GetNonVirtualTemp(path);
        logf("LaunchFileIfExists: gIsStoreBuild, path='%s'\n", path);
    }
    LaunchFileShell(path, nullptr, "open");
    return true;
}

// Updates the drive letter for a path that could have been on a removable drive,
// if that same path can be found on a different removable drive
// returns true if the path has been changed
bool AdjustVariableDriveLetter(Str& path) {
    // Don't bother if the file path is still valid
    if (file::Exists(path)) {
        return false;
    }
    // only check absolute path on drives i.e. those that start with "d:\"
    if (len(path) < 4 || path.s[1] != ':') {
        return false;
    }

    // Iterate through all (other) removable drives and try to find the file there
    char szDrive[] = "A:\\";
    char origDrive = path.s[0];
    for (DWORD driveMask = GetLogicalDrives(); driveMask; driveMask >>= 1) {
        if ((driveMask & 1) && szDrive[0] != origDrive && path::HasVariableDriveLetter(szDrive)) {
            path.s[0] = szDrive[0];
            if (file::Exists(path)) {
                return true;
            }
        }
        szDrive[0]++;
    }
    path.s[0] = origDrive;
    return false;
}

// files are considered untrusted, if they're either loaded from a
// non-file URL in plugin mode, or if they're marked as being from
// an untrusted zone (e.g. by the browser that's downloaded them)
bool IsUntrustedFile(Str filePath, Str fileURL) {
    TempStr protocol;
    if (fileURL && !str::IsNull(str::Parse(fileURL, "%S:", &protocol))) {
        if (len(protocol) > 1 && !str::EqI(protocol, StrL("file"))) {
            return true;
        }
    }

    if (file::GetZoneIdentifier(filePath) >= URLZONE_INTERNET) {
        return true;
    }

    // check all parents of embedded files and ADSs as well
    TempStr path = str::DupTemp(filePath);
    while (len(path) > 2 && str::ContainsChar(Str(path.s + 2, path.len - 2), ':')) {
        Str lastColon = str::SliceFromCharLast(path, ':');
        *lastColon.s = '\0';
        if (file::GetZoneIdentifier(path) >= URLZONE_INTERNET) {
            return true;
        }
    }

    return false;
}
