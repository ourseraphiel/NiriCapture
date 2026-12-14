#pragma once
#include "shared/config.hpp"
#include "ui/clipboard_utils.hpp"
#include <QImage>
#include <QString>

namespace hyprcapture::ui {
struct CaptureOutputResult {
    QString savedPath;
    QString saveError;
    QString restoreClipboardPath;
    bool    showThumbnail = false;
    bool    clipboardRequested = false;
    QString clipboardPath;
    bool    temporaryClipboardFile = false;
};

QString plannedCaptureOutputPath(const CaptureDefaults&, const QString& windowClass, const QString& windowTitle);
enum class PngSaveResult { Saved, Collision, Failed };
PngSaveResult savePngResult(const QImage&, const QString& path);
bool savePng(const QImage&, const QString& path);
CaptureOutputResult writeCaptureOutput(const QImage&, const CaptureDefaults&,
                                       const ClipboardSnapshotData&, const QString&, const QString&);

// One shared instance per capture, including thumbnails on multiple outputs.
struct CaptureSave {
    CaptureDefaults defaults;
    QImage image;
    FilenameMetadata metadata;
    QString savedPath;
    QString error;
    bool save();
};
} // namespace hyprcapture::ui
