#include "ui/capture_output.hpp"
#include "shared/thumbnail_config.hpp"
#include "ui/timing.hpp"
#include "ui/mapped_image.hpp"
#include <QVariantAnimation>
#include "ui/material_icon.hpp"
#include <QScrollArea>
#include <QCheckBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCoreApplication>
#include "ui/capture_overlay.hpp"
#include <QColorSpace>

#include "ui/clipboard_utils.hpp"
#include "ui/color_mix.hpp"
#include "ui/overlay_paint.hpp"
#include "ui/remembered_settings.hpp"
#include "ui/result_thumbnail.hpp"
#include "ui/annotation_editor.hpp"
#include "ui/i18n.hpp"
#include "ui/screenshot_notification.hpp"
#include "ui/watermark.hpp"
#include "shared/protocol.hpp"

#include <LayerShellQt/Window>

#include <QApplication>
#include <QByteArray>
#include <QButtonGroup>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEnterEvent>
#include <QFile>
#include <QFrame>
#include <QFileInfo>
#include <QGuiApplication>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QIcon>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMouseEvent>
#include <QMetaObject>
#include <QPalette>
#include <QAbstractButton>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointer>
#include <QDeadlineTimer>
#include <QScopeGuard>
#include <QProcess>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QSizePolicy>
#include <QStringList>
#include <QStyleHints>
#include <QSvgRenderer>
#include <QThread>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QTimer>
#include <QThreadPool>
#include <QRunnable>
#include <QTransform>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <utility>

namespace {

constexpr double kWindowFrameFallbackRadius = 8.0;
constexpr int kOverlayFadeDurationMs = 100;
constexpr int kModeIconSize = 24;
constexpr int kCancelIconSize = 16;
constexpr int kConfirmIconSize = 20;
constexpr int kSelectArrowIconSize = 12;
constexpr int kSelectionHandleHitRadius = 10;
constexpr int kSelectionHandlePaintSize = 8;
constexpr int kMaxArtifactDimension = 32768;
constexpr qint64 kMaxArtifactBytes = 512LL * 1024LL * 1024LL;
constexpr qint64 kMaxSessionArtifactBytes = 768LL * 1024LL * 1024LL;
constexpr qint64 kMaxSessionJsonBytes = 8LL * 1024LL * 1024LL;
constexpr int kMaxLogicalCoordinate = 1'000'000;
constexpr int kMaxSessionMonitors = 64;
constexpr int kThumbnailPreviewMaxWidth = 720;
constexpr int kThumbnailPreviewMaxHeight = 480;

struct DispatchCommandResult {
    bool    success = false;
    QString error;
};

struct TransparentAutoChoice {
    QString format;
    QString codec;
    QString warning;
};


QString qString(const std::string& value) {
    return QString::fromStdString(value);
}

using hyprcapture::ui::traceTiming;
using hyprcapture::ui::CaptureOutputResult;
using hyprcapture::ui::savePng;
using hyprcapture::ui::plannedCaptureOutputPath;
using hyprcapture::ui::writeCaptureOutput;
using hyprcapture::ui::ScopedUiTiming;

bool writePrivateTextFile(const QString& path, const QByteArray& bytes) {
    if (path.isEmpty() || bytes.isEmpty() || !hyprcapture::ui::isPrivateRuntimePath(path))
        return false;

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return false;
    if (!file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
        file.remove();
        return false;
    }
    if (file.write(bytes) != bytes.size()) {
        file.remove();
        return false;
    }
    return true;
}

void cleanupArtifactFiles(const QStringList& paths) {
    QStringList dirs;
    for (const QString& path : paths) {
        if (!hyprcapture::ui::isPrivateRuntimePath(path))
            continue;
        QFile::remove(path);
        const QString dir = QFileInfo(path).absolutePath();
        if (!dirs.contains(dir))
            dirs.push_back(dir);
    }

    for (const QString& dir : dirs) {
        if (!hyprcapture::ui::isPrivateRuntimePath(dir))
            continue;
        QDir parent(QFileInfo(dir).absolutePath());
        parent.rmdir(QFileInfo(dir).fileName());
    }
}

QString thumbnailTargetPath(const hyprcapture::CaptureDefaults& defaults, const QString& plannedOutputPath) {
    if (defaults.save)
        return plannedOutputPath;
    if (!defaults.showThumbnail)
        return {};
    return hyprcapture::ui::runtimeFile("thumbnail-full", ".png");
}

QString thumbnailDeleteRoot(const hyprcapture::CaptureDefaults& defaults) {
    if (!defaults.save)
        return {};
    return QString::fromStdString(hyprcapture::expandUserPath(defaults.saveDir).string());
}

QString saveThumbnailPreview(const QImage &image, const hyprcapture::CaptureDefaults &defaults) {
    if (image.isNull())
        return {};

    QElapsedTimer timer;
    timer.start();
    const auto bounded = hyprcapture::normalizedThumbnailDefaults(defaults);
    const QSize maxSize(std::max<int>(kThumbnailPreviewMaxWidth, bounded.thumbnailMaxWidth * 4),
                        std::max<int>(kThumbnailPreviewMaxHeight, bounded.thumbnailMaxHeight * 4));
    QImage preview = image;
    if (preview.width() > maxSize.width() || preview.height() > maxSize.height())
        preview = preview.scaled(maxSize, Qt::KeepAspectRatio, Qt::FastTransformation);

    const QString path = hyprcapture::ui::runtimeFile("thumbnail-preview", ".png");
    if (!hyprcapture::ui::savePrivatePng(preview, path))
        return {};
    traceTiming(QStringLiteral("thumbnail_preview_save"), timer.elapsed());
    return path;
}

double maxScreenDevicePixelRatio() {
    double dpr = 1.0;
    for (const auto* screen : QGuiApplication::screens())
        dpr = std::max(dpr, screen ? screen->devicePixelRatio() : 1.0);
    return dpr;
}

QIcon toolbarIcon(std::string_view name, double rotationDegrees = 0.0) {
    return hyprcapture::ui::materialIcon(name, QApplication::palette().color(QPalette::WindowText), rotationDegrees);
}

QString cssRgba(QColor color, int alpha = -1) {
    if (alpha >= 0)
        color.setAlpha(alpha);
    return QStringLiteral("rgba(%1,%2,%3,%4)").arg(color.red()).arg(color.green()).arg(color.blue()).arg(color.alpha());
}

using hyprcapture::ui::mixedColor;

// Rendered as a child of the layer-shell overlay: native Qt tooltip windows
// become fullscreen surfaces with layer-shell. Installed as an application
// event filter so it also covers the embedded annotation editor.
class HoverTip final : public QFrame {
  public:
    explicit HoverTip(QWidget* overlay) : QFrame(overlay), m_overlay(overlay) {
        setObjectName("hoverTip");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_ShowWithoutActivating);
        setFrameShape(QFrame::NoFrame);

        const auto palette = QApplication::palette();
        const QColor window = palette.color(QPalette::Window);
        const QColor text = palette.color(QPalette::WindowText);
        setStyleSheet(QStringLiteral(
            "QFrame#hoverTip { background: %1; border: 1px solid %2; border-radius: 6px; }"
            "QLabel { color: %3; background: transparent; }")
            .arg(cssRgba(window), cssRgba(mixedColor(text, window, 0.55)), cssRgba(text)));

        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(8, 5, 8, 5);
        m_label = new QLabel(this);
        m_label->setTextFormat(Qt::PlainText);
        m_label->setWordWrap(true);
        m_label->setAlignment(Qt::AlignCenter);
        layout->addWidget(m_label);

        m_hideTimer.setSingleShot(true);
        connect(&m_hideTimer, &QTimer::timeout, this, &HoverTip::hideTip);
        hide();
        if (auto* app = QCoreApplication::instance())
            app->installEventFilter(this);
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        switch (event->type()) {
            case QEvent::ToolTip:
            case QEvent::MouseButtonPress:
            case QEvent::KeyPress:
            case QEvent::Wheel:
            case QEvent::Leave:
            case QEvent::Hide:
                break;
            default:
                return false;
        }

        auto* widget = qobject_cast<QWidget*>(watched);
        const bool owned = widget && (widget == m_overlay || m_overlay->isAncestorOf(widget));
        switch (event->type()) {
            case QEvent::ToolTip:
                if (owned && widget->isVisible() && !widget->toolTip().isEmpty()) {
                    showFor(widget);
                    event->accept();
                    return true;
                }
                break;
            case QEvent::MouseButtonPress:
            case QEvent::KeyPress:
            case QEvent::Wheel:
            case QEvent::Leave:
                if (owned)
                    hideTip();
                break;
            case QEvent::Hide:
                if (watched == m_overlay || owned)
                    hideTip();
                break;
            default:
                break;
        }
        return false;
    }

  private:
    void hideTip() {
        m_hideTimer.stop();
        hide();
    }

    void showFor(QWidget* target) {
        const QString text = target->toolTip();
        if (text.isEmpty())
            return;

        const QRect bounds = m_overlay->rect().adjusted(8, 8, -8, -8);
        const QFontMetrics metrics(m_label->font());
        int textWidth = 0;
        for (const QString& line : text.split('\n'))
            textWidth = std::max(textWidth, metrics.horizontalAdvance(line));
        const int maxWidth = std::max(80, std::min(480, bounds.width() - 32));
        m_label->setFixedWidth(std::clamp(textWidth + 2, 1, maxWidth));
        m_label->setText(text);
        adjustSize();

        const QRect targetRect(target->mapTo(m_overlay, QPoint(0, 0)), target->size());
        int x = targetRect.center().x() - width() / 2;
        int y = targetRect.top() - height() - 8;
        if (y < bounds.top())
            y = targetRect.bottom() + 8;
        x = std::clamp(x, bounds.left(), std::max(bounds.left(), bounds.right() - width() + 1));
        y = std::clamp(y, bounds.top(), std::max(bounds.top(), bounds.bottom() - height() + 1));
        move(x, y);
        raise();
        show();
        m_hideTimer.start(2600);
    }

    QWidget* m_overlay = nullptr;
    QLabel* m_label = nullptr;
    QTimer m_hideTimer;
};

QString toolbarStyleSheet(const QPalette& palette) {
    const QColor window = palette.color(QPalette::Window);
    const QColor text = palette.color(QPalette::WindowText);
    const QColor highlight = palette.color(QPalette::Highlight);
    const QColor highlightedText = palette.color(QPalette::HighlightedText);
    const QColor border = mixedColor(text, window, 0.55);
    const QColor hover = mixedColor(window, highlight, 0.16);
    const QColor checked = mixedColor(window, highlight, 0.32);
    const QColor modeChecked = mixedColor(text, window, 0.72);

    return QStringLiteral(
               "#toolbar { background: %1; border: 1px solid %2; border-radius: 8px; }"
               "QPushButton { color: %3; background: transparent; padding: 6px 10px; border: none; border-radius: 5px; outline: none; }"
               "QPushButton:hover { background: %4; }"
               "QPushButton:checked { color: %3; background: %5; }"
               "QPushButton:pressed { color: %6; background: %7; }"
               "QPushButton#captureModeButton { padding: 4px 6px; background: transparent; border: none; outline: none; }"
               "QPushButton#captureModeButton:hover { background: transparent; }"
               "QPushButton#captureModeButton:checked { background: %8; border-radius: 7px; }"
               "QPushButton#captureModeButton:pressed { background: %8; border-radius: 7px; }"
               "QLabel { color: %3; }")
        .arg(cssRgba(window, 238),
             cssRgba(border, 150),
             cssRgba(text),
             cssRgba(hover, 180),
             cssRgba(checked, 220),
             cssRgba(highlightedText),
             cssRgba(highlight),
             cssRgba(modeChecked));
}

bool imageSizeWithinBounds(const QSize& size) {
    if (size.isEmpty() || size.width() <= 0 || size.height() <= 0 || size.width() > kMaxArtifactDimension || size.height() > kMaxArtifactDimension)
        return false;

    const auto width = static_cast<qint64>(size.width());
    const auto height = static_cast<qint64>(size.height());
    if (width > std::numeric_limits<qint64>::max() / height)
        return false;
    const auto pixels = width * height;
    if (pixels > std::numeric_limits<qint64>::max() / 4)
        return false;
    return pixels * 4 <= kMaxArtifactBytes;
}

QImage boundedImage(const QSize& size, QImage::Format format) {
    if (!imageSizeWithinBounds(size))
        return {};
    const int bytesPerPixel = format == QImage::Format_RGBA16FPx4_Premultiplied || format == QImage::Format_RGBA16FPx4 ? 8 : 4;
    if (qint64(size.width()) * size.height() * bytesPerPixel > kMaxArtifactBytes) return {};
    return QImage(size, format);
}

QSize boundedScaledSize(int width, int height, double scaleX, double scaleY) {
    if (width <= 0 || height <= 0 || !std::isfinite(scaleX) || !std::isfinite(scaleY) || scaleX <= 0.0 || scaleY <= 0.0)
        return {};

    const double scaledWidth = std::ceil(width * scaleX);
    const double scaledHeight = std::ceil(height * scaleY);
    if (!std::isfinite(scaledWidth) || !std::isfinite(scaledHeight) || scaledWidth < 1.0 || scaledHeight < 1.0 ||
        scaledWidth > kMaxArtifactDimension || scaledHeight > kMaxArtifactDimension)
        return {};

    const QSize size(static_cast<int>(scaledWidth), static_cast<int>(scaledHeight));
    return imageSizeWithinBounds(size) ? size : QSize{};
}

bool boundedDoubleToInt(double value, int minimum, int maximum, bool ceilValue, int& out) {
    if (!std::isfinite(value))
        return false;
    const double rounded = ceilValue ? std::ceil(value) : std::floor(value);
    if (rounded < minimum || rounded > maximum)
        return false;
    out = static_cast<int>(rounded);
    return true;
}

QRect protocolRect(const hyprcapture::Rect& rect) {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    if (!boundedDoubleToInt(rect.x, -kMaxLogicalCoordinate, kMaxLogicalCoordinate, false, x) ||
        !boundedDoubleToInt(rect.y, -kMaxLogicalCoordinate, kMaxLogicalCoordinate, false, y) ||
        !boundedDoubleToInt(rect.width, 1, kMaxArtifactDimension, true, width) ||
        !boundedDoubleToInt(rect.height, 1, kMaxArtifactDimension, true, height))
        return {};

    return QRect(QPoint(x, y), QSize(width, height));
}

bool protocolPoint(const hyprcapture::Point& input, QPoint& point) {
    int x = 0;
    int y = 0;
    if (!boundedDoubleToInt(input.x, -kMaxLogicalCoordinate, kMaxLogicalCoordinate, false, x) ||
        !boundedDoubleToInt(input.y, -kMaxLogicalCoordinate, kMaxLogicalCoordinate, false, y))
        return false;

    point = QPoint(x, y);
    return true;
}

QImage loadRawRgba(const QString& path, int width, int height, bool topDown, qint64& remainingSessionBytes) {
    QFile file(path);
    if (path.isEmpty() || width <= 0 || height <= 0 || width > kMaxArtifactDimension || height > kMaxArtifactDimension)
        return {};

    const auto pixelFormat = QImage::Format_RGBA8888;
    const qint64 expected = static_cast<qint64>(width) * static_cast<qint64>(height) * 4;
    const auto finish = [&](QImage image) {
        if (!topDown) image = image.flipped(Qt::Vertical);
        image.setColorSpace(QColorSpace::SRgb);
        return image;
    };
    if (expected <= 0 || expected > kMaxArtifactBytes || expected > remainingSessionBytes || !hyprcapture::ui::isPrivateRuntimeFile(path, expected) ||
        !file.open(QIODevice::ReadOnly))
        return {};

    if (file.size() != expected)
        return {};
    QImage image = hyprcapture::ui::mapRawRgba(file, width, height);
    if (!image.isNull()) {
        remainingSessionBytes -= expected;
        return finish(image);
    }
    // Mapping is an optimization, not a prerequisite (e.g. address-space
    // pressure). Retain the bounded owned-buffer path as a fallback.
    image = QImage(width, height, pixelFormat);
    if (image.isNull())
        return {};
    qint64 read = 0;
    while (read < expected) {
        const auto count = file.read(reinterpret_cast<char*>(image.bits()) + read, expected - read);
        if (count <= 0)
            return {};
        read += count;
    }
    if (!file.atEnd())
        return {};
    remainingSessionBytes -= expected;
    return finish(std::move(image));
}

int inverseRotationDegreesForMonitorTransform(int transform) {
    switch (transform) {
        case 1:
        case 5: return 90;
        case 2:
        case 6: return 180;
        case 3:
        case 7: return -90;
        default: return 0;
    }
}

QImage rotateMonitorArtifactToLogicalOrientation(const QImage& image, int transform) {
    if (transform == 0 || image.isNull())
        return image;

    QTransform imageTransform;
    imageTransform.rotate(inverseRotationDegreesForMonitorTransform(transform));
    auto logical = image.transformed(imageTransform, Qt::FastTransformation);
    if (transform >= 4 && transform <= 7)
        logical = logical.flipped(Qt::Horizontal);
    return logical.convertToFormat(image.format());
}

QImage normalizeMonitorArtifactImage(const QImage& image, int transform, const QRect& logicalGeometry) {
    Q_UNUSED(logicalGeometry)
    if (image.isNull() || transform == 0)
        return image;

    return rotateMonitorArtifactToLogicalOrientation(image, transform);
}

QRect logicalRectToImageRect(const QRect& logicalRect, const QRect& logicalGeometry, const QSize& imageSize) {
    const QRect clipped = logicalRect.intersected(logicalGeometry);
    if (!clipped.isValid() || !logicalGeometry.isValid() || imageSize.isEmpty())
        return {};

    const double scaleX = static_cast<double>(imageSize.width()) / std::max(1, logicalGeometry.width());
    const double scaleY = static_cast<double>(imageSize.height()) / std::max(1, logicalGeometry.height());
    const int x1 = static_cast<int>(std::floor((clipped.x() - logicalGeometry.x()) * scaleX));
    const int y1 = static_cast<int>(std::floor((clipped.y() - logicalGeometry.y()) * scaleY));
    const int x2 = static_cast<int>(std::ceil((clipped.x() + clipped.width() - logicalGeometry.x()) * scaleX));
    const int y2 = static_cast<int>(std::ceil((clipped.y() + clipped.height() - logicalGeometry.y()) * scaleY));
    return QRect(QPoint(x1, y1), QSize(std::max(1, x2 - x1), std::max(1, y2 - y1))).intersected(QRect(QPoint(0, 0), imageSize));
}

QRect logicalRectToOutputRect(const QRect& logicalRect, const QRect& outputLogicalGeometry, double scaleX, double scaleY) {
    if (!logicalRect.isValid() || !outputLogicalGeometry.isValid() || scaleX <= 0.0 || scaleY <= 0.0)
        return {};

    const int x1 = static_cast<int>(std::floor((logicalRect.x() - outputLogicalGeometry.x()) * scaleX));
    const int y1 = static_cast<int>(std::floor((logicalRect.y() - outputLogicalGeometry.y()) * scaleY));
    const int x2 = static_cast<int>(std::ceil((logicalRect.x() + logicalRect.width() - outputLogicalGeometry.x()) * scaleX));
    const int y2 = static_cast<int>(std::ceil((logicalRect.y() + logicalRect.height() - outputLogicalGeometry.y()) * scaleY));
    return QRect(QPoint(x1, y1), QSize(std::max(1, x2 - x1), std::max(1, y2 - y1)));
}

} // namespace

CaptureOverlay::CaptureOverlay(hyprcapture::CaptureDefaults defaults, bool quick, QString sessionJson, QWidget* parent)
    : QMainWindow(parent), m_defaults(std::move(defaults)), m_mode(m_defaults.mode), m_quick(quick) {
    QElapsedTimer constructorTimer;
    constructorTimer.start();
    QElapsedTimer parseTimer;
    parseTimer.start();
    const std::string requestedLanguage = m_defaults.language;
    parseSessionJson(sessionJson);
    if (!requestedLanguage.empty() && requestedLanguage != "auto" && requestedLanguage != "system")
        m_defaults.language = requestedLanguage;
    hyprcapture::ui::installUiTranslations(qString(m_defaults.language));
    if (!m_quick && hyprcapture::ui::restoreSettings(m_defaults)) {
        m_mode = m_defaults.mode;
    }
    m_confirmBeforeCapture = m_defaults.confirmBeforeCapture && !m_defaults.inPlaceEditToolbar && !m_quick;
    traceTiming(QStringLiteral("parse_session"), parseTimer.elapsed());

    QElapsedTimer preCaptureTimer;
    preCaptureTimer.start();
    captureScreensBeforeOverlay();
    traceTiming(QStringLiteral("prepare_desktop"), preCaptureTimer.elapsed());

    initializeOverlay(preferredOverlayLogicalGeometry());
    traceTiming(QStringLiteral("overlay_construct"), constructorTimer.elapsed());
    if (m_quick)
        QTimer::singleShot(0, this, &CaptureOverlay::finishCapture);
}

CaptureOverlay::CaptureOverlay(const CaptureOverlay& source, const QRect& overlayGeometry, bool active, QWidget* parent)
    : QMainWindow(parent),
      m_defaults(source.m_defaults),
      m_mode(source.m_mode),
      m_quick(source.m_quick),
      m_recordError(source.m_recordError),
      m_sessionDecoded(source.m_sessionDecoded),
      m_regionCaptureAvailable(source.m_regionCaptureAvailable),
      m_confirmBeforeCapture(source.m_confirmBeforeCapture),
      m_overlayActive(active),
      m_cursorLogicalPosition(source.m_cursorLogicalPosition),
      m_hasCursorLogicalPosition(source.m_hasCursorLogicalPosition),
      m_desktopImage(source.m_desktopImage),
      m_desktopGeometry(source.m_desktopGeometry),
      m_sessionMonitorCount(source.m_sessionMonitorCount),
      m_monitorArtifacts(source.m_monitorArtifacts) {
    initializeOverlay(overlayGeometry);
}

void CaptureOverlay::initializeOverlay(const QRect& overlayGeometry) {
    setWindowFlags(Qt::FramelessWindowHint | Qt::Tool);
    setAttribute(Qt::WA_TranslucentBackground);
    setMouseTracking(true);
    setCursor(Qt::CrossCursor);

    m_overlayLogicalGeometry = overlayGeometry.isValid() ? overlayGeometry : QRect(0, 0, 1280, 720);
    setGeometry(m_overlayLogicalGeometry);

    QElapsedTimer toolbarTimer;
    toolbarTimer.start();
    buildToolbar();
    new HoverTip(this);
    connect(this, &CaptureOverlay::finishingStarted, this, &CaptureOverlay::saveRememberedSettings);
    traceTiming(QStringLiteral("build_toolbar"), toolbarTimer.elapsed());

    winId();
    QScreen* targetScreen = screenForOverlayGeometry(m_overlayLogicalGeometry);
    if (targetScreen && windowHandle())
        windowHandle()->setScreen(targetScreen);
    if (auto* layerWindow = LayerShellQt::Window::get(windowHandle())) {
        layerWindow->setScope("niricapture-ui");
        layerWindow->setLayer(LayerShellQt::Window::LayerOverlay);
        if (targetScreen)
            layerWindow->setScreen(targetScreen);
        layerWindow->setAnchors(LayerShellQt::Window::Anchors{LayerShellQt::Window::AnchorTop} | LayerShellQt::Window::AnchorBottom |
                                LayerShellQt::Window::AnchorLeft | LayerShellQt::Window::AnchorRight);
        layerWindow->setExclusiveZone(-1);
        layerWindow->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityExclusive);
        layerWindow->setActivateOnShow(true);
        layerWindow->setDesiredSize(QSize(0, 0));
    }
    if (m_toolbar)
        m_toolbar->setVisible(m_overlayActive);
}

void CaptureOverlay::saveRememberedSettings() {
    if (!m_defaults.rememberSettings || m_quick)
        return;
    auto snapshot = m_defaults;
    snapshot.mode = m_mode;
    snapshot.fullscreenScope = currentFullscreenScope();
    if (!hyprcapture::ui::saveSettings(snapshot))
        qWarning("NiriCapture: could not save remembered settings");
}

CaptureOverlay::~CaptureOverlay() {
    if (m_saveWorker) m_saveWorker->wait();
    // QProcess destruction may emit finished after the toolbar children are gone.
    for (auto* process : findChildren<QProcess*>())
        process->disconnect(this);
}

QScreen* CaptureOverlay::overlayScreen() const {
    return screenForOverlayGeometry(m_overlayLogicalGeometry);
}

hyprcapture::OverlayScope CaptureOverlay::overlayScope() const {
    return m_defaults.overlayScope;
}

bool CaptureOverlay::isOverlayActive() const {
    return m_overlayActive;
}

void CaptureOverlay::setOverlayActive(bool active) {
    if (m_overlayActive == active)
        return;

    m_overlayActive = active;
    if (!active) {
        clearPendingConfirm();
        m_dragStart = {};
        m_dragEnd = {};
    }
    if (m_toolbar)
        m_toolbar->setVisible(active);
    if (m_editor)
        m_editor->setVisible(active && m_editing);
    if (active) {
        setCursor(Qt::CrossCursor);
        raise();
        activateWindow();
        refreshInitialCursorPosition();
    }
    update();
}

void CaptureOverlay::adoptInteractionState(const CaptureOverlay& source) {
    if (&source == this)
        return;

    m_mode = source.m_mode;
    m_recordError = source.m_recordError;
    clearPendingConfirm();
    updateToolbarControlsForMode();
    updateStatus();
}

bool CaptureOverlay::requestActivation() {
    if (!m_overlayActive)
        emit activationRequested();
    return m_overlayActive;
}

void CaptureOverlay::parseSessionJson(const QString& json) {
    const QByteArray encoded = json.toUtf8();
    const auto       decoded = hyprcapture::decodeSessionJson(std::string(encoded.constData(), static_cast<std::size_t>(encoded.size())));
    if (!decoded)
        return;

    m_sessionDecoded = true;
    m_regionCaptureAvailable = decoded->regionCaptureAvailable;
    m_defaults = decoded->defaults;
    m_mode = m_defaults.mode;
    if (decoded->cursorPosition) {
        QPoint cursorPosition;
        if (protocolPoint(*decoded->cursorPosition, cursorPosition)) {
            m_cursorLogicalPosition = cursorPosition;
            m_hasCursorLogicalPosition = true;
        }
    }

    m_sessionMonitorCount = std::min(static_cast<int>(decoded->monitors.size()), kMaxSessionMonitors);
    QStringList artifactFiles;
    qint64 remainingArtifactBytes = kMaxSessionArtifactBytes;

    for (std::size_t i = 0; i < decoded->monitors.size() && i < kMaxSessionMonitors; ++i) {
        const auto& info = decoded->monitors[i];
        MonitorArtifact artifact;
        artifact.name = qString(info.name);
        artifact.logicalGeometry = protocolRect(info.logicalGeometry);
        artifact.transform = info.transform;
        artifact.focused = info.focused;
        const QString artifactPath = qString(info.artifactPath);
        const QString cursorArtifactPath = qString(info.cursorArtifactPath);
        artifact.image = loadRawRgba(artifactPath, info.artifactWidth, info.artifactHeight, info.artifactTopDown, remainingArtifactBytes);
        artifact.image = normalizeMonitorArtifactImage(artifact.image, artifact.transform, artifact.logicalGeometry);
        artifact.previewCornerRadii =
            hyprcapture::ui::detectScreenCornerRadii(artifact.image, artifact.logicalGeometry.size());
        artifact.cursorImage =
            loadRawRgba(cursorArtifactPath,
                        info.cursorArtifactWidth,
                        info.cursorArtifactHeight,
                        info.cursorArtifactTopDown,
                        remainingArtifactBytes);
        artifact.cursorImage = normalizeMonitorArtifactImage(artifact.cursorImage, artifact.transform, artifact.logicalGeometry);
        artifactFiles.push_back(artifactPath);
        artifactFiles.push_back(cursorArtifactPath);
        if (!artifact.logicalGeometry.isValid())
            continue;
        m_desktopGeometry = m_desktopGeometry.united(artifact.logicalGeometry);
        if (!artifact.image.isNull())
            m_monitorArtifacts.push_back(std::move(artifact));
    }

    cleanupArtifactFiles(artifactFiles);
}

void CaptureOverlay::captureScreensBeforeOverlay() {
    if (!m_desktopGeometry.isValid())
        for (const auto* screen : QGuiApplication::screens())
            m_desktopGeometry = m_desktopGeometry.united(screen->geometry());

    if (!m_desktopGeometry.isValid())
        return;

    // paintDesktop() draws these artifacts directly. Compose a full desktop
    // only if a later export needs its background/fallback pixels.
    if (!m_monitorArtifacts.empty())
        return;

    const QString grimProgram = hyprcapture::ui::trustedSystemProgram(QStringLiteral("grim"));
    QProcess      grim;
    const auto terminateGrim = [&] {
        if (grim.state() == QProcess::NotRunning) return;
        grim.kill();
        grim.waitForFinished(100);
    };
    const auto cleanupGrim = qScopeGuard(terminateGrim);
    if (!grimProgram.isEmpty()) {
        grim.setProcessEnvironment(hyprcapture::ui::trustedProcessEnvironment());
        grim.start(grimProgram, {"-t", "png", "-"});
    }
    bool finished = false;
    if (!grimProgram.isEmpty()) {
        QDeadlineTimer deadline(1500);
        // The helper is still constructing the overlay. Poll briefly
        // without pumping unrelated widget events.
        while (!deadline.hasExpired() && grim.state() != QProcess::NotRunning) {
            finished = grim.waitForFinished(std::min<qint64>(20, deadline.remainingTime()));
        }
    }
    if (finished && grim.exitStatus() == QProcess::NormalExit && grim.exitCode() == 0) {
        QImage grimImage;
        if (grimImage.loadFromData(grim.readAllStandardOutput(), "PNG") && !grimImage.isNull()) {
            const QImage converted = grimImage.convertToFormat(QImage::Format_RGBA8888);
            if (imageSizeWithinBounds(converted.size())) {
                m_desktopImage = converted;
                return;
            }
        }
    }
    terminateGrim();

    const double scale = maxScreenDevicePixelRatio();
    const QSize imageSize = boundedScaledSize(m_desktopGeometry.width(), m_desktopGeometry.height(), scale, scale);
    m_desktopImage = boundedImage(imageSize, QImage::Format_RGBA8888);
    if (m_desktopImage.isNull())
        return;
    m_desktopImage.fill(QColor(30, 34, 38));

    QPainter painter(&m_desktopImage);
    const auto screens = QGuiApplication::screens();
    for (auto* screen : screens) {
        const QPixmap pixmap = screen->grabWindow(0);
        if (pixmap.isNull())
            continue;
        const QRect target = logicalRectToOutputRect(screen->geometry(), m_desktopGeometry, scale, scale).intersected(m_desktopImage.rect());
        if (target.isValid())
            painter.drawPixmap(target, pixmap);
    }
}

void CaptureOverlay::ensureDesktopImage() {
    if (!m_desktopImage.isNull() || !m_desktopGeometry.isValid())
        return;

    if (!m_monitorArtifacts.empty()) {
        double scaleX = 1.0;
        double scaleY = 1.0;
        for (const auto& artifact : m_monitorArtifacts) {
            if (!artifact.image.isNull() && artifact.logicalGeometry.isValid()) {
                scaleX = std::max(scaleX, static_cast<double>(artifact.image.width()) / std::max(1, artifact.logicalGeometry.width()));
                scaleY = std::max(scaleY, static_cast<double>(artifact.image.height()) / std::max(1, artifact.logicalGeometry.height()));
            }
        }

        const QSize imageSize = boundedScaledSize(m_desktopGeometry.width(), m_desktopGeometry.height(), scaleX, scaleY);
        m_desktopImage = boundedImage(imageSize, QImage::Format_RGBA8888);
        if (m_desktopImage.isNull())
            return;
        m_desktopImage.fill(QColor(30, 34, 38));

        QPainter painter(&m_desktopImage);
        for (const auto& artifact : m_monitorArtifacts) {
            const QRect target = logicalRectToOutputRect(artifact.logicalGeometry, m_desktopGeometry, scaleX, scaleY).intersected(m_desktopImage.rect());
            if (target.isValid())
                painter.drawImage(target, artifact.image);
        }
    }
}

QRect CaptureOverlay::preferredOverlayLogicalGeometry() const {
    if (m_hasCursorLogicalPosition) {
        for (const auto& artifact : m_monitorArtifacts) {
            if (artifact.logicalGeometry.contains(m_cursorLogicalPosition))
                return artifact.logicalGeometry;
        }

        if (QScreen* screen = QGuiApplication::screenAt(m_cursorLogicalPosition))
            return screen->geometry();
    }

    for (const auto& artifact : m_monitorArtifacts) {
        if (artifact.focused && artifact.logicalGeometry.isValid())
            return artifact.logicalGeometry;
    }

    if (QScreen* screen = QGuiApplication::screenAt(QCursor::pos()))
        return screen->geometry();
    if (QScreen* screen = QGuiApplication::primaryScreen())
        return screen->geometry();
    return m_desktopGeometry.isValid() ? m_desktopGeometry : QRect(0, 0, 1280, 720);
}

QScreen* CaptureOverlay::screenForOverlayGeometry(const QRect& logicalGeometry) const {
    QScreen* bestScreen = nullptr;
    int      bestArea = 0;
    for (QScreen* screen : QGuiApplication::screens()) {
        if (!screen)
            continue;
        const QRect intersection = logicalGeometry.intersected(screen->geometry());
        const int area = intersection.isValid() ? intersection.width() * intersection.height() : 0;
        if (area > bestArea) {
            bestScreen = screen;
            bestArea = area;
        }
    }

    if (bestScreen)
        return bestScreen;
    if (m_hasCursorLogicalPosition)
        bestScreen = QGuiApplication::screenAt(m_cursorLogicalPosition);
    if (!bestScreen)
        bestScreen = QGuiApplication::screenAt(QCursor::pos());
    return bestScreen ? bestScreen : QGuiApplication::primaryScreen();
}

void CaptureOverlay::buildToolbar() {
    m_toolbar = new QWidget(this);
    m_toolbar->setObjectName("toolbar");
    m_toolbar->setAttribute(Qt::WA_StyledBackground);
    m_toolbar->setStyleSheet(toolbarStyleSheet(QApplication::palette()));
    m_toolbarOpacity = new QGraphicsOpacityEffect(m_toolbar);
    m_toolbarOpacity->setOpacity(m_overlayOpacity);
    m_toolbar->setGraphicsEffect(m_toolbarOpacity);

    auto* rootLayout = new QVBoxLayout(m_toolbar);
    rootLayout->setContentsMargins(10, 7, 10, 7);
    rootLayout->setSpacing(5);
    // relayoutToolbar() owns the screen-width clamp; asynchronous label changes
    // must not reset the toolbar to its unconstrained size hint.
    rootLayout->setSizeConstraint(QLayout::SetNoConstraint);

    auto* layout = new QHBoxLayout();
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    rootLayout->addLayout(layout);

    auto* group = new QButtonGroup(this);
    const auto addMode = [&](const QString& tooltip, hyprcapture::CaptureMode mode, const QIcon& icon) {
        auto* button = new QPushButton(m_toolbar);
        button->setObjectName("captureModeButton");
        button->setProperty("captureMode", qString(hyprcapture::toString(mode)));
        button->setFlat(true);
        button->setFocusPolicy(Qt::NoFocus);
        button->setIcon(icon);
        button->setIconSize(QSize(kModeIconSize, kModeIconSize));
        button->setFixedSize(36, 32);
        button->setToolTip(hyprcapture::ui::uiText(tooltip));
        button->setAccessibleName(hyprcapture::ui::uiText(tooltip));
        button->setCheckable(true);
        button->setChecked(mode == m_mode);
        group->addButton(button);
        layout->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, mode] {
            if (m_editing && m_mode == mode)
                return;
            const bool wasEditing = m_editing;
            const bool wasActiveMode = m_mode == mode;
            setMode(mode);
            if (mode == hyprcapture::CaptureMode::Fullscreen && (wasActiveMode || wasEditing)) {
                if (confirmBeforeCaptureEnabled())
                    beginPendingConfirm(hyprcapture::CaptureMode::Fullscreen);
                else
                    finishCapture();
            }
        });
    };
    addMode("Fullscreen", hyprcapture::CaptureMode::Fullscreen, toolbarIcon("screenshot_monitor"));
    addMode("Region", hyprcapture::CaptureMode::Region, toolbarIcon("select_all"));

    auto* cancel = new QPushButton(m_toolbar);
    cancel->setObjectName("captureCancel");
    cancel->setFlat(true);
    cancel->setFocusPolicy(Qt::NoFocus);
    cancel->setIcon(toolbarIcon("close"));
    cancel->setIconSize(QSize(kCancelIconSize, kCancelIconSize));
    cancel->setFixedSize(36, 32);
    cancel->setToolTip(hyprcapture::ui::uiText("Cancel"));
    cancel->setAccessibleName(hyprcapture::ui::uiText("Cancel"));
    layout->addWidget(cancel);
    connect(cancel, &QPushButton::clicked, this, &CaptureOverlay::cancelCapture);

    m_confirmButton = new QPushButton(m_toolbar);
    m_confirmButton->setFlat(true);
    m_confirmButton->setFocusPolicy(Qt::NoFocus);
    m_confirmButton->setIcon(toolbarIcon("check"));
    m_confirmButton->setIconSize(QSize(kConfirmIconSize, kConfirmIconSize));
    m_confirmButton->setFixedSize(36, 32);
    m_confirmButton->setToolTip(hyprcapture::ui::uiText("Capture"));
    m_confirmButton->setAccessibleName(hyprcapture::ui::uiText("Capture"));
    layout->addWidget(m_confirmButton);
    connect(m_confirmButton, &QPushButton::clicked, this, &CaptureOverlay::confirmPendingCapture);

    m_status = new QLabel(m_toolbar);
    m_status->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    layout->addWidget(m_status);

    updateToolbarControlsForMode();
    updateStatus();
    relayoutToolbar();
}

double CaptureOverlay::overlayOpacity() const {
    return m_overlayOpacity;
}

void CaptureOverlay::setOverlayOpacity(double opacity) {
    m_overlayOpacity = std::clamp(opacity, 0.0, 1.0);
    if (m_toolbarOpacity)
        m_toolbarOpacity->setOpacity(m_overlayOpacity);
    update();
}

void CaptureOverlay::runOverlayFade(double start, double end, std::function<void()> finished) {
    if (m_fadeAnimation) {
        m_fadeAnimation->stop();
        m_fadeAnimation->deleteLater();
        m_fadeAnimation = nullptr;
    }

    setOverlayOpacity(start);

    auto* animation = new QPropertyAnimation(this, "overlayOpacity", this);
    m_fadeAnimation = animation;
    animation->setDuration(kOverlayFadeDurationMs);
    animation->setStartValue(start);
    animation->setEndValue(end);
    animation->setEasingCurve(QEasingCurve::InOutCubic);
    connect(animation, &QPropertyAnimation::finished, this, [this, animation, finished = std::move(finished)]() mutable {
        if (m_fadeAnimation == animation)
            m_fadeAnimation = nullptr;
        animation->deleteLater();
        if (finished)
            finished();
    });
    animation->start();
}

void CaptureOverlay::fadeOutThen(std::function<void()> finished) {
    if (m_fadeOutStarted)
        return;
    m_fadeOutStarted = true;


    runOverlayFade(m_overlayOpacity, 0.0, [this, finished = std::move(finished)]() mutable {
        hide();
        if (finished)
            finished();
    });
}

void CaptureOverlay::enterEvent(QEnterEvent* event) {
    requestActivation();
    rememberGuidePoint(event->position());
    updateSelectionPaint();
    QMainWindow::enterEvent(event);
}

void CaptureOverlay::leaveEvent(QEvent* event) {
    if (m_guidePoint) {
        m_guidePoint.reset();
        updateSelectionPaint();
    }
    QMainWindow::leaveEvent(event);
}

bool CaptureOverlay::event(QEvent* event) {
    const bool update = event->type() == QEvent::UpdateRequest;
    std::optional<ScopedUiTiming> updateTiming;
    if (m_firstUpdatePending && update) {
        m_firstUpdatePending = false;
        updateTiming.emplace(QStringLiteral("overlay.first_update.%1.%2").arg(x()).arg(y()));
    }
    return QMainWindow::event(event);
}

void CaptureOverlay::showEvent(QShowEvent* event) {
    traceTiming(QStringLiteral("overlay.show.%1.%2").arg(x()).arg(y()));
    QMainWindow::showEvent(event);
    // A compositor session already initialized hit testing/status from its
    // frozen cursor position. Do not schedule another full-screen repaint
    // immediately after the first frame just to apply the same position.
    if (!m_hasCursorLogicalPosition)
        QTimer::singleShot(0, this, &CaptureOverlay::refreshInitialCursorPosition);
}

bool CaptureOverlay::confirmBeforeCaptureEnabled() const {
    return m_confirmBeforeCapture;
}

bool CaptureOverlay::pendingConfirmActive() const {
    return m_pendingConfirm;
}

bool CaptureOverlay::regionSelectionValid(const QRect& selection) const {
    const QRect clipped = selection.normalized().intersected(regionCaptureBounds());
    return clipped.width() > 4 && clipped.height() > 4;
}

void CaptureOverlay::setSelectionRect(const QRect& rect) {
    const QRect clipped = rect.normalized().intersected(regionCaptureBounds());
    m_dragStart = clipped.topLeft();
    m_dragEnd = clipped.bottomRight();
}

void CaptureOverlay::updateConfirmButtonVisibility() {
    if (!m_confirmButton)
        return;

    // The editor provides its own confirm/cancel actions; the pill's Capture
    // is dead while editing, so hide it exactly like the pill's Cancel.
    if (m_editing) {
        m_confirmButton->hide();
        m_confirmButton->setFixedSize(0, 0);
        m_confirmButton->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
        return;
    }

    m_confirmButton->setVisible(true);
    m_confirmButton->setFixedSize(36, 32);
    m_confirmButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void CaptureOverlay::beginPendingConfirm(hyprcapture::CaptureMode mode) {
    m_mode = mode;
    m_pendingConfirm = true;
    m_confirmDragMode = ConfirmDragMode::None;
    m_dragging = false;
    updateToolbarControlsForMode();
    updateStatus();
    update();
}

void CaptureOverlay::clearPendingConfirm() {
    m_pendingConfirm = false;
    m_confirmDragMode = ConfirmDragMode::None;
    m_dragging = false;
    setCursor(Qt::CrossCursor);
    updateConfirmButtonVisibility();
}

void CaptureOverlay::confirmPendingCapture() {
    if (!pendingConfirmActive()) {
        // Idle toolbar: Capture acts immediately on a valid fullscreen or
        // region target instead of waiting for a pending confirmation.
        if (m_mode == hyprcapture::CaptureMode::Fullscreen)
            finishCapture();
        else if (m_mode == hyprcapture::CaptureMode::Region && regionSelectionValid(normalizedSelection()))
            finishCapture();
        return;
    }

    if (m_mode == hyprcapture::CaptureMode::Region && !regionSelectionValid(normalizedSelection()))
        return;

    m_pendingConfirm = false;
    m_confirmDragMode = ConfirmDragMode::None;
    updateConfirmButtonVisibility();
    finishCapture();
}

CaptureOverlay::ConfirmDragMode CaptureOverlay::confirmRegionDragModeAt(const QPoint& point) const {
    const QRect selection = normalizedSelection().intersected(regionCaptureBounds());
    if (!regionSelectionValid(selection))
        return ConfirmDragMode::NewSelection;

    const int hit = kSelectionHandleHitRadius;
    const bool nearLeft = std::abs(point.x() - selection.left()) <= hit && point.y() >= selection.top() - hit && point.y() <= selection.bottom() + hit;
    const bool nearRight = std::abs(point.x() - selection.right()) <= hit && point.y() >= selection.top() - hit && point.y() <= selection.bottom() + hit;
    const bool nearTop = std::abs(point.y() - selection.top()) <= hit && point.x() >= selection.left() - hit && point.x() <= selection.right() + hit;
    const bool nearBottom = std::abs(point.y() - selection.bottom()) <= hit && point.x() >= selection.left() - hit && point.x() <= selection.right() + hit;

    if (nearLeft && nearTop)
        return ConfirmDragMode::ResizeTopLeft;
    if (nearRight && nearTop)
        return ConfirmDragMode::ResizeTopRight;
    if (nearRight && nearBottom)
        return ConfirmDragMode::ResizeBottomRight;
    if (nearLeft && nearBottom)
        return ConfirmDragMode::ResizeBottomLeft;
    if (nearLeft)
        return ConfirmDragMode::ResizeLeft;
    if (nearTop)
        return ConfirmDragMode::ResizeTop;
    if (nearRight)
        return ConfirmDragMode::ResizeRight;
    if (nearBottom)
        return ConfirmDragMode::ResizeBottom;
    if (selection.contains(point))
        return ConfirmDragMode::MoveSelection;
    return ConfirmDragMode::NewSelection;
}

Qt::CursorShape CaptureOverlay::cursorForConfirmDragMode(ConfirmDragMode mode) const {
    switch (mode) {
        case ConfirmDragMode::MoveSelection: return Qt::SizeAllCursor;
        case ConfirmDragMode::ResizeLeft:
        case ConfirmDragMode::ResizeRight: return Qt::SizeHorCursor;
        case ConfirmDragMode::ResizeTop:
        case ConfirmDragMode::ResizeBottom: return Qt::SizeVerCursor;
        case ConfirmDragMode::ResizeTopLeft:
        case ConfirmDragMode::ResizeBottomRight: return Qt::SizeFDiagCursor;
        case ConfirmDragMode::ResizeTopRight:
        case ConfirmDragMode::ResizeBottomLeft: return Qt::SizeBDiagCursor;
        case ConfirmDragMode::NewSelection:
        case ConfirmDragMode::None: return Qt::CrossCursor;
    }
    return Qt::CrossCursor;
}

void CaptureOverlay::updateConfirmCursor(const QPoint& point) {
    if (!pendingConfirmActive() || m_mode != hyprcapture::CaptureMode::Region) {
        setCursor(Qt::CrossCursor);
        return;
    }

    const ConfirmDragMode mode = m_dragging ? m_confirmDragMode : confirmRegionDragModeAt(point);
    setCursor(cursorForConfirmDragMode(mode));
}

QRect CaptureOverlay::regionSelectionForDrag(const QPoint& point) const {
    const QRect bounds = regionCaptureBounds();
    const QPoint clamped = clampedToRect(point, bounds);
    QRect selection = m_confirmDragStartSelection;

    if (m_confirmDragMode == ConfirmDragMode::NewSelection)
        return QRect(m_confirmDragStart, clamped).normalized().intersected(bounds);

    if (m_confirmDragMode == ConfirmDragMode::MoveSelection) {
        QRect moved = selection.translated(clamped - m_confirmDragStart);
        if (moved.left() < bounds.left())
            moved.moveLeft(bounds.left());
        if (moved.top() < bounds.top())
            moved.moveTop(bounds.top());
        if (moved.right() > bounds.right())
            moved.moveRight(bounds.right());
        if (moved.bottom() > bounds.bottom())
            moved.moveBottom(bounds.bottom());
        return moved.intersected(bounds);
    }

    int left = selection.left();
    int top = selection.top();
    int right = selection.right();
    int bottom = selection.bottom();
    switch (m_confirmDragMode) {
        case ConfirmDragMode::ResizeLeft:
        case ConfirmDragMode::ResizeTopLeft:
        case ConfirmDragMode::ResizeBottomLeft: left = clamped.x(); break;
        default: break;
    }
    switch (m_confirmDragMode) {
        case ConfirmDragMode::ResizeTop:
        case ConfirmDragMode::ResizeTopLeft:
        case ConfirmDragMode::ResizeTopRight: top = clamped.y(); break;
        default: break;
    }
    switch (m_confirmDragMode) {
        case ConfirmDragMode::ResizeRight:
        case ConfirmDragMode::ResizeTopRight:
        case ConfirmDragMode::ResizeBottomRight: right = clamped.x(); break;
        default: break;
    }
    switch (m_confirmDragMode) {
        case ConfirmDragMode::ResizeBottom:
        case ConfirmDragMode::ResizeBottomRight:
        case ConfirmDragMode::ResizeBottomLeft: bottom = clamped.y(); break;
        default: break;
    }

    return QRect(QPoint(left, top), QPoint(right, bottom)).normalized().intersected(bounds);
}

void CaptureOverlay::setMode(hyprcapture::CaptureMode mode) {
    if (m_editing)
        leaveInPlaceEdit();

    clearPendingConfirm();
    m_mode = mode;
    updateToolbarControlsForMode();
    updateStatus();
    update();
}

void CaptureOverlay::updateToolbarControlsForMode() {
    if (auto* cancel = m_toolbar->findChild<QPushButton*>("captureCancel"))
        cancel->setVisible(!m_editing);
    for (auto* button : m_toolbar->findChildren<QPushButton*>("captureModeButton")) {
        const auto mode = hyprcapture::parseCaptureMode(button->property("captureMode").toString().toStdString());
        button->setVisible(true);
        button->setFixedSize(QSize(36, 32));
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        button->setChecked(mode == m_mode);
    }

    updateConfirmButtonVisibility();
    relayoutToolbar();
}

int CaptureOverlay::monitorCount() const {
    return std::max(m_sessionMonitorCount, static_cast<int>(QGuiApplication::screens().size()));
}

bool CaptureOverlay::hasMultipleMonitors() const {
    return monitorCount() > 1;
}

hyprcapture::FullscreenScope CaptureOverlay::currentFullscreenScope() const {
    if (!hasMultipleMonitors())
        return hyprcapture::FullscreenScope::All;
    return m_defaults.fullscreenScope;
}

void CaptureOverlay::paintDesktop(QPainter& painter, const QRect& target) const {
    if (!target.isValid())
        return;

    if (!m_monitorArtifacts.empty()) {
        painter.save();
        painter.fillRect(target, QColor(30, 34, 38));

        const QRect globalTarget = localToDesktopLogicalRect(target);
        for (const auto& artifact : m_monitorArtifacts) {
            if (artifact.image.isNull() || !artifact.logicalGeometry.isValid())
                continue;

            if (!globalTarget.intersects(artifact.logicalGeometry))
                continue;

            const QRect destination = globalToLocalRect(artifact.logicalGeometry);
            hyprcapture::ui::paintClippedImage(painter, target, destination, artifact.image);
        }
        painter.restore();
        return;
    }

    if (m_desktopImage.isNull()) {
        painter.fillRect(target, QColor(30, 34, 38));
        return;
    }

    const QRect destination = globalToLocalRect(m_desktopGeometry);
    if (destination.isValid())
        hyprcapture::ui::paintClippedImage(painter, target, destination, m_desktopImage);
    else
        painter.fillRect(target, QColor(30, 34, 38));
}

void CaptureOverlay::paintCursorSnapshot(QPainter& painter, const QRect& outputRect, const QRect& globalRect,
                                         const std::vector<MonitorArtifact>& monitors, bool includeCursor) {
    if (!includeCursor || !outputRect.isValid() || !globalRect.isValid())
        return;

    for (const auto& artifact : monitors) {
        if (artifact.cursorImage.isNull() || !artifact.logicalGeometry.isValid())
            continue;

        const QRect logicalPart = globalRect.intersected(artifact.logicalGeometry);
        const QRect source =
            hyprcapture::ui::mapLogicalRectToPixels(logicalPart, artifact.logicalGeometry, artifact.cursorImage.rect());
        const QRect target = hyprcapture::ui::mapLogicalRectToPixels(logicalPart, globalRect, outputRect);
        if (!source.isValid() || !target.isValid())
            continue;
        hyprcapture::ui::paintImageLayer(painter, target, artifact.cursorImage, source);
    }
}

bool CaptureOverlay::eventFilter(QObject* watched, QEvent* event) {
    if (m_firstEditorPaintPending && event->type() == QEvent::Paint && watched->objectName() == "annotationCanvas") {
        m_firstEditorPaintPending = false;
        traceTiming(QStringLiteral("overlay.editor_first_paint_begin native=%1")
                    .arg(m_editor && m_editor->externalImagePresentation()));
    }
    return QMainWindow::eventFilter(watched, event);
}

void CaptureOverlay::paintEvent(QPaintEvent*) {
    std::optional<ScopedUiTiming> paintTiming;
    if (std::exchange(m_firstPaintPending, false) && hyprcapture::ui::timingEnabled())
        paintTiming.emplace(QStringLiteral("overlay.first_paint.%1.%2").arg(x()).arg(y()));
    std::optional<ScopedUiTiming> visiblePaintTiming;
    if (m_overlayActive && m_overlayOpacity > 0.0 && std::exchange(m_firstVisiblePaintPending, false) && hyprcapture::ui::timingEnabled())
        visiblePaintTiming.emplace(QStringLiteral("overlay.first_visible_paint.%1.%2").arg(x()).arg(y()));
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
    if (!m_overlayActive)
        return;
    m_paintedSelectionBounds = selectionPaintBounds();
    m_paintedGuideRegion = selectionGuidePaintRegion();
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.setOpacity(m_overlayOpacity);

    paintDesktop(painter, rect());
    painter.save();
    QPainterPath dim;
    dim.addRect(rect());
    QPainterPath undimmed;
    std::vector<QRect> fullscreenPreview;
    if (m_mode == hyprcapture::CaptureMode::Fullscreen) {
        if (perMonitorScreenshot() && m_defaults.save) {
            for (const auto& artifact : m_monitorArtifacts)
                fullscreenPreview.push_back(globalToLocalRect(artifact.logicalGeometry));
            if (fullscreenPreview.empty())
                for (const auto* screen : QGuiApplication::screens())
                    fullscreenPreview.push_back(globalToLocalRect(screen->geometry()));
        } else {
            fullscreenPreview.push_back(fullscreenCaptureRect());
        }
    }
    // The mask follows the selection.
    if (m_editing && m_editor) {
        undimmed.addRect(m_editor->canvasGeometry());
    }
    else if (m_mode == hyprcapture::CaptureMode::Fullscreen) {
        undimmed.setFillRule(Qt::WindingFill);
        for (const auto& preview : fullscreenPreview) undimmed.addRect(preview);
    }
    else if (m_mode==hyprcapture::CaptureMode::Region && normalizedSelection().width()>4 && normalizedSelection().height()>4)
        undimmed.addRect(normalizedSelection().intersected(regionCaptureBounds()));
    painter.setClipPath(dim.subtracted(undimmed));
    painter.fillRect(rect(), QColor(0, 0, 0, 80));
    painter.restore();
    if (m_editing)
        return;

    const QRect sel = normalizedSelection().intersected(regionCaptureBounds());
    const bool selectionLargeEnough = sel.width() > 4 && sel.height() > 4;
    const bool selectionVisible = selectionLargeEnough || m_dragging;
    const auto drawFullscreenPreview = [this, &painter](const QRect& cap) {
        if (!cap.isValid())
            return;
        constexpr qreal penWidth = 2.0;
        constexpr qreal inset = penWidth / 2.0;
        auto            radii = fullscreenPreviewCornerRadii(cap);
        radii.topLeft = std::max(0.0, radii.topLeft - inset);
        radii.topRight = std::max(0.0, radii.topRight - inset);
        radii.bottomRight = std::max(0.0, radii.bottomRight - inset);
        radii.bottomLeft = std::max(0.0, radii.bottomLeft - inset);
        painter.setPen(QPen(QColor(255, 255, 255, 230), penWidth));
        painter.setBrush(Qt::NoBrush);
        const QRectF frame = QRectF(cap).adjusted(inset, inset, -inset, -inset);
        painter.drawPath(hyprcapture::ui::screenPreviewPath(frame, radii));
    };
    if (m_mode == hyprcapture::CaptureMode::Region && selectionVisible) {
        paintDesktop(painter, sel);
        painter.setPen(QPen(QColor(255, 255, 255, 230), 2));
        painter.drawRect(sel.adjusted(0, 0, -1, -1));
        if (pendingConfirmActive() && m_mode == hyprcapture::CaptureMode::Region && regionSelectionValid(sel)) {
            painter.setPen(QPen(QColor(30, 34, 38, 220), 1));
            painter.setBrush(QColor(255, 255, 255, 235));
            const int half = kSelectionHandlePaintSize / 2;
            const QPoint points[] = {sel.topLeft(), QPoint(sel.center().x(), sel.top()), sel.topRight(), QPoint(sel.right(), sel.center().y()),
                                     sel.bottomRight(), QPoint(sel.center().x(), sel.bottom()), sel.bottomLeft(), QPoint(sel.left(), sel.center().y())};
            for (const QPoint& point : points)
                painter.drawRect(QRect(point - QPoint(half, half), QSize(kSelectionHandlePaintSize, kSelectionHandlePaintSize)));
        }
    } else if (pendingConfirmActive() && m_mode == hyprcapture::CaptureMode::Fullscreen) {
        for (const auto& cap : fullscreenPreview) {
            if (!cap.isValid()) continue;
            paintDesktop(painter, cap);
            drawFullscreenPreview(cap);
        }
    }
    if (selectionGuidesVisible()) {
        const QPoint point = *m_guidePoint;
        const QRect  screen = localScreenRectAt(point).intersected(rect());
        if (screen.contains(point)) {
            // A dark halo under a light hairline keeps the guides visible on any content.
            const qreal x = point.x() + 0.5;
            const qreal y = point.y() + 0.5;
            const QLineF horizontal(screen.left(), y, screen.right() + 1, y);
            const QLineF vertical(x, screen.top(), x, screen.bottom() + 1);
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing, false);
            painter.setPen(QPen(QColor(0, 0, 0, 110), 3));
            painter.drawLine(horizontal);
            painter.drawLine(vertical);
            painter.setPen(QPen(QColor(255, 255, 255, 220), 1));
            painter.drawLine(horizontal);
            painter.drawLine(vertical);
            painter.restore();
        }
    }
}

void CaptureOverlay::mousePressEvent(QMouseEvent* event) {
    if (m_editing || m_finishing)
        return;
    if (!requestActivation())
        return;
    if (m_toolbar->geometry().contains(event->pos()))
        return;
    rememberCursorLocalPosition(event->position());
    if (event->button() != Qt::LeftButton)
        return;

    if (pendingConfirmActive()) {
        if (m_mode == hyprcapture::CaptureMode::Region) {
            m_confirmDragMode = confirmRegionDragModeAt(event->pos());
            setCursor(cursorForConfirmDragMode(m_confirmDragMode));
            m_confirmDragStart = clampedToRect(event->pos(), regionCaptureBounds());
            m_confirmDragStartSelection = normalizedSelection().intersected(regionCaptureBounds());
            m_dragging = true;
            if (m_confirmDragMode == ConfirmDragMode::NewSelection) {
                m_dragStart = m_confirmDragStart;
                m_dragEnd = m_confirmDragStart;
            }
            updateStatus();
            update();
            return;
        }
    }

    if (m_mode == hyprcapture::CaptureMode::Fullscreen) {
        if (confirmBeforeCaptureEnabled())
            beginPendingConfirm(hyprcapture::CaptureMode::Fullscreen);
        else
            finishCapture();
        return;
    }

    m_dragging = true;
    m_recordError.clear();
    m_dragStart = event->pos();
    m_dragEnd = clampedToRect(event->pos(), regionCaptureBounds());
    update();
}

void CaptureOverlay::mouseMoveEvent(QMouseEvent* event) {
    if (m_editing || m_finishing)
        return;
    if (!requestActivation())
        return;
    rememberCursorLocalPosition(event->position());
    if (pendingConfirmActive()) {
        if (m_mode == hyprcapture::CaptureMode::Region) {
            updateConfirmCursor(event->pos());
            if (m_dragging)
                setSelectionRect(regionSelectionForDrag(event->pos()));
            updateStatus();
            updateSelectionPaint();
            return;
        }
    }

    if (!m_dragging) {
        if (m_defaults.selectionGuides)
            updateSelectionPaint();
        return;
    }
    m_dragEnd = clampedToRect(event->pos(), regionCaptureBounds());
    updateSelectionPaint();
}

void CaptureOverlay::mouseReleaseEvent(QMouseEvent* event) {
    if (m_editing || m_finishing)
        return;
    if (!requestActivation())
        return;
    rememberCursorLocalPosition(event->position());
    if (event->button() != Qt::LeftButton)
        return;

    if (pendingConfirmActive()) {
        if (m_mode == hyprcapture::CaptureMode::Region && m_dragging) {
            m_dragging = false;
            setSelectionRect(regionSelectionForDrag(event->pos()));
            m_confirmDragMode = ConfirmDragMode::None;
            if (!regionSelectionValid(normalizedSelection()))
                m_pendingConfirm = false;
            updateConfirmCursor(event->pos());
            updateStatus();
            update();
        }
        return;
    }

    m_dragging = false;
    m_dragEnd = clampedToRect(event->pos(), regionCaptureBounds());
    if (m_mode == hyprcapture::CaptureMode::Region) {
        if (!regionSelectionValid(normalizedSelection()))
            return;
        // In-place editing opens on release; plain region capture finishes
        // on release unless confirm-before-capture waits for Enter/Capture.
        if (m_defaults.inPlaceEditToolbar || m_quick || !confirmBeforeCaptureEnabled())
            finishCapture();
        else
            beginPendingConfirm(hyprcapture::CaptureMode::Region);
        return;
    }

    if (confirmBeforeCaptureEnabled())
        beginPendingConfirm(hyprcapture::CaptureMode::Fullscreen);
    else
        finishCapture();
}

void CaptureOverlay::wheelEvent(QWheelEvent* event) {
    if (!m_editing && !m_finishing)
        requestActivation();
    QMainWindow::wheelEvent(event);
}

void CaptureOverlay::keyPressEvent(QKeyEvent* event) {
    if (m_finishing)
        return;
    if (m_editing) {
        if (event->key() == Qt::Key_Escape)
            cancelCapture();
        else if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
            exportInPlaceImage();
        return;
    }
    if (event->key() == Qt::Key_Escape) {
        cancelCapture();
    } else if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        if (pendingConfirmActive()) {
            confirmPendingCapture();
            return;
        }
        if (confirmBeforeCaptureEnabled()) {
            if (m_mode == hyprcapture::CaptureMode::Region && !regionSelectionValid(normalizedSelection()))
                return;
            beginPendingConfirm(m_mode);
            return;
        }
        finishCapture();
    }
}

void CaptureOverlay::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    relayoutToolbar();
}

QRect CaptureOverlay::normalizedSelection() const {
    return QRect(m_dragStart, m_dragEnd).normalized();
}

QRect CaptureOverlay::captureRectForMode() const {
    if (m_mode == hyprcapture::CaptureMode::Region && normalizedSelection().isValid())
        return normalizedSelection().intersected(regionCaptureBounds());
    return fullscreenCaptureRect();
}

bool CaptureOverlay::perMonitorScreenshot() const {
    return m_mode == hyprcapture::CaptureMode::Fullscreen &&
           currentFullscreenScope() == hyprcapture::FullscreenScope::PerMonitor;
}

const CaptureOverlay::MonitorArtifact* CaptureOverlay::fullscreenMonitorArtifact(const QRect& geometry) const {
    const MonitorArtifact* found = nullptr;
    for (const auto& artifact : m_monitorArtifacts) {
        if (artifact.logicalGeometry != geometry) continue;
        if (!found || artifact.focused) found = &artifact;
    }
    return found;
}

QRect CaptureOverlay::fullscreenCaptureRect() const {
    if (perMonitorScreenshot()) {
        if (m_perMonitorGeometry.isValid())
            return globalToLocalRect(m_perMonitorGeometry);
        const auto cursor = cursorLogicalPosition();
        for (const auto& artifact : m_monitorArtifacts)
            if (artifact.logicalGeometry.contains(cursor)) return globalToLocalRect(artifact.logicalGeometry);
        if (const auto* screen = QGuiApplication::screenAt(cursor))
            return globalToLocalRect(screen->geometry());
        if (!m_monitorArtifacts.empty()) return globalToLocalRect(m_monitorArtifacts.front().logicalGeometry);
        if (const auto* screen = QGuiApplication::primaryScreen())
            return globalToLocalRect(screen->geometry());
    }
    if (currentFullscreenScope() == hyprcapture::FullscreenScope::Current)
        return localScreenRectAt(globalToLocalRect(QRect(cursorLogicalPosition(), QSize(1, 1))).topLeft());
    if (m_desktopGeometry.isValid())
        return globalToLocalRect(m_desktopGeometry);
    return rect();
}

hyprcapture::ui::ScreenCornerRadii CaptureOverlay::fullscreenPreviewCornerRadii(const QRect& localRect) const {
    const QString configured = QString::fromStdString(m_defaults.fullscreenPreviewRounding).trimmed();
    if (configured.compare(QStringLiteral("auto"), Qt::CaseInsensitive) != 0) {
        bool ok = false;
        const double radius = configured.toDouble(&ok);
        if (ok && std::isfinite(radius)) {
            const double bounded = std::clamp(radius, 0.0, 512.0);
            return {.topLeft = bounded, .topRight = bounded, .bottomRight = bounded, .bottomLeft = bounded};
        }
    }

    const QRect globalRect = localToDesktopLogicalRect(localRect);
    const auto artifact = std::ranges::find_if(m_monitorArtifacts, [&globalRect](const MonitorArtifact& candidate) {
        return candidate.logicalGeometry == globalRect;
    });
    return artifact == m_monitorArtifacts.end() ? hyprcapture::ui::ScreenCornerRadii{} : artifact->previewCornerRadii;
}

QRect CaptureOverlay::regionCaptureBounds() const {
    return rect();
}

QRect CaptureOverlay::selectionPaintBounds() const {
    if (m_editing)
        return rect();
    // Everything paintEvent draws that follows the cursor or selection; the
    // dim mask elsewhere is static, so only this area needs repainting.
    QRect bounds;
    if (m_mode == hyprcapture::CaptureMode::Fullscreen)
        bounds |= fullscreenCaptureRect();
    else
        bounds |= normalizedSelection().intersected(regionCaptureBounds());
    const int margin = kSelectionHandlePaintSize / 2 + 3;
    return bounds.isValid() ? bounds.adjusted(-margin, -margin, margin, margin) : QRect{};
}

void CaptureOverlay::updateSelectionPaint() {
    const QRect next = selectionPaintBounds();
    if (next == rect())
        update();
    else if (const QRegion dirty = QRegion(m_paintedSelectionBounds) | next | m_paintedGuideRegion | selectionGuidePaintRegion(); !dirty.isEmpty())
        update(dirty);
}

bool CaptureOverlay::selectionGuidesVisible() const {
    if (!m_defaults.selectionGuides || !m_guidePoint || m_editing || m_finishing || !m_overlayActive)
        return false;
    // During confirmation the guides only follow an active region drag or resize.
    if (pendingConfirmActive())
        return m_dragging && m_mode == hyprcapture::CaptureMode::Region;
    return m_mode == hyprcapture::CaptureMode::Region;
}

QRegion CaptureOverlay::selectionGuidePaintRegion() const {
    if (!selectionGuidesVisible())
        return {};
    const QPoint point = *m_guidePoint;
    const QRect  screen = localScreenRectAt(point).intersected(rect());
    if (!screen.contains(point))
        return {};
    constexpr int halo = 2;
    QRegion region(QRect(screen.left(), point.y() - halo, screen.width(), 2 * halo + 1));
    region |= QRect(point.x() - halo, screen.top(), 2 * halo + 1, screen.height());
    return region;
}

void CaptureOverlay::rememberGuidePoint(const QPointF& localPosition) {
    const QPoint point(static_cast<int>(std::floor(localPosition.x())), static_cast<int>(std::floor(localPosition.y())));
    if (rect().contains(point))
        m_guidePoint = point;
    else
        m_guidePoint.reset();
}

QRect CaptureOverlay::localScreenRectAt(const QPoint& localPos) const {
    if (!m_monitorArtifacts.empty()) {
        const QPoint logicalPoint = localToDesktopLogicalPoint(localPos);
        for (const auto& artifact : m_monitorArtifacts) {
            if (artifact.logicalGeometry.contains(logicalPoint))
                return globalToLocalRect(artifact.logicalGeometry).intersected(rect());
        }
    }

    QScreen* screen = QGuiApplication::screenAt(mapToGlobal(localPos));
    if (!screen)
        screen = QGuiApplication::screenAt(cursorLogicalPosition());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    return screen ? globalToLocalRect(screen->geometry()).intersected(rect()) : rect();
}

QPoint CaptureOverlay::clampedToRect(const QPoint& point, const QRect& bounds) const {
    if (!bounds.isValid())
        return point;
    return QPoint(std::clamp(point.x(), bounds.left(), bounds.right()), std::clamp(point.y(), bounds.top(), bounds.bottom()));
}

QRect CaptureOverlay::globalToLocalRect(const QRect& rect) const {
    if (m_overlayLogicalGeometry.isValid())
        return QRect(rect.topLeft() - m_overlayLogicalGeometry.topLeft(), rect.size());
    return QRect(mapFromGlobal(rect.topLeft()), rect.size());
}

QRect CaptureOverlay::localToDesktopLogicalRect(const QRect& rect) const {
    if (m_overlayLogicalGeometry.isValid())
        return QRect(m_overlayLogicalGeometry.topLeft() + rect.topLeft(), rect.size());
    return QRect(QPoint(mapToGlobal(rect.topLeft())), rect.size());
}

QPoint CaptureOverlay::localToDesktopLogicalPoint(const QPoint& point) const {
    if (m_overlayLogicalGeometry.isValid())
        return m_overlayLogicalGeometry.topLeft() + point;
    return mapToGlobal(point);
}

QRect CaptureOverlay::desktopSourceRectForGlobalRect(const QRect& rect) const {
    if (m_desktopImage.isNull() || !m_desktopGeometry.isValid() || !rect.isValid())
        return {};

    const QRect clipped = rect.intersected(m_desktopGeometry);
    if (!clipped.isValid())
        return {};

    const double scaleX = static_cast<double>(m_desktopImage.width()) / std::max(1, m_desktopGeometry.width());
    const double scaleY = static_cast<double>(m_desktopImage.height()) / std::max(1, m_desktopGeometry.height());
    return logicalRectToOutputRect(clipped, m_desktopGeometry, scaleX, scaleY).intersected(m_desktopImage.rect());
}

QRect CaptureOverlay::localToDesktopSourceRect(const QRect& rect) const {
    return desktopSourceRectForGlobalRect(localToDesktopLogicalRect(rect));
}

QPoint CaptureOverlay::cursorLogicalPosition() const {
    if (m_hasCursorLogicalPosition)
        return m_cursorLogicalPosition;
    const QPoint local = mapFromGlobal(QCursor::pos());
    if (rect().contains(local))
        return localToDesktopLogicalPoint(local);
    return QCursor::pos();
}

void CaptureOverlay::rememberCursorPosition(const QPointF& globalPosition) {
    int x = 0;
    int y = 0;
    if (!boundedDoubleToInt(globalPosition.x(), -kMaxLogicalCoordinate, kMaxLogicalCoordinate, false, x) ||
        !boundedDoubleToInt(globalPosition.y(), -kMaxLogicalCoordinate, kMaxLogicalCoordinate, false, y))
        return;

    m_cursorLogicalPosition = QPoint(x, y);
    m_hasCursorLogicalPosition = true;
}

void CaptureOverlay::rememberCursorLocalPosition(const QPointF& localPosition) {
    rememberGuidePoint(localPosition);
    rememberCursorPosition(localToDesktopLogicalPoint(QPoint(static_cast<int>(std::floor(localPosition.x())), static_cast<int>(std::floor(localPosition.y())))));
}

void CaptureOverlay::refreshInitialCursorPosition() {
    if (!m_hasCursorLogicalPosition) {
        const QPoint local = mapFromGlobal(QCursor::pos());
        if (rect().contains(local))
            rememberCursorLocalPosition(local);
        else
            rememberCursorPosition(QCursor::pos());
    }
    updateStatus();
    update();
}

hyprcapture::FilenameMetadata CaptureOverlay::resolvedFilenameMetadata() const {
    return hyprcapture::resolveFilenameMetadata(m_mode);
}

void CaptureOverlay::updateStatus() {
    if (!m_status)
        return;

    const auto setStatusText = [this](const QString& text) {
        if (text.isEmpty()) {
            m_status->clear();
            m_status->hide();
            m_status->setFixedSize(0, 0);
            m_status->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
            return;
        }

        m_status->setVisible(true);
        m_status->setMinimumSize(0, 0);
        m_status->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        m_status->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        const auto translated = hyprcapture::ui::uiText(text);
        m_status->setToolTip(translated);
        m_status->setAccessibleName(translated);
        m_status->setText(m_status->fontMetrics().elidedText(translated, Qt::ElideRight, std::max(100, width() / 3)));
        m_status->adjustSize();
    };

    if (!m_recordError.isEmpty()) {
        setStatusText(m_recordError);
        relayoutToolbar();
        return;
    }

    updateConfirmButtonVisibility();

    if (pendingConfirmActive() && m_mode == hyprcapture::CaptureMode::Region &&
        !regionSelectionValid(normalizedSelection()))
        setStatusText("choose area");
    else
        setStatusText(QString{});
    relayoutToolbar();
}

void CaptureOverlay::relayoutToolbar() {
    if (!m_toolbar)
        return;

    m_toolbar->setMinimumWidth(0);
    m_toolbar->setMaximumWidth(QWIDGETSIZE_MAX);
    m_toolbar->adjustSize();
    const int maxWidth = std::max(1, width() - 32);
    if (m_toolbar->width() > maxWidth)
        m_toolbar->setFixedWidth(maxWidth);
    else
        m_toolbar->setFixedWidth(m_toolbar->sizeHint().width());
    if (m_editing && m_editor) {
        m_editor->setGeometry(rect());
        m_editor->setImageDisplayRect(m_editImageRect);
        m_editor->setCaptureToolbarSize(m_toolbar->size());
        m_toolbar->move(m_editor->captureToolbarGeometry().topLeft());
        m_toolbar->raise();
    } else {
        m_toolbar->move(std::max(16, (width() - m_toolbar->width()) / 2),
                        std::max(16, height() - m_toolbar->height() - 40));
    }
}

QImage CaptureOverlay::renderDesktopRectAtDisplayResolution(const QRect& globalRect) const {
    if (perMonitorScreenshot()) {
        if (const auto* artifact = fullscreenMonitorArtifact(globalRect))
            return renderDesktopSnapshot(globalRect, std::span(artifact, 1), m_defaults.includeCursor);
    }
    return renderDesktopSnapshot(globalRect, m_monitorArtifacts, m_defaults.includeCursor);
}

QImage CaptureOverlay::renderDesktopSnapshot(const QRect& globalRect, std::span<const MonitorArtifact> monitors,
                                           bool includeCursor) {
    ScopedUiTiming timing(QStringLiteral("overlay.render.desktop"));
    if (!globalRect.isValid() || monitors.empty())
        return {};

    struct DrawPart {
        const MonitorArtifact* artifact = nullptr;
        QRect                  logical;
        QRect                  source;
        QRect                  target;
    };

    std::vector<DrawPart> drawParts;
    QRect                 outputBounds;
    const auto artifactAxisScale = [](const MonitorArtifact& artifact, bool horizontal) {
        if (artifact.image.isNull() || !artifact.logicalGeometry.isValid())
            return 0.0;
        const int logicalSize = horizontal ? artifact.logicalGeometry.width() : artifact.logicalGeometry.height();
        const int imageSize = horizontal ? artifact.image.width() : artifact.image.height();
        return logicalSize > 0 ? static_cast<double>(imageSize) / logicalSize : 0.0;
    };
    for (const auto& artifact : monitors) {
        if (artifact.image.isNull() || !artifact.logicalGeometry.isValid())
            continue;

        const QRect logicalPart = globalRect.intersected(artifact.logicalGeometry);
        if (!logicalPart.isValid())
            continue;

        const QRect source = logicalRectToImageRect(logicalPart, artifact.logicalGeometry, artifact.image.size());
        if (!source.isValid())
            continue;

        drawParts.push_back({.artifact = &artifact, .logical = logicalPart, .source = source});
    }
    if (drawParts.empty())
        return {};

    if (drawParts.size() == 1) {
        drawParts.front().target = QRect(QPoint(), drawParts.front().source.size());
    } else {
        double scale = 0.0;
        QRect logicalBounds;
        for (const auto& part : drawParts) {
            scale = std::max({scale, artifactAxisScale(*part.artifact, true), artifactAxisScale(*part.artifact, false)});
            logicalBounds = logicalBounds.united(part.logical);
        }
        if (boundedScaledSize(logicalBounds.width(), logicalBounds.height(), scale, scale).isEmpty())
            return {};
        const auto edge = [scale](int v) { return qRound(v * scale); };
        for (auto& part : drawParts) {
            const int x = part.logical.x() - logicalBounds.x(), y = part.logical.y() - logicalBounds.y();
            const QPoint first(edge(x), edge(y));
            const QPoint end(edge(x + part.logical.width()), edge(y + part.logical.height()));
            part.target = QRect(first, QSize(end.x() - first.x(), end.y() - first.y()));
        }
    }
    for (const auto& part : drawParts)
        outputBounds = outputBounds.united(part.target);
    if (!outputBounds.isValid()) return {};

    QImage image = boundedImage(outputBounds.size(), QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    image.fill(Qt::transparent);
    image.setColorSpace(QColorSpace::SRgb);

    QPainter painter(&image);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    for (const auto& part : drawParts) {
        const QRect target = part.target.translated(-outputBounds.topLeft()).intersected(image.rect());
        if (target.isValid())
            painter.drawImage(target, part.artifact->image, part.source);
    }
    if (includeCursor) {
        for (const auto& part : drawParts) {
            if (part.artifact->cursorImage.isNull())
                continue;
            const QRect source = logicalRectToImageRect(part.logical, part.artifact->logicalGeometry, part.artifact->cursorImage.size());
            const QRect target = part.target.translated(-outputBounds.topLeft()).intersected(image.rect());
            hyprcapture::ui::paintImageLayer(painter, target, part.artifact->cursorImage, source);
        }
    }

    return image;
}

QImage CaptureOverlay::renderFallbackMonitor(const QScreen* screen) const {
    if (!screen) return {};
    const auto geometry = screen->geometry();
    const auto source = desktopSourceRectForGlobalRect(geometry);
    if (!source.isValid()) return {};
    const auto scale = screen->devicePixelRatio();
    const auto size = boundedScaledSize(geometry.width(), geometry.height(), scale, scale);
    if (size.isEmpty()) return {};
    const auto image = m_desktopImage.copy(source);
    return image.size() == size ? image : image.scaled(size, Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

QImage CaptureOverlay::renderResultImage() {
    ScopedUiTiming timing(QStringLiteral("overlay.render_result"));
    const QRect cap = captureRectForMode();
    if (!cap.isValid())
        return {};

    if (!m_monitorArtifacts.empty()) {
        const QImage highResolution = renderDesktopRectAtDisplayResolution(localToDesktopLogicalRect(cap));
        if (!highResolution.isNull())
            return highResolution;
    }

    ensureDesktopImage();
    if (perMonitorScreenshot() && m_monitorArtifacts.empty()) {
        const auto geometry = localToDesktopLogicalRect(cap);
        const auto image = renderFallbackMonitor(QGuiApplication::screenAt(geometry.center()));
        if (!image.isNull()) return image;
    }
    const QRect desktopSource = localToDesktopSourceRect(cap);
    const QSize outputSize = desktopSource.isValid() ? desktopSource.size() : cap.size();
    QImage image = boundedImage(outputSize.expandedTo(QSize(1, 1)), QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    image.fill(Qt::transparent);

    QPainter painter(&image);
    if (!m_desktopImage.isNull() && desktopSource.isValid())
        painter.drawImage(image.rect(), m_desktopImage, desktopSource);
    else
        painter.fillRect(image.rect(), QColor(30, 34, 38));

    return image;
}

void CaptureOverlay::beginInPlaceEdit(const QImage& capturedImage) {
    traceTiming("overlay.begin_edit_requested");
    ScopedUiTiming timing("overlay.begin_edit");
    if (m_editing)
        return;
    if (perMonitorScreenshot())
        m_perMonitorGeometry = localToDesktopLogicalRect(fullscreenCaptureRect());
    auto image = capturedImage.isNull() ? renderResultImage() : capturedImage;
    if (image.isNull()) {
        m_perMonitorGeometry = {};
        m_recordError = tr("Could not capture the selected target");
        updateStatus();
        return;
    }
    hyprcapture::ui::applyWatermark(image, m_defaults);
    m_editImageRect = captureRectForMode();
    if (!rect().contains(m_editImageRect))
        m_editImageRect = {};
    if (!m_editor) {
        m_editor = new AnnotationEditor(this);
        m_editor->setObjectName("inPlaceEditor");
        // Embedded: the editor must let ToolTip events through to HoverTip.
        m_editor->setProperty("hyprcaptureOverlayHoverTip", true);
        m_editor->setOcrConfig(m_defaults.ocr, true);
        if (auto* canvas = m_editor->findChild<QWidget*>("annotationCanvas")) canvas->installEventFilter(this);
        connect(m_editor, &AnnotationEditor::previewChanged, this, [this] {
            update();
        });
        connect(m_editor, &AnnotationEditor::imageDisplayGeometryChanged, this, [this] {
            update(); // Repaint the mask when the editor moves/resizes.
        });
        connect(m_editor, &AnnotationEditor::captureRectChangeRequested, this, [this](const QRect& requested) {
            if (!m_editing || m_finishing || m_mode != hyprcapture::CaptureMode::Region) return;
            const QRect target = requested.intersected(regionCaptureBounds());
            if (!regionSelectionValid(target)) return;
            const QPoint previousStart = m_dragStart, previousEnd = m_dragEnd;
            m_dragStart = target.topLeft();
            m_dragEnd = target.bottomRight();
            auto image = renderResultImage();
            if (image.isNull()) { m_dragStart = previousStart; m_dragEnd = previousEnd; return; }
            hyprcapture::ui::applyWatermark(image, m_defaults);
            m_editImageRect = target;
            m_editor->replaceCaptureImage(image, target);
            updateStatus();
            update();
        });
        connect(m_editor, &AnnotationEditor::saveRequested, this, [this] {
            if (m_finishing) return;
            const bool previousSave = std::exchange(m_defaults.save, true);
            exportInPlaceImage();
            // Nothing started: Capture stays clipboard-only for a retry.
            if (!m_finishing) m_defaults.save = previousSave;
        });
        connect(m_editor, &AnnotationEditor::confirmRequested, this,
                [this] { exportInPlaceImage(); });
        connect(m_editor,&AnnotationEditor::cancelRequested,this,[this] { cancelCapture(); });
        connect(m_editor, &AnnotationEditor::pinRequested, this, &CaptureOverlay::pinInPlaceImage);
        connect(m_editor, &AnnotationEditor::reselectRequested, this, &CaptureOverlay::leaveInPlaceEdit);
        connect(m_editor, &AnnotationEditor::toolbarGeometryChanged, this, [this] {
            if (m_editing && m_toolbar) {
                m_toolbar->move(m_editor->captureToolbarGeometry().topLeft());
                m_toolbar->raise();
            }
        });
    }
    m_firstEditorPaintPending = true;
    m_editing = true;
    m_pendingConfirm = false;
    m_dragging = false;
    m_recordError.clear();
    m_editor->setGeometry(rect());
    m_editor->setRegionResizeBounds(m_mode == hyprcapture::CaptureMode::Region ? regionCaptureBounds() : QRect());
    m_editor->setSaveActionVisible(!m_defaults.save);
    m_editor->setImage(image, false);
    m_editor->setImageDisplayRect(m_editImageRect);
    m_editor->show();
    m_editor->raise();
    m_editor->setFocus();
    updateToolbarControlsForMode();
    updateStatus();
    update();
    emit editingChanged(true);
    traceTiming("overlay.editor_ready");
}

void CaptureOverlay::refreshInPlaceImage() {
    if (!m_editing || !m_editor)
        return;
    auto image = renderResultImage();
    if (image.isNull()) {
        m_recordError = tr("Could not capture the selected target");
        updateStatus();
        return;
    }
    hyprcapture::ui::applyWatermark(image, m_defaults);
    m_editor->setImage(image, true);
    m_editor->setImageDisplayRect(m_editImageRect);
    m_recordError.clear();
}

void CaptureOverlay::leaveInPlaceEdit() {
    if (!m_editing)
        return;
    m_editing = false;
    m_perMonitorGeometry = {};
    m_toolbar->show();
    m_editor->hide();
    m_editedOutput = {};
    m_dragStart = {};
    m_dragEnd = {};
    clearPendingConfirm();
    m_recordError.clear();
    updateToolbarControlsForMode();
    updateStatus();
    setFocus();
    update();
    emit editingChanged(false);
}

void CaptureOverlay::exportInPlaceImage() {
    if (!m_editing || m_finishing || !m_editor)
        return;
    m_editedOutput = m_editor->resultImage();
    if (m_editedOutput.isNull())
        return;
    m_finishing = true;
    m_editor->setEnabled(false);
    m_toolbar->setEnabled(false);
    renderAndSaveCapture();
}

void CaptureOverlay::pinInPlaceImage() {
    if (!m_editing || m_finishing || !m_editor)
        return;
    const auto image = m_editor->resultImage();
    const auto path = hyprcapture::ui::runtimeFile("pin", ".png");
    if (image.isNull() || !hyprcapture::ui::savePrivatePng(image, path)) {
        m_recordError = tr("Could not prepare the pinned image");
        updateStatus();
        return;
    }
    const auto socketPath = hyprcapture::ui::runtimeFile("pin-ready", ".socket");
    auto* server = new QLocalServer(this);
    server->setSocketOptions(QLocalServer::UserAccessOption);
    if (socketPath.isEmpty() || !server->listen(socketPath)) {
        server->deleteLater();
        QFile::remove(path);
        m_recordError = tr("Could not open the pinned image");
        updateStatus();
        return;
    }
    struct PendingPin {
        bool finished = false;
        QPointer<QLocalSocket> socket;
        QByteArray reply;
        QMetaObject::Connection destroyedConnection;
    };
    auto pending = std::make_shared<PendingPin>();
    auto* timeout = new QTimer(this);
    timeout->setSingleShot(true);
    const auto complete = [this, pending, server, timeout, path, socketPath](bool success, const QString& error) {
        if (pending->finished)
            return;
        pending->finished = true;
        QObject::disconnect(pending->destroyedConnection);
        timeout->stop();
        server->close();
        if (pending->socket) {
            if (success) {
                pending->socket->write("accepted\n");
                pending->socket->flush();
                success = pending->socket->bytesToWrite() == 0 || pending->socket->waitForBytesWritten(250);
            }
            if (!success)
                pending->socket->abort();
            pending->socket->deleteLater();
        }
        QFile::remove(path);
        QFile::remove(socketPath);
        server->deleteLater();
        timeout->deleteLater();
        m_finishing = false;
        if (m_editor)
            m_editor->setEnabled(true);
        if (m_toolbar)
            m_toolbar->setEnabled(true);
        if (success) {
            // Pin adds a desktop reference; it still completes the same
            // configured save, clipboard and thumbnail pipeline as Confirm.
            exportInPlaceImage();
        } else {
            m_recordError = error.isEmpty() ? tr("Could not open the pinned image") : error;
            updateStatus();
        }
    };
    pending->destroyedConnection = connect(this, &QObject::destroyed, qApp, [pending, path, socketPath] {
        if (!pending->finished) {
            pending->finished = true;
            QFile::remove(path);
            QFile::remove(socketPath);
        }
    });
    connect(timeout, &QTimer::timeout, this, [complete] { complete(false, {}); });
    connect(server, &QLocalServer::newConnection, this, [this, pending, server, complete] {
        while (server->hasPendingConnections()) {
            auto* socket = server->nextPendingConnection();
            if (pending->finished || pending->socket) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            pending->socket = socket;
            const auto readReply = [pending, socket, complete] {
                pending->reply += socket->readAll();
                if (pending->reply.size() > 4096) {
                    complete(false, {});
                    return;
                }
                const auto newline = pending->reply.indexOf('\n');
                if (newline < 0)
                    return;
                const auto reply = pending->reply.left(newline);
                if (reply == "ready")
                    complete(true, {});
                else
                    complete(false, reply.startsWith("error:") ? QString::fromUtf8(reply.mid(6)) : QString{});
            };
            connect(socket, &QLocalSocket::readyRead, this, readReply);
            connect(socket, &QLocalSocket::disconnected, this, [pending, complete] {
                if (!pending->finished)
                    complete(false, {});
            });
            readReply();
        }
    });
    m_recordError.clear();
    m_finishing = true;
    m_editor->setEnabled(false);
    if (m_toolbar)
        m_toolbar->setEnabled(false);
    timeout->start(5000);
    QStringList args{"--pin-image", path, "--pin-consume-source", "--pin-ready-socket", socketPath,
                     "--language", qString(m_defaults.language)};
    const QRect pinGeometry = localToDesktopLogicalRect(m_editor->canvasGeometry().translated(m_editor->pos()));
    args << "--pin-geometry" << QStringLiteral("%1,%2,%3,%4")
        .arg(pinGeometry.x()).arg(pinGeometry.y()).arg(pinGeometry.width()).arg(pinGeometry.height());
    if (auto* screen = overlayScreen())
        args << "--pin-monitor" << screen->name();
    if (!QProcess::startDetached(QCoreApplication::applicationFilePath(), args)) {
        complete(false, {});
        return;
    }
}

void CaptureOverlay::finishCapture() {
    if (m_finishing)
        return;
    if (m_defaults.inPlaceEditToolbar) {
        beginInPlaceEdit();
        return;
    }
    m_finishing = true;

    emit finishingStarted();
    renderAndSaveCapture();
}

void CaptureOverlay::renderAndSaveCapture() {
    if (perMonitorScreenshot() && !m_perMonitorGeometry.isValid())
        m_perMonitorGeometry = localToDesktopLogicalRect(fullscreenCaptureRect());
    QElapsedTimer renderTimer;
    renderTimer.start();
    const bool edited = !m_editedOutput.isNull();
    auto image = edited ? m_editedOutput : renderResultImage();
    traceTiming(QStringLiteral("render_result"), renderTimer.elapsed());
    if (image.isNull()) {
        m_finishing = false;
        if (isVisible())
            updateStatus();
        else
            qApp->quit();
        return;
    }

    QElapsedTimer watermarkTimer;
    watermarkTimer.start();
    if (!edited)
        hyprcapture::ui::applyWatermark(image, m_defaults);
    traceTiming(QStringLiteral("apply_watermark"), watermarkTimer.elapsed());

    const auto filenameMetadata = resolvedFilenameMetadata();
    const QString plannedOutputPath = plannedCaptureOutputPath(m_defaults,
                                                               QString::fromStdString(filenameMetadata.windowClass),
                                                               QString::fromStdString(filenameMetadata.windowTitle));
    const QString targetPath = thumbnailTargetPath(m_defaults, plannedOutputPath);
    const QString restoreClipboardPath =
        (m_defaults.clipboard && m_defaults.showThumbnail) ? hyprcapture::ui::runtimeFile("clipboard", ".json") : QString{};
    // The thumbnail is launched only after the save completes, so its Open and
    // Delete actions target the file that was actually written. A file created
    // between planning and publishing (audit F08) makes the save retry the
    // next suffix, and the planned path may belong to another file.

    if (!m_fadeOutStarted && !edited) {
        traceTiming(QStringLiteral("fade_start"));
        fadeOutThen({});
    }

    hyprcapture::ui::ClipboardSnapshotData clipboardSnapshot;
    if (m_defaults.clipboard && m_defaults.showThumbnail && !restoreClipboardPath.isEmpty()) {
        QElapsedTimer snapshotTimer;
        snapshotTimer.start();
        clipboardSnapshot = hyprcapture::ui::captureClipboardSnapshotData();
        traceTiming(QStringLiteral("clipboard_snapshot_collect"), snapshotTimer.elapsed());
    }

    saveImage(image,
              clipboardSnapshot,
              m_defaults.save ? plannedOutputPath : targetPath,
              restoreClipboardPath,
              m_mode,
              filenameMetadata);
}

void CaptureOverlay::saveImage(const QImage& image,
                               hyprcapture::ui::ClipboardSnapshotData clipboardSnapshot,
                               const QString& outputPath,
                               const QString& restoreClipboardPath,
                               hyprcapture::CaptureMode mode,
                               hyprcapture::FilenameMetadata filenameMetadata) {
    const auto defaults = m_defaults;
    const bool edited = !m_editedOutput.isNull();
    std::vector<QImage> otherScreens;
    if (defaults.save && perMonitorScreenshot()) {
        const QRect mainScreen = localToDesktopLogicalRect(fullscreenCaptureRect());
        const auto append = [&](QImage sdr) {
            hyprcapture::ui::applyWatermark(sdr, defaults);
            otherScreens.push_back(std::move(sdr));
        };
        if (m_monitorArtifacts.empty()) {
            const auto* primary = QGuiApplication::screenAt(mainScreen.center());
            for (const auto* screen : QGuiApplication::screens())
                if (screen != primary) append(renderFallbackMonitor(screen));
        } else {
            const auto* primary = fullscreenMonitorArtifact(mainScreen);
            for (const auto& artifact : m_monitorArtifacts) {
                if (&artifact == primary) continue;
                append(renderDesktopSnapshot(artifact.logicalGeometry, std::span(&artifact, 1), defaults.includeCursor));
            }
        }
    }

    QPointer<CaptureOverlay> overlay(this);
    auto* app = qApp; // The overlay joins the worker before the application is destroyed.
    m_saveWorker.reset(QThread::create([overlay, app, image, defaults, edited, outputPath, restoreClipboardPath,
                                       mode, filenameMetadata, otherScreens = std::move(otherScreens),
                                       clipboardSnapshot = std::move(clipboardSnapshot)] {
        QElapsedTimer totalTimer;
        totalTimer.start();
        auto result = std::shared_ptr<CaptureOutputResult>(new CaptureOutputResult(
            writeCaptureOutput(image, defaults, clipboardSnapshot, outputPath, restoreClipboardPath)),
            [](CaptureOutputResult* result) {
                if (result->temporaryClipboardFile) QFile::remove(result->clipboardPath);
                hyprcapture::ui::discardClipboardSnapshot(result->restoreClipboardPath);
                delete result;
            });
        QStringList savedScreens;
        bool extraScreenFailed = false;
        if (!result->savedPath.isEmpty() && result->saveError.isEmpty()) {
            auto additional = defaults;
            additional.clipboard = false;
            additional.showThumbnail = false;
            for (const auto& sdr : otherScreens) {
                const QString path = plannedCaptureOutputPath(additional, qString(filenameMetadata.windowClass), qString(filenameMetadata.windowTitle));
                auto saved = writeCaptureOutput(sdr, additional, {}, path, {});
                if (!saved.savedPath.isEmpty()) savedScreens << saved.savedPath;
                else extraScreenFailed = true;
            }
        }
        traceTiming(QStringLiteral("output_worker_total"), totalTimer.elapsed());
        QMetaObject::invokeMethod(app, [overlay, image, result, defaults, mode,
                                       filenameMetadata, edited, outputPath, savedScreens, extraScreenFailed] {
            if (!overlay || overlay->m_captureAborted) return;
            overlay->m_saveWorker->wait();
            overlay->m_saveWorker.reset();
            traceTiming(QStringLiteral("output_ready"));
            if (result->saveError.isEmpty() && result->clipboardRequested) {
                const bool copied = hyprcapture::ui::copyImageFileToClipboardDetached(
                    result->clipboardPath, QStringLiteral("image/png"),
                    result->temporaryClipboardFile, result->restoreClipboardPath);
                if (!copied)
                    hyprcapture::ui::copyImageToClipboard(image, result->restoreClipboardPath);
            }
            if ((defaults.save && result->savedPath.isEmpty()) || !result->saveError.isEmpty()) {
                overlay->m_finishing = false;
                // The fade-out started before this save may still be running (or
                // may have hidden the overlay). Undo it so the failure is visible
                // and Escape/Cancel can still quit instead of trapping the user.
                if (overlay->m_fadeAnimation) {
                    overlay->m_fadeAnimation->stop();
                    overlay->m_fadeAnimation->deleteLater();
                    overlay->m_fadeAnimation = nullptr;
                }
                overlay->m_fadeOutStarted = false;
                overlay->setOverlayOpacity(1.0);
                if (!edited) overlay->m_perMonitorGeometry = {};
                if (overlay->m_editor) overlay->m_editor->setEnabled(true);
                if (overlay->m_toolbar) overlay->m_toolbar->setEnabled(true);
                overlay->m_recordError = result->saveError.isEmpty()
                    ? tr("Could not save the image. Check the output directory and try again.") : result->saveError;
                overlay->show();
                overlay->updateStatus();
                return;
            }
            const auto complete = [self = overlay.data(), image, result, defaults, mode,
                                   filenameMetadata, edited, savedScreens, extraScreenFailed] {
                if (defaults.save)
                    hyprcapture::ui::showScreenshotNotification(defaults, mode, filenameMetadata, result->savedPath);
                for (const auto& path : savedScreens)
                    hyprcapture::ui::showScreenshotNotification(defaults, mode, filenameMetadata, path);
                if (extraScreenFailed)
                    hyprcapture::ui::showNotification(tr("NiriCapture"), tr("Could not save one or more monitor images."));
                if (result->showThumbnail) {
                    // Prefer the downscaled preview; the target is the path the
                    // save actually published, never the pre-save planned path.
                    QString previewPath = result->savedPath;
                    if (defaults.save && !edited) {
                        const QString renderedPreview = saveThumbnailPreview(image, defaults);
                        if (!renderedPreview.isEmpty())
                            previewPath = renderedPreview;
                    }
                    self->showThumbnail(previewPath, result->savedPath, result->restoreClipboardPath);
                }
                result->restoreClipboardPath.clear(); // The thumbnail now owns the snapshot.
                qApp->quit();
            };
            if (edited) {
                emit overlay->finishingStarted();
                overlay->fadeOutThen(complete);
            } else {
                complete();
            }
        }, Qt::QueuedConnection);
    }));
    m_saveWorker->start();
}

void CaptureOverlay::showThumbnail(const QString& previewPath, const QString& targetPath, const QString& restoreClipboardPath) {
    if (previewPath.isEmpty())
        return;

    QStringList args{"--thumbnail-window", previewPath, "--thumbnail-timeout-ms", QString::number(m_defaults.thumbnailTimeoutMs)};
    args << "--thumbnail-monitor" << qString(m_defaults.thumbnailMonitor);
    for (const auto &argument : hyprcapture::thumbnailStyleArguments(m_defaults))
        args << qString(argument);
    args << "--language" << qString(m_defaults.language);
    hyprcapture::CaptureSession saveSession;
    saveSession.id = "thumbnail-save";
    saveSession.defaults = m_defaults;
    saveSession.defaults.mode = m_mode;
    const auto metadata = resolvedFilenameMetadata();
    saveSession.filenameMetadata = metadata;
    // Expand metadata and time once, at capture time. Escape percent signs so
    // strftime does not interpret a title containing percent on manual save.
    QString filename = QString::fromStdString(hyprcapture::makeTimestampedFilename(
        m_defaults.filenameTemplate, metadata.windowClass, metadata.windowTitle));
    filename.replace("%", "%%");
    saveSession.defaults.filenameTemplate = filename.toStdString();
    const auto requestPath = hyprcapture::ui::runtimeFile("thumbnail-save", ".json");
    if (writePrivateTextFile(requestPath, QByteArray::fromStdString(hyprcapture::encodeSessionJson(saveSession))))
        args << "--thumbnail-save-session" << requestPath;
    if (!targetPath.isEmpty())
        args << "--thumbnail-target" << targetPath;
    const QString deleteRoot = thumbnailDeleteRoot(m_defaults);
    if (!deleteRoot.isEmpty())
        args << "--thumbnail-delete-root" << deleteRoot;
    if (!restoreClipboardPath.isEmpty())
        args << "--restore-clipboard" << restoreClipboardPath;
    if (!QProcess::startDetached(QCoreApplication::applicationFilePath(), args)) {
        if (!requestPath.isEmpty()) QFile::remove(requestPath);
    }
    traceTiming(QStringLiteral("thumbnail_started"));
}

void CaptureOverlay::cancelCapture() {
    m_finishing = true;
    if (m_editing && m_editor) {
        m_editor->setEnabled(false);
        m_toolbar->setEnabled(false);
    }
    emit finishingStarted();
    fadeOutThen([this] {
        qApp->quit();
    });
}
