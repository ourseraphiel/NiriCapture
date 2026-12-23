#include "ui/capture_output.hpp"
#include "ui/timing.hpp"
#include <QColorSpace>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
namespace hyprcapture::ui {

// Turns an expanded template into "<name>.png". Only an image or video
// extension is replaced: in "shot 12.30.45" the dots belong to the name.
static QString pngFileName(const QString& expanded) {
    static const QStringList extensions{"png", "jpg", "jpeg", "webp", "bmp", "gif", "tif", "tiff", "heic", "heif", "avif", "jxl", "mp4", "mkv", "webm"};
    const QFileInfo info(expanded);
    QString name = extensions.contains(info.suffix(), Qt::CaseInsensitive) ? info.completeBaseName() : info.fileName();
    // A path component holds 255 bytes. The save adds a temporary-file affix
    // and collision suffixes around this name.
    constexpr qsizetype maxBytes = 220;
    while (name.toUtf8().size() > maxBytes)
        name.chop(name.size() > 1 && name.back().isLowSurrogate() ? 2 : 1);
    return name + QStringLiteral(".png");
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
        // Planned-path collisions are avoided at planning time; a file created
        // between planning and publishing (audit F08) retries the next suffix
        // instead of losing the capture. Bounded at 100 attempts.
        for (int attempt = 0; attempt <= 100 && result.savedPath.isEmpty(); ++attempt) {
            QString candidate = outputPath;
            if (attempt > 0) {
                const QFileInfo info(outputPath);
                const QString suffix = info.suffix().isEmpty() ? QStringLiteral("png") : info.suffix();
                candidate = info.absolutePath() + QLatin1Char('/') +
                            QStringLiteral("%1-%2.%3").arg(info.completeBaseName()).arg(attempt).arg(suffix);
            }
            const PngSaveResult saveResult = savePngResult(image, candidate);
            if (saveResult == PngSaveResult::Saved) {
                result.savedPath = candidate;
            } else if (saveResult == PngSaveResult::Failed) {
                break;
            }
        }
        if (result.savedPath.isEmpty()) {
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
    return uniqueOutputPath(dir, pngFileName(filename));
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
