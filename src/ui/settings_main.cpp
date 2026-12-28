#include "ui/SettingsStyle.h"
#include "ui/SettingsWindow.h"

#include "config/AppPaths.h"
#include "ipc/DaemonLauncher.h"
#include "ipc/IpcClient.h"
#include "ipc/IpcProtocol.h"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QFont>
#include <QIcon>
#include <QJsonObject>
#include <QPointer>
#include <QSocketNotifier>
#include <QStyleHints>
#include <QTimer>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <memory>
#include <unistd.h>

namespace {
int g_sigPipe[2] = {-1, -1};

void handleTerminationSignal(int)
{
    if (g_sigPipe[1] >= 0) {
        const char byte = 1;
        while (::write(g_sigPipe[1], &byte, 1) < 0 && errno == EINTR) {}
    }
}

QIcon applicationIcon()
{
    const QIcon themed = QIcon::fromTheme(QStringLiteral("khat"));
    if (!themed.isNull()) {
        return themed;
    }

    QIcon fallback;
    for (const int size : {16, 22, 24, 32, 48, 64, 128, 256, 512}) {
        fallback.addFile(QStringLiteral(":/icons/khat-%1.png").arg(size),
                         QSize(size, size));
    }
    return fallback;
}
} // namespace

int main(int argc, char **argv)
{
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("khat-settings"));
    app.setApplicationDisplayName(QStringLiteral("khat-settings"));
    app.setApplicationVersion(QStringLiteral(KHAT_VERSION));
    // Keep the desktop entry so GNOME associates the window with its launcher.
    app.setDesktopFileName(QStringLiteral("khat"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("khat Settings"));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption socketOption(
        QStringLiteral("socket"),
        QStringLiteral("Connect to a specific khatd Unix socket."),
        QStringLiteral("path"));
    parser.addOption(socketOption);
    parser.process(app);

    const QString socketPath = parser.isSet(socketOption)
        ? parser.value(socketOption)
        : Ipc::instanceSocketPath(AppPaths::defaults().runtimeDir);

    // Ensure khatd is running BEFORE creating any window.
    if (!Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
        QString launchErr;
        const auto outcome = DaemonLauncher::launchDetached(socketPath, daemonExe, nullptr, &launchErr);
        if (outcome == DaemonLauncher::LaunchOutcome::Failed
            && !Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
            qWarning("khat-settings: %s", qPrintable(launchErr));
            return static_cast<int>(Ipc::ExitCode::Unavailable);
        }
    }

    Ipc::IpcClient client(socketPath);
    client.setMaxLineBytes(Ipc::kMaxUiSnapshotBytes);
    QString connectErr;
    if (!client.connectAndSend({Ipc::kProtocolVersion, 1, QStringLiteral("ui.attach"), {}},
                               3000, &connectErr)) {
        qWarning("khat-settings: %s", qPrintable(connectErr));
        return static_cast<int>(Ipc::ExitCode::Unavailable);
    }

    std::unique_ptr<SettingsWindow> window;
    QPointer<Ipc::IpcClient> notifyClient;
    qint64 shownActivation = 0;
    qint64 attachId = 1;
    qint64 nextId = 2;
    bool attached = false;
    bool closingByDaemon = false;
    bool closingByUser = false;
    bool reconnected = false;

    std::unique_ptr<QSocketNotifier> signalNotifier;
    if (::pipe(g_sigPipe) == 0) {
        ::fcntl(g_sigPipe[0], F_SETFL, O_NONBLOCK);
        ::fcntl(g_sigPipe[1], F_SETFL, O_NONBLOCK);
        ::fcntl(g_sigPipe[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(g_sigPipe[1], F_SETFD, FD_CLOEXEC);
        ::signal(SIGTERM, handleTerminationSignal);
        ::signal(SIGINT, handleTerminationSignal);
        signalNotifier = std::make_unique<QSocketNotifier>(
            g_sigPipe[0], QSocketNotifier::Read, &app);
        QObject::connect(signalNotifier.get(), &QSocketNotifier::activated, &app, [&] {
            char buf[32];
            while (::read(g_sigPipe[0], buf, sizeof(buf)) > 0) {}
            closingByDaemon = true;
            client.closeGracefully();
            window.reset();
            app.exit(0);
        });
    }

    auto ensureWindow = [&] {
        if (window) {
            return;
        }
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
        app.setWindowIcon(applicationIcon());

        window = std::make_unique<SettingsWindow>();
        QObject::connect(window.get(), &SettingsWindow::commandRequested, &app,
                         [&](const QJsonObject &command) {
                             const QString action = command.value(QStringLiteral("action")).toString();
                             Ipc::IpcRequest req;
                             req.id = nextId++;
                             if (action == QStringLiteral("add")) {
                                 req.cmd = QStringLiteral("account.add");
                                 req.args = {{QStringLiteral("wait"), false}};
                             } else if (action == QStringLiteral("reauthorize")) {
                                 req.cmd = QStringLiteral("account.reauthorize");
                                 req.args = {{QStringLiteral("account"), command.value(QStringLiteral("id"))},
                                             {QStringLiteral("wait"), false}};
                             } else if (action == QStringLiteral("cancel")) {
                                 req.cmd = QStringLiteral("account.cancel");
                             } else if (action == QStringLiteral("remove")) {
                                 req.cmd = QStringLiteral("account.remove");
                                 req.args = {{QStringLiteral("account"), command.value(QStringLiteral("id"))}};
                             } else if (action == QStringLiteral("check")) {
                                 req.cmd = QStringLiteral("sync.check");
                                 if (command.contains(QStringLiteral("id"))) {
                                     req.args = {{QStringLiteral("account"), command.value(QStringLiteral("id"))}};
                                 }
                             } else if (action == QStringLiteral("config_patch")) {
                                 req.cmd = QStringLiteral("config.set");
                                 req.args = {{QStringLiteral("patch"), command.value(QStringLiteral("patch"))}};
                             } else if (action == QStringLiteral("account_update")) {
                                 req.cmd = QStringLiteral("account.update");
                                 req.args = {{QStringLiteral("account"), command.value(QStringLiteral("id"))},
                                             {QStringLiteral("patch"), command.value(QStringLiteral("patch"))}};
                             } else if (action == QStringLiteral("notifications")) {
                                 req.cmd = QStringLiteral("config.set");
                                 req.args = {{QStringLiteral("patch"),
                                              QJsonObject{{QStringLiteral("notifications"),
                                                           command.value(QStringLiteral("notifications"))}}}};
                             } else if (action == QStringLiteral("pause")) {
                                 req.cmd = QStringLiteral("service.pause");
                             } else if (action == QStringLiteral("resume")) {
                                 req.cmd = QStringLiteral("service.resume");
                             } else if (action == QStringLiteral("pubsub_pause")) {
                                 req.cmd = QStringLiteral("pubsub.pause");
                             } else if (action == QStringLiteral("pubsub_resume")) {
                                 req.cmd = QStringLiteral("pubsub.resume");
                             } else if (action == QStringLiteral("autostart")) {
                                 req.cmd = QStringLiteral("service.autostart");
                                 req.args = {{QStringLiteral("action"), command.value(QStringLiteral("value"))}};
                             } else if (action == QStringLiteral("quit")) {
                                 closingByDaemon = true;
                                 req.cmd = QStringLiteral("service.quit");
                                 QTimer::singleShot(300, &app, [&] { app.exit(0); });
                             } else if (action == QStringLiteral("test_notification")) {
                                 // notify.test is a streaming IPC command; run it on a short-lived
                                 // QObject-parented client and destroy it via deleteLater() so we
                                 // never free the emitter while its signal is still on the stack.
                                 if (notifyClient) {
                                     QPointer<Ipc::IpcClient> previous = notifyClient;
                                     notifyClient.clear();
                                     previous->disconnect(&app);
                                     previous->abort();
                                     previous->deleteLater();
                                 }
                                 auto *nc = new Ipc::IpcClient(socketPath, &app);
                                 nc->setMaxLineBytes(Ipc::kMaxCliResponseBytes);
                                 notifyClient = nc;
                                 const QPointer<Ipc::IpcClient> safeNc(nc);
                                 auto finishNotify = [&, safeNc](bool ok, const QString &text) {
                                     if (notifyClient != safeNc) {
                                         return;
                                     }
                                     notifyClient.clear();
                                     if (window) {
                                         window->showTestNotificationResult(ok, text);
                                     }
                                     if (safeNc) {
                                         safeNc->disconnect(&app);
                                         safeNc->abort();
                                         safeNc->deleteLater();
                                     }
                                 };
                                 QObject::connect(nc, &Ipc::IpcClient::replyReceived, &app,
                                                  [finishNotify](const Ipc::IpcMessage &reply) {
                                                      finishNotify(
                                                          reply.ok,
                                                          reply.ok ? (reply.message.isEmpty()
                                                                          ? QStringLiteral("Test notification sent.")
                                                                          : reply.message)
                                                                   : reply.error);
                                                  });
                                 QObject::connect(nc, &Ipc::IpcClient::protocolError, &app,
                                                  [finishNotify](const QString &err) {
                                                      finishNotify(false, err);
                                                  });
                                 QObject::connect(nc, &Ipc::IpcClient::disconnected, &app,
                                                  [finishNotify](bool) {
                                                      finishNotify(
                                                          false, QStringLiteral("Daemon disconnected."));
                                                  });
                                 QString err;
                                 if (!nc->connectAndSend({Ipc::kProtocolVersion, 1,
                                                          QStringLiteral("notify.test"), {}},
                                                         2000, &err)) {
                                     finishNotify(false, err);
                                 }
                                 return;
                             } else {
                                 return;
                             }
                             QString sendErr;
                             if (!client.sendMessage(req, &sendErr)) {
                                 qWarning("khat-settings: %s", qPrintable(sendErr));
                             }
                         });

        QObject::connect(window.get(), &SettingsWindow::closed, &app, [&] {
            if (closingByDaemon || closingByUser) {
                app.exit(0);
                return;
            }
            closingByUser = true;
            client.sendMessage({Ipc::kProtocolVersion, nextId++, QStringLiteral("ui.close"),
                                {{QStringLiteral("activation"), shownActivation}}});
            client.closeGracefully();
            QTimer::singleShot(150, &app, [&] { app.exit(0); });
        });
    };

    QTimer startup;
    startup.setSingleShot(true);
    QObject::connect(&startup, &QTimer::timeout, &app, [&] { app.exit(2); });
    startup.start(10000);

    QObject::connect(&client, &Ipc::IpcClient::replyReceived, &app,
                     [&](const Ipc::IpcMessage &msg) {
                         if (!attached && msg.id == attachId) {
                             if (!msg.ok) {
                                 app.exit(2);
                                 return;
                             }
                             // If another khat-settings already owns the window, exit
                             // immediately WITHOUT instantiating Qt widgets.
                             if (msg.data.value(QStringLiteral("already_open")).toBool()) {
                                 closingByDaemon = true;
                                 client.closeGracefully();
                                 QTimer::singleShot(50, &app, [&] { app.exit(0); });
                                 return;
                             }
                             attached = true;
                             shownActivation = msg.data.value(QStringLiteral("activation")).toInteger();
                         } else if (!msg.ok && window) {
                             window->showCommandError(msg.error);
                             qWarning("khat-settings: command failed: %s", qPrintable(msg.error));
                         }
                     });

    QObject::connect(&client, &Ipc::IpcClient::eventReceived, &app,
                     [&](const Ipc::IpcMessage &msg) {
                         if (msg.event == QStringLiteral("snapshot")) {
                             const QJsonObject snapshot = msg.data;
                             if (!window && !snapshot.value(QStringLiteral("activate")).toBool()) {
                                 app.exit(2);
                                 return;
                             }
                             ensureWindow();
                             if (!window->applySnapshot(snapshot)) {
                                 app.exit(2);
                                 return;
                             }
                             if (snapshot.value(QStringLiteral("activate")).toBool()) {
                                 startup.stop();
                                 shownActivation = snapshot.value(QStringLiteral("activation")).toInteger();
                                 window->showNormal();
                                 window->raise();
                                 window->activateWindow();
                             }
                         } else if (msg.event == QStringLiteral("activate") && window) {
                             shownActivation = msg.data.value(QStringLiteral("activation")).toInteger();
                             window->showNormal();
                             window->raise();
                             window->activateWindow();
                         } else if (msg.event == QStringLiteral("close")
                                    || msg.event == QStringLiteral("closing")) {
                             closingByDaemon = true;
                             client.closeGracefully();
                             if (msg.event == QStringLiteral("closing")) {
                                 window.reset();
                                 app.exit(0);
                             } else {
                                 QTimer::singleShot(50, &app, [&] { app.exit(0); });
                             }
                         }
                     });

    QObject::connect(&client, &Ipc::IpcClient::protocolError, &app, [&](const QString &err) {
        qWarning("khat-settings: %s", qPrintable(err));
        app.exit(2);
    });

    QObject::connect(&client, &Ipc::IpcClient::disconnected, &app, [&](bool expected) {
        if (expected || closingByDaemon || closingByUser) {
            app.exit(0);
            return;
        }
        if (reconnected) {
            app.exit(1);
            return;
        }
        reconnected = true;
        // Bounded single reconnect attempt in case khatd restarted cleanly.
        QTimer::singleShot(400, &app, [&] {
            if (closingByDaemon || closingByUser) {
                return;
            }
            attached = false;
            attachId = nextId++;
            if (!Ipc::IpcClient::isDaemonReachable(socketPath, 500)
                || !client.connectAndSend({Ipc::kProtocolVersion, attachId,
                                           QStringLiteral("ui.attach"), {}},
                                          1500)) {
                app.exit(1);
            }
        });
    });

    const int rc = app.exec();
    signalNotifier.reset();
    ::signal(SIGTERM, SIG_DFL);
    ::signal(SIGINT, SIG_DFL);
    if (g_sigPipe[0] >= 0) {
        ::close(g_sigPipe[0]);
        g_sigPipe[0] = -1;
    }
    if (g_sigPipe[1] >= 0) {
        ::close(g_sigPipe[1]);
        g_sigPipe[1] = -1;
    }
    return rc;
}
