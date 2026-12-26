#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include <sys/types.h>

namespace ProcessMatch {

// Reads /proc/<pid>/exe and strips any trailing " (deleted)" marker.
// Returns empty string when unreadable or not owned by the current user.
QString executableForPid(pid_t pid, bool requireOwnUid = true);

// Returns true when pid is owned by current UID and its resolved exe path
// matches one of allowedExecutables.
bool pidMatchesExecutables(pid_t pid, const QStringList &allowedExecutables);

// Finds all processes owned by the current UID (excluding self) whose exe
// matches one of allowedExecutables.
QList<pid_t> findProcessesByExecutables(const QStringList &allowedExecutables);

// Finds legacy v0.1.32 `khat` daemon processes whose exe matches expectedKhatPath
// AND whose cmdline contains "--background". Never matches unrelated binaries.
QList<pid_t> findLegacyDaemons(const QString &expectedKhatPath);

// Reads the PID from a QLockFile-format lock file (first line), or 0.
pid_t readLockFilePid(const QString &lockFilePath);

} // namespace ProcessMatch
