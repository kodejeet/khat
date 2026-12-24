#pragma once

#include "config/AppPaths.h"

#include <QStringList>

namespace CliCommands {

int runSubcommand(const QStringList &args, const AppPaths &paths);
int stopDaemonProcesses(const AppPaths &paths, bool quiet = false, bool json = false);
int runForegroundDaemon(const QString &daemonExe);

} // namespace CliCommands
