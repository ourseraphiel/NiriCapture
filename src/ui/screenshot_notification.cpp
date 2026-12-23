#include "ui/screenshot_notification.hpp"

#include "ui/clipboard_utils.hpp"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QProcess>
#include <QStringList>

#include <algorithm>

namespace hyprcapture::ui {
namespace {

constexpr int kNotificationTimeoutMs = 5000;

bool launchNotification(const QString& program, const QStringList& arguments, int deliveryTimeoutMs) {
    if (program.isEmpty())
        return false;
    QProcess process;
    process.setProgram(program);
    process.setArguments(arguments);
    process.setProcessEnvironment(trustedProcessEnvironment());
    if (deliveryTimeoutMs <= 0)
        return process.startDetached();

    QElapsedTimer elapsed;
    elapsed.start();
    process.start();
    if (!process.waitForStarted(deliveryTimeoutMs)) {
        process.kill();
        process.waitForFinished(100);
        return false;
    }
    const int remainingMs = std::max(1, deliveryTimeoutMs - static_cast<int>(elapsed.elapsed()));
    if (process.state() != QProcess::NotRunning && !process.waitForFinished(remainingMs)) {
        process.kill();
        process.waitForFinished(100);
        return false;
    }
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

bool showSystemNotification(const QString& title, const QString& body, const QString& imagePath, int deliveryTimeoutMs) {
    QStringList arguments{
        QStringLiteral("--app-name=NiriCapture"),
        QStringLiteral("--urgency=low"),
        QStringLiteral("--expire-time=%1").arg(kNotificationTimeoutMs),
    };
    if (!imagePath.isEmpty()) {
        arguments << QStringLiteral("--icon=%1").arg(imagePath);
        arguments << QStringLiteral("--hint=string:image-path:%1").arg(imagePath);
    } else {
        arguments << QStringLiteral("--icon=camera-photo");
    }
    // Text from a template may start with a dash; it is never an option.
    arguments << QStringLiteral("--") << (title.isEmpty() ? QStringLiteral("NiriCapture") : title) << body;
    // notify-send returns after the notification daemon replies to Notify;
    // without --wait it does not wait for the popup to expire or be dismissed.
    return launchNotification(trustedSystemProgram(QStringLiteral("notify-send")), arguments, deliveryTimeoutMs);
}

} // namespace

bool showNotification(const QString& title, const QString& body, const QString& imagePath, int deliveryTimeoutMs) {
    return showSystemNotification(title, body, imagePath, deliveryTimeoutMs);
}

bool showScreenshotNotification(const CaptureDefaults& defaults,
                                CaptureMode mode,
                                const FilenameMetadata& metadata,
                                const QString& savedPath) {
    if (!defaults.screenshotNotification || savedPath.isEmpty())
        return false;

    const QFileInfo fileInfo(savedPath);
    const auto title = QString::fromStdString(formatScreenshotNotificationTemplate(defaults.notificationTitleTemplate,
                                                                                    mode,
                                                                                    metadata.windowClass,
                                                                                    metadata.windowTitle,
                                                                                    fileInfo.fileName().toStdString(),
                                                                                    savedPath.toStdString()));
    const auto body = QString::fromStdString(formatScreenshotNotificationTemplate(defaults.notificationBodyTemplate,
                                                                                   mode,
                                                                                   metadata.windowClass,
                                                                                   metadata.windowTitle,
                                                                                   fileInfo.fileName().toStdString(),
                                                                                   savedPath.toStdString()));

    return showNotification(title, body, savedPath);
}

} // namespace hyprcapture::ui
