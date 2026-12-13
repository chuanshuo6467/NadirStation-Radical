// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/Settings.h>

#include <QDir>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>

namespace nadir {
namespace {

bool safeMode_ = false;
QSettings* instance_ = nullptr;
QString location_;

}  // namespace

void useSafeMode(bool on) {
    safeMode_ = on;
}

bool safeMode() {
    return safeMode_;
}

QString settingsLocation() {
    settings();
    return location_;
}

QSettings& settings() {
    if (instance_) return *instance_;

    if (safeMode_) {
        // A fresh file every time: safe mode exists to answer "is it the configuration?", so a state
        // left over from the last safe run would be the one thing that ruins the answer.
        const auto directory = QStandardPaths::writableLocation(QStandardPaths::TempLocation);
        QDir().mkpath(directory);
        location_ = directory + QStringLiteral("/nadirstation-safe-settings.ini");
        QFile::remove(location_);
        instance_ = new QSettings(location_, QSettings::IniFormat);
        return *instance_;
    }

    // The organisation and application names are the ones main() sets on QCoreApplication, spelled out
    // here so the store does not depend on being called after those lines.
    instance_ = new QSettings(QStringLiteral("AGcov"), QStringLiteral("NadirStation"));
    location_ = instance_->fileName();
    return *instance_;
}

}  // namespace nadir
