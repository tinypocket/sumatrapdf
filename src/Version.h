/* Copyright 2026 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// Optional per-build overrides (PRE_RELEASE_VER, GIT_COMMIT_ID, …); empty by default.
#include "BuildConfig.h"

// CURR_VERSION can be over-written externally
// SumatraPDF+ fork: the third component is the fork's own release number, so
// successive fork builds compare as newer (CompareProgramVersion treats a
// missing component as 0, so 3.7.1 > 3.7). Bump it for every release, or the
// update check sees the same version and reports "You have the latest version".
#ifndef CURR_VERSION
#define CURR_VERSION 3.7.70
#endif
#ifndef CURR_VERSION_COMMA
#define CURR_VERSION_COMMA 3, 7, 70
#endif

// this is sth. like "3.5"
#define CURR_VERSION_MAJOR_STRA QM(CURR_VERSION)

// VER_QUALIFIER allows people who recompile SumatraPDF to add
// a distinguishing string at the end of the version number
// (e.g. version 2.3.2z or 2.4opt)

#define _QUOTEME(x) #x
#define QM(x) _QUOTEME(x)
#define _QUOTEME2(x, y) _QUOTEME(x##y)
#define QM2(x, y) _QUOTEME2(x, y)
#define _QUOTEME3(x, y, z) _QUOTEME(x##y##z)
#define QM3(x, y, z) _QUOTEME3(x, y, z)
#define _QUOTEME4(x, y, z, u) _QUOTEME(x##y##z##u)
#define QM4(x, y, z, u) _QUOTEME4(x, y, z, u)

// version as displayed in UI and included in resources
// CURR_VERSION is 3.6.16105 for pre-release builds
#ifndef PRE_RELEASE_VER
#ifndef VER_QUALIFIER
#define CURR_VERSION_STRA QM(CURR_VERSION)
#else
#define CURR_VERSION_STRA QM2(CURR_VERSION, VER_QUALIFIER)
#endif
#define VER_RESOURCE_STR CURR_VERSION_STRA
#define VER_RESOURCE CURR_VERSION_COMMA, 0
#define UPDATE_CHECK_VER TEXT(QM(CURR_VERSION))
#define UPDATE_CHECK_VERA QM(CURR_VERSION)
#else
#ifndef VER_QUALIFIER
#define CURR_VERSION_STRA QM3(CURR_VERSION, ., PRE_RELEASE_VER)
#define VER_RESOURCE_STR QM3(CURR_VERSION, .0., PRE_RELEASE_VER)
#else
#define CURR_VERSION_STRA QM4(CURR_VERSION, ., PRE_RELEASE_VER, VER_QUALIFIER)
#define VER_RESOURCE_STR QM4(CURR_VERSION, .0., PRE_RELEASE_VER, VER_QUALIFIER)
#endif
#define VER_RESOURCE CURR_VERSION_COMMA, PRE_RELEASE_VER
#define UPDATE_CHECK_VER TEXT(QM(PRE_RELEASE_VER))
#define UPDATE_CHECK_VERA QM(PRE_RELEASE_VER)
#endif
#define CURR_VERSION_STR TEXT(CURR_VERSION_STRA)

#define kCopyrightStr "Copyright 2006-2026 all authors (GPLv3)"
#define kPublisherStr "NektarPDF"

#define kAppName "NektarPDF"
#define kAppNameW L"NektarPDF"
// What the app was called up to 3.7.68. An install and settings under this name
// are taken over (see RemoveOldNameInstall and MoveDataFromOldName).
#define kOldAppName "SumatraPDF+"
#define kOldExeName "SumatraPDF+.exe"
// Stays as it was: nobody sees it, the installer finds the old install by it,
// and Windows remembers the default PDF app by it.
#define kAppRegistryName "SumatraPDFPlus"
