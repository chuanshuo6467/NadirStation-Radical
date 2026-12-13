// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Where the application's settings live, in one place.
//
// It is a function rather than a QSettings built at each call site for two reasons: --safe-mode has to
// be able to point every read at a throwaway file without touching the operator's configuration, and a
// later format change needs one door to walk through instead of forty.

#include <nadir/core/Export.h>

#include <QString>

class QSettings;

namespace nadir {

// Call before the first settings() call, which is before anything else reads a setting.
NADIR_CORE_API void useSafeMode(bool on);
NADIR_CORE_API bool safeMode();

// The one instance. In safe mode it is a temporary ini file that is emptied on every start, so the
// program behaves like a fresh installation and the real configuration is left exactly as it was.
NADIR_CORE_API QSettings& settings();

// What settings() actually points at: a registry key, a plist or an ini file. Shown on the About page
// and by --list-plugins, because "which file is it reading" is the first question in every support
// thread.
NADIR_CORE_API QString settingsLocation();

}  // namespace nadir
