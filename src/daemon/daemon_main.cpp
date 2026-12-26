#include "app/AppController.h"
#include "app/SingleInstance.h"
#include "app/UiSession.h"
#include "app/UnixSignalHandler.h"
#include "config/AppPaths.h"
#include "daemon/DaemonCommandRouter.h"
#include "ipc/DaemonLauncher.h"
#include "ipc/IpcProtocol.h"
#include "ipc/ServiceControl.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextStream>

#include <csignal>

namespace {
bool runningUnderSystemdUnit()
{
    return qEnvironmentVariableIsSet("INVOCATION_ID");
}

int fail(const QString &message, int code = 1)
{
    QTextStream(stderr) << "khatd: " << message << '\n';
    return code;
}
} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("khatd"));
    QCoreApplication::setApplicationVersion(QStringLiteral(KHAT_VERSION));
    QCoreApplication::setOrganizationName(QStringLiteral("khat"));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("khatd: headless Gmail notification daemon for khat"));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption foregroundOption(
        {QStringLiteral("f"), QStringLiteral("foreground")},
        QStringLiteral("Run in the foreground (used by systemd and launchers)."));
    QCommandLineOption validateConfigOption(
        QStringLiteral("validate-config"),
        QStringLiteral("Validate config.json and optional oauth-client.json without starting the daemon."));
    QCommandLineOption jsonOption(
        QStringLiteral("json"),
        QStringLiteral("Emit JSON output (with --validate-config)."));
    parser.addOptions({foregroundOption, validateConfigOption, jsonOption});
    parser.process(app);

    const AppPaths paths = AppPaths::defaults();

    if (parser.isSet(validateConfigOption)) {
        QStringList errors;
        OAuthClientStatus client;
        const bool ok = AppController::validateFiles(paths, &errors, &client);
        if (parser.isSet(jsonOption)) {
            const QJsonObject payload{
                {QStringLiteral("valid"), ok},
                {QStringLiteral("configPath"), paths.configFile},
                {QStringLiteral("errors"), QJsonArray::fromStringList(errors)},
                {QStringLiteral("oauthClient"), QJsonObject{
                                                    {QStringLiteral("source"), client.source},
                                                    {QStringLiteral("path"), client.path},
                                                    {QStringLiteral("valid"), client.valid},
                                                    {QStringLiteral("error"), client.error},
                                                }},
            };
            QTextStream(stdout) << QJsonDocument(payload).toJson(QJsonDocument::Compact) << '\n';
        } else if (ok) {
            QTextStream(stdout) << "Configuration is valid (OAuth client: " << client.source << ").\n";
        } else {
            for (const QString &err : errors) {
                QTextStream(stderr) << "khatd: " << err << '\n';
            }
        }
        return ok ? static_cast<int>(Ipc::ExitCode::Ok)
                  : static_cast<int>(Ipc::ExitCode::ConfigError);
    }

    const bool detach = !parser.isSet(foregroundOption) && !runningUnderSystemdUnit()
        && !qEnvironmentVariableIsSet(DaemonLauncher::kReadinessFdEnv);
    const QString socketPath = Ipc::instanceSocketPath(paths.runtimeDir);
    if (detach) {
        qint64 pid = 0;
        QString message;
        const auto outcome = DaemonLauncher::launchDetached(
            socketPath, QCoreApplication::applicationFilePath(), &pid, &message);
        if (outcome == DaemonLauncher::LaunchOutcome::Failed) {
            return fail(message, static_cast<int>(Ipc::ExitCode::Error));
        }
        if (outcome == DaemonLauncher::LaunchOutcome::AlreadyRunning) {
            SingleInstance target(paths.runtimeDir);
            QString resp;
            QString err;
            if (target.sendCommand(QStringLiteral("ping"), &resp, &err)) {
                QTextStream(stdout) << resp << '\n';
                return 0;
            }
            return fail(err, static_cast<int>(Ipc::ExitCode::Unavailable));
        }
        QTextStream(stdout) << message << '\n';
        return 0;
    }

    SingleInstance instance(paths.runtimeDir);
    QString instanceError;
    if (!instance.acquire(&instanceError, QFileInfo(paths.stateFile).absolutePath())) {
        QString response;
        QString error;
        if (instance.sendCommand(QStringLiteral("ping"), &response, &error)) {
            QTextStream(stdout) << response << '\n';
            return 0;
        }
        DaemonLauncher::reportDetachedLaunchFailure();
        return fail(instanceError + QStringLiteral(" ") + error,
                    static_cast<int>(Ipc::ExitCode::Unavailable));
    }

    ::signal(SIGPIPE, SIG_IGN);

    UnixSignalHandler signalHandler;
    QString signalError;
    if (!signalHandler.install(&signalError)) {
        QTextStream(stderr) << "khatd: warning: " << signalError << '\n';
    }

    AppControllerOptions options;
    options.paths = paths;
    AppController controller(options);

    QString initializationError;
    if (!controller.initialize(&initializationError)) {
        DaemonLauncher::reportDetachedLaunchFailure();
        return fail(initializationError, static_cast<int>(Ipc::ExitCode::ConfigError));
    }

    ServiceControl serviceControl;
    DaemonCommandRouter *router = nullptr;
    UiSession uiSession(instance.socketPath(), [&router] {
        return router ? router->buildUiSnapshot() : QJsonObject{};
    });

    bool quitting = false;
    auto performQuit = [&] {
        if (quitting) {
            return;
        }
        quitting = true;
        instance.setCommandHandler({});
        instance.setJsonHandler({});
        instance.setStreamHandler({});
        uiSession.notifyDaemonQuitting();
        controller.shutdown();
        app.quit();
    };

    // Removing the account from config precedes asynchronous revocation and
    // keyring deletion. Keep the event loop alive until both have finished.
    enum class DeferredQuit { None, WindowClosed, Explicit };
    auto deferred = DeferredQuit::None;
    const auto requestQuit = [&] {
        if (controller.hasPendingRemovals())
            deferred = DeferredQuit::Explicit;
        else
            performQuit();
    };
    QObject::connect(&controller, &AppController::removalsFinished, &app, [&] {
        if (controller.hasPendingRemovals() || quitting)
            return;
        const bool stop = deferred == DeferredQuit::Explicit
            || (deferred == DeferredQuit::WindowClosed && !uiSession.isAttached()
                && !controller.configStore()->config().runInBackground);
        deferred = DeferredQuit::None;
        if (stop)
            performQuit();
    }, Qt::QueuedConnection);

    DaemonCommandRouter commandRouter(&controller, &uiSession, &serviceControl, requestQuit);
    {
        const QString selfDaemon = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        const QString prefix = QDir::cleanPath(QFileInfo(selfDaemon).absolutePath()
                                               + QStringLiteral("/../.."));
        commandRouter.setOwnershipPaths(
            selfDaemon,
            prefix + QStringLiteral("/bin/khat"));
    }
    router = &commandRouter;
    uiSession.setCommandHandler(
        [&commandRouter](const Ipc::IpcRequest &req, QJsonObject *data,
                         QString *message, QString *error, int *code) {
            return commandRouter.handleJsonRequest(req, data, message, error, code);
        });

    const auto scheduleUi = [&uiSession] { uiSession.schedulePublish(); };
    QObject::connect(&controller, &AppController::settingsChanged, &uiSession, scheduleUi);
    QObject::connect(controller.scheduler(), &SyncScheduler::scheduleChanged, &uiSession, scheduleUi);
    QObject::connect(controller.scheduler(), &SyncScheduler::runningChanged, &uiSession, scheduleUi);
    QObject::connect(controller.scheduler(), &SyncScheduler::checkStarted, &uiSession, scheduleUi);
    QObject::connect(controller.scheduler(), &SyncScheduler::checkFinished, &uiSession, scheduleUi);
    QObject::connect(controller.connectivityMonitor(), &ConnectivityMonitor::stateChanged,
                     &uiSession, scheduleUi);

    // When Run in background is disabled, closing the Settings window cleanly
    // stops khatd as well (exit 0 so systemd Restart=on-failure does not respawn).
    QObject::connect(&uiSession, &UiSession::sessionClosed, &app, [&] {
        if (quitting || controller.configStore()->config().runInBackground
            || deferred == DeferredQuit::Explicit)
            return;
        if (controller.hasPendingRemovals())
            deferred = DeferredQuit::WindowClosed;
        else
            performQuit();
    });

    instance.setCommandHandler(
        [&commandRouter](const QString &cmd, QString *msg) {
            return commandRouter.handleLegacyCommand(cmd, msg);
        });
    instance.setJsonHandler(
        [&commandRouter](const Ipc::IpcRequest &req, QJsonObject *data,
                         QString *msg, QString *err, int *code) {
            return commandRouter.handleJsonRequest(req, data, msg, err, code);
        });
    instance.setStreamHandler(
        [&commandRouter](QLocalSocket *socket, const Ipc::IpcRequest &req, QString *err) {
            return commandRouter.handleStreamRequest(socket, req, err);
        });

    QObject::connect(&signalHandler, &UnixSignalHandler::terminationRequested, &app,
                     [&](int) { performQuit(); });
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &controller,
                     &AppController::shutdown);

    DaemonLauncher::confirmDetachedLaunch(app.applicationPid());
    return app.exec();
}
