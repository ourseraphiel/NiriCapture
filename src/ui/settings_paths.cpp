#include "ui/settings_paths.hpp"

#include <QFileInfo>
#include <QStandardPaths>

namespace hyprcapture::ui {
namespace {

QString configHome() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
}

} // namespace

QString settingsWritePath(const QString& fileName) {
    return configHome() + QStringLiteral("/niricapture/") + fileName;
}

QString settingsLegacyPath(const QString& fileName) {
    return configHome() + QStringLiteral("/hyprcapture/") + fileName;
}

QString settingsReadPath(const QString& fileName) {
    const QString current = settingsWritePath(fileName);
    if (QFileInfo::exists(current))
        return current;
    const QString legacy = settingsLegacyPath(fileName);
    if (QFileInfo::exists(legacy))
        return legacy;
    return current;
}

} // namespace hyprcapture::ui
