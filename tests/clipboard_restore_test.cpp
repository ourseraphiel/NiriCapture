// Clipboard restore regressions, run against fake wl-copy/wl-paste in a private HOME.
#include "ui/clipboard_utils.hpp"

#include <QClipboard>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QMimeData>
#include <QTemporaryDir>
#include <QThread>

#include <cstdlib>
#include <iostream>

namespace ui = hyprcapture::ui;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::cerr << "FAIL: " << what << '\n';
        ++failures;
    }
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

void writeScript(const QString& path, const QByteArray& body) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write("#!/bin/sh\n" + body) < 0)
        std::exit(2);
    file.close();
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
}

bool waitFor(const QString& path) {
    QElapsedTimer timer;
    timer.start();
    while (!QFile::exists(path) && timer.elapsed() < 3000)
        QThread::msleep(10);
    return QFile::exists(path);
}

} // namespace

int main(int argc, char** argv) {
    // The trusted-executable check rejects world-writable parents, so avoid /tmp:
    // use the per-user runtime directory, else the build directory.
    const QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const QDir base(runtimeDir.isEmpty() ? QDir::currentPath() : runtimeDir);
    QTemporaryDir home(base.filePath(QStringLiteral("clipboard-restore-XXXXXX")));
    if (!home.isValid())
        return 2;
    const QString bin = home.filePath(QStringLiteral(".nix-profile/bin"));
    const QString store = home.filePath(QStringLiteral("selection"));
    const QString broken = home.filePath(QStringLiteral("broken"));
    QDir().mkpath(bin);
    QDir().mkpath(home.filePath(QStringLiteral("runtime")));
    qputenv("HOME", QFile::encodeName(home.path()));
    qputenv("XDG_RUNTIME_DIR", QFile::encodeName(home.filePath(QStringLiteral("runtime"))));
    qunsetenv("XDG_STATE_HOME");
    writeScript(bin + QStringLiteral("/wl-copy"),
                "[ -e '" + QFile::encodeName(broken) + "' ] && exit 1\ncat > '" + QFile::encodeName(store) + ".tmp' && mv '" +
                    QFile::encodeName(store) + ".tmp' '" + QFile::encodeName(store) + "'\n");
    writeScript(bin + QStringLiteral("/wl-paste"), "cat '" + QFile::encodeName(store) + "'\n");

    QGuiApplication app(argc, argv);
    if (ui::trustedSystemProgram(QStringLiteral("wl-copy")) != bin + QStringLiteral("/wl-copy")) {
        std::cerr << "fake wl-copy was not resolved\n";
        return 2;
    }

    QImage shot(QSize(4, 4), QImage::Format_ARGB32);
    shot.fill(Qt::red);

    // The fallback copy used after a failed detached wl-copy must stay restorable.
    {
        ui::ClipboardSnapshotData data;
        data.valid = true;
        data.empty = false;
        data.text = QStringLiteral("previous clipboard");
        const QString snapshot = ui::saveClipboardSnapshotData(data);
        check(!snapshot.isEmpty(), "text snapshot saved");
        check(ui::copyImageToClipboard(shot, snapshot), "fallback image copy succeeds");
        ui::restoreClipboardSnapshot(snapshot);
        check(readFile(store) == "previous clipboard", "text is restored after a fallback image copy");
    }

    // A failed restore must not lose an image-only clipboard.
    {
        QImage previous(QSize(3, 3), QImage::Format_ARGB32);
        previous.fill(Qt::blue);
        ui::ClipboardSnapshotData data;
        data.valid = true;
        data.empty = false;
        data.image = previous;
        const QString snapshot = ui::saveClipboardSnapshotData(data);
        const QString png = home.filePath(QStringLiteral("shot.png"));
        QFile::remove(store);
        check(ui::savePrivatePng(shot, png), "screenshot written");
        check(ui::copyImageFileToClipboardDetached(png, QStringLiteral("image/png"), false, snapshot), "detached copy starts");
        check(waitFor(store), "fake selection appears");
        QFile marker(broken);
        check(marker.open(QIODevice::WriteOnly), "wl-copy broken");
        marker.close();
        // wl-paste still works, so restore gets past the selection check.
        check(!ui::restoreClipboardSnapshot(snapshot), "failed restore is reported");
        const auto* mime = QGuiApplication::clipboard()->mimeData();
        check(mime && mime->hasImage(), "previous image is offered through Qt when wl-copy fails");
        check(QFile::exists(snapshot), "snapshot is kept when the image could not be restored");
    }

    return failures ? 1 : 0;
}
