#include "ui/SettingsWindow.h"
#include "ui/SettingsStyle.h"

#include <QApplication>
#include <QFont>
#include <QIcon>
#include <QJsonDocument>
#include <QSocketNotifier>
#include <QStyleHints>
#include <QTimer>
#include <cerrno>
#include <cstdio>
#include <unistd.h>

namespace {
QIcon applicationIcon()
{
    const QIcon themed = QIcon::fromTheme(QStringLiteral("khat"));
    if (!themed.isNull()) {
        return themed;
    }

    QIcon fallback;
    for (const int size : {16, 24, 32, 48, 64, 128, 256, 512}) {
        fallback.addFile(QStringLiteral(":/icons/khat-%1.png").arg(size),
                         QSize(size, size));
    }
    return fallback;
}

} // namespace

int main(int argc, char **argv)
{
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    QApplication::setStyle(QStringLiteral("Fusion"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    app.styleHints()->setColorScheme(Qt::ColorScheme::Dark);
#endif
    app.setPalette(SettingsStyle::darkPalette());
    QFont base = app.font();
    if (base.pointSizeF() > 0 && base.pointSizeF() < 10.5) {
        base.setPointSizeF(10.5);
    }
    SettingsStyle::applyCleanFont(base);
    app.setFont(base);
    app.setApplicationName(QStringLiteral("khat-settings"));
    app.setApplicationDisplayName(QStringLiteral("khat-settings"));
    // Keep the desktop entry so GNOME associates the window with its launcher.
    app.setDesktopFileName(QStringLiteral("khat"));
    app.setWindowIcon(applicationIcon());
    if (app.arguments().value(1) != "--pipe")
        return 1;

    SettingsWindow window;
    const auto send = [&](const QJsonObject &command) {
        const auto line = QJsonDocument(command).toJson(QJsonDocument::Compact) + '\n';
        if (std::fwrite(line.constData(), 1, line.size(), stdout) != size_t(line.size())
            || std::fflush(stdout) != 0)
            app.exit(1);
    };
    QObject::connect(&window, &SettingsWindow::commandRequested, &app, send);
    qint64 shown = 0;
    QObject::connect(&window, &SettingsWindow::closed, &app, [&] {
        send({{"action", "closed"}, {"activation", shown}});
        app.exit(0);
    });

    // Do not keep a hidden GUI alive if startup stalls before the first open.
    QTimer startup;
    startup.setSingleShot(true);
    QObject::connect(&startup, &QTimer::timeout, &app, [&] { app.exit(2); });
    startup.start(10000);
    QByteArray buffer;
    QSocketNotifier input(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&input, &QSocketNotifier::activated, &app, [&] {
        char bytes[8192];
        const auto n = ::read(STDIN_FILENO, bytes, sizeof(bytes));
        if (n < 0 && errno == EINTR)
            return;
        if (n <= 0) {
            app.exit(0);
            return;
        }
        buffer.append(bytes, n);
        while (true) {
            const auto end = buffer.indexOf('\n');
            if (end < 0)
                break;
            if (end > 1024 * 1024) {
                app.exit(2);
                return;
            }
            const auto snapshot = QJsonDocument::fromJson(buffer.first(end)).object();
            buffer.remove(0, end + 1);
            if ((startup.isActive() && !snapshot.value("activate").toBool())
                || !window.applySnapshot(snapshot)) {
                app.exit(2);
                return;
            }
            if (snapshot.value("activate").toBool()) {
                startup.stop();
                shown = snapshot.value("activation").toInteger();
                window.showNormal();
                window.raise();
                window.activateWindow();
            }
        }
        if (buffer.size() > 1024 * 1024)
            app.exit(2);
    });
    return app.exec();
}
