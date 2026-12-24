#include "ipc/ServiceControl.h"

#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QStringList>

#include <utility>

ServiceControl::ServiceControl(QString systemctlPath, QString unitName)
    : m_systemctl(systemctlPath.isEmpty()
                      ? QStandardPaths::findExecutable(QStringLiteral("systemctl"))
                      : std::move(systemctlPath))
    , m_unitName(std::move(unitName))
{
}

bool ServiceControl::isAvailable() const
{
    if (m_systemctl.isEmpty()) {
        return false;
    }
    const QFileInfo info(m_systemctl);
    return info.exists() && info.isFile() && info.isExecutable();
}

bool ServiceControl::run(const QStringList &args, QString *stdoutText,
                         QString *stderrText, int *exitCode, int timeoutMs) const
{
    if (m_systemctl.isEmpty()) {
        if (stderrText) {
            *stderrText = QStringLiteral("systemctl is not available.");
        }
        if (exitCode) {
            *exitCode = -1;
        }
        return false;
    }

    QProcess process;
    process.start(m_systemctl, QStringList{QStringLiteral("--user")} + args);
    if (!process.waitForStarted(2000)) {
        if (stderrText) {
            *stderrText = QStringLiteral("Could not launch systemctl.");
        }
        if (exitCode) {
            *exitCode = -1;
        }
        return false;
    }
    if (!process.waitForFinished(timeoutMs)) {
        process.kill();
        process.waitForFinished(1000);
        if (stderrText) {
            *stderrText = QStringLiteral("systemctl timed out.");
        }
        if (exitCode) {
            *exitCode = -1;
        }
        return false;
    }

    if (stdoutText) {
        *stdoutText = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
    }
    if (stderrText) {
        *stderrText = QString::fromUtf8(process.readAllStandardError()).trimmed();
    }
    if (exitCode) {
        *exitCode = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    }
    return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

ServiceStatus ServiceControl::status() const
{
    ServiceStatus result;
    if (!isAvailable()) {
        result.error = QStringLiteral("systemctl is not available.");
        return result;
    }

    QString showOut;
    QString showErr;
    int code = -1;
    const bool ok = run(
        {QStringLiteral("show"),
         QStringLiteral("-p"), QStringLiteral("LoadState,ActiveState,UnitFileState,FragmentPath,ExecStart"),
         m_unitName},
        &showOut, &showErr, &code);
    if (!ok) {
        result.error = showErr.isEmpty()
            ? QStringLiteral("systemd user manager is unavailable.")
            : showErr;
        return result;
    }

    result.systemdAvailable = true;
    for (const QString &line : showOut.split(QLatin1Char('\n'))) {
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            continue;
        }
        const QString key = line.left(eq);
        const QString val = line.mid(eq + 1);
        if (key == QStringLiteral("LoadState")) {
            result.unitInstalled = (val == QStringLiteral("loaded"));
        } else if (key == QStringLiteral("ActiveState")) {
            result.active = (val == QStringLiteral("active") || val == QStringLiteral("activating")
                             || val == QStringLiteral("reloading"));
        } else if (key == QStringLiteral("UnitFileState")) {
            result.enabled = (val == QStringLiteral("enabled")
                              || val == QStringLiteral("enabled-runtime"));
        } else if (key == QStringLiteral("FragmentPath")) {
            result.fragmentPath = val;
        } else if (key == QStringLiteral("ExecStart")) {
            result.execStart = val;
        }
    }
    return result;
}

bool ServiceControl::enable(QString *error) const
{
    if (!isAvailable()) {
        if (error) {
            *error = QStringLiteral("systemd user services are not available on this system.");
        }
        return false;
    }
    daemonReload();
    QString stderrText;
    if (!run({QStringLiteral("enable"), m_unitName}, nullptr, &stderrText, nullptr)) {
        if (error) {
            *error = stderrText.isEmpty()
                ? QStringLiteral("Could not enable %1.").arg(m_unitName)
                : stderrText;
        }
        return false;
    }
    return true;
}

bool ServiceControl::disable(QString *error) const
{
    if (!isAvailable()) {
        if (error) {
            *error = QStringLiteral("systemd user services are not available on this system.");
        }
        return false;
    }
    QString stderrText;
    if (!run({QStringLiteral("disable"), m_unitName}, nullptr, &stderrText, nullptr)) {
        if (error) {
            *error = stderrText.isEmpty()
                ? QStringLiteral("Could not disable %1.").arg(m_unitName)
                : stderrText;
        }
        return false;
    }
    return true;
}

bool ServiceControl::start(QString *error) const
{
    QString stderrText;
    if (!run({QStringLiteral("start"), m_unitName}, nullptr, &stderrText, nullptr)) {
        if (error) {
            *error = stderrText.isEmpty()
                ? QStringLiteral("Could not start %1.").arg(m_unitName)
                : stderrText;
        }
        return false;
    }
    return true;
}

bool ServiceControl::stop(QString *error) const
{
    QString stderrText;
    if (!run({QStringLiteral("stop"), m_unitName}, nullptr, &stderrText, nullptr)) {
        if (error) {
            *error = stderrText.isEmpty()
                ? QStringLiteral("Could not stop %1.").arg(m_unitName)
                : stderrText;
        }
        return false;
    }
    return true;
}

bool ServiceControl::restart(QString *error) const
{
    QString stderrText;
    if (!run({QStringLiteral("restart"), m_unitName}, nullptr, &stderrText, nullptr)) {
        if (error) {
            *error = stderrText.isEmpty()
                ? QStringLiteral("Could not restart %1.").arg(m_unitName)
                : stderrText;
        }
        return false;
    }
    return true;
}

bool ServiceControl::tryRestart(QString *error) const
{
    QString stderrText;
    if (!run({QStringLiteral("try-restart"), m_unitName}, nullptr, &stderrText, nullptr)) {
        if (error) {
            *error = stderrText.isEmpty()
                ? QStringLiteral("Could not restart %1.").arg(m_unitName)
                : stderrText;
        }
        return false;
    }
    return true;
}

bool ServiceControl::daemonReload(QString *error) const
{
    QString stderrText;
    if (!run({QStringLiteral("daemon-reload")}, nullptr, &stderrText, nullptr)) {
        if (error) {
            *error = stderrText.isEmpty()
                ? QStringLiteral("Could not reload the systemd user daemon.")
                : stderrText;
        }
        return false;
    }
    return true;
}

bool ServiceControl::unitMatchesExecutable(const ServiceStatus &status,
                                           const QString &expectedExecutable) const
{
    if (!status.unitInstalled || expectedExecutable.isEmpty()) {
        return false;
    }
    const QString canonical = QFileInfo(expectedExecutable).canonicalFilePath();
    const QString target = canonical.isEmpty() ? expectedExecutable : canonical;
    return status.execStart.contains(expectedExecutable)
        || status.execStart.contains(target);
}
