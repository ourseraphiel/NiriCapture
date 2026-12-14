#pragma once

#include <atomic>

#include "shared/config.hpp"
#include "ui/overlay_paint.hpp"

#include <QImage>
#include <QMainWindow>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRegion>
#include <QString>
#include <functional>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <vector>

class QButtonGroup;
class QCheckBox;
class QEnterEvent;
class QGraphicsOpacityEffect;
class QLabel;
class QPainter;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QWheelEvent;
class QPropertyAnimation;
class QScreen;
class QTimer;
class InlineSelect;
class QProcess;
class QThreadPool;
class QThread;
class AnnotationEditor;

namespace hyprcapture::ui {
struct ClipboardSnapshotData;
}

class CaptureOverlay final : public QMainWindow {
    Q_OBJECT
    Q_PROPERTY(double overlayOpacity READ overlayOpacity WRITE setOverlayOpacity)

  public:
    explicit CaptureOverlay(hyprcapture::CaptureDefaults defaults, bool quick, QString sessionJson, QWidget* parent = nullptr);
    CaptureOverlay(const CaptureOverlay& source, const QRect& overlayGeometry, bool active, QWidget* parent = nullptr);
    ~CaptureOverlay() override;

    QScreen* overlayScreen() const;
    hyprcapture::OverlayScope overlayScope() const;
    bool isOverlayActive() const;
    bool isEditing() const { return m_editing; }
    void setOverlayActive(bool active);
    void adoptInteractionState(const CaptureOverlay& source);

  signals:
    void activationRequested();
    void finishingStarted();
    void editingChanged(bool editing);

  protected:
    bool event(QEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

  private:
    enum class ConfirmDragMode { None, NewSelection, MoveSelection, ResizeLeft, ResizeTop, ResizeRight, ResizeBottom, ResizeTopLeft, ResizeTopRight, ResizeBottomRight, ResizeBottomLeft };

    struct MonitorArtifact {
        QRect   logicalGeometry;
        QImage  image;
        QImage  cursorImage;
        QString name;
        int     transform = 0;
        bool    focused = false;
        hyprcapture::ui::ScreenCornerRadii previewCornerRadii;
    };

    friend class InPlaceEditorTest;
    void buildToolbar();
    void initializeOverlay(const QRect& overlayGeometry);
    bool requestActivation();
    void parseSessionJson(const QString& json);
    void captureScreensBeforeOverlay();
    void ensureDesktopImage();
    QRect preferredOverlayLogicalGeometry() const;
    QScreen* screenForOverlayGeometry(const QRect& logicalGeometry) const;
    void setMode(hyprcapture::CaptureMode mode);
    void updateToolbarControlsForMode();
    void beginPendingConfirm(hyprcapture::CaptureMode mode);
    void clearPendingConfirm();
    void confirmPendingCapture();
    bool confirmBeforeCaptureEnabled() const;
    bool pendingConfirmActive() const;
    void updateConfirmButtonVisibility();
    void setSelectionRect(const QRect& rect);
    bool regionSelectionValid(const QRect& selection) const;
    ConfirmDragMode confirmRegionDragModeAt(const QPoint& point) const;
    Qt::CursorShape cursorForConfirmDragMode(ConfirmDragMode mode) const;
    void updateConfirmCursor(const QPoint& point);
    QRect regionSelectionForDrag(const QPoint& point) const;
    void finishCapture();
    void beginInPlaceEdit(const QImage& capturedImage = {});
    void refreshInPlaceImage();
    void leaveInPlaceEdit();
    void exportInPlaceImage();
    void pinInPlaceImage();
    void cancelCapture();
    void renderAndSaveCapture();
    void saveImage(const QImage& image,
                   hyprcapture::ui::ClipboardSnapshotData clipboardSnapshot,
                   const QString& outputPath,
                   const QString& restoreClipboardPath,
                   bool thumbnailStarted,
                   hyprcapture::CaptureMode mode,
                   hyprcapture::FilenameMetadata filenameMetadata);
    QImage renderResultImage();
    QImage renderFallbackMonitor(const QScreen* screen) const;
    QImage renderDesktopRectAtDisplayResolution(const QRect& globalRect) const;
    void paintDesktop(QPainter& painter, const QRect& target) const;
    static void paintCursorSnapshot(QPainter& painter, const QRect& outputRect, const QRect& globalRect,
                                    const std::vector<MonitorArtifact>& monitors, bool includeCursor);
    static QImage renderDesktopSnapshot(const QRect& globalRect, std::span<const MonitorArtifact> monitors,
                                        bool includeCursor);
    bool m_firstEditorPaintPending = false;
    QRect normalizedSelection() const;
    QRect captureRectForMode() const;
    QRect fullscreenCaptureRect() const;
    bool perMonitorScreenshot() const;
    const MonitorArtifact* fullscreenMonitorArtifact(const QRect& geometry) const;
    hyprcapture::ui::ScreenCornerRadii fullscreenPreviewCornerRadii(const QRect& localRect) const;
    QRect regionCaptureBounds() const;
    QRect localScreenRectAt(const QPoint& localPos) const;
    QRect selectionPaintBounds() const;
    void updateSelectionPaint();
    bool selectionGuidesVisible() const;
    QRegion selectionGuidePaintRegion() const;
    void rememberGuidePoint(const QPointF& localPosition);
    QPoint clampedToRect(const QPoint& point, const QRect& bounds) const;
    QRect globalToLocalRect(const QRect& rect) const;
    QRect localToDesktopLogicalRect(const QRect& rect) const;
    QPoint localToDesktopLogicalPoint(const QPoint& point) const;
    QRect desktopSourceRectForGlobalRect(const QRect& rect) const;
    QRect localToDesktopSourceRect(const QRect& rect) const;
    QPoint cursorLogicalPosition() const;
    void rememberCursorPosition(const QPointF& globalPosition);
    void rememberCursorLocalPosition(const QPointF& localPosition);
    void refreshInitialCursorPosition();
    int monitorCount() const;
    bool hasMultipleMonitors() const;
    hyprcapture::FullscreenScope currentFullscreenScope() const;
    hyprcapture::FilenameMetadata resolvedFilenameMetadata() const;
    void updateStatus();
    void relayoutToolbar();
    void showThumbnail(const QString& previewPath, const QString& targetPath, const QString& restoreClipboardPath);
    double overlayOpacity() const;
    void setOverlayOpacity(double opacity);
    void fadeOutThen(std::function<void()> finished);
    void runOverlayFade(double start, double end, std::function<void()> finished);

    hyprcapture::CaptureDefaults m_defaults;
    hyprcapture::CaptureMode     m_mode;
    bool                      m_quick = false;
    QString                   m_recordError;
    bool                      m_sessionDecoded = false;
    bool                      m_regionCaptureAvailable = false;
    bool                      m_confirmBeforeCapture = false;
    bool                      m_pendingConfirm = false;
    ConfirmDragMode           m_confirmDragMode = ConfirmDragMode::None;
    bool                      m_dragging = false;
    std::unique_ptr<QThread>  m_saveWorker;
    bool                      m_captureAborted = false;
    bool                      m_finishing = false;
    bool                      m_editing = false;
    AnnotationEditor*         m_editor = nullptr;
    QImage                    m_editedOutput;
    QRect                     m_editImageRect;
    bool                      m_fadeOutStarted = false;
    bool                      m_overlayActive = true;
    bool                      m_firstPaintPending = true;
    bool                      m_firstVisiblePaintPending = true;
    QRect                     m_paintedSelectionBounds;
    QRegion                   m_paintedGuideRegion;
    // Local pointer position for selection guides; empty while the pointer is outside this overlay.
    std::optional<QPoint>     m_guidePoint;
    bool                      m_firstUpdatePending = true;
    // A mapped overlay must already contain the frozen desktop, not a transparent warm-up frame.
    double                    m_overlayOpacity = 1.0;
    QPoint                    m_dragStart;
    QPoint                    m_dragEnd;
    QPoint                    m_confirmDragStart;
    QRect                     m_confirmDragStartSelection;
    QRect                     m_perMonitorGeometry;
    QPoint                    m_cursorLogicalPosition;
    bool                      m_hasCursorLogicalPosition = false;

    QWidget*     m_toolbar = nullptr;
    QGraphicsOpacityEffect* m_toolbarOpacity = nullptr;
    QPropertyAnimation* m_fadeAnimation = nullptr;
    void saveRememberedSettings();
    QPushButton*  m_confirmButton = nullptr;
    QLabel*      m_status = nullptr;
    QImage       m_desktopImage;
    QRect        m_desktopGeometry;
    QRect        m_overlayLogicalGeometry;
    int          m_sessionMonitorCount = 0;
    std::vector<MonitorArtifact> m_monitorArtifacts;
};
