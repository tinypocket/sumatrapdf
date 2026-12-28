/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "base/Base.h"
#include "base/UITask.h"
#include "base/SquareTreeParser.h"
#include "base/Http.h"
#include "base/Win.h"
#include "base/File.h"
#include "base/Crypto.h"

#include "wingui/Layout.h"
#include "wingui/UIModels.h"
#include "wingui/WinGui.h"
#include "wingui/WebView.h"

#include "Settings.h"
#include "GlobalPrefs.h"
#include "AppTools.h"
#include "AppSettings.h"
#include "Version.h"
#include "SumatraConfig.h"
#include "Translations.h"
#include "SumatraPDF.h"
#include "Flags.h"
#include "Notifications.h"
#include "MainWindow.h"
#include "HomePage.h"
#include "Installer.h"
#include "UpdateCheck.h"

static Kind kNotifUpdateCheckInProgress = StrL("notifUpdateCheckInProgress").s;

// certificate on www.sumatrapdfreader.org is not supported by win7 and win8.1
// (doesn't have the ciphers they understand) so we have a backup on backblaze

// clang-format off
// tried in order; later entries are backups if earlier HTTP gets fail
#if defined(PRE_RELEASE_VER) || defined(DEBUG)
static const Str updateInfoURLs[] = {
    StrL("https://www.sumatrapdfreader.org/updatecheck-pre-release.txt"),
    StrL("https://kjk-files.s3.us-west-001.backblazeb2.com/software/sumatrapdf/sumpdf-prerelease-update.txt"),
};
#else
static const Str updateInfoURLs[] = {
    StrL("https://www.sumatrapdfreader.org/update-check-rel.txt"),
};
#endif

#ifndef kWebisteDownloadPageURL
#if defined(PRE_RELEASE_VER)
#define kWebisteDownloadPageURL "https://github.com/tinypocket/sumatrapdf/releases/latest"
#else
// SumatraPDF+ fork: the manual-download fallback points at this fork's releases,
// not upstream, so an unsigned build that can't self-install still lands users
// on the right download page.
#define kWebisteDownloadPageURL "https://github.com/tinypocket/sumatrapdf/releases/latest"
#endif
#endif
// clang-format on

// What the update machinery is doing. One thing at a time:
//   Idle --StartAsyncUpdateCheck--> Checking --UpdateCheckFinish--> Idle
//   Idle | Checking --user confirms (Update button, toast, dialog)--> Downloading
//   Downloading --DownloadUpdateFinish--> Idle (+ installs, or the update is
//                                         pending again after a failure)
// A download can overtake a check (Update clicked while a manual check runs):
// the check's answer is then stale and is dropped when it lands, so the user is
// never asked twice. Whether an update is available is separate: gPendingUpdate
// (it shows the caption's Update button) and is kept through a failed download
// so there is always a way to retry.
enum class UpdatePhase {
    Idle,
    Checking,
    Downloading,
};
static UpdatePhase gUpdatePhase = UpdatePhase::Idle;

static Str UpdatePhaseName(UpdatePhase phase) {
    switch (phase) {
        case UpdatePhase::Checking:
            return StrL("checking");
        case UpdatePhase::Downloading:
            return StrL("downloading");
        default:
            return StrL("idle");
    }
}

static void SetUpdatePhase(UpdatePhase phase) {
    logf("update: %s -> %s\n", UpdatePhaseName(gUpdatePhase), UpdatePhaseName(phase));
    gUpdatePhase = phase;
}

struct UpdateInfo {
    HWND hwndParent = nullptr;
    Str latestVer;

    Str installer64;
    Str portable64;

    Str installer32;
    Str portable32;

    Str installerArm64;
    Str portableArm64;

    Str dlURL;
    Str installerPath;

    UpdateInfo() = default;
    ~UpdateInfo() {
        str::Free(latestVer);
        str::Free(installer64);
        str::Free(portable64);
        str::Free(installer32);
        str::Free(portable32);
        str::Free(installerArm64);
        str::Free(portableArm64);
        str::Free(dlURL);
        str::Free(installerPath);
    }
};

// An available update found at startup. The caption's Update button remains
// visible until the user starts the update (owned here until then).
static UpdateInfo* gPendingUpdate = nullptr;

static Str GetPrivateUpdateFeedURL() {
    return gGlobalPrefs ? gGlobalPrefs->updateFeedURL : Str{};
}

bool IsUpdateAvailable() {
    return gPendingUpdate != nullptr;
}

static void RefreshUpdateButtons() {
    for (MainWindow* win : gWindows) {
        if (!IsMainWindowValid(win)) {
            continue;
        }
        RelayoutCaption(win);
        HwndInvalidate(win->hwndFrame);
    }
}

static void SetPendingUpdate(UpdateInfo* updateInfo) {
    delete gPendingUpdate;
    gPendingUpdate = updateInfo;
    logf("SetPendingUpdate: version '%s'\n", updateInfo->latestVer);
    RefreshUpdateButtons();
}

/*
The format of update information downloaded from the server:

[SumatraPDF]
Latest: 14276
Installer64: https://www.sumatrapdfreader.org/dl/prerel/14276/SumatraPDF-prerel-64-install.exe
Installer32: https://www.sumatrapdfreader.org/dl/prerel/14276/SumatraPDF-prerel-install.exe
PortableExe64: https://www.sumatrapdfreader.org/dl/prerel/14276/SumatraPDF-prerel-64.exe
PortableExe32: https://www.sumatrapdfreader.org/dl/prerel/14276/SumatraPDF-prerel.exe
PortableZip64: https://www.sumatrapdfreader.org/dl/prerel/14276/SumatraPDF-prerel-64.zip
PortableZip32: https://www.sumatrapdfreader.org/dl/prerel/14276/SumatraPDF-prerel.zip

[Promo]
[
    Name = MarkLexis
    URL = https://marklexis.arslexis.io
    Info = Bookmarking web application
]
*/
static UpdateInfo* ParseUpdateInfo(Str d) {
    // if a user configures os-wide proxy that is not a regular ie proxy
    // (which we pick up) we might get garbage http response
    // check if response looks valid
    if (!d) {
        return nullptr;
    }
    Str prefix = (d.s[0] == '[') ? StrL("[SumatraPDF]") : StrL("SumatraPDF");
    if (!str::StartsWith(d, prefix)) {
        return nullptr;
    }

    SquareTreeNode* root = ParseSquareTree(d);
    if (!root) {
        return nullptr;
    }
    AutoDelete delRoot(root);

    SetPromoString(SerializeSquareTreeNodeTemp(root->GetChild(StrL("Promo"))));

    SquareTreeNode* node = root->GetChild(StrL("SumatraPDF"));
    if (!node) {
        return nullptr;
    }

    Str latestVer = node->GetValue(StrL("Latest"));
    if (!IsValidProgramVersion(latestVer)) {
        return nullptr;
    }
    auto* res = new UpdateInfo();
    res->latestVer = str::Dup(latestVer);

    // those are optional. if missing, we'll just tell the user to go to website to download
    res->installer64 = str::Dup(node->GetValue(StrL("Installer64")));
    res->installerArm64 = str::Dup(node->GetValue(StrL("InstallerArm64")));
    res->installer32 = str::Dup(node->GetValue(StrL("Installer32")));

    res->portable64 = str::Dup(node->GetValue(StrL("PortableExe64")));
    res->portableArm64 = str::Dup(node->GetValue(StrL("PortableExeArm64")));
    res->portable32 = str::Dup(node->GetValue(StrL("PortableExe32")));

    // Figure out which executable to download. This MUST agree with how
    // StartInstallerAutoUpgrade() will launch it: an installed copy is upgraded
    // by running an installer, a portable one by overwriting itself.
    //
    // It used to key off IsDllBuild(), which despite the name only reports
    // whether THIS exe embeds the installer payload (IDR_DLL_PAK). The
    // installed SumatraPDF+.exe has no payload, so an installed copy downloaded
    // the *portable* exe and then ran it with -install - and a portable build
    // is not an installer, hence "Not a valid installer".
    Str dlURL;
    bool wantInstaller = IsOurExeInstalled();
    if (IsArmBuild()) {
        dlURL = wantInstaller ? res->installerArm64 : res->portableArm64;
    } else if (IsProcess64()) {
        dlURL = wantInstaller ? res->installer64 : res->portable64;
    } else {
        dlURL = wantInstaller ? res->installer32 : res->portable32;
    }
    res->dlURL = str::Dup(dlURL);
    return res;
}

static bool ShouldCheckForUpdate(UpdateCheck updateCheckType) {
    if (gUpdatePhase != UpdatePhase::Idle) {
        logf("CheckForUpdate: skipping, already %s\n", UpdatePhaseName(gUpdatePhase));
        return false;
    }

    // when forcing, we download pre-release, which shows greater version than our build
    // so we don't want to download during automatic check, only when user initiated

#if defined(FORCE_AUTO_UPDATE)
    if (updateCheckType == UpdateCheck::UserInitiated) {
        return true;
    } else {
        return false;
    }
#endif

    if (!HasPermission(Perm::InternetAccess)) {
        logf("CheckForUpdate: skipping because no internet access\n");
        return false;
    }

    if (updateCheckType == UpdateCheck::UserInitiated) {
        return true;
    }

    // Automatic checks remain disabled in plugin mode, stress testing, and
    // restricted settings where the app isn't allowed to save preferences.
    if (!HasPermission(Perm::SavePreferences)) {
        logf("CheckForUpdate: skipping auto check because no prefs access\n");
        return false;
    }

    // only applies to automatic update check
    if (!gGlobalPrefs->checkForUpdates) {
        return false;
    }
    return true;
}

// Remember what is open so the freshly installed copy can put it back.
// ReopenOnce has been in the settings schema all along, documented as "data
// required for reloading documents after an auto-update", but nothing ever
// read or wrote it - so an update silently lost the user's open documents.
// The marker is one-shot: startup restores, then clears it, so this does not
// become a permanent session-restore for someone who has that turned off.
static void RememberOpenFilesForUpdate() {
    Vec<Str>* reopen = gGlobalPrefs->reopenOnce;
    if (!reopen) {
        reopen = new Vec<Str>();
        gGlobalPrefs->reopenOnce = reopen;
    }
    for (Str s : *reopen) {
        str::Free(s);
    }
    reopen->Reset();
    reopen->Append(str::Dup(StrL("SessionData")));
    // SaveSettings runs RememberSessionState, which fills sessionData with the
    // open windows and their tabs
    SaveSettings();
}

void StartInstallerAutoUpgrade(Str installerPath) {
    bool privateFeed = !!GetPrivateUpdateFeedURL();
    if (!privateFeed) {
        TempStr expectedSigner = GetExecutableSignerTemp(GetSelfExePathTemp());
        TempStr installerSigner = GetExecutableSignerTemp(installerPath);
        if (!expectedSigner || !installerSigner || !str::Eq(expectedSigner, installerSigner) ||
            !IsPEFileSigned(installerPath)) {
            logf("StartInstallerAutoUpgrade: refusing an update with an untrusted signature\n");
            return;
        }
    }
    str::Builder cmd;
    if (IsOurExeInstalled()) {
        // no need for sleep because it shows the installer dialog anyway.
        // A private feed means the fully-silent SumatraPDF+ auto-update, which
        // installs without buttons and relaunches (-fast-install), same as the
        // pre-release one-click path.
        if (gIsPreReleaseBuild || privateFeed) {
            cmd.Append(" -fast-install");
        } else {
            cmd.Append(" -install");
        }
    } else {
        // we're asking to over-write over ourselves, so also wait 2 secs to allow
        // our process to exit
        cmd.Append(fmt(R"( -sleep-ms 2000 -exit-when-done -update-self-to "%s")", GetSelfExePathTemp()));
    }
    logf("StartInstallerAutoUpgrade: installer cmd: '%s'\n", ToStr(cmd));
    // last thing before handing over: the settings file must be on disk before
    // the installer replaces us
    RememberOpenFilesForUpdate();
    CreateProcessHelper(installerPath, ToStr(cmd));
}

static void ExitAfterStartingUpdater() {
    // Exit immediately so the updater can overwrite our exe. PostQuitMessage(0)
    // is unreliable when the dialog was shown from a uitask during startup.
    if (gPluginMode) {
        PostQuitMessage(0);
        return;
    }
    ::ExitProcess(0);
}

// What the user picked in the update dialog. Nothing is fetched before this
// returns Download: an update is announced, and the bytes only move once the
// user has actually said yes.
enum class UpdateChoice {
    Dismiss,
    Download, // confirmed, but the installer is not on disk yet
};

// Takes ownership of updateInfo. Only ever called after the user confirmed.
static void StartUpdateDownload(HWND hwndForNotif, UpdateInfo* updateInfo, bool installWhenDone);

static UpdateChoice NotifyUserOfUpdate(UpdateInfo* updateInfo) {
    auto mainInstr = _TRA("New version available");
    auto ver = updateInfo->latestVer;
    auto fmtStr = _TRA("You have version '%s' and version '%s' is available.\nDo you want to install the new version?");
    auto content = str::Dup(fmt(fmtStr.s, StrL(CURR_VERSION_STRA), ver));

    auto installerPath = updateInfo->installerPath;
    bool didDownloadInstaller = file::Exists(installerPath);

    constexpr int kBtnIdDontInstall = 100;
    constexpr int kBtnIdInstall = 101;
    auto title = str::ReplaceTemp(_TRA("SumatraPDF Update"), StrL("SumatraPDF"), StrL(kAppName));
    TASKDIALOGCONFIG dialogConfig{};
    TASKDIALOG_BUTTON buttons[2];

    buttons[0].nButtonID = kBtnIdDontInstall;
    auto s = _TRA("Don't install");
    buttons[0].pszButtonText = CWStrTemp(s);
    buttons[1].nButtonID = kBtnIdInstall;
    if (didDownloadInstaller) {
        s = _TRA("Install and relaunch");
    } else {
        s = _TRA("Download update");
    }
    buttons[1].pszButtonText = CWStrTemp(s);

    DWORD flags =
        TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT | TDF_ENABLE_HYPERLINKS | TDF_POSITION_RELATIVE_TO_WINDOW;
    if (trans::IsCurrLangRtl()) {
        flags |= TDF_RTL_LAYOUT;
    }
    dialogConfig.cbSize = sizeof(TASKDIALOGCONFIG);
    dialogConfig.pszWindowTitle = CWStrTemp(title);
    dialogConfig.pszMainInstruction = CWStrTemp(mainInstr);
    dialogConfig.pszContent = CWStrTemp(content);
    dialogConfig.nDefaultButton = kBtnIdInstall;
    dialogConfig.dwFlags = (TASKDIALOG_FLAGS)flags;
    dialogConfig.cxWidth = 0;
    dialogConfig.pfCallback = nullptr;
    dialogConfig.dwCommonButtons = 0;
    dialogConfig.cButtons = dimof(buttons);
    dialogConfig.pButtons = &buttons[0];
    dialogConfig.pszMainIcon = TD_INFORMATION_ICON;
    dialogConfig.hwndParent = updateInfo->hwndParent;

    int buttonPressedId = 0;

    auto hr = TaskDialogIndirect(&dialogConfig, &buttonPressedId, nullptr, nullptr);
    ReportIf(hr == E_INVALIDARG);
    bool doInstall = (hr == S_OK) && (buttonPressedId == kBtnIdInstall);

    // persist timeOfLastUpdateCheck
    SaveSettings();
    if (!doInstall) {
        file::Delete(installerPath);
        return UpdateChoice::Dismiss;
    }

    // Nothing has been downloaded yet - that is the normal case now, since the
    // check only announces the update. The user just confirmed, so the caller
    // goes and fetches it.
    if (!didDownloadInstaller) {
        return UpdateChoice::Download;
    }

    StartInstallerAutoUpgrade(installerPath);
    ExitAfterStartingUpdater();
    return UpdateChoice::Dismiss;
}

struct UpdateProgressData {
    HWND hwndForNotif = nullptr;
    i64 nDownloaded = 0;
};

struct DownloadUpdateAsyncData {
    HWND hwndForNotif = nullptr;
    UpdateInfo* updateInfo = nullptr;
    // the user already said yes (Update button, toast, dialog): install as
    // soon as it lands instead of asking again
    bool installWhenDone = false;
    HttpProgress httpProgress = {};

    DownloadUpdateAsyncData() = default;
    ~DownloadUpdateAsyncData() { delete updateInfo; }
};

static void DownloadUpdateFinish(DownloadUpdateAsyncData* data) {
    auto* hwndForNotif = data->hwndForNotif;
    auto* updateInfo = data->updateInfo;
    data->updateInfo = nullptr;
    bool installWhenDone = data->installWhenDone;
    delete data;
    SetUpdatePhase(UpdatePhase::Idle);
    RemoveNotificationsForGroup(hwndForNotif, kNotifUpdateCheckInProgress);

    bool downloaded = updateInfo->installerPath && file::Exists(updateInfo->installerPath);
    if (!downloaded) {
        // Failed (network, size cap, bad signature). It used to be dropped
        // with only a log line, after the Update button had already gone, so
        // there was no feedback and no way to retry short of a restart.
        logf("DownloadUpdateFinish: the download of '%s' failed\n", updateInfo->dlURL);
        TempStr msg = fmt("Couldn't download NektarPDF %s. Use the Update button to try again.", updateInfo->latestVer);
        SetPendingUpdate(updateInfo);
        if (IsWindow(hwndForNotif)) {
            NotificationCreateArgs nargs;
            nargs.hwndParent = hwndForNotif;
            nargs.msg = msg;
            nargs.warning = true;
            nargs.groupId = kNotifUpdateCheckInProgress;
            nargs.timeoutMs = 10 * 1000;
            nargs.corner = NotifCorner::BottomLeft;
            ShowNotification(nargs);
        }
        return;
    }
    if (installWhenDone) {
        SaveSettings(); // persist timeOfLastUpdateCheck
        StartInstallerAutoUpgrade(updateInfo->installerPath);
        delete updateInfo;
        ExitAfterStartingUpdater();
        return;
    }
    NotifyUserOfUpdate(updateInfo);
    delete updateInfo;
}

static void UpdateDownloadProgressNotif(UpdateProgressData* data) {
    TempStr size = FormatFileSizeTransTemp(data->nDownloaded);
    logf("UpdateDownloadProgressNotif: %s\n", size);
    auto* wnd = GetNotificationForGroup(data->hwndForNotif, kNotifUpdateCheckInProgress);
    if (wnd) {
        TempStr msg = fmt("Downloading update: %s\n", size);
        NotificationUpdateMessage(wnd, msg, 0, true);
    } else {
        logf("UpdateDownloadProgressNotif: no wnd\n");
    }
    delete data;
}

static void UpdateProgressCb(UpdateProgressData* data, HttpProgress* progress) {
    logf("UpdateProgressCb: n: %d\n", (int)progress->nDownloaded);
    auto* fnData = new UpdateProgressData;
    fnData->hwndForNotif = data->hwndForNotif;
    fnData->nDownloaded = progress->nDownloaded;
    auto fn = MkFunc0<UpdateProgressData>(UpdateDownloadProgressNotif, fnData);
    uitask::Post(fn, nullptr);
}

static void DownloadUpdateAsync(DownloadUpdateAsyncData* data) {
    auto* hwndForNotif = data->hwndForNotif;
    auto* updateInfo = data->updateInfo;

    TempStr installerPath = GetTempFilePathTemp("sumatra-installer");
    // the installer must be named .exe or it won't be able to self-elevate
    // with "runas"
    installerPath = str::JoinTemp(installerPath, StrL(".exe"));
    UpdateProgressData pd;
    pd.hwndForNotif = hwndForNotif;
    auto cb = MkFunc1<UpdateProgressData, HttpProgress*>(UpdateProgressCb, &pd);
    constexpr i64 kMaxUpdateDownloadSize = 256LL * 1024 * 1024;
    bool ok = HttpGetToFile(updateInfo->dlURL, installerPath, cb, kMaxUpdateDownloadSize);
    logf("ShowAutoUpdateDialog: HttpGetToFile(): ok=%d, downloaded to '%s'\n", (int)ok, installerPath);
    if (ok && GetPrivateUpdateFeedURL()) {
        // Private feed (SumatraPDF+ fork): the manifest and installer already had
        // to share the feed's origin and came over HTTPS, so we trust the
        // download without requiring an Authenticode signature (fork builds are
        // unsigned). If/when the build is signed the same file still installs.
    } else {
        TempStr expectedSigner = GetExecutableSignerTemp(GetSelfExePathTemp());
        TempStr installerSigner = ok ? GetExecutableSignerTemp(installerPath) : TempStr{};
        ok = ok && expectedSigner && installerSigner && str::Eq(expectedSigner, installerSigner) &&
             IsPEFileSigned(installerPath);
    }
    if (ok) {
        updateInfo->installerPath = str::Dup(installerPath);
    } else {
        file::Delete(installerPath);
    }

    // process the rest on ui thread to avoid threading issues
    auto fn = MkFunc0<DownloadUpdateAsyncData>(DownloadUpdateFinish, data);
    uitask::Post(fn, "TaskShowAutoUpdateDialog");
}

static Str GetExpectedDownloadOrigin();

// Called when the user clicks the caption's Update button. A manifest without
// an installer URL falls back to the feed's website instead of attempting an
// empty download.
void DownloadAndInstallPendingUpdate(MainWindow* win) {
    if (!win || !gPendingUpdate) {
        return;
    }
    if (gUpdatePhase == UpdatePhase::Downloading) {
        logf("DownloadAndInstallPendingUpdate: already downloading\n");
        return;
    }
    UpdateInfo* updateInfo = gPendingUpdate;
    gPendingUpdate = nullptr;
    RefreshUpdateButtons();

    if (!updateInfo->dlURL) {
        Str url = GetPrivateUpdateFeedURL() ? GetExpectedDownloadOrigin() : StrL(kWebisteDownloadPageURL);
        SumatraLaunchBrowser(url);
        delete updateInfo;
        return;
    }
    updateInfo->hwndParent = win->hwndFrame;
    // clicking the Update button IS the confirmation, so install when it lands
    StartUpdateDownload(win->hwndCanvas, updateInfo, true);
}

// The only place a download is started. Every caller reaches it from an
// explicit user action - the caption's Update button, the toast's "Update now",
// or the confirmation dialog - so an update never downloads on its own.
static void StartUpdateDownload(HWND hwndForNotif, UpdateInfo* updateInfo, bool installWhenDone) {
    // the update being fetched is no longer "available": the button goes until
    // the download succeeds (installs) or fails (comes back)
    if (gPendingUpdate && gPendingUpdate != updateInfo) {
        delete gPendingUpdate;
        gPendingUpdate = nullptr;
        RefreshUpdateButtons();
    }
    // a manual check's "Checking..." shares the group; this replaces it
    RemoveNotificationsForGroup(hwndForNotif, kNotifUpdateCheckInProgress);

    // progress notification updated by UpdateDownloadProgressNotif (same group)
    NotificationCreateArgs nargs;
    nargs.hwndParent = hwndForNotif;
    nargs.msg = _TRA("Downloading update...");
    nargs.warning = true;
    nargs.groupId = kNotifUpdateCheckInProgress;
    nargs.timeoutMs = 0;
    nargs.corner = NotifCorner::BottomLeft;
    nargs.xMargin = 2;
    nargs.yMargin = 2;
    ShowNotification(nargs);

    SetUpdatePhase(UpdatePhase::Downloading);
    auto* fnData = new DownloadUpdateAsyncData;
    fnData->hwndForNotif = hwndForNotif;
    fnData->updateInfo = updateInfo;
    fnData->installWhenDone = installWhenDone;
    auto fn = MkFunc0<DownloadUpdateAsyncData>(DownloadUpdateAsync, fnData);
    RunAsync(fn, "DownloadUpdateAsync");
}

static bool ShouldDownloadUpdate(UpdateInfo* updateInfo) {
    if (gIsStoreBuild) {
        // I assume store will take care of updates
        return false;
    }
    Str latestVer = updateInfo->latestVer;
    Str myVer = StrL(UPDATE_CHECK_VERA);
    if (gIsDebugBuild) {
        // in debug build we compare against pre-rel version, like "17616"
        // but our version is like "3.6" so it triggers update
        myVer = StrL("50000");
    }
    bool hasUpdate = CompareProgramVersion(latestVer, myVer) > 0;
    return hasUpdate;
}

static HRESULT CALLBACK TaskDialogHyperlinkCallback(HWND /*hwnd*/, UINT msg, WPARAM /*wParam*/, LPARAM lParam,
                                                    LONG_PTR /*lpRefData*/) {
    if (msg == TDN_HYPERLINK_CLICKED) {
        WCHAR* url = (WCHAR*)lParam;
        SumatraLaunchBrowser(ToUtf8Temp(url));
    }
    return S_OK;
}

static const Str kExpectedDlHost = StrL("https://www.sumatrapdfreader.org/");

// Keep the scheme, host, and optional port, including the first slash. Requiring
// downloads to start with this value prevents a private manifest from silently
// redirecting updates to another machine.
static Str GetURLOrigin(Str url) {
    int authorityStart = str::IndexOfAfter(url, StrL("://"));
    if (authorityStart <= 0) {
        return {};
    }
    Str authorityAndPath(url.s + authorityStart, len(url) - authorityStart);
    int slash = str::IndexOfChar(authorityAndPath, '/');
    if (slash < 0) {
        return {};
    }
    return Str(url.s, authorityStart + slash + 1);
}

static Str GetExpectedDownloadOrigin() {
    Str privateFeed = GetPrivateUpdateFeedURL();
    return privateFeed ? GetURLOrigin(privateFeed) : kExpectedDlHost;
}

static void NotifySuspiciousUpdate(HWND hwndParent, Str dlURL, Str expectedOrigin) {
    logf("NotifySuspiciousUpdate: suspicious download url '%s'\n", dlURL);
    ReportIfFast(true);
    auto title = str::ReplaceTemp(_TRA("SumatraPDF Update"), StrL("SumatraPDF"), StrL(kAppName));
    auto content = fmt(R"(Suspicious update.

Download link should come from <a href="%s">%s</a> but is %s.

Visit <a href="%s">%s</a> to download the latest version.)",
                       expectedOrigin, expectedOrigin, dlURL, expectedOrigin, expectedOrigin);

    TASKDIALOGCONFIG dialogConfig{};
    DWORD flags =
        TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT | TDF_ENABLE_HYPERLINKS | TDF_POSITION_RELATIVE_TO_WINDOW;
    if (trans::IsCurrLangRtl()) {
        flags |= TDF_RTL_LAYOUT;
    }

    constexpr int kBtnIdVisitWebsite = 100;
    TASKDIALOG_BUTTON buttons[1];
    buttons[0].nButtonID = kBtnIdVisitWebsite;
    buttons[0].pszButtonText = CWStrTemp(_TRA("Visit &Website"));

    dialogConfig.cbSize = sizeof(TASKDIALOGCONFIG);
    dialogConfig.pszWindowTitle = CWStrTemp(title);
    dialogConfig.pszContent = CWStrTemp(content);
    dialogConfig.dwFlags = (TASKDIALOG_FLAGS)flags;
    dialogConfig.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    dialogConfig.cButtons = dimof(buttons);
    dialogConfig.pButtons = buttons;
    dialogConfig.nDefaultButton = kBtnIdVisitWebsite;
    dialogConfig.pszMainIcon = TD_WARNING_ICON;
    dialogConfig.hwndParent = hwndParent;
    dialogConfig.pfCallback = TaskDialogHyperlinkCallback;
    int buttonPressedId = 0;
    TaskDialogIndirect(&dialogConfig, &buttonPressedId, nullptr, nullptr);
    if (buttonPressedId == kBtnIdVisitWebsite) {
        SumatraLaunchBrowser(expectedOrigin);
    }
}

// Shown only for a user-initiated update check that couldn't download/parse the
// update info. Tells the user and points them at the download page so they can
// update manually (e.g. if TLS validation or the network failed).
static void NotifyUpdateCheckFailed(HWND hwndParent, DWORD err) {
    logf("NotifyUpdateCheckFailed: err=%#x\n", (unsigned)err);
    auto title = str::ReplaceTemp(_TRA("SumatraPDF Update"), StrL("SumatraPDF"), StrL(kAppName));
    auto mainInstr = _TRA("Couldn't check for updates");
    TempStr msg = fmt(_TRA("Couldn't download update information (error %#x).").s, err);
    TempStr content = fmt(R"(%s

Visit <a href="%s">%s</a> to download the latest version.)",
                          msg, StrL(kWebisteDownloadPageURL), StrL(kWebisteDownloadPageURL));

    TASKDIALOGCONFIG dialogConfig{};
    DWORD flags =
        TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT | TDF_ENABLE_HYPERLINKS | TDF_POSITION_RELATIVE_TO_WINDOW;
    if (trans::IsCurrLangRtl()) {
        flags |= TDF_RTL_LAYOUT;
    }

    constexpr int kBtnIdVisitWebsite = 100;
    TASKDIALOG_BUTTON buttons[1];
    buttons[0].nButtonID = kBtnIdVisitWebsite;
    buttons[0].pszButtonText = CWStrTemp(_TRA("Visit &Website"));

    dialogConfig.cbSize = sizeof(TASKDIALOGCONFIG);
    dialogConfig.pszWindowTitle = CWStrTemp(title);
    dialogConfig.pszMainInstruction = CWStrTemp(mainInstr);
    dialogConfig.pszContent = CWStrTemp(content);
    dialogConfig.dwFlags = (TASKDIALOG_FLAGS)flags;
    dialogConfig.dwCommonButtons = TDCBF_CLOSE_BUTTON;
    dialogConfig.cButtons = dimof(buttons);
    dialogConfig.pButtons = buttons;
    dialogConfig.nDefaultButton = kBtnIdVisitWebsite;
    dialogConfig.pszMainIcon = TD_WARNING_ICON;
    dialogConfig.hwndParent = hwndParent;
    dialogConfig.pfCallback = TaskDialogHyperlinkCallback;
    int buttonPressedId = 0;
    TaskDialogIndirect(&dialogConfig, &buttonPressedId, nullptr, nullptr);
    if (buttonPressedId == kBtnIdVisitWebsite) {
        SumatraLaunchBrowser(kWebisteDownloadPageURL);
    }
}

static DWORD MaybeStartUpdateDownload(HWND hwndParent, HttpRsp* rsp, UpdateCheck updateCheckType) {
    // for store builds we do update check but ignore the result
#if 0
    if (gIsStoreBuild) {
        return 0;
    }
#endif

    Str url = rsp->url;
    logf("MaybeStartUpdateDownload: url '%s', status %d, error %d, bytes %d\n", url, (int)rsp->httpStatusCode,
         (int)rsp->error, len(rsp->data));

    if (rsp->error != 0) {
        logf("ShowAutoUpdateDialog: http get of '%s' failed with %d\n", url, (int)rsp->error);
        return rsp->error;
    }
    if (rsp->httpStatusCode != 200) {
        logf("ShowAutoUpdateDialog: http get of '%s' failed with code %d\n", url, (int)rsp->httpStatusCode);
        return ERROR_INTERNET_INVALID_URL;
    }

    Str privateFeed = GetPrivateUpdateFeedURL();
    bool isValidURL = privateFeed && str::StartsWith(url, privateFeed);
    if (!privateFeed) {
        for (auto updateInfoURL : updateInfoURLs) {
            if (str::StartsWith(url, updateInfoURL)) {
                isValidURL = true;
                break;
            }
        }
    }
    if (!isValidURL) {
        logf("ShowAutoUpdateDialog: '%s' is not a valid url\n", url);
        return ERROR_INTERNET_INVALID_URL;
    }
    str::Builder* data = &rsp->data;
    if (0 == len(*data)) {
        logf("ShowAutoUpdateDialog: empty response from url '%s'\n", url);
        return ERROR_INTERNET_CONNECTION_ABORTED;
    }

    UpdateInfo* updateInfo = ParseUpdateInfo(ToStr(*data));
    if (!updateInfo) {
        logf("ShowAutoUpdateDialog: ParseUpdateInfo() failed. URL: '%s'\nAuto update data:\n%s\n", url, ToStr(*data));
        return ERROR_INTERNET_INCORRECT_FORMAT;
    }
    updateInfo->hwndParent = hwndParent;

    MainWindow* win = FindMainWindowByHwnd(hwndParent);
    if (!win) {
        // could be destroyed since we issued update check
        delete updateInfo;
        return 0;
    }
    HWND hwndForNotif = win->hwndCanvas;
    if (!ShouldDownloadUpdate(updateInfo)) {
        Str myVer = StrL(UPDATE_CHECK_VERA);
        logf("ShowAutoUpdateDialog: myVer >= latestVer ('%s' >= '%s')\n", myVer, updateInfo->latestVer);
        /* if automated => don't notify that there is no new version */
        if (updateCheckType == UpdateCheck::UserInitiated) {
            auto* wnd = GetNotificationForGroup(hwndForNotif, kNotifUpdateCheckInProgress);
            if (wnd) {
                NotificationUpdateMessage(wnd, _TRA("You have the latest version."), 5 * 1000, true);
            }
        }
        delete updateInfo;
        return 0;
    }

    Str expectedOrigin = GetExpectedDownloadOrigin();
    if (updateInfo->dlURL && (!expectedOrigin || !str::StartsWithI(updateInfo->dlURL, expectedOrigin))) {
        RemoveNotificationsForGroup(win->hwndCanvas, kNotifUpdateCheckInProgress);
        NotifySuspiciousUpdate(hwndParent, updateInfo->dlURL, expectedOrigin);
        delete updateInfo;
        return 0;
    }

    // Startup checks are intentionally quiet. Keep the parsed manifest and
    // surface it as a caption action; downloading starts only after a click.
    // For the SumatraPDF+ private feed we also pop a subtle toast: a 10s window
    // to tap "Update now" and self-install (download + install + relaunch; a
    // Program Files install still shows one UAC prompt). Ignore it and the toast
    // just fades - the caption's Update button remains for later.
    if (updateCheckType == UpdateCheck::Automatic) {
        RemoveNotificationsForGroup(hwndForNotif, kNotifUpdateCheckInProgress);
        SetPendingUpdate(updateInfo);
        if (GetPrivateUpdateFeedURL() && updateInfo->dlURL) {
            NotificationCreateArgs nargs;
            nargs.hwndParent = hwndForNotif;
            nargs.groupId = kNotifUpdateCheckInProgress;
            nargs.timeoutMs = 10 * 1000;
            nargs.corner = NotifCorner::BottomLeft;
            nargs.msg =
                fmt("NektarPDF %s is available. [Update now](CmdInstallPrereleaseUpdate)", updateInfo->latestVer);
            ShowNotification(nargs);
        }
        return 0;
    }

    if (!updateInfo->dlURL) {
        logf("ShowAutoUpdateDialog: didn't find download url. Auto update data:\n%s\n", ToStr(*data));
        RemoveNotificationsForGroup(win->hwndCanvas, kNotifUpdateCheckInProgress);
        // nothing to fetch ourselves, so a confirmation sends them to the
        // download page rather than doing nothing
        if (NotifyUserOfUpdate(updateInfo) == UpdateChoice::Download) {
            Str dlPage = GetPrivateUpdateFeedURL() ? GetExpectedDownloadOrigin() : StrL(kWebisteDownloadPageURL);
            SumatraLaunchBrowser(dlPage);
        }
        delete updateInfo;
        return 0;
    }

    // A manual "Check for update" announces what it found and asks first. It
    // used to download the installer right here, before the user had agreed to
    // anything, and only then put up the confirmation dialog - so declining
    // still cost a full installer download.
    RemoveNotificationsForGroup(hwndForNotif, kNotifUpdateCheckInProgress);
    UpdateChoice choice = NotifyUserOfUpdate(updateInfo);
    if (choice != UpdateChoice::Download) {
        delete updateInfo;
        return 0;
    }
    // confirmed: fetch it, and install once it lands - they already said yes,
    // so do not ask a second time
    StartUpdateDownload(hwndForNotif, updateInfo, true);
    return 0;
}

static void BuildUpdateURL(str::Builder& url, Str baseURL, UpdateCheck updateCheckType) {
    url.Reset(baseURL);
    url.Append(str::ContainsChar(baseURL, '?') ? StrL("&v=") : StrL("?v="));
    url.Append(UPDATE_CHECK_VERA);
    TempStr osVerTemp = GetWindowsVerTemp();
    url.Append("&os=");
    url.Append(osVerTemp);
    url.Append("&64bit=");
    url.Append(IsProcess64() ? "yes" : "no");
    url.Append("&arm=");
    url.Append(IsArmBuild() ? "yes" : "no");
    Str lang = trans::GetCurrentLangCode();
    url.Append("&lang=");
    url.Append(lang);
    TempStr webView2ver = GetWebView2VersionTemp();
    if (webView2ver) {
        url.Append("&webview=");
        url.Append(webView2ver);
    }
    if (gIsStoreBuild) {
        url.Append("&store");
    }
    url.Append("&simd=");
    url.Append(LatestSupportedSIMD().s);
    url.Append("&withPromo");
    if (UpdateCheck::UserInitiated == updateCheckType) {
        url.Append("&force");
    }
}

struct UpdateCheckAsyncData {
    MainWindow* win = nullptr;
    UpdateCheck updateCheckType = UpdateCheck::Automatic;
    HttpRsp* rsp = nullptr;
    UpdateCheckAsyncData() = default;
    ~UpdateCheckAsyncData() { delete rsp; }
};

static void UpdateCheckFinish(UpdateCheckAsyncData* data) {
    log("UpdateCheckFinish\n");
    AutoDelete delData(data);
    if (gUpdatePhase != UpdatePhase::Checking) {
        // a download the user started meanwhile overtook this check; its
        // answer is stale and acting on it would ask them a second time
        logf("UpdateCheckFinish: dropped, the update is already %s\n", UpdatePhaseName(gUpdatePhase));
        return;
    }
    SetUpdatePhase(UpdatePhase::Idle);

    auto updateCheckType = data->updateCheckType;
    auto* rsp = data->rsp;
    MainWindow* win = nullptr;
    if (IsMainWindowValid(data->win)) {
        win = data->win;
    } else {
        if (len(gWindows) > 0) {
            win = gWindows[0];
        }
    }
    if (!win) {
        return;
    }
    HWND hwnd = win->hwndFrame;
    DWORD err = MaybeStartUpdateDownload(hwnd, rsp, updateCheckType);
    if ((err != 0) && (updateCheckType == UpdateCheck::UserInitiated)) {
        RemoveNotificationsForGroup(win->hwndCanvas, kNotifUpdateCheckInProgress);
        // a manual check that couldn't fetch update info: tell the user and point
        // them at the website so they can update manually
        NotifyUpdateCheckFailed(hwnd, err);
    }
}

static void UpdateCheckAsync(UpdateCheckAsyncData* data) {
    auto updateCheckType = data->updateCheckType;
    HttpRsp* rsp = nullptr;
    bool downloaded = false;
    auto download = [&](Str updateInfoURL) {
        str::Builder url;
        BuildUpdateURL(url, updateInfoURL, updateCheckType);
        Str uri = ToStr(url);
        auto* result = new HttpRsp;
        str::ReplaceWithCopy(&result->url, uri);
        downloaded = HttpGet(uri, result);
        return result;
    };
    Str privateFeed = GetPrivateUpdateFeedURL();
    if (privateFeed) {
        rsp = download(privateFeed);
    } else {
        for (auto updateInfoURL : updateInfoURLs) {
            delete rsp;
            rsp = download(updateInfoURL);
            if (downloaded) {
                break;
            }
        }
    }
    data->rsp = rsp;
    auto fn = MkFunc0<UpdateCheckAsyncData>(UpdateCheckFinish, data);
    uitask::Post(fn, "TaskUpdateCheckFinish");
}

// start auto-update check by downloading auto-update information from url
// on a background thread and processing the retrieved data on ui thread
// if autoCheck is true, this is a check *not* triggered by explicit action
// of the user and therefore will show less UI
void StartAsyncUpdateCheck(MainWindow* win, UpdateCheck updateCheckType) {
    if (!ShouldCheckForUpdate(updateCheckType)) {
        return;
    }

    if (UpdateCheck::UserInitiated == updateCheckType) {
        NotificationCreateArgs args;
        args.hwndParent = win->hwndCanvas;
        args.msg = _TRA("Checking for update...");
        args.warning = true;
        args.timeoutMs = 0;
        args.groupId = kNotifUpdateCheckInProgress;
        ShowNotification(args);
    }
    GetSystemTimeAsFileTime(&gGlobalPrefs->timeOfLastUpdateCheck);
    SetUpdatePhase(UpdatePhase::Checking);

    // data freed in UpdateCheckFinish()
    auto* data = new UpdateCheckAsyncData();
    data->win = win;
    data->updateCheckType = updateCheckType;
    auto fn = MkFunc0<UpdateCheckAsyncData>(UpdateCheckAsync, data);
    RunAsync(fn, "UpdateCheckAsync");
}

// the assumption is that this is a portable version downloaded to temp directory
// we should copy ourselves over the existing file, launch ourselves and
// tell our new copy to delete ourselves
void UpdateSelfTo(Str path) {
    ReportIf(!path);
    if (!file::Exists(path)) {
        logf("UpdateSelfTo: failed because destination doesn't exist\n");
        return;
    }

    auto sleepMs = gCli->sleepMs;
    logf("UpdateSelfTo: '%s', sleep for %d ms\n", path, sleepMs);
    // sleeping for a bit to make sure that the program that launched us
    // had time to exit so that we can overwrite it
    ::Sleep(gCli->sleepMs);

    TempStr srcPath = GetSelfExePathTemp();
    bool ok = file::OverwriteAtomicRetry(srcPath, path, 20, 250);
    if (!ok) {
        logf("UpdateSelfTo: failed to overwrite self file\n");
        return;
    }
    logf("UpdateSelfTo: copied self to file\n");

    TempStr args = fmt(R"(-sleep-ms 500 -delete-file "%s")", srcPath);
    CreateProcessHelper(path, args);
}
