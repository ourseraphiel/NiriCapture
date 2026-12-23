// "Other applications..." must keep the thumbnail, and with it the D-Bus
// connection that owns the portal request, until the chooser has an answer.
#include "ui/result_thumbnail.hpp"
#include <QApplication>
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusUnixFileDescriptor>
#include <QElapsedTimer>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <csignal>
#include <sys/prctl.h>

namespace {
void require(bool condition, const char* message) {
    if (condition) return;
    std::fprintf(stderr, "thumbnail portal test failed: %s\n", message);
    std::exit(1);
}
void spin(int ms) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < ms) { QApplication::processEvents(); QThread::msleep(5); }
}
} // namespace

class Portal final : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.OpenURI")
  public:
    explicit Portal(QDBusConnection bus) : m_bus(std::move(bus)) {}
    std::atomic<uint> response{0};
    std::atomic<int> requests{0};
    std::atomic<bool> fail{false};
  public slots:
    QDBusObjectPath OpenFile(const QString&, const QDBusUnixFileDescriptor& file, const QVariantMap& options, const QDBusMessage& call) {
        ++requests;
        require(file.isValid() && options.value("ask").toBool(), "portal request arguments");
        if (fail) {
            m_bus.send(call.createErrorReply(QDBusError::Failed, "no portal backend"));
            call.setDelayedReply(true);
            return {};
        }
        const QString path = "/org/freedesktop/portal/desktop/request/" + call.service().mid(1).replace('.', '_') +
                             '/' + options.value("handle_token").toString();
        const QString caller = call.service();
        QTimer::singleShot(400, this, [this, path, caller] {
            auto signal = QDBusMessage::createTargetedSignal(caller, path, "org.freedesktop.portal.Request", "Response");
            signal << response.load() << QVariantMap{};
            m_bus.send(signal);
        });
        return QDBusObjectPath(path);
    }
  private:
    QDBusConnection m_bus;
};

int main(int argc, char** argv) {
    QProcess daemon;
    daemon.setChildProcessModifier([] { prctl(PR_SET_PDEATHSIG, SIGKILL); }); // also when a check fails
    daemon.start("dbus-daemon", {"--session", "--nofork", "--print-address"});
    if (!daemon.waitForStarted(2000)) { std::puts("SKIP: dbus-daemon is not available"); return 77; }
    require(daemon.waitForReadyRead(5000), "private bus starts");
    const QByteArray address = daemon.readLine().trimmed();
    qputenv("DBUS_SESSION_BUS_ADDRESS", address);
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);

    auto bus = QDBusConnection::connectToBus(QString::fromUtf8(address), "portal");
    QThread worker;
    auto* portal = new Portal(bus);
    portal->moveToThread(&worker);
    worker.start();
    require(bus.registerObject("/org/freedesktop/portal/desktop", portal, QDBusConnection::ExportAllSlots) &&
            bus.registerService("org.freedesktop.portal.Desktop"), "fake portal registers");

    QTemporaryDir dir;
    QPixmap pixmap(200, 100);
    pixmap.fill(Qt::red);
    const QString path = dir.filePath("shot.png");
    require(pixmap.save(path), "sample image");
    const auto choose = [&](ResultThumbnail& thumbnail) {
        thumbnail.show();
        for (auto* button : thumbnail.findChildren<QPushButton*>())
            if (button->text() == "Other applications...") button->click();
    };
    {
        portal->response = 1; // cancelled by the user
        ResultThumbnail thumbnail(pixmap, path, {}, dir.path(), 100);
        choose(thumbnail);
        spin(250); // longer than the auto-close timeout
        require(portal->requests == 1, "portal is asked");
        require(thumbnail.isVisible(), "thumbnail stays while the chooser is open");
        spin(200);
        require(thumbnail.isVisible(), "cancelling the chooser keeps the thumbnail");
        spin(250);
        require(!thumbnail.isVisible(), "auto-close resumes after the chooser");
    }
    {
        portal->response = 0;
        ResultThumbnail thumbnail(pixmap, path, {}, dir.path(), 0);
        choose(thumbnail);
        spin(250);
        require(thumbnail.isVisible(), "thumbnail waits for the choice");
        spin(400);
        require(!thumbnail.isVisible(), "choosing an application closes the thumbnail");
    }
    {
        portal->fail = true;
        ResultThumbnail thumbnail(pixmap, path, {}, dir.path(), 0);
        choose(thumbnail);
        spin(300);
        require(thumbnail.isVisible(), "a failing portal keeps the thumbnail");
    }
    worker.quit();
    worker.wait();
    delete portal;
    daemon.kill();
    daemon.waitForFinished(1000);
    std::puts("thumbnail portal tests passed");
    std::fflush(stdout);
    return 0;
}
#include "thumbnail_portal_test.moc"
