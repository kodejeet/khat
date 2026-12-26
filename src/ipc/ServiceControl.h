#pragma once

#include <QString>

#include <functional>

class QObject;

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
    void statusAsync(QObject *context, std::function<void(ServiceStatus)> callback) const;

    bool enable(QString *error = nullptr) const;
    bool disable(QString *error = nullptr) const;
    void setEnabledAsync(bool enable, QObject *context,
                         std::function<void(bool ok, const QString &error)> callback) const;
    bool start(QString *error = nullptr) const;
    bool stop(QString *error = nullptr) const;
    bool restart(QString *error = nullptr) const;
    bool tryRestart(QString *error = nullptr) const;
    bool daemonReload(QString *error = nullptr) const;

    // Extracts the exact executable path from systemctl's ExecStart output or a
    // raw unit ExecStart= line (handles quoting and systemd escapes).
    static QString parseExecStartExecutable(const QString &execStart);
    static ServiceStatus parseShowOutput(const QString &showOut);

    // Returns true only when the unit's parsed executable matches expectedExecutable
    // exactly after canonicalization (never substring matching).
    bool unitMatchesExecutable(const ServiceStatus &status,
                               const QString &expectedExecutable) const;
    // Use effective ExecStart. A matching fragment can have a foreign drop-in.
    bool ownsUnit(const ServiceStatus &status, const QString &daemonExe,
                  const QString &legacyCliExe) const;

private:
    bool run(const QStringList &args, QString *stdoutText, QString *stderrText,
             int *exitCode, int timeoutMs = 4000) const;

    QString m_systemctl;
    QString m_unitName;
};
