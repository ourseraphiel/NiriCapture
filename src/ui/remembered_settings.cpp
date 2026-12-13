#include "ui/remembered_settings.hpp"

#include <QDir>
#include <QSettings>
#include <QStandardPaths>
#include <QStringList>
#include <utility>

namespace hyprcapture::ui {
namespace {
QString settingsPath() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/hyprcapture/last-settings.ini";
}

// Use the same allowlist in both directions. Newly added configuration fields must
// not silently become persistent (paths, capture targets and launch policy in particular).
void transfer(QSettings& settings, CaptureDefaults& defaults, bool reading) {
    const auto value = [&](const char* key, const QString& fallback) {
        if (reading)
            return settings.value(key, fallback).toString();
        settings.setValue(key, fallback);
        return fallback;
    };
    const auto enumeration = [&](const char* key, auto& target, auto parse) {
        target = parse(value(key, QString::fromStdString(toString(target))).toStdString(), target);
    };
    enumeration("fullscreenScope", defaults.fullscreenScope, parseFullscreenScope);
    enumeration("windowBackground", defaults.windowBackground, parseWindowBackground);
}
}

bool restoreSettings(CaptureDefaults& defaults) {
    if (!defaults.rememberSettings) return false;
    QSettings settings(settingsPath(), QSettings::IniFormat);
    if (settings.value("version").toInt() != 1 || settings.status() != QSettings::NoError) return false;
    transfer(settings, defaults, true);
    return true;
}

bool saveSettings(const CaptureDefaults& defaults) {
    if (!defaults.rememberSettings) return true;
    QDir directory(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation));
    if (!directory.mkpath("hyprcapture")) return false;
    QSettings settings(settingsPath(), QSettings::IniFormat);
    // Only dropdown choices persist; discard keys written by older versions.
    settings.remove("mode");
    settings.remove("screenshotFormat");
    settings.setValue("version", 1);
    auto snapshot = defaults;
    transfer(settings, snapshot, false);
    settings.sync();
    return settings.status() == QSettings::NoError;
}
}
