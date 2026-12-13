#include "shared/protocol.hpp"
#include "ui/timing.hpp"
#include "shared/config.hpp"
#include "ui/capture_overlay.hpp"
#include "ui/clipboard_utils.hpp"
#include "ui/result_thumbnail.hpp"
#include "ui/thumbnail_style.hpp"
#include "ui/capture_output.hpp"
#include "ui/hdr_thumbnail.hpp"
#include "ui/i18n.hpp"
#include "ui/pinned_image.hpp"
#include "ui/hdr_backdrop.hpp"
#include "ui/screenshot_notification.hpp"

#include <LayerShellQt/Shell>
#include <LayerShellQt/Window>

#include <QApplication>
#include <QSocketNotifier>
#include <QCommandLineParser>
#include <QCursor>
#include <QDir>
#include <QDebug>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <functional>
#include <QPaintEvent>
#include <QPainter>
#include <QPixmap>
#include <QProcess>
#include <QScreen>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/syscall.h>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace {

std::vector<QScreen*> thumbnailScreens(QString selector) {
    selector = selector.trimmed();
    if (selector.compare(QStringLiteral("all"), Qt::CaseInsensitive) == 0) {
        const auto screens = QGuiApplication::screens();
        return {screens.begin(), screens.end()};
    }
    if (selector.compare(QStringLiteral("primary"), Qt::CaseInsensitive) == 0) {
        if (QScreen* primary = QGuiApplication::primaryScreen())
            return {primary};
        return {nullptr};
    }
    if (!selector.isEmpty() && selector.compare(QStringLiteral("active"), Qt::CaseInsensitive) != 0) {
        for (QScreen* screen : QGuiApplication::screens()) {
            if (screen && screen->name().compare(selector, Qt::CaseInsensitive) == 0)
                return {screen};
        }
    }
    if (QScreen* active = QGuiApplication::screenAt(QCursor::pos()))
        return {active};
    return {QGuiApplication::primaryScreen()};
}

constexpr qint64 MAX_SESSION_JSON_BYTES = 8LL * 1024LL * 1024LL;
constexpr qint64 MAX_THUMBNAIL_SOURCE_BYTES = 128LL * 1024LL * 1024LL;
constexpr int    MAX_THUMBNAIL_DIMENSION = 32768;
constexpr int    THUMBNAIL_DECODE_MAX_WIDTH = 720;
constexpr int    THUMBNAIL_DECODE_MAX_HEIGHT = 480;
constexpr int    MAX_THUMBNAIL_TIMEOUT_MS = 60 * 60 * 1000;

bool flagValue(const QCommandLineParser& parser, const QString& name, bool fallback) {
    const auto value = parser.value(name);
    if (value.isEmpty())
        return fallback;
    return value != "0" && value != "false";
}

bool hasArgument(int argc, char** argv, const char* name) {
    for (int i = 1; i < argc; ++i) {
        if (QString::fromLocal8Bit(argv[i]) == QLatin1String(name))
            return true;
    }
    return false;
}

int boundedInt(QString value, int fallback, int minimum, int maximum) {
    bool ok = false;
    const int parsed = value.toInt(&ok);
    if (!ok)
        return fallback;
    return std::clamp(parsed, minimum, maximum);
}

QPixmap loadThumbnailPixmap(const QString &path, const hyprcapture::CaptureDefaults &defaults) {
    const QFileInfo info(path);
    if (path.isEmpty() || !info.exists() || !info.isFile() || !info.isReadable() || info.size() < 0 || info.size() > MAX_THUMBNAIL_SOURCE_BYTES)
        return {};

    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize sourceSize = reader.size();
    if (sourceSize.isEmpty() || sourceSize.width() <= 0 || sourceSize.height() <= 0 || sourceSize.width() > MAX_THUMBNAIL_DIMENSION ||
        sourceSize.height() > MAX_THUMBNAIL_DIMENSION)
        return {};

    const auto maximum = hyprcapture::ui::thumbnail::maximumSize(defaults) * 4;
    reader.setScaledSize(
        sourceSize.scaled(std::max(THUMBNAIL_DECODE_MAX_WIDTH, maximum.width()), std::max(THUMBNAIL_DECODE_MAX_HEIGHT, maximum.height()), Qt::KeepAspectRatio));
    const QImage image = reader.read();
    if (image.isNull())
        return {};
    return QPixmap::fromImage(image);
}

bool pathIsUnderDirectory(const QString& path, const QString& root) {
    const QString pathCanonical = QFileInfo(path).canonicalFilePath();
    const QString rootCanonical = QFileInfo(root).canonicalFilePath();
    return !pathCanonical.isEmpty() && !rootCanonical.isEmpty() && pathCanonical.startsWith(rootCanonical + QLatin1Char('/'));
}

bool trustedDirectory(const QString& path) {
    const QByteArray native = QFile::encodeName(QFileInfo(path).canonicalFilePath());
    struct stat      st {};
    return !native.isEmpty() && stat(native.constData(), &st) == 0 && S_ISDIR(st.st_mode) && (st.st_uid == 0 || st.st_uid == geteuid()) &&
        (st.st_mode & 0022) == 0;
}

class ResultThumbnailCollection {
  public:
    ResultThumbnailCollection(const QPixmap &pixmap, const QString &path, const QString &restoreClipboardPath, const QString &deleteRoot, int timeoutMs,
                              bool copyFile, const std::vector<QScreen *> &screens, const hyprcapture::CaptureDefaults &defaults) {
        for (QScreen* screen : screens) {
            m_thumbnails.push_back(
                std::make_unique<ResultThumbnail>(pixmap, path, restoreClipboardPath, deleteRoot, timeoutMs, copyFile, screen, nullptr, defaults));
        }
        if (m_thumbnails.empty())
            m_thumbnails.push_back(
                std::make_unique<ResultThumbnail>(pixmap, path, restoreClipboardPath, deleteRoot, timeoutMs, copyFile, nullptr, nullptr, defaults));
        connectSwipeSynchronization();
    }

    void setSaveCapture(const std::shared_ptr<hyprcapture::ui::CaptureSave>& capture) {
        for (const auto& thumbnail : m_thumbnails) {
            thumbnail->setSaveCapture(capture);
            QObject::connect(thumbnail.get(), &ResultThumbnail::captureSaved, thumbnail.get(), [this] {
                for (const auto& other : m_thumbnails) other->refreshSaveActions();
            });
        }
    }

    void setHdrImage(const QImage& image) {
        for (const auto& thumbnail : m_thumbnails) thumbnail->setHdrImage(image);
    }

    void setDragPath(const QString& path) {
        for (const auto& thumbnail : m_thumbnails) thumbnail->setDragPath(path);
    }

    void show() {
        for (const auto& thumbnail : m_thumbnails)
            thumbnail->show();
    }

    void setOutputPath(const QString& path) {
        for (const auto& thumbnail : m_thumbnails)
            thumbnail->setOutputPath(path);
    }

    void setImagePixmap(const QPixmap& pixmap) {
        for (const auto& thumbnail : m_thumbnails)
            thumbnail->setImagePixmap(pixmap);
    }

  private:
    void connectSwipeSynchronization() {
        if (m_thumbnails.size() < 2)
            return;

        for (const auto& sourceOwner : m_thumbnails) {
            ResultThumbnail* source = sourceOwner.get();
            QObject::connect(source, &ResultThumbnail::swipeOffsetChanged, source, [this, source](const QPointF& offset) {
                for (const auto& thumbnail : m_thumbnails) {
                    if (thumbnail.get() != source)
                        thumbnail->applySynchronizedSwipeOffset(offset);
                }
            });
            QObject::connect(source, &ResultThumbnail::swipeResetStarted, source, [this, source] {
                for (const auto& thumbnail : m_thumbnails) {
                    if (thumbnail.get() != source)
                        thumbnail->resetSynchronizedSwipe();
                }
            });
            QObject::connect(source, &ResultThumbnail::swipeActionStarted, source, [this, source](bool deleteRequested) {
                for (const auto& thumbnail : m_thumbnails) {
                    if (thumbnail.get() != source)
                        thumbnail->animateSynchronizedSwipeOut(deleteRequested);
                }
            });
        }
    }

    std::vector<std::unique_ptr<ResultThumbnail>> m_thumbnails;
};

} // namespace

int main(int argc, char** argv) {
    // This standalone helper owns its process policy, before Qt starts threads.
    // Every temporary/thumbnail writer inherits it.
    umask(0077);
    qputenv("QT_WAYLAND_SHELL_INTEGRATION", "layer-shell");
#if LAYERSHELLQTINTERFACE_ENABLE_DEPRECATED_SINCE(6, 6)
    LayerShellQt::Shell::useLayerShell();
#endif

    hyprcapture::ui::traceTiming(QStringLiteral("ui.entry"));
    QApplication app(argc, argv);
    QApplication::setApplicationName("hyprcapture-ui");
    hyprcapture::ui::traceTiming(QStringLiteral("ui.app_ready"));

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOptions({
        {{"m", "mode"}, "Capture mode.", "mode", "region"},
        {"fullscreen-scope", "Fullscreen scope.", "scope", "all"},
        {"overlay-scope", "Overlay monitor scope.", "scope", "fix"},
        {"window-background", "Window background.", "background", "follow-system"},
        {"window-border", "Window border policy.", "policy", "keep"},
        {"window-shadow", "Window shadow policy.", "policy", "keep"},
        {"save", "Save output.", "0|1", "1"},
        {"clipboard", "Copy output.", "0|1", "1"},
        {"thumbnail", "Show thumbnail.", "0|1", "1"},
        {"screenshot-notification", "Show a notification after a successful screenshot.", "0|1", "1"},
        {"include-cursor", "Include cursor.", "0|1", "0"},
        {"remember-settings", "Restore previous interactive settings.", "0|1", "0"},
        {"confirm-before-capture", "Require explicit confirmation after target selection for normal open captures.", "0|1", "0"},
        {"in-place-edit-toolbar", "Edit the captured image in the overlay before output.", "0|1", "0"},
        {"language", "Interface language, or auto for environment/system language.", "locale", "auto"},
        {"pin-image", "Show an image as a desktop pin.", "path"},
        {"pin-monitor", "Initial output for a desktop pin.", "name"},
        {"pin-geometry", "Initial desktop logical rectangle for a desktop pin.", "x,y,width,height"},
        {"pin-consume-source", "Consume a validated private runtime image after loading a pin."},
        {"pin-ready-socket", "Private socket for acknowledging a desktop pin launch.", "path"},
        {{"fushion-mode", "fusion-mode"}, "Enable fushion toolbar behavior.", "0|1", "0"},
        {"capture-fullscreen-clients-as-monitor", "Capture fullscreen clients as their monitor in window/fusion mode.", "0|1", "0"},
        {"dynamic-window-metadata", "Use capture-aware window metadata in screenshot filename templates.", "0|1", "1"},
        {"window-wheel-scroll", "Enable wheel-based window selection.", "0|1", "1"},
        {"window-wheel-scope", "Window wheel selection scope: workspace or under-cursor.", "scope", "workspace"},
        {"fullscreen-preview-rounding", "Fullscreen preview rounding: auto, 0, or logical pixels.", "rounding", "auto"},
        {"save-dir", "Save directory.", "path", "$XDG_PICTURES_DIR/Screenshots"},
        {"screenshot-format", "Legacy screenshot format: png or heic.", "format", "png"},
        {"screenshot-mode", "Default screenshot mode: sdr or hdr.", "mode"},
        {"show-hdr-control", "Show the SDR/HDR segmented control.", "bool", "1"},
        {"hdr-save-sdr", "Also save SDR PNG alongside HDR HEIC.", "bool", "0"},
        {"hdr-drag-format", "HDR drag format: heic or sdr.", "format", "heic"},
        {"hdr-clipboard-format", "HDR clipboard format: heic or sdr.", "format", "heic"},
        {"filename-template", "Filename strftime template with {window_class}/{window_title}.", "template", "Screenshot-%Y-%m-%d-%H%M%S.png"},
        {"notification-title-template", "Screenshot notification title template.", "template", "Screenshot captured"},
        {"notification-body-template", "Screenshot notification body template.", "template", "Saved {filename} ({window_title})"},
        {"thumbnail-timeout-ms", "Thumbnail timeout.", "ms", "5000"},
        {"thumbnail-monitor", "Thumbnail monitor: active, primary, all, or output name.", "monitor", "active"},
        {"thumbnail-max-width", "Result thumbnail max width.", "value", "180"},
        {"thumbnail-max-height", "Result thumbnail max height.", "value", "120"},
        {"thumbnail-margin", "Result thumbnail margin.", "value", "24"},
        {"thumbnail-rounding", "Result thumbnail image corner radius.", "value", "0"},
        {"thumbnail-opacity", "Result thumbnail opacity.", "value", "100"},
        {"thumbnail-border-size", "Result thumbnail image border size.", "value", "0"},
        {"thumbnail-position", "Result thumbnail position.", "value", "bottom_right"},
        {"thumbnail-border-color", "Result thumbnail border color.", "value", ""},
        {"thumbnail-animation", "Animate result thumbnail swipes.", "0|1", "1"},
        {"watermark", "Watermark image path or built-in id.", "path|id", ""},
        {"watermark-position", "Watermark position.", "position", "central"},
        {"watermark-width", "Watermark width in pixels or screenshot-width percent.", "width", "20%"},
        {"watermark-offset", "Watermark x/y offset in pixels or percent.", "vec2", "0 0"},
        {"session-json", "Compositor session metadata.", "json", "{}"},
        {"session-json-file", "Private compositor session metadata file.", "path"},
        {"thumbnail-save-session", "Private capture settings for manual save.", "path"},
        {"thumbnail-save-sdr", "Full resolution SDR capture for manual save.", "path"},
        {"thumbnail-save-hdr", "Full resolution HDR capture for manual save.", "path"},
        {"thumbnail-hdr-preview", "Private HDR thumbnail pixels.", "path"},
        {"thumbnail-window", "Show a normal thumbnail window for an image path.", "path"},
        {"thumbnail-target", "Path opened or deleted by a thumbnail preview.", "path"},
        {"thumbnail-drag-target", "File representation used for dragging.", "path"},
        {"thumbnail-delete-root", "Directory where thumbnail files may be deleted.", "path"},
        {"restore-clipboard", "Clipboard snapshot to restore when deleting the thumbnail image.", "path"},
        {"ocr-api-url", "PaddleOCR HTTP endpoint URL.", "url", ""},
        {"ocr-api-key", "Optional PaddleOCR HTTP API key.", "key", ""},
        {"ocr-mode", "OCR editor tool mode.", "mode", "off"},
        {"ocr-engine", "External OCR engine.", "engine", "tesseract"},
        {"ocr-languages", "Tesseract languages.", "languages", "eng+chi_sim"},
        {"ocr-command", "OCR argv command with {image} substitution.", "command", ""},
        {"ocr-output", "Custom OCR output: text or json.", "format", "text"},
        {"ocr-timeout", "OCR deadline in seconds.", "seconds", "30"},
        {"quick", "Capture immediately."},
    });
    parser.process(app);
    hyprcapture::ui::installUiTranslations(parser.value("language"));

    if (parser.isSet("pin-image")) {
        QLocalSocket readySocket;
        const QString readyPath = parser.value("pin-ready-socket");
        if (!readyPath.isEmpty()) {
            if (!hyprcapture::ui::isPrivateRuntimePath(readyPath))
                return 1;
            readySocket.connectToServer(readyPath);
            if (!readySocket.waitForConnected(1500))
                return 1;
        }
        QRect pinGeometry;
        if (parser.isSet("pin-geometry")) {
            const auto fields = parser.value("pin-geometry").split(',');
            int values[4]{};
            bool valid = fields.size() == 4;
            for (int i = 0; valid && i < 4; ++i)
                values[i] = fields[i].toInt(&valid);
            if (!valid || values[2] <= 0 || values[3] <= 0) {
                qWarning("HyprCapture: invalid pin geometry");
                return 1;
            }
            pinGeometry = QRect(values[0], values[1], values[2], values[3]);
        }
        QString error;
        QScreen* pinScreen = nullptr;
        for (QScreen* screen : QGuiApplication::screens())
            if (screen->name() == parser.value("pin-monitor"))
                pinScreen = screen;
        std::unique_ptr<QWidget> pin(createPinnedImage(parser.value("pin-image"), parser.isSet("pin-consume-source"), &error, pinScreen, pinGeometry));
        if (!pin) {
            if (!readyPath.isEmpty()) {
                readySocket.write("error:" + error.toUtf8().replace('\n', ' ').left(1000) + '\n');
                readySocket.flush();
                if (readySocket.bytesToWrite() != 0)
                    readySocket.waitForBytesWritten(500);
            }
            qWarning("HyprCapture: %s", qPrintable(error));
            return 1;
        }
        if (!readyPath.isEmpty()) {
            readySocket.write("ready\n");
            readySocket.flush();
            if (readySocket.bytesToWrite() != 0 && !readySocket.waitForBytesWritten(500))
                return 1;
            QByteArray accepted;
            QElapsedTimer responseTimer;
            responseTimer.start();
            while (!accepted.contains('\n') && responseTimer.elapsed() < 1500) {
                accepted += readySocket.readAll();
                if (accepted.contains('\n'))
                    break;
                if (!readySocket.waitForReadyRead(std::max(1, 1500 - int(responseTimer.elapsed()))))
                    break;
            }
            if (accepted != "accepted\n")
                return 1;
        }
        return app.exec();
    }

    if (hasArgument(argc, argv, "--thumbnail-window")) {
        const QString thumbnailPath = parser.value("thumbnail-window");
        const QString thumbnailTarget = parser.value("thumbnail-target").isEmpty() ? thumbnailPath : parser.value("thumbnail-target");
        hyprcapture::CaptureDefaults thumbnailDefaults;
        hyprcapture::ui::thumbnail::readStyleOptions(parser, thumbnailDefaults);
        const QPixmap pixmap = loadThumbnailPixmap(thumbnailPath, thumbnailDefaults);
        if (pixmap.isNull())
            return 1;
        ResultThumbnailCollection thumbnails(pixmap, thumbnailTarget, parser.value("restore-clipboard"), parser.value("thumbnail-delete-root"),
                                             boundedInt(parser.value("thumbnail-timeout-ms"), 5000, 0, MAX_THUMBNAIL_TIMEOUT_MS), false,
                                             thumbnailScreens(parser.value("thumbnail-monitor")), thumbnailDefaults);
        thumbnails.setHdrImage(hyprcapture::ui::takeHdrThumbnail(parser.value("thumbnail-hdr-preview")));
        thumbnails.setDragPath(parser.value("thumbnail-drag-target"));
        const auto saveRequest = parser.value("thumbnail-save-session");
        if (hyprcapture::ui::isPrivateRuntimeFile(saveRequest, 8 * 1024 * 1024)) {
            QFile file(saveRequest);
            if (file.open(QIODevice::ReadOnly) && file.size() <= 8 * 1024 * 1024) {
                const auto session = hyprcapture::decodeSessionJson(file.readAll().toStdString());
                file.close();
                QFile::remove(saveRequest);
                if (session) {
                    auto capture = std::make_shared<hyprcapture::ui::CaptureSave>();
                    capture->defaults = session->defaults;
                    if (session->filenameMetadata) capture->metadata = *session->filenameMetadata;
                    if (capture->defaults.save) capture->savedPath = thumbnailTarget;
                    else {
                        const auto sdr = parser.value("thumbnail-save-sdr");
                        capture->image = hyprcapture::ui::isPrivateRuntimeFile(sdr, 512LL * 1024 * 1024) ? QImage(sdr) : QImage(thumbnailTarget);
                        if (hyprcapture::ui::isPrivateRuntimePath(sdr)) QFile::remove(sdr);
                        capture->hdrImage = hyprcapture::ui::takeHdrThumbnail(parser.value("thumbnail-save-hdr"), true);
                    }
                    thumbnails.setSaveCapture(capture);
                }
            }
        }
        thumbnails.show();
        return app.exec();
    }

    hyprcapture::CaptureDefaults defaults;
    defaults.ocr.apiUrl = parser.value("ocr-api-url").toStdString();
    defaults.ocr.apiKey = parser.value("ocr-api-key").toStdString();
    defaults.ocr.mode = parser.value("ocr-mode").toStdString();
    defaults.ocr.engine = parser.value("ocr-engine").toStdString();
    defaults.ocr.languages = parser.value("ocr-languages").toStdString();
    defaults.ocr.command = parser.value("ocr-command").toStdString();
    defaults.ocr.output = parser.value("ocr-output").toStdString();
    bool ocrTimeoutValid = false;
    defaults.ocr.timeout = parser.value("ocr-timeout").toLongLong(&ocrTimeoutValid);
    if (!ocrTimeoutValid || !hyprcapture::validateOcrConfig(defaults.ocr).empty()) parser.showHelp(1);
    defaults.mode = hyprcapture::parseCaptureMode(parser.value("mode").toStdString(), defaults.mode);
    defaults.fullscreenScope = hyprcapture::parseFullscreenScope(parser.value("fullscreen-scope").toStdString(), defaults.fullscreenScope);
    defaults.overlayScope = hyprcapture::parseOverlayScope(parser.value("overlay-scope").toStdString(), defaults.overlayScope);
    defaults.windowBackground = hyprcapture::parseWindowBackground(parser.value("window-background").toStdString(), defaults.windowBackground);
    defaults.windowBorder = hyprcapture::parseDecorationPolicy(parser.value("window-border").toStdString(), defaults.windowBorder);
    defaults.windowShadow = hyprcapture::parseDecorationPolicy(parser.value("window-shadow").toStdString(), defaults.windowShadow);
    defaults.save = flagValue(parser, "save", defaults.save);
    defaults.clipboard = flagValue(parser, "clipboard", defaults.clipboard);
    defaults.showThumbnail = flagValue(parser, "thumbnail", defaults.showThumbnail);
    defaults.screenshotNotification = flagValue(parser, "screenshot-notification", defaults.screenshotNotification);
    defaults.includeCursor = flagValue(parser, "include-cursor", defaults.includeCursor);
    defaults.rememberSettings = flagValue(parser, "remember-settings", defaults.rememberSettings);
    defaults.confirmBeforeCapture = flagValue(parser, "confirm-before-capture", defaults.confirmBeforeCapture);
    defaults.inPlaceEditToolbar = flagValue(parser, "in-place-edit-toolbar", defaults.inPlaceEditToolbar);
    defaults.language = parser.value("language").toStdString();
    defaults.fushionMode = flagValue(parser, "fushion-mode", defaults.fushionMode);
    defaults.captureFullscreenClientsAsMonitor =
        flagValue(parser, "capture-fullscreen-clients-as-monitor", defaults.captureFullscreenClientsAsMonitor);
    defaults.dynamicWindowMetadata = flagValue(parser, "dynamic-window-metadata", defaults.dynamicWindowMetadata);
    defaults.windowWheelScroll = flagValue(parser, "window-wheel-scroll", defaults.windowWheelScroll);
    defaults.windowWheelScope =
        hyprcapture::parseWindowWheelScope(parser.value("window-wheel-scope").toStdString(), defaults.windowWheelScope);
    defaults.fullscreenPreviewRounding = parser.value("fullscreen-preview-rounding").toStdString();
    defaults.saveDir = parser.value("save-dir").toStdString();
    defaults.screenshotFormat = parser.value("screenshot-format").toStdString();
    if (defaults.screenshotFormat != "png" && defaults.screenshotFormat != "heic") parser.showHelp(1);
    if (parser.isSet("screenshot-mode")) {
        const auto mode = parser.value("screenshot-mode");
        if (mode != "sdr" && mode != "hdr") parser.showHelp(1);
        defaults.screenshotFormat = mode == "hdr" ? "heic" : "png";
    }
    defaults.showHdrControl = flagValue(parser, "show-hdr-control", defaults.showHdrControl);
    defaults.hdrSaveSdr = flagValue(parser, "hdr-save-sdr", defaults.hdrSaveSdr);
    defaults.hdrDragFormat = parser.value("hdr-drag-format").toStdString();
    defaults.hdrClipboardFormat = parser.value("hdr-clipboard-format").toStdString();
    if ((defaults.hdrDragFormat != "heic" && defaults.hdrDragFormat != "sdr") ||
        (defaults.hdrClipboardFormat != "heic" && defaults.hdrClipboardFormat != "sdr")) parser.showHelp(1);
    defaults.filenameTemplate = parser.value("filename-template").toStdString();
    defaults.notificationTitleTemplate = parser.value("notification-title-template").toStdString();
    defaults.notificationBodyTemplate = parser.value("notification-body-template").toStdString();
    defaults.thumbnailTimeoutMs = boundedInt(parser.value("thumbnail-timeout-ms"), defaults.thumbnailTimeoutMs, 0, MAX_THUMBNAIL_TIMEOUT_MS);
    defaults.thumbnailMonitor = parser.value("thumbnail-monitor").toStdString();
    hyprcapture::ui::thumbnail::readStyleOptions(parser, defaults);
    defaults.watermark = parser.value("watermark").toStdString();
    defaults.watermarkPosition = hyprcapture::parseWatermarkPosition(parser.value("watermark-position").toStdString(), defaults.watermarkPosition);
    defaults.watermarkWidth = parser.value("watermark-width").toStdString();
    defaults.watermarkOffset = parser.value("watermark-offset").toStdString();

    QString sessionJson = parser.value("session-json");
    QString sessionPath = parser.value("session-json-file");
    if (!sessionPath.isEmpty()) {
        QFile file(sessionPath);
        const bool loaded = hyprcapture::ui::isPrivateRuntimeFile(sessionPath, MAX_SESSION_JSON_BYTES) && file.open(QIODevice::ReadOnly);
        if (loaded)
            sessionJson = QString::fromUtf8(file.readAll());
        if (hyprcapture::ui::isPrivateRuntimePath(sessionPath))
            QFile::remove(sessionPath);
    }
    hyprcapture::ui::traceTiming(QStringLiteral("ui.session_loaded"));

    const bool quick = parser.isSet("quick");
    CaptureOverlay overlay(defaults, quick, sessionJson);
    const auto     overlayScope = overlay.overlayScope();

    std::vector<std::unique_ptr<CaptureOverlay>> extraOverlays;
    std::vector<CaptureOverlay*>                 overlays{&overlay};
    if (!quick && overlayScope != hyprcapture::OverlayScope::Fix) {
        QScreen* launchScreen = overlay.overlayScreen();
        for (QScreen* screen : QGuiApplication::screens()) {
            if (!screen || screen == launchScreen)
                continue;
            const bool active = overlayScope == hyprcapture::OverlayScope::All;
            auto       extra = std::make_unique<CaptureOverlay>(overlay, screen->geometry(), active);
            overlays.push_back(extra.get());
            extraOverlays.push_back(std::move(extra));
        }
    }

    CaptureOverlay* activeOverlay = &overlay;
    if (overlayScope == hyprcapture::OverlayScope::Focus) {
        for (CaptureOverlay* candidate : overlays) {
            QObject::connect(candidate, &CaptureOverlay::activationRequested, &app, [&, candidate] {
                if (activeOverlay->isEditing())
                    return;
                if (activeOverlay == candidate)
                    return;
                candidate->adoptInteractionState(*activeOverlay);
                activeOverlay->setOverlayActive(false);
                candidate->setOverlayActive(true);
                activeOverlay = candidate;
            });
        }
    }
    if (overlays.size() > 1) {
        for (CaptureOverlay* candidate : overlays) {
            QObject::connect(candidate, &CaptureOverlay::editingChanged, &app, [&, candidate](bool editing) {
                if (editing)
                    activeOverlay = candidate;
                for (CaptureOverlay* peer : overlays) {
                    if (peer != candidate)
                        peer->setOverlayActive(!editing && overlayScope == hyprcapture::OverlayScope::All);
                }
            });
            QObject::connect(candidate, &CaptureOverlay::finishingStarted, &app, [&, candidate] {
                for (CaptureOverlay* peer : overlays)
                    if (peer != candidate)
                        peer->setOverlayActive(false);
            });
        }
    }

    for (CaptureOverlay* candidate : overlays) {
        QObject::connect(candidate, &CaptureOverlay::scrollingChanged, &app, [&, candidate](bool scrolling) {
            activeOverlay = candidate;
            for (CaptureOverlay* peer : overlays) {
                if (scrolling && peer != candidate)
                    peer->hide();
                else
                    peer->show();
            }
            if (!scrolling) {
                candidate->raise();
                candidate->activateWindow();
            }
        });
    }

    hyprcapture::ui::traceTiming(QStringLiteral("ui.show_begin"));
    for (CaptureOverlay* candidate : overlays) {
        candidate->show();
        candidate->raise();
    }
    overlay.activateWindow();
    overlay.raise();
    hyprcapture::ui::traceTiming(QStringLiteral("ui.show_end"));

    const int exitCode = app.exec();
    return exitCode;
}
