#include "ui/capture_output.hpp"
#include "ui/timing.hpp"
#include <QColorSpace>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImageWriter>
namespace hyprcapture::ui {

bool savePng(const QImage& image, const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return false;
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        file.remove();
        return false;
    }

    QImageWriter writer(&file, "PNG");
    writer.setQuality(75);
    QImage tagged = image;
    tagged.setColorSpace(QColorSpace::SRgb);
    if (!writer.write(tagged)) {
        file.remove();
        return false;
    }
    return true;
}

static QString uniqueOutputPath(const QDir& dir, const QString& rawFilename) {
    QFileInfo info(QFileInfo(rawFilename).fileName());
    QString   base = info.completeBaseName();
    QString   suffix = info.suffix();
    if (base.isEmpty())
        base = QStringLiteral("Screenshot");
    if (suffix.isEmpty())
        suffix = QStringLiteral("png");

    for (int i = 0; i < 1000; ++i) {
        const QString filename = i == 0 ? QStringLiteral("%1.%2").arg(base, suffix) : QStringLiteral("%1-%2.%3").arg(base).arg(i).arg(suffix);
        const QString path = dir.filePath(filename);
        if (!QFileInfo::exists(path))
            return path;
    }

    return dir.filePath(QStringLiteral("%1-%2.%3").arg(base).arg(QDateTime::currentMSecsSinceEpoch()).arg(suffix));
}

CaptureOutputResult writeCaptureOutput(const QImage& image,
                                       const hyprcapture::CaptureDefaults& defaults,
                                       const hyprcapture::ui::ClipboardSnapshotData& clipboardSnapshot,
                                       const QString& outputPath,
                                       const QString& restoreClipboardPath) {
    CaptureOutputResult result;
    result.showThumbnail = defaults.showThumbnail;

    if (defaults.clipboard && defaults.showThumbnail && !restoreClipboardPath.isEmpty()) {
        QElapsedTimer timer;
        timer.start();
        if (hyprcapture::ui::saveClipboardSnapshotDataToPath(clipboardSnapshot, restoreClipboardPath))
            result.restoreClipboardPath = restoreClipboardPath;
        traceTiming(QStringLiteral("clipboard_snapshot_save"), timer.elapsed());
    }

    if (!outputPath.isEmpty()) {
        if (savePng(image, outputPath)) {
            result.savedPath = outputPath;
        } else {
            if (result.saveError.isEmpty())
                result.saveError = QStringLiteral("Could not save the image. Check the output directory and try again.");
            return result;
        }
    }

    result.clipboardRequested = defaults.clipboard;
    if (defaults.clipboard) {
        if (!result.savedPath.isEmpty()) {
            result.clipboardPath = result.savedPath;
        } else {
            const auto path = hyprcapture::ui::runtimeFile("clipboard-copy", ".png");
            if (hyprcapture::ui::savePrivatePng(image, path)) {
                result.clipboardPath = path;
                result.temporaryClipboardFile = true;
            }
        }
    }

    return result;
}

QString plannedCaptureOutputPath(const hyprcapture::CaptureDefaults& defaults, const QString& windowClass, const QString& windowTitle) {
    if (!defaults.save)
        return {};

    const auto dirPath = hyprcapture::expandUserPath(defaults.saveDir);
    QDir       dir(QString::fromStdString(dirPath.string()));
    if (!dir.exists())
        dir.mkpath(".");
    const auto filename = QString::fromStdString(hyprcapture::makeTimestampedFilename(defaults.filenameTemplate, windowClass.toStdString(), windowTitle.toStdString()));
    return uniqueOutputPath(dir, QFileInfo(filename).completeBaseName() + QStringLiteral(".png"));
}

bool CaptureSave::save() {
    if (!savedPath.isEmpty()) return true;
    error.clear();
    auto outputDefaults = defaults;
    outputDefaults.save = true;
    outputDefaults.clipboard = false;
    outputDefaults.showThumbnail = defaults.showThumbnail;
    const auto path = plannedCaptureOutputPath(outputDefaults, QString::fromStdString(metadata.windowClass), QString::fromStdString(metadata.windowTitle));
    const auto result = writeCaptureOutput(image, outputDefaults, {}, path, {});
    error = result.saveError;
    if (result.savedPath.isEmpty() || !error.isEmpty()) {
        if (error.isEmpty()) error = QStringLiteral("Could not save the image. Check the output directory and try again.");
        return false;
    }
    savedPath = result.savedPath;
    return true;
}
} // namespace hyprcapture::ui
