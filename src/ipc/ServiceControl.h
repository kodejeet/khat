#pragma once

#include <QString>

struct ServiceStatus
{
    bool systemdAvailable = false;
    bool unitInstalled = false;
    bool enabled = false;
    bool active = false;
    QString fragmentPath;
    QString execStart;
    QString error;
};

// Thin wrapper around `systemctl --user` for the khat.service user unit.
// Accepts an injected systemctl binary path for isolated unit tests.
class ServiceControl
{
public:
    explicit ServiceControl(QString systemctlPath = {}, QString unitName = QStringLiteral("khat.service"));

    bool isAvailable() const;
    ServiceStatus status() const;

    bool enable(QString *error = nullptr) const;
    bool disable(QString *error = nullptr) const;
    bool start(QString *error = nullptr) const;
    bool stop(QString *error = nullptr) const;
    bool restart(QString *error = nullptr) const;
    bool tryRestart(QString *error = nullptr) const;
    bool daemonReload(QString *error = nullptr) const;

    // Returns true when the installed/active unit points to expectedExecutable.
    bool unitMatchesExecutable(const ServiceStatus &status,
                               const QString &expectedExecutable) const;

private:
    bool run(const QStringList &args, QString *stdoutText, QString *stderrText,
             int *exitCode, int timeoutMs = 4000) const;

    QString m_systemctl;
    QString m_unitName;
};
