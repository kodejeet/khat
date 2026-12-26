#include "ipc/ProcessMatch.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace ProcessMatch {

namespace {
QString normalizePath(const QString &path)
{
    QString clean = QDir::cleanPath(path);
    const QString canonical = QFileInfo(clean).canonicalFilePath();
    return canonical.isEmpty() ? clean : canonical;
}

QSet<QString> normalizedSet(const QStringList &paths)
{
    QSet<QString> set;
    for (const QString &path : paths) {
        if (path.isEmpty()) {
            continue;
        }
        set.insert(QDir::cleanPath(path));
        const QString canonical = QFileInfo(path).canonicalFilePath();
        if (!canonical.isEmpty()) {
            set.insert(canonical);
        }
    }
    return set;
}

bool hasCmdlineArg(pid_t pid, const QByteArray &arg)
{
    QFile cmdline(QStringLiteral("/proc/%1/cmdline").arg(pid));
    if (!cmdline.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QList<QByteArray> parts = cmdline.readAll().split('\0');
    return parts.contains(arg);
}
} // namespace

QString executableForPid(pid_t pid, bool requireOwnUid)
{
    if (pid <= 0) {
        return QString();
    }
    if (requireOwnUid) {
        struct stat st {};
        const QByteArray procPath = QFile::encodeName(QStringLiteral("/proc/%1").arg(pid));
        if (::stat(procPath.constData(), &st) != 0 || st.st_uid != ::geteuid()) {
            return QString();
        }
    }
    const QString exeLink = QStringLiteral("/proc/%1/exe").arg(pid);
    QFileInfo info(exeLink);
    QString target = info.symLinkTarget();
    if (target.isEmpty()) {
        char buf[4096];
        const QByteArray encoded = QFile::encodeName(exeLink);
        const ssize_t n = ::readlink(encoded.constData(), buf, sizeof(buf) - 1);
        if (n <= 0) {
            return QString();
        }
        buf[n] = '\0';
        target = QFile::decodeName(buf);
    }
    constexpr auto kDeletedSuffix = " (deleted)";
    if (target.endsWith(QLatin1String(kDeletedSuffix))) {
        target.chop(static_cast<qsizetype>(std::char_traits<char>::length(kDeletedSuffix)));
    }
    return QDir::cleanPath(target);
}

bool pidMatchesExecutables(pid_t pid, const QStringList &allowedExecutables)
{
    const QSet<QString> allowed = normalizedSet(allowedExecutables);
    if (allowed.isEmpty()) {
        return false;
    }
    const QString exe = executableForPid(pid, true);
    if (exe.isEmpty()) {
        return false;
    }
    return allowed.contains(exe) || allowed.contains(normalizePath(exe));
}

QList<pid_t> findProcessesByExecutables(const QStringList &allowedExecutables)
{
    QList<pid_t> matches;
    const QSet<QString> allowed = normalizedSet(allowedExecutables);
    if (allowed.isEmpty()) {
        return matches;
    }
    const QDir procDir(QStringLiteral("/proc"));
    const QStringList entries = procDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::NoSort);
    const pid_t self = ::getpid();
    for (const QString &entry : entries) {
        bool ok = false;
        const pid_t pid = entry.toInt(&ok);
        if (!ok || pid <= 0 || pid == self) {
            continue;
        }
        const QString exe = executableForPid(pid, true);
        if (!exe.isEmpty() && (allowed.contains(exe) || allowed.contains(normalizePath(exe)))) {
            matches.append(pid);
        }
    }
    return matches;
}

QList<pid_t> findLegacyDaemons(const QString &expectedKhatPath)
{
    QList<pid_t> matches;
    for (const pid_t pid : findProcessesByExecutables({expectedKhatPath})) {
        if (hasCmdlineArg(pid, QByteArrayLiteral("--background"))) {
            matches.append(pid);
        }
    }
    return matches;
}

pid_t readLockFilePid(const QString &lockFilePath)
{
    QFile file(lockFilePath);
    if (!file.open(QIODevice::ReadOnly)) {
        return 0;
    }
    bool ok = false;
    const qint64 pid = file.readLine(64).trimmed().toLongLong(&ok);
    return (ok && pid > 0) ? static_cast<pid_t>(pid) : 0;
}

} // namespace ProcessMatch
