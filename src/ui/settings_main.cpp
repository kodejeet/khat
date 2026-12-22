#include "ui/SettingsWindow.h"

#include <QApplication>
#include <QIcon>
#include <QJsonDocument>
#include <QSocketNotifier>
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
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("khat"));
    app.setDesktopFileName(QStringLiteral("khat"));
    app.setWindowIcon(applicationIcon());
    if (app.arguments().value(1) != "--pipe")
        return 1;

    SettingsWindow window(nullptr, nullptr);
    QObject::connect(&window, &SettingsWindow::commandRequested, &app,
                     [&](const QJsonObject &command) {
        const auto line = QJsonDocument(command).toJson(QJsonDocument::Compact) + '\n';
        if (std::fwrite(line.constData(), 1, line.size(), stdout) != size_t(line.size())
            || std::fflush(stdout) != 0)
            app.quit();
    });
    QByteArray buffer;
    QSocketNotifier input(STDIN_FILENO, QSocketNotifier::Read);
    QObject::connect(&input, &QSocketNotifier::activated, &app, [&] {
        char bytes[8192];
        const auto n = ::read(STDIN_FILENO, bytes, sizeof(bytes));
        if (n < 0 && errno == EINTR)
            return;
        if (n <= 0) {
            app.quit();
            return;
        }
        buffer.append(bytes, n);
        while (true) {
            const auto end = buffer.indexOf('\n');
            if (end < 0)
                break;
            const auto snapshot = QJsonDocument::fromJson(buffer.first(end)).object();
            buffer.remove(0, end + 1);
            if (!window.applySnapshot(snapshot)) {
                app.exit(2);
                return;
            }
            if (snapshot.value("activate").toBool()) {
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
