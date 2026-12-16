#pragma once

#include <QString>

namespace hyprcapture::ui {

// New location for user configuration files.
QString settingsWritePath(const QString& fileName);

// Legacy HyprCapture location, read only when the new file is absent.
QString settingsLegacyPath(const QString& fileName);

// New path when it exists, otherwise the legacy path when it exists, otherwise
// the new path. Callers must write through settingsWritePath().
QString settingsReadPath(const QString& fileName);

} // namespace hyprcapture::ui
