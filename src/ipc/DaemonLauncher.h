#pragma once

#include <QString>
#include <QtGlobal>

namespace DaemonLauncher {

inline constexpr const char kReadinessFdEnv[] = "KHAT_BACKGROUND_READINESS_FD";

enum class LaunchOutcome
{
    Started,
    AlreadyRunning,
    Failed,
};

QString resolveDaemonExecutable();
QString resolveSettingsExecutable();

LaunchOutcome launchDetached(const QString &socketPath,
                             const QString &daemonExecutable,
                             qint64 *pid = nullptr,
                             QString *message = nullptr,
                             int timeoutMs = 10000);

void confirmDetachedLaunch(qint64 pid);
void reportDetachedLaunchFailure();

} // namespace DaemonLauncher
