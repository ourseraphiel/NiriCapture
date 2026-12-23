#include "ui/clipboard_utils.hpp"
#include "ui/capture_output.hpp"
#include "shared/process_environment.hpp"
#include "shared/ocr_result.hpp"
#include "shared/trusted_path.hpp"

#include <QBuffer>
#include <QClipboard>
#include <QColor>
#include <QColorSpace>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QPixmap>
#include <QProcess>
#include <QProcessEnvironment>
#include <QUrl>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <utility>
#include <sys/stat.h>
#include <unistd.h>

namespace hyprcapture::ui {
namespace {

constexpr qint64 kMaxClipboardSnapshotBytes = 16 * 1024 * 1024;
constexpr qint64 kMaxClipboardImageBytes = 128 * 1024 * 1024;
constexpr qint64 kMaxClipboardTextBytes = 4 * 1024 * 1024;
constexpr qint64 kMaxClipboardUrlBytes = 1024 * 1024;
constexpr int    kMaxClipboardUrls = 128;

QString trustedExecutablePath(const QString& path) {
    const auto trusted = security::trustedExecutablePath(QFile::encodeName(path).toStdString());
    return trusted ? QFile::decodeName(trusted->c_str()) : QString{};
}

// USER comes from the environment: only a plain name may become a path component.
QString perUserProfileDirectory() {
    const QString user = qEnvironmentVariable("USER");
    if (user.isEmpty() || user == QLatin1String(".") || user == QLatin1String("..") || user.contains(QLatin1Char('/')) ||
        user.contains(QLatin1Char(':')))
        return {};
    return QStringLiteral("/etc/profiles/per-user/%1/bin").arg(user);
}

QString trustedSystemProgramImpl(const QString& name) {
    QStringList directories;
#ifdef NIRICAPTURE_TRUSTED_BIN_DIRS
    directories.append(QString::fromUtf8(NIRICAPTURE_TRUSTED_BIN_DIRS).split(QLatin1Char(':'), Qt::SkipEmptyParts));
#endif
    if (const QString home = QDir::homePath(); !home.isEmpty())
        directories.append(QDir(home).filePath(QStringLiteral(".nix-profile/bin")));
    if (const auto bin = security::xdgNixProfileBinDirectory(); !bin.empty())
        directories.append(QFile::decodeName(bin.c_str()));
    if (const QString directory = perUserProfileDirectory(); !directory.isEmpty())
        directories.append(directory);
    directories.append({QStringLiteral("/run/current-system/sw/bin"), QStringLiteral("/nix/var/nix/profiles/default/bin")});
    directories.append({QStringLiteral("/usr/local/bin"), QStringLiteral("/usr/bin"), QStringLiteral("/bin")});
    directories.removeDuplicates();

    for (const QString& dir : directories) {
        const QString trusted = trustedExecutablePath(QDir(dir).filePath(name));
        if (!trusted.isEmpty())
            return trusted;
    }
    return {};
}

QString wlCopyProgram() {
    return trustedSystemProgramImpl(QStringLiteral("wl-copy"));
}

bool ensurePrivateDirectory(const QString& path) {
    const QByteArray native = QFile::encodeName(path);
    if (native.isEmpty())
        return false;

    if (mkdir(native.constData(), 0700) != 0 && errno != EEXIST)
        return false;

    struct stat st {};
    if (lstat(native.constData(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid())
        return false;

    if ((st.st_mode & 0777) != 0700 && chmod(native.constData(), 0700) != 0)
        return false;

    return true;
}

QString privateRuntimeRoot() {
    const QString rootName = QStringLiteral("niricapture-%1").arg(QString::number(static_cast<qulonglong>(geteuid())));
    QStringList   bases;
    if (const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR"); !runtime.isEmpty())
        bases.append(QFile::decodeName(runtime));
    bases.append({QStringLiteral("/dev/shm"), QDir::tempPath()});
    bases.removeDuplicates();
    for (const QString& base : bases) {
        const QFileInfo baseInfo(base);
        if (!baseInfo.exists() || !baseInfo.isDir())
            continue;
        const QString path = QDir(base).filePath(rootName);
        if (ensurePrivateDirectory(path))
            return path;
    }
    return {};
}

bool pathIsInPrivateRuntimeRoot(const QString& path) {
    const QString root = privateRuntimeRoot();
    if (root.isEmpty())
        return false;

    const QString rootCanonical = QFileInfo(root).canonicalFilePath();
    if (rootCanonical.isEmpty() || path.isEmpty())
        return false;

    const QFileInfo pathInfo(path);
    if (pathInfo.exists()) {
        const QString pathCanonical = pathInfo.canonicalFilePath();
        if (pathCanonical.isEmpty())
            return false;
        return pathCanonical == rootCanonical || pathCanonical.startsWith(rootCanonical + QLatin1Char('/'));
    }

    const QString parentCanonical = QFileInfo(pathInfo.absolutePath()).canonicalFilePath();
    const QString filename = pathInfo.fileName();
    if (parentCanonical.isEmpty() || filename.isEmpty() || filename == QLatin1String(".") || filename == QLatin1String(".."))
        return false;

    return parentCanonical == rootCanonical || parentCanonical.startsWith(rootCanonical + QLatin1Char('/'));
}

bool privateRuntimeFileExists(const QString& path, qint64 maxSize) {
    if (path.isEmpty() || !pathIsInPrivateRuntimeRoot(path))
        return false;
    const QFileInfo info(path);
    return info.exists() && info.isFile() && info.isReadable() && info.size() >= 0 && info.size() <= maxSize;
}

bool utf8WithinLimit(const QString& value, qint64 maxBytes) {
    return value.toUtf8().size() <= maxBytes;
}

bool imageWithinLimit(const QImage& image, qint64 maxBytes) {
    return !image.isNull() && image.sizeInBytes() >= 0 && image.sizeInBytes() <= maxBytes;
}

bool savedFileWithinLimit(const QString& path, qint64 maxBytes) {
    const QFileInfo info(path);
    return info.exists() && info.isFile() && info.size() >= 0 && info.size() <= maxBytes;
}

bool urlsWithinLimit(const QList<QUrl>& urls) {
    if (urls.size() > kMaxClipboardUrls)
        return false;

    qint64 totalBytes = 0;
    for (const auto& url : urls) {
        const qint64 urlBytes = url.toString().toUtf8().size();
        if (urlBytes < 0 || totalBytes + urlBytes > kMaxClipboardUrlBytes)
            return false;
        totalBytes += urlBytes;
    }
    return true;
}

bool copyBytesWithWlCopy(const QByteArray& bytes, const QString& mimeType) {
    if (bytes.isEmpty())
        return false;

    const QString program = wlCopyProgram();
    if (program.isEmpty())
        return false;

    QProcess process;
    process.setProgram(program);
    process.setArguments({QStringLiteral("--type"), mimeType});
    process.setProcessEnvironment(trustedProcessEnvironment());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    process.start();
    if (!process.waitForStarted(1000))
        return false;

    qsizetype written = 0;
    while (written < bytes.size()) {
        const qint64 chunk = process.write(bytes.constData() + written, bytes.size() - written);
        if (chunk <= 0) {
            process.kill();
            process.waitForFinished(500);
            return false;
        }
        written += chunk;
        if (!process.waitForBytesWritten(1000)) {
            process.kill();
            process.waitForFinished(500);
            return false;
        }
    }
    process.closeWriteChannel();

    if (!process.waitForFinished(2500)) {
        process.kill();
        process.waitForFinished(500);
        return false;
    }

    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

bool writePrivateFile(const QString& path, const QByteArray& bytes);

constexpr qint64 kMaxClipboardSelectionMarkerBytes = 4096;

void saveClipboardSelection(const QString& snapshotPath, const QString& mimeType, const QByteArray& digest) {
    if (!snapshotPath.isEmpty() && privateRuntimeFileExists(snapshotPath, kMaxClipboardSnapshotBytes))
        writePrivateFile(snapshotPath + QStringLiteral(".selection"), mimeType.toUtf8() + '\n' + digest.toHex());
}

QByteArray currentClipboardDigest(const QString& mimeType) {
    const QString wlPaste = trustedSystemProgramImpl(QStringLiteral("wl-paste"));
    if (wlPaste.isEmpty()) {
        const auto* clipboard = QGuiApplication::clipboard();
        const auto* mime = clipboard ? clipboard->mimeData() : nullptr;
        if (!mime || !mime->hasFormat(mimeType)) return {};
        const auto bytes = mime->data(mimeType);
        if (bytes.isEmpty() || bytes.size() > kMaxClipboardImageBytes) return {};
        return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    }

    QProcess process;
    process.setProgram(wlPaste);
    process.setArguments({QStringLiteral("--no-newline"), QStringLiteral("--type"), mimeType});
    process.setProcessEnvironment(trustedProcessEnvironment());
    process.setStandardErrorFile(QProcess::nullDevice());
    process.start();
    if (!process.waitForStarted(1000)) return {};

    QElapsedTimer deadline;
    deadline.start();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 size = 0;
    for (;;) {
        const QByteArray bytes = process.readAllStandardOutput();
        size += bytes.size();
        const auto remaining = 2500 - deadline.elapsed();
        if (size > kMaxClipboardImageBytes || remaining <= 0) break;
        hash.addData(bytes);
        if (process.state() == QProcess::NotRunning) {
            if (size > 0 && process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0)
                return hash.result();
            return {};
        }
        process.waitForReadyRead(static_cast<int>(remaining));
    }

    process.kill();
    process.waitForFinished(500);
    return {};
}

bool clipboardMatchesSnapshotSelection(const QString& path) {
    const QString selectionPath = path + QStringLiteral(".selection");
    QFile file(selectionPath);
    if (!privateRuntimeFileExists(selectionPath, kMaxClipboardSelectionMarkerBytes) || !file.open(QIODevice::ReadOnly))
        return false;
    const auto marker = file.read(kMaxClipboardSelectionMarkerBytes);
    const auto separator = marker.indexOf('\n');
    if (separator <= 0 || marker.size() - separator - 1 != 64) return false;
    // Managers can re-offer the same bytes from a different Wayland data
    // source. Compare the selection's MIME payload instead of the owner PID.
    return currentClipboardDigest(QString::fromUtf8(marker.first(separator))).toHex() == marker.sliced(separator + 1);
}

bool copyFileWithWlCopyDetached(const QString& path, const QString& mimeType, bool removeAfterCopy, const QString& snapshotPath = {}) {
    if (path.isEmpty() || !QFileInfo::exists(path) || !savedFileWithinLimit(path, kMaxClipboardImageBytes))
        return false;
    if (removeAfterCopy && !pathIsInPrivateRuntimeRoot(path))
        return false;

    const QString program = wlCopyProgram();
    if (program.isEmpty())
        return false;

    QProcess process;
    process.setProgram(program);
    process.setArguments({QStringLiteral("--type"), mimeType});
    process.setWorkingDirectory(QStringLiteral("/"));
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setProcessEnvironment(trustedProcessEnvironment());
    process.setStandardInputFile(QFileInfo(path).absoluteFilePath());

    QByteArray digest;
    if (!snapshotPath.isEmpty()) {
        QFile file(path);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (file.open(QIODevice::ReadOnly) && hash.addData(&file))
            digest = hash.result();
    }
    const bool started = process.startDetached();
    if (started && !digest.isEmpty())
        saveClipboardSelection(snapshotPath, mimeType, digest);
    if (started && removeAfterCopy)
        QFile::remove(path);
    return started;
}

bool clearWithWlCopy() {
    const QString program = wlCopyProgram();
    if (program.isEmpty())
        return false;

    QProcess process;
    process.setProgram(program);
    process.setArguments({QStringLiteral("--clear")});
    process.setProcessEnvironment(trustedProcessEnvironment());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    process.start();
    if (!process.waitForStarted(1000))
        return false;
    if (!process.waitForFinished(2500)) {
        process.kill();
        process.waitForFinished(500);
        return false;
    }
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

QByteArray pngBytes(const QImage& image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly))
        return {};
    QImageWriter writer(&buffer, "PNG");
    writer.setQuality(75);
    if (!writer.write(image))
        return {};
    return bytes;
}

enum class AtomicWriteResult { Published, Collision, Failed };

void fsyncDirectoryBestEffort(const QString& directory) {
    const int descriptor = ::open(directory.toUtf8().constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (descriptor < 0)
        return;
    int result = 0;
    do {
        result = ::fsync(descriptor);
    } while (result != 0 && errno == EINTR);
    ::close(descriptor);
}

// Writes content to a hidden temp file in the target directory (0600, checked
// write/flush/fsync/close), then publishes it with link() so an existing
// target is never overwritten. Filesystems without hard links fall back to
// an exclusive-create copy, which also never overwrites. The temp file is
// removed on every path; the directory is fsynced best-effort after publish
// so the new entry is durable (some filesystems reject dir fsync).
AtomicWriteResult writeFileAtomically(const QString& path, const std::function<bool(QFile&)>& writeContent) {
    const QFileInfo targetInfo(path);
    const QString directory = targetInfo.absolutePath();
    const QString fileName = targetInfo.fileName();
    if (directory.isEmpty() || fileName.isEmpty())
        return AtomicWriteResult::Failed;

    QByteArray tempTemplate = QFile::encodeName(directory + QStringLiteral("/.") + fileName + QStringLiteral(".tmpXXXXXX"));
    const int tempFd = ::mkstemp(tempTemplate.data());
    if (tempFd < 0)
        return AtomicWriteResult::Failed;
    const QString tempPath = QFile::decodeName(tempTemplate);
    const auto removeTemp = [&] { ::unlink(tempPath.toUtf8().constData()); };

    QFile file;
    if (!file.open(tempFd, QIODevice::WriteOnly) || ::fchmod(file.handle(), 0600) != 0) {
        if (file.isOpen())
            file.close();
        else
            ::close(tempFd);
        removeTemp();
        return AtomicWriteResult::Failed;
    }
    if (!writeContent(file) || !file.flush()) {
        file.close();
        removeTemp();
        return AtomicWriteResult::Failed;
    }
    int fsyncResult = 0;
    do {
        fsyncResult = ::fsync(file.handle());
    } while (fsyncResult != 0 && errno == EINTR);
    // QFile::close() returns void in Qt 6, so check ::close() on a dup'd fd.
    const int closeFd = ::dup(file.handle());
    file.close();
    if (fsyncResult != 0 || closeFd < 0 || ::close(closeFd) != 0) {
        removeTemp();
        return AtomicWriteResult::Failed;
    }

    const QByteArray targetPath = QFile::encodeName(path);
    if (::link(tempPath.toUtf8().constData(), targetPath.constData()) == 0) {
        removeTemp();
        fsyncDirectoryBestEffort(directory);
        return AtomicWriteResult::Published;
    }
    const int linkError = errno;
    if (linkError == EEXIST) {
        removeTemp();
        return AtomicWriteResult::Collision;
    }
    if (linkError != EPERM && linkError != EOPNOTSUPP && linkError != EXDEV && linkError != EMLINK) {
        removeTemp();

        return AtomicWriteResult::Failed;
    }

    // Fallback for filesystems without hard links: exclusive-create the
    // target and stream-copy; on any failure remove the target we created.
    const int targetFd = ::open(targetPath.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (targetFd < 0) {
        removeTemp();
        return errno == EEXIST ? AtomicWriteResult::Collision : AtomicWriteResult::Failed;
    }
    bool copied = true;
    {
        const int sourceFd = ::open(tempPath.toUtf8().constData(), O_RDONLY | O_CLOEXEC);
        if (sourceFd < 0) {
            copied = false;
        } else {
            char buffer[65536];
            ssize_t count = 0;
            while (copied && (count = ::read(sourceFd, buffer, sizeof(buffer))) > 0) {
                ssize_t written = 0;
                while (written < count) {
                    const ssize_t result = ::write(targetFd, buffer + written, static_cast<size_t>(count - written));
                    if (result <= 0) {
                        copied = false;
                        break;
                    }
                    written += result;
                }
            }
            if (count < 0)
                copied = false;
            ::close(sourceFd);
        }
    }
    if (copied) {
        int result = 0;
        do {
            result = ::fsync(targetFd);
        } while (result != 0 && errno == EINTR);
        copied = result == 0;
    }
    if (::close(targetFd) != 0)
        copied = false;
    removeTemp();
    if (!copied) {
        ::unlink(targetPath.constData());
        return AtomicWriteResult::Failed;
    }
    fsyncDirectoryBestEffort(directory);
    return AtomicWriteResult::Published;
}

bool writePrivateFile(const QString& path, const QByteArray& bytes) {
    return writeFileAtomically(path,
                               [&bytes](QFile& file) {
                                   qsizetype offset = 0;
                                   while (offset < bytes.size()) {
                                       const qint64 written = file.write(bytes.constData() + offset, bytes.size() - offset);
                                       if (written <= 0)
                                           return false;
                                       offset += written;
                                   }
                                   return true;
                               }) == AtomicWriteResult::Published;
}

bool copyImageToQtClipboard(const QImage& image) {
    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return false;
    clipboard->setImage(image);
    return true;
}

void removeSnapshotFiles(const QJsonObject& obj, const QString& path) {
    if (obj.contains("image")) {
        const QString imagePath = obj.value("image").toString();
        if (pathIsInPrivateRuntimeRoot(imagePath))
            QFile::remove(imagePath);
    }
    if (pathIsInPrivateRuntimeRoot(path))
        QFile::remove(path);
}

bool snapshotStringValue(const QJsonObject& obj, const QString& key, QString& out) {
    if (!obj.contains(key))
        return true;
    const auto value = obj.value(key);
    if (!value.isString())
        return false;
    out = value.toString();
    return utf8WithinLimit(out, kMaxClipboardTextBytes);
}

bool snapshotUrlsValue(const QJsonObject& obj, QList<QUrl>& out) {
    if (!obj.contains("urls"))
        return true;
    const auto value = obj.value("urls");
    if (!value.isArray())
        return false;

    QList<QUrl> urls;
    for (const auto urlValue : value.toArray()) {
        if (!urlValue.isString())
            return false;
        urls.push_back(QUrl(urlValue.toString()));
        if (!urlsWithinLimit(urls))
            return false;
    }

    out = std::move(urls);
    return true;
}

bool snapshotColorValue(const QJsonObject& obj, QColor& out) {
    if (!obj.contains("color"))
        return true;
    const auto value = obj.value("color");
    if (!value.isString())
        return false;
    const QColor color(value.toString());
    if (!color.isValid())
        return false;
    out = color;
    return true;
}

bool snapshotImageValue(const QJsonObject& obj, QString& out) {
    if (!obj.contains("image"))
        return true;
    const auto value = obj.value("image");
    if (!value.isString())
        return false;
    out = value.toString();
    return privateRuntimeFileExists(out, kMaxClipboardImageBytes);
}

} // namespace

QString runtimeFile(const QString& prefix, const QString& suffix) {
    static std::atomic_uint64_t counter{0};
    const QString root = privateRuntimeRoot();
    if (root.isEmpty())
        return {};
    return QDir(root).filePath(QStringLiteral("%1-%2-%3-%4%5")
                                   .arg(prefix)
                                   .arg(QCoreApplication::applicationPid())
                                   .arg(QDateTime::currentMSecsSinceEpoch())
                                   .arg(counter.fetch_add(1, std::memory_order_relaxed))
                                   .arg(suffix));
}

QString trustedSystemProgram(const QString& name) {
    return trustedSystemProgramImpl(name);
}

QProcessEnvironment trustedProcessEnvironment() {
    const auto source = QProcessEnvironment::systemEnvironment();
    QProcessEnvironment env;
    QStringList directories;
#ifdef NIRICAPTURE_TRUSTED_BIN_DIRS
    directories.append(QString::fromUtf8(NIRICAPTURE_TRUSTED_BIN_DIRS).split(QLatin1Char(':'), Qt::SkipEmptyParts));
#endif
    if (const QString home = QDir::homePath(); !home.isEmpty())
        directories.append(QDir(home).filePath(QStringLiteral(".nix-profile/bin")));
    if (const auto bin = security::xdgNixProfileBinDirectory(); !bin.empty())
        directories.append(QFile::decodeName(bin.c_str()));
    if (const QString directory = perUserProfileDirectory(); !directory.isEmpty())
        directories.append(directory);
    directories.append({QStringLiteral("/run/current-system/sw/bin"), QStringLiteral("/nix/var/nix/profiles/default/bin")});
    directories.append({QStringLiteral("/usr/local/bin"), QStringLiteral("/usr/bin"), QStringLiteral("/bin")});
    directories.removeDuplicates();
    env.insert(QStringLiteral("PATH"), directories.join(QLatin1Char(':')));
    for (const QString& name : source.keys()) {
        if (desktopEnvironmentNameAllowed(name.toStdString()))
            env.insert(name, source.value(name));
    }
    return env;
}

bool isPrivateRuntimePath(const QString& path) {
    return pathIsInPrivateRuntimeRoot(path);
}

bool isPrivateRuntimeFile(const QString& path, qint64 maxSize) {
    return privateRuntimeFileExists(path, maxSize);
}

namespace {
// Screenshots are tagged sRGB before writing (historical capture_output
// behavior); private clipboard/OCR PNGs are written untagged (historical
// clipboard_utils behavior) so their pixels survive a save/load round trip.
PngSaveResult savePngTagged(const QImage& image, const QString& path, bool tagSRgb) {
    const AtomicWriteResult result = writeFileAtomically(
        path,
        [&image, tagSRgb](QFile& file) {
            QImageWriter writer(&file, "PNG");
            writer.setQuality(75);
            QImage tagged = image;
            if (tagSRgb)
                tagged.setColorSpace(QColorSpace::SRgb);
            return writer.write(tagged);
        });
    switch (result) {
    case AtomicWriteResult::Published:
        return PngSaveResult::Saved;
    case AtomicWriteResult::Collision:
        return PngSaveResult::Collision;
    case AtomicWriteResult::Failed:
        return PngSaveResult::Failed;
    }
    return PngSaveResult::Failed;
}
} // namespace

PngSaveResult savePngResult(const QImage& image, const QString& path) {
    return savePngTagged(image, path, true);
}

bool savePng(const QImage& image, const QString& path) {
    return savePngResult(image, path) == PngSaveResult::Saved;
}

bool savePrivatePng(const QImage& image, const QString& path) {
    if (image.isNull() || path.isEmpty())
        return false;
    return savePngTagged(image, path, false) == PngSaveResult::Saved;
}

ClipboardSnapshotData captureClipboardSnapshotData() {
    ClipboardSnapshotData snapshot;
    const auto* clipboard = QGuiApplication::clipboard();
    const auto* mime = clipboard ? clipboard->mimeData() : nullptr;
    if (!mime)
        return snapshot;

    bool sawContent = false;
    bool capturedContent = false;
    if (mime->hasText()) {
        sawContent = true;
        const QString text = mime->text();
        if (utf8WithinLimit(text, kMaxClipboardTextBytes)) {
            snapshot.text = text;
            capturedContent = true;
        }
    }
    if (mime->hasHtml()) {
        sawContent = true;
        const QString html = mime->html();
        if (utf8WithinLimit(html, kMaxClipboardTextBytes)) {
            snapshot.html = html;
            capturedContent = true;
        }
    }
    if (mime->hasUrls()) {
        sawContent = true;
        QList<QUrl> urls;
        for (const auto& url : mime->urls()) {
            urls.append(url);
            if (!urlsWithinLimit(urls)) {
                urls.clear();
                break;
            }
        }
        if (!urls.isEmpty()) {
            snapshot.urls = std::move(urls);
            capturedContent = true;
        }
    }
    if (mime->hasColor()) {
        sawContent = true;
        const QColor color = qvariant_cast<QColor>(mime->colorData());
        if (color.isValid()) {
            snapshot.color = color;
            capturedContent = true;
        }
    }
    if (mime->hasImage()) {
        sawContent = true;
        QImage image = qvariant_cast<QImage>(mime->imageData());
        if (image.isNull()) {
            const QPixmap pixmap = qvariant_cast<QPixmap>(mime->imageData());
            image = pixmap.toImage();
        }
        if (imageWithinLimit(image, kMaxClipboardImageBytes)) {
            snapshot.image = image;
            capturedContent = true;
        }
    }

    if (!capturedContent && sawContent)
        return {};

    snapshot.valid = true;
    snapshot.empty = !capturedContent;
    return snapshot;
}

bool saveClipboardSnapshotDataToPath(const ClipboardSnapshotData& snapshot, const QString& path) {
    if (!snapshot.valid)
        return false;

    QJsonObject root;
    root.insert("empty", snapshot.empty);
    bool wroteContent = false;
    if (!snapshot.text.isEmpty()) {
        if (!utf8WithinLimit(snapshot.text, kMaxClipboardTextBytes))
            return false;
        root.insert("text", snapshot.text);
        root.insert("empty", false);
        wroteContent = true;
    }
    if (!snapshot.html.isEmpty()) {
        if (!utf8WithinLimit(snapshot.html, kMaxClipboardTextBytes))
            return false;
        root.insert("html", snapshot.html);
        root.insert("empty", false);
        wroteContent = true;
    }
    if (!snapshot.urls.isEmpty()) {
        if (!urlsWithinLimit(snapshot.urls))
            return false;
        QJsonArray urls;
        for (const auto& url : snapshot.urls)
            urls.append(url.toString());
        root.insert("urls", urls);
        root.insert("empty", false);
        wroteContent = true;
    }
    if (snapshot.color.isValid()) {
        root.insert("color", snapshot.color.name(QColor::HexArgb));
        root.insert("empty", false);
        wroteContent = true;
    }
    QString imagePath;
    if (!snapshot.image.isNull()) {
        if (!imageWithinLimit(snapshot.image, kMaxClipboardImageBytes))
            return false;
        imagePath = runtimeFile("clipboard-image", ".png");
        if (savePrivatePng(snapshot.image, imagePath) && savedFileWithinLimit(imagePath, kMaxClipboardImageBytes)) {
            root.insert("image", imagePath);
            root.insert("empty", false);
            wroteContent = true;
        } else if (!imagePath.isEmpty())
            QFile::remove(imagePath);
    }
    if (!snapshot.empty && !wroteContent) {
        if (!imagePath.isEmpty())
            QFile::remove(imagePath);
        return false;
    }

    const QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (json.size() > kMaxClipboardSnapshotBytes || !writePrivateFile(path, json)) {
        if (!imagePath.isEmpty())
            QFile::remove(imagePath);
        return false;
    }
    return true;
}

QString saveClipboardSnapshotData(const ClipboardSnapshotData& snapshot) {
    const QString path = runtimeFile("clipboard", ".json");
    return saveClipboardSnapshotDataToPath(snapshot, path) ? path : QString{};
}

QString saveClipboardSnapshot() {
    return saveClipboardSnapshotData(captureClipboardSnapshotData());
}

bool copyTextToClipboardDetached(const QString& text) {
    const QByteArray bytes = text.toUtf8();
    if (bytes.isEmpty() || bytes.size() > static_cast<qsizetype>(OcrMaxBytes)) return false;
    const QString path = runtimeFile("clipboard-text", ".txt");
    if (path.isEmpty() || !writePrivateFile(path, bytes)) return false;
    if (copyFileWithWlCopyDetached(path, QStringLiteral("text/plain;charset=utf-8"), true)) return true;
    QFile::remove(path);
    return false;
}

bool copyImageToClipboard(const QImage& image, const QString& snapshotPath) {
    if (!imageWithinLimit(image, kMaxClipboardImageBytes))
        return false;

    const QByteArray bytes = pngBytes(image);
    if (bytes.isEmpty() || bytes.size() > kMaxClipboardImageBytes)
        return copyImageToQtClipboard(image);

    // Restore only replaces a selection it recognises, so every copy path has to record one.
    const auto mimeType = QStringLiteral("image/png");
    const auto digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    if (copyBytesWithWlCopy(bytes, mimeType)) {
        saveClipboardSelection(snapshotPath, mimeType, digest);
        return true;
    }

    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return false;
    auto* mime = new QMimeData;
    mime->setImageData(image);
    mime->setData(mimeType, bytes);
    clipboard->setMimeData(mime);
    saveClipboardSelection(snapshotPath, mimeType, digest);
    return true;
}

bool copyImageFileToClipboardDetached(const QString& path, const QString& mimeType, bool removeAfterCopy, const QString& snapshotPath) {
    return copyFileWithWlCopyDetached(path, mimeType, removeAfterCopy, snapshotPath);
}

bool copyFileUrlToClipboard(const QString& path, const QString& snapshotPath) {
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    if (canonical.isEmpty() || !info.exists() || !info.isFile())
        return false;

    const QUrl url = QUrl::fromLocalFile(canonical);
    const QByteArray uriList = (url.toString() + QStringLiteral("\r\n")).toUtf8();
    if (!uriList.isEmpty() && uriList.size() <= kMaxClipboardUrlBytes) {
        if (snapshotPath.isEmpty()) {
            if (copyBytesWithWlCopy(uriList, QStringLiteral("text/uri-list"))) return true;
        } else {
            const auto temp = runtimeFile("clipboard-url", ".txt");
            if (writePrivateFile(temp, uriList)) {
                if (copyFileWithWlCopyDetached(temp, QStringLiteral("text/uri-list"), true, snapshotPath)) return true;
                QFile::remove(temp);
            }
        }
    }

    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return false;

    auto* mime = new QMimeData;
    mime->setUrls({url});
    const auto mimeType = QStringLiteral("text/uri-list");
    if (!snapshotPath.isEmpty())
        saveClipboardSelection(snapshotPath, mimeType, QCryptographicHash::hash(mime->data(mimeType), QCryptographicHash::Sha256));
    clipboard->setMimeData(mime);
    return true;
}

bool copyPixmapToClipboard(const QPixmap& pixmap) {
    if (pixmap.isNull())
        return false;
    return copyImageToClipboard(pixmap.toImage());
}

void discardClipboardSnapshot(const QString& path) {
    if (path.isEmpty())
        return;
    if (pathIsInPrivateRuntimeRoot(path))
        QFile::remove(path + QStringLiteral(".selection"));

    QFile file(path);
    if (!privateRuntimeFileExists(path, kMaxClipboardSnapshotBytes) || !file.open(QIODevice::ReadOnly)) {
        if (pathIsInPrivateRuntimeRoot(path))
            QFile::remove(path);
        return;
    }

    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (doc.isObject())
        removeSnapshotFiles(doc.object(), path);
    else if (pathIsInPrivateRuntimeRoot(path))
        QFile::remove(path);
}

bool restoreClipboardSnapshot(const QString& path) {
    if (path.isEmpty())
        return true;
    if (!clipboardMatchesSnapshotSelection(path)) {
        discardClipboardSnapshot(path);
        return true;
    }
    QFile::remove(path + QStringLiteral(".selection"));

    QFile file(path);
    if (!privateRuntimeFileExists(path, kMaxClipboardSnapshotBytes) || !file.open(QIODevice::ReadOnly))
        return true;

    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return true;

    const auto obj = doc.object();
    if (obj.contains("empty") && !obj.value("empty").isBool()) {
        removeSnapshotFiles(obj, path);
        return true;
    }

    QString     text;
    QString     html;
    QList<QUrl> urls;
    QColor      color;
    QString     imagePath;
    if (!snapshotStringValue(obj, QStringLiteral("text"), text) || !snapshotStringValue(obj, QStringLiteral("html"), html) ||
        !snapshotUrlsValue(obj, urls) || !snapshotColorValue(obj, color) || !snapshotImageValue(obj, imagePath)) {
        removeSnapshotFiles(obj, path);
        return true;
    }

    if (obj.value("empty").toBool(false)) {
        if (!clearWithWlCopy()) {
            auto* clipboard = QGuiApplication::clipboard();
            if (clipboard)
                clipboard->clear();
        }
        removeSnapshotFiles(obj, path);
        return true;
    }

    // Set when the saved image could not be handed back; its files are then kept.
    bool imageLost = false;
    const auto finish = [&] {
        if (!imageLost)
            removeSnapshotFiles(obj, path);
        return !imageLost;
    };

    if (!imagePath.isEmpty()) {
        QFile imageFile(imagePath);
        if (imageFile.open(QIODevice::ReadOnly) && imageFile.size() <= kMaxClipboardImageBytes &&
            copyBytesWithWlCopy(imageFile.readAll(), QStringLiteral("image/png"))) {
            return finish();
        }
        imageLost = true;
    }

    if (!text.isEmpty() && copyBytesWithWlCopy(text.toUtf8(), QStringLiteral("text/plain"))) {
        return finish();
    }

    if (!html.isEmpty() && copyBytesWithWlCopy(html.toUtf8(), QStringLiteral("text/html"))) {
        return finish();
    }

    if (!urls.isEmpty()) {
        QString uriList;
        for (const auto& url : urls)
            uriList += url.toString() + QStringLiteral("\r\n");
        const QByteArray bytes = uriList.toUtf8();
        if (bytes.size() <= kMaxClipboardUrlBytes && copyBytesWithWlCopy(bytes, QStringLiteral("text/uri-list"))) {
            return finish();
        }
    }

    auto* clipboard = QGuiApplication::clipboard();
    if (!clipboard)
        return false;

    auto* mime = new QMimeData;
    if (!text.isEmpty())
        mime->setText(text);
    if (!html.isEmpty())
        mime->setHtml(html);
    if (!urls.isEmpty())
        mime->setUrls(urls);
    if (color.isValid())
        mime->setColorData(color);
    if (imageLost)
        mime->setImageData(QImage(imagePath));
    clipboard->setMimeData(mime);
    return finish();
}

} // namespace hyprcapture::ui
