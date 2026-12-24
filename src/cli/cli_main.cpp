#include "cli/CliCommands.h"
#include "cli/CliOutput.h"
#include "config/AppPaths.h"
#include "ipc/DaemonLauncher.h"
#include "ipc/IpcClient.h"
#include "ipc/IpcProtocol.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFileInfo>
#include <QTextStream>

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("khat"));
    QCoreApplication::setApplicationVersion(QStringLiteral(KHAT_VERSION));
    QCoreApplication::setOrganizationName(QStringLiteral("khat"));

    const AppPaths paths = AppPaths::defaults();
    const QString socketPath = Ipc::instanceSocketPath(paths.runtimeDir);
    const QStringList rawArgs = app.arguments().mid(1);

    // Subcommand dispatch when the first argument is not a legacy flag.
    if (!rawArgs.isEmpty() && !rawArgs.first().startsWith(QLatin1Char('-'))) {
        return CliCommands::runSubcommand(rawArgs, paths);
    }

    // Intercept top-level --help / -h and --version / -v (with optional --json)
    // so the full subcommand summary is always printed cleanly.
    if (rawArgs.contains(QStringLiteral("-h")) || rawArgs.contains(QStringLiteral("--help"))) {
        CliOutput::printHelp();
        return 0;
    }
    if (rawArgs.contains(QStringLiteral("-v")) || rawArgs.contains(QStringLiteral("--version"))) {
        CliOutput::printVersion(rawArgs.contains(QStringLiteral("--json")));
        return 0;
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("khat: minimal native Gmail notifications for GNOME"));
    parser.setSingleDashWordOptionMode(QCommandLineParser::ParseAsLongOptions);

    QCommandLineOption settingsOption(
        {QStringLiteral("s"), QStringLiteral("settings")},
        QStringLiteral("Open the settings window."));
    QCommandLineOption closeSettingsOption(
        QStringLiteral("close-settings"),
        QStringLiteral("Close Settings and keep checking mail in the background."));
    QCommandLineOption backgroundOption(
        {QStringLiteral("b"), QStringLiteral("background")},
        QStringLiteral("Run the background mail checker."));
    QCommandLineOption checkNowOption(
        {QStringLiteral("c"), QStringLiteral("check-now")},
        QStringLiteral("Check enabled accounts for new mail immediately."));
    QCommandLineOption exitOption(
        {QStringLiteral("e"), QStringLiteral("exit")},
        QStringLiteral("Stop the mail checker and close Settings."));
    QCommandLineOption foregroundOption(
        {QStringLiteral("f"), QStringLiteral("foreground")},
        QStringLiteral("With --background: do not detach from the terminal."));
    QCommandLineOption jsonOption(
        QStringLiteral("json"),
        QStringLiteral("Emit JSON output where supported."));
    parser.addOptions({settingsOption, closeSettingsOption, backgroundOption,
                       checkNowOption, exitOption, foregroundOption, jsonOption});
    if (!parser.parse(app.arguments())) {
        CliOutput::printError(parser.errorText(), rawArgs.contains(QStringLiteral("--json")),
                              Ipc::ExitCode::Usage);
        return static_cast<int>(Ipc::ExitCode::Usage);
    }

    const bool json = parser.isSet(jsonOption);
    const int selectedModes = parser.isSet(settingsOption) + parser.isSet(backgroundOption)
        + parser.isSet(checkNowOption) + parser.isSet(exitOption) + parser.isSet(closeSettingsOption);
    if (selectedModes > 1) {
        CliOutput::printError(
            QStringLiteral("--settings, --close-settings, --background, --check-now, and --exit are mutually exclusive."),
            json, Ipc::ExitCode::Usage);
        return static_cast<int>(Ipc::ExitCode::Usage);
    }
    if (parser.isSet(foregroundOption) && !parser.isSet(backgroundOption)) {
        CliOutput::printError(QStringLiteral("--foreground only applies to --background."),
                              json, Ipc::ExitCode::Usage);
        return static_cast<int>(Ipc::ExitCode::Usage);
    }

    if (parser.isSet(exitOption)) {
        return CliCommands::stopDaemonProcesses(paths, false, json);
    }
    if (parser.isSet(closeSettingsOption)) {
        if (!QFileInfo::exists(socketPath)) {
            return 0;
        }
        Ipc::IpcClient client(socketPath);
        QString error;
        if (!client.sendLegacyCommand(QStringLiteral("close-settings"), nullptr, &error)) {
            CliOutput::printError(error, json, Ipc::ExitCode::Unavailable);
            return static_cast<int>(Ipc::ExitCode::Unavailable);
        }
        return 0;
    }

    const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
    if (parser.isSet(backgroundOption) && parser.isSet(foregroundOption)) {
        return CliCommands::runForegroundDaemon(daemonExe);
    }

    if (selectedModes == 0 && KHAT_HAS_GUI == 0) {
        const bool running = Ipc::IpcClient::isDaemonReachable(socketPath, 250);
        if (json) {
            CliCommands::runSubcommand({QStringLiteral("status"), QStringLiteral("--json")}, paths);
            return 0;
        }
        CliOutput::printShortStatus(QStringLiteral(KHAT_VERSION), running, false);
        return 0;
    }

    if (parser.isSet(settingsOption) && KHAT_HAS_GUI == 0) {
        CliOutput::printError(
            QStringLiteral("GUI frontend (khat-settings) is not installed. "
                           "Re-run install.sh --both (or --gui) to install it."),
            json, Ipc::ExitCode::NotInstalled);
        return static_cast<int>(Ipc::ExitCode::NotInstalled);
    }

    if (parser.isSet(checkNowOption)) {
        QStringList sub{QStringLiteral("check")};
        if (json) {
            sub << QStringLiteral("--json");
        }
        return CliCommands::runSubcommand(sub, paths);
    }

    QString launchMessage;
    const auto outcome = DaemonLauncher::launchDetached(socketPath, daemonExe, nullptr, &launchMessage);
    if (outcome == DaemonLauncher::LaunchOutcome::Failed
        && !Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        CliOutput::printError(launchMessage, json, Ipc::ExitCode::Unavailable);
        return static_cast<int>(Ipc::ExitCode::Unavailable);
    }
    if (parser.isSet(backgroundOption) && outcome == DaemonLauncher::LaunchOutcome::Started) {
        CliOutput::printMessage(launchMessage, json);
        return 0;
    }

    const QString command = parser.isSet(backgroundOption)
        ? QStringLiteral("ping")
        : QStringLiteral("show-settings");
    Ipc::IpcClient client(socketPath);
    QString response;
    QString error;
    if (!client.sendLegacyCommand(command, &response, &error)) {
        CliOutput::printError(error, json, Ipc::ExitCode::Unavailable);
        return static_cast<int>(Ipc::ExitCode::Unavailable);
    }
    if (!response.isEmpty()) {
        CliOutput::printMessage(response, json);
    }
    return 0;
}
