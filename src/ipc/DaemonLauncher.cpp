#include "ipc/DaemonLauncher.h"

#include "ipc/IpcClient.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

namespace DaemonLauncher {

namespace {
bool isExecutableFile(const QString &path)
{
    if (path.isEmpty()) {
        return false;
    }
    const QFileInfo info(path);
    return info.exists() && info.isFile() && info.isExecutable();
}
} // namespace

QString resolveDaemonExecutable()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir::cleanPath(appDir + QStringLiteral("/../libexec/khat/khatd")),
        QDir::cleanPath(appDir + QStringLiteral("/khatd")),
#ifdef KHAT_DAEMON_PATH
        QStringLiteral(KHAT_DAEMON_PATH),
#endif
        QStandardPaths::findExecutable(QStringLiteral("khatd")),
    };
    for (const QString &candidate : candidates) {
        if (isExecutableFile(candidate)) {
            return QFileInfo(candidate).canonicalFilePath();
        }
    }
    return QString();
}

QString resolveSettingsExecutable()
{
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir::cleanPath(appDir + QStringLiteral("/../../bin/khat-settings")),
        QDir::cleanPath(appDir + QStringLiteral("/khat-settings")),
#ifdef KHAT_SETTINGS_PATH
        QStringLiteral(KHAT_SETTINGS_PATH),
#endif
        QStandardPaths::findExecutable(QStringLiteral("khat-settings")),
    };
    for (const QString &candidate : candidates) {
        if (isExecutableFile(candidate)) {
            return QFileInfo(candidate).canonicalFilePath();
        }
    }
    return QString();
}

void confirmDetachedLaunch(qint64 pid)
{
    const int descriptor = qEnvironmentVariableIntValue(kReadinessFdEnv);
    if (descriptor <= 0) {
        return;
    }
    ::signal(SIGPIPE, SIG_IGN);
    const QByteArray payload = QByteArrayLiteral("K") + QByteArray::number(pid) + '\n';
    while (::write(descriptor, payload.constData(), static_cast<size_t>(payload.size())) < 0
           && errno == EINTR) {}
    ::close(descriptor);
    ::unsetenv(kReadinessFdEnv);
}

void reportDetachedLaunchFailure()
{
    const int descriptor = qEnvironmentVariableIntValue(kReadinessFdEnv);
    if (descriptor <= 0) {
        return;
    }
    ::signal(SIGPIPE, SIG_IGN);
    while (::write(descriptor, "E", 1) < 0 && errno == EINTR) {}
    ::close(descriptor);
    ::unsetenv(kReadinessFdEnv);
}

LaunchOutcome launchDetached(const QString &socketPath,
                             const QString &daemonExecutable,
                             qint64 *pid,
                             QString *message,
                             int timeoutMs)
{
    if (pid) {
        *pid = 0;
    }
    if (Ipc::IpcClient::isDaemonReachable(socketPath, 250)) {
        return LaunchOutcome::AlreadyRunning;
    }
    if (!isExecutableFile(daemonExecutable)) {
        if (message) {
            *message = QStringLiteral("Cannot find the khatd background service binary.");
        }
        return LaunchOutcome::Failed;
    }

    int descriptors[2];
    if (::pipe(descriptors) != 0) {
        if (message) {
            *message = QStringLiteral("Could not create the readiness pipe: %1")
                           .arg(QString::fromLocal8Bit(std::strerror(errno)));
        }
        return LaunchOutcome::Failed;
    }

    const pid_t middle = ::fork();
    if (middle < 0) {
        if (message) {
            *message = QStringLiteral("Could not fork: %1")
                           .arg(QString::fromLocal8Bit(std::strerror(errno)));
        }
        ::close(descriptors[0]);
        ::close(descriptors[1]);
        return LaunchOutcome::Failed;
    }
    if (middle == 0) {
        ::setsid();
        const pid_t daemon = ::fork();
        if (daemon == 0) {
            ::close(descriptors[0]);
            const int nullDevice = ::open("/dev/null", O_RDWR);
            if (nullDevice >= 0) {
                ::dup2(nullDevice, STDIN_FILENO);
                ::dup2(nullDevice, STDOUT_FILENO);
                ::dup2(nullDevice, STDERR_FILENO);
                if (nullDevice > STDERR_FILENO) {
                    ::close(nullDevice);
                }
            }
            if (descriptors[1] != 3) {
                if (::dup2(descriptors[1], 3) < 0) {
                    _exit(126);
                }
                ::close(descriptors[1]);
            }
            ::setenv(kReadinessFdEnv, "3", 1);
            const QByteArray exePath = QFile::encodeName(daemonExecutable);
            QByteArray exeName = QFileInfo(daemonExecutable).fileName().toLocal8Bit();
            char *const arguments[] = {exeName.data(),
                                       const_cast<char *>("--foreground"), nullptr};
            ::execv(exePath.constData(), arguments);
            _exit(127);
        }
        _exit(daemon < 0 ? 126 : 0);
    }

    int status = 0;
    while (::waitpid(middle, &status, 0) < 0 && errno == EINTR) {}
    ::close(descriptors[1]);

    char payload[32] = {};
    pollfd ready{descriptors[0], POLLIN, 0};
    const QDeadlineTimer deadline(qBound(500, timeoutMs, 30000));
    int result = 0;
    do {
        const qint64 remaining = deadline.remainingTime();
        result = ::poll(&ready, 1, remaining > 0 ? static_cast<int>(remaining) : 0);
    } while (result < 0 && errno == EINTR && !deadline.hasExpired());

    const ssize_t received = result > 0
        ? ::read(descriptors[0], payload, sizeof(payload) - 1)
        : -1;
    ::close(descriptors[0]);

    if (result == 0) {
        if (message) {
            *message = QStringLiteral("Timed out waiting for khatd to start.");
        }
        return LaunchOutcome::Failed;
    }

    if (received >= 2 && payload[0] == 'K') {
        payload[received] = '\0';
        const qint64 startedPid = QByteArray(payload + 1).simplified().toLongLong();
        if (pid) {
            *pid = startedPid;
        }
        if (message) {
            *message = QStringLiteral("khat is running in the background (PID %1).").arg(startedPid);
        }
        return LaunchOutcome::Started;
    }
    if (received >= 1 && payload[0] == 'E') {
        if (message) {
            *message = QStringLiteral("khatd could not start in the background.");
        }
        return LaunchOutcome::Failed;
    }
    if (message) {
        *message = QStringLiteral("khatd exited before reporting readiness.");
    }
    return LaunchOutcome::Failed;
}

} // namespace DaemonLauncher
