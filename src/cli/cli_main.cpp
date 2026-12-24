#include "config/AppPaths.h"
#include "ipc/DaemonLauncher.h"
#include "ipc/IpcClient.h"
#include "ipc/IpcProtocol.h"
#include "ipc/ProcessMatch.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QTextStream>
#include <QThread>

#include <csignal>
#include <unistd.h>

namespace {
int fail(const QString &message, Ipc::ExitCode code = Ipc::ExitCode::Error)
{
    QTextStream(stderr) << "khat: " << message << '\n';
    return static_cast<int>(code);
}

QString resolveLegacyKhatPath()
{
    return QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
}

QList<pid_t> matchingDaemonPids(const QString &daemonExe, const QString &selfExe)
{
    QList<pid_t> pids;
    if (!daemonExe.isEmpty()) {
        pids.append(ProcessMatch::findProcessesByExecutables({daemonExe}));
    }
    if (!selfExe.isEmpty()) {
        for (const pid_t pid : ProcessMatch::findLegacyDaemons(selfExe)) {
            if (!pids.contains(pid)) {
                pids.append(pid);
            }
        }
    }
    return pids;
}

int stopKhat(const AppPaths &paths)
{
    bool confirmedRunning = false;
    bool socketWasPresent = false;
    const QString socketPath = Ipc::instanceSocketPath(paths.runtimeDir);
    Ipc::IpcClient client(socketPath);

    if (QFileInfo::exists(socketPath)) {
        socketWasPresent = true;
        QString response;
        QString error;
        confirmedRunning = client.sendLegacyCommand(QStringLiteral("quit"), &response, &error, 3000);
        const QDeadlineTimer deadline(3000);
        while (deadline.remainingTime() > 0 && QFileInfo::exists(socketPath)) {
            QThread::msleep(100);
        }
    }

    const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
    const QString selfExe = resolveLegacyKhatPath();
    QList<pid_t> targets = matchingDaemonPids(daemonExe, selfExe);
    if (targets.isEmpty() && !confirmedRunning && socketWasPresent
        && QFileInfo::exists(socketPath)) {
        QTextStream(stdout) << "khat is not running.\n";
        return 0;
    }

    const bool ranAnywhere = confirmedRunning || !targets.isEmpty() || socketWasPresent;
    for (const pid_t pid : targets) {
        ::kill(pid, SIGTERM);
    }

    const QDeadlineTimer gracefulDeadline(3000);
    while (!targets.isEmpty() && gracefulDeadline.remainingTime() > 0) {
        QThread::msleep(150);
        targets = matchingDaemonPids(daemonExe, selfExe);
    }

    int forced = 0;
    for (const pid_t pid : targets) {
        ::kill(pid, SIGKILL);
        ++forced;
    }
    const QDeadlineTimer killDeadline(2000);
    while (!matchingDaemonPids(daemonExe, selfExe).isEmpty() && killDeadline.remainingTime() > 0) {
        QThread::msleep(150);
    }

    if (!ranAnywhere) {
        QTextStream(stdout) << "khat is not running.\n";
        return 0;
    }
    QTextStream(stdout) << "khat stopped.\n";
    if (forced > 0) {
        QTextStream(stdout) << "khat had to force-kill " << forced << " process(es).\n";
    }
    return 0;
}

int runForegroundDaemon(const QString &daemonExe)
{
    if (daemonExe.isEmpty()) {
        return fail(QStringLiteral("Cannot find the khatd background service binary."),
                    Ipc::ExitCode::Unavailable);
    }
    const QByteArray exePath = QFile::encodeName(daemonExe);
    QByteArray exeName = QFileInfo(daemonExe).fileName().toLocal8Bit();
    char *const arguments[] = {exeName.data(), const_cast<char *>("--foreground"), nullptr};
    ::execv(exePath.constData(), arguments);
    return fail(QStringLiteral("Failed to execute khatd."), Ipc::ExitCode::Unavailable);
}
} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("khat"));
    QCoreApplication::setApplicationVersion(QStringLiteral(KHAT_VERSION));
    QCoreApplication::setOrganizationName(QStringLiteral("khat"));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("khat: minimal native Gmail notifications for GNOME"));
    parser.addHelpOption();
    parser.addVersionOption();

    QCommandLineOption settingsOption(
        {QStringLiteral("s"), QStringLiteral("settings")},
        QStringLiteral("Open the settings window."));
    QCommandLineOption closeSettingsOption(
        QStringLiteral("close-settings"),
        QStringLiteral("Close Settings and keep checking mail in the background."));
    QCommandLineOption backgroundOption(
        {QStringLiteral("b"), QStringLiteral("background")},
        QStringLiteral("Run the background mail checker (detached unless --foreground is given)."));
    QCommandLineOption checkNowOption(
        {QStringLiteral("c"), QStringLiteral("check-now")},
        QStringLiteral("Check enabled accounts for new mail immediately."));
    QCommandLineOption exitOption(
        {QStringLiteral("e"), QStringLiteral("exit")},
        QStringLiteral("Stop the mail checker and close Settings."));
    QCommandLineOption foregroundOption(
        {QStringLiteral("f"), QStringLiteral("foreground")},
        QStringLiteral("With --background: do not detach from the terminal."));
    parser.addOptions({settingsOption, closeSettingsOption, backgroundOption,
                       checkNowOption, exitOption, foregroundOption});
    parser.process(app);

    const int selectedModes = parser.isSet(settingsOption) + parser.isSet(backgroundOption)
        + parser.isSet(checkNowOption) + parser.isSet(exitOption) + parser.isSet(closeSettingsOption);
    if (selectedModes > 1) {
        return fail(QStringLiteral("--settings, --close-settings, --background, --check-now, and --exit "
                                   "are mutually exclusive."),
                    Ipc::ExitCode::Usage);
    }
    if (parser.isSet(foregroundOption) && !parser.isSet(backgroundOption)) {
        return fail(QStringLiteral("--foreground only applies to --background."),
                    Ipc::ExitCode::Usage);
    }

    const AppPaths paths = AppPaths::defaults();
    const QString socketPath = Ipc::instanceSocketPath(paths.runtimeDir);
    Ipc::IpcClient client(socketPath);

    if (parser.isSet(exitOption)) {
        return stopKhat(paths);
    }
    if (parser.isSet(closeSettingsOption)) {
        if (!QFileInfo::exists(socketPath)) {
            return 0;
        }
        QString error;
        return client.sendLegacyCommand(QStringLiteral("close-settings"), nullptr, &error)
            ? 0
            : fail(error, Ipc::ExitCode::Unavailable);
    }

    const QString daemonExe = DaemonLauncher::resolveDaemonExecutable();
    if (parser.isSet(backgroundOption) && parser.isSet(foregroundOption)) {
        return runForegroundDaemon(daemonExe);
    }

    if (selectedModes == 0 && KHAT_HAS_GUI == 0) {
        const bool running = Ipc::IpcClient::isDaemonReachable(socketPath, 250);
        QTextStream out(stdout);
        out << "khat " << QStringLiteral(KHAT_VERSION) << " (CLI-only)\n"
            << "Daemon: " << (running ? "running" : "stopped") << '\n'
            << "Run 'khat --help' for available options.\n";
        return 0;
    }

    if (parser.isSet(settingsOption) && KHAT_HAS_GUI == 0) {
        return fail(QStringLiteral("GUI frontend (khat-settings) is not installed. "
                                   "Re-run install.sh --both (or --gui) to install it."),
                    Ipc::ExitCode::NotInstalled);
    }

    QString launchMessage;
    const auto outcome = DaemonLauncher::launchDetached(socketPath, daemonExe, nullptr, &launchMessage);
    if (outcome == DaemonLauncher::LaunchOutcome::Failed
        && !Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        return fail(launchMessage, Ipc::ExitCode::Unavailable);
    }
    if (parser.isSet(backgroundOption) && outcome == DaemonLauncher::LaunchOutcome::Started) {
        QTextStream(stdout) << launchMessage << '\n';
        return 0;
    }

    QString command = QStringLiteral("ping");
    if (parser.isSet(checkNowOption)) {
        command = QStringLiteral("check-now");
    } else if (parser.isSet(settingsOption) || selectedModes == 0) {
        command = QStringLiteral("show-settings");
    }

    QString response;
    QString error;
    if (!client.sendLegacyCommand(command, &response, &error)) {
        return fail(error, Ipc::ExitCode::Unavailable);
    }
    if (!response.isEmpty()) {
        QTextStream(stdout) << response << '\n';
    }
    return 0;
}
