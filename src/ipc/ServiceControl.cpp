#include "ipc/ServiceControl.h"

#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringList>
#include <QTimer>

#include <utility>

namespace {
QString canonicalOrClean(const QString &path)
{
    if (path.isEmpty()) {
        return QString();
    }
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? QDir::cleanPath(path) : canonical;
}

QString unescapeSystemdToken(const QString &raw)
{
    QString out;
    out.reserve(raw.size());
    for (int i = 0; i < raw.size(); ++i) {
        const QChar ch = raw.at(i);
        if (ch == QLatin1Char('\\') && i + 1 < raw.size()) {
            const QChar next = raw.at(++i);
            if (next == QLatin1Char('n')) {
                out += QLatin1Char('\n');
            } else if (next == QLatin1Char('t')) {
                out += QLatin1Char('\t');
            } else if (next == QLatin1Char('r')) {
                out += QLatin1Char('\r');
            } else if (next == QLatin1Char('s')) {
                out += QLatin1Char(' ');
            } else if (next == QLatin1Char('x') && i + 2 < raw.size()) {
                bool ok = false;
                const uint code = raw.mid(i + 1, 2).toUInt(&ok, 16);
                if (ok) {
                    out += QChar(code);
                    i += 2;
                } else {
                    out += QLatin1Char('\\');
                    out += next;
                }
            } else {
                out += next;
            }
        } else if (ch == QLatin1Char('%') && i + 1 < raw.size()
                   && raw.at(i + 1) == QLatin1Char('%')) {
            out += QLatin1Char('%');
            ++i;
        } else if (ch == QLatin1Char('$') && i + 1 < raw.size()
                   && raw.at(i + 1) == QLatin1Char('$')) {
            out += QLatin1Char('$');
            ++i;
        } else {
            out += ch;
        }
    }
    return out;
}
} // namespace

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

ServiceStatus ServiceControl::parseShowOutput(const QString &showOut)
{
    ServiceStatus result;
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

    return parseShowOutput(showOut);
}

void ServiceControl::statusAsync(QObject *context,
                                 std::function<void(ServiceStatus)> callback) const
{
    if (!callback) {
        return;
    }
    if (!isAvailable()) {
        ServiceStatus st;
        st.error = QStringLiteral("systemctl is not available.");
        callback(st);
        return;
    }

    auto *process = new QProcess(context);
    auto *timer = new QTimer(process);
    timer->setSingleShot(true);
    auto done = std::make_shared<bool>(false);
    const QPointer<QObject> safeCtx(context);
    const QPointer<QProcess> safeProc(process);

    auto finish = [done, safeCtx, safeProc, timer, callback = std::move(callback)](
                      const ServiceStatus &st) {
        if (*done) {
            return;
        }
        *done = true;
        timer->stop();
        if (safeProc) {
            safeProc->deleteLater();
        }
        if (!safeCtx && callback) {
            return;
        }
        callback(st);
    };

    QObject::connect(timer, &QTimer::timeout, process, [safeProc, finish] {
        if (safeProc) {
            safeProc->kill();
        }
        ServiceStatus st;
        st.error = QStringLiteral("systemctl timed out.");
        finish(st);
    });
    QObject::connect(process, &QProcess::errorOccurred, process,
                     [finish](QProcess::ProcessError) {
                         ServiceStatus st;
                         st.error = QStringLiteral("Could not launch systemctl.");
                         finish(st);
                     });
    QObject::connect(process, &QProcess::finished, process,
                     [safeProc, finish](int exitCode, QProcess::ExitStatus exitStatus) {
                         if (!safeProc || exitStatus != QProcess::NormalExit || exitCode != 0) {
                             ServiceStatus st;
                             const QString err = safeProc
                                 ? QString::fromUtf8(safeProc->readAllStandardError()).trimmed()
                                 : QString();
                             st.error = err.isEmpty()
                                 ? QStringLiteral("systemd user manager is unavailable.")
                                 : err;
                             finish(st);
                             return;
                         }
                         const QString out = QString::fromUtf8(safeProc->readAllStandardOutput()).trimmed();
                         finish(parseShowOutput(out));
                     });

    timer->start(4000);
    process->start(m_systemctl,
                   {QStringLiteral("--user"), QStringLiteral("show"),
                    QStringLiteral("-p"),
                    QStringLiteral("LoadState,ActiveState,UnitFileState,FragmentPath,ExecStart"),
                    m_unitName});
}

void ServiceControl::setEnabledAsync(
    bool enableUnit, QObject *context,
    std::function<void(bool ok, const QString &error)> callback) const
{
    if (!callback) {
        return;
    }
    if (!isAvailable()) {
        callback(false, QStringLiteral("systemd user services are not available on this system."));
        return;
    }

    const QString verb = enableUnit ? QStringLiteral("enable") : QStringLiteral("disable");
    const QString systemctl = m_systemctl;
    const QString unitName = m_unitName;
    const QPointer<QObject> safeCtx(context);

    auto runVerb = [safeCtx, systemctl, unitName, verb, callback] {
        if (!safeCtx) {
            return;
        }
        auto *proc = new QProcess(safeCtx);
        auto *timer = new QTimer(proc);
        timer->setSingleShot(true);
        auto done = std::make_shared<bool>(false);
        const QPointer<QProcess> safeProc(proc);
        auto finish = [done, safeCtx, safeProc, timer, callback](bool ok, const QString &err) {
            if (*done) {
                return;
            }
            *done = true;
            timer->stop();
            if (safeProc) {
                safeProc->deleteLater();
            }
            if (safeCtx) {
                callback(ok, err);
            }
        };
        QObject::connect(timer, &QTimer::timeout, proc, [safeProc, finish] {
            if (safeProc) {
                safeProc->kill();
            }
            finish(false, QStringLiteral("systemctl timed out."));
        });
        QObject::connect(proc, &QProcess::errorOccurred, proc,
                         [finish](QProcess::ProcessError) {
                             finish(false, QStringLiteral("Could not launch systemctl."));
                         });
        QObject::connect(proc, &QProcess::finished, proc,
                         [safeProc, verb, unitName, finish](int code, QProcess::ExitStatus st) {
                             const bool ok = (st == QProcess::NormalExit && code == 0);
                             QString err;
                             if (!ok) {
                                 err = safeProc
                                     ? QString::fromUtf8(safeProc->readAllStandardError()).trimmed()
                                     : QString();
                                 if (err.isEmpty()) {
                                     err = QStringLiteral("Could not %1 %2.").arg(verb, unitName);
                                 }
                             }
                             finish(ok, err);
                         });
        timer->start(4000);
        proc->start(systemctl, {QStringLiteral("--user"), verb, unitName});
    };

    if (!enableUnit) {
        runVerb();
        return;
    }

    // Best-effort daemon-reload before enable, non-blocking.
    auto *reload = new QProcess(context);
    auto *timer = new QTimer(reload);
    timer->setSingleShot(true);
    auto advanced = std::make_shared<bool>(false);
    const QPointer<QProcess> safeReload(reload);
    auto proceed = [advanced, safeReload, timer, runVerb] {
        if (*advanced) {
            return;
        }
        *advanced = true;
        timer->stop();
        if (safeReload) {
            safeReload->deleteLater();
        }
        runVerb();
    };
    QObject::connect(timer, &QTimer::timeout, reload, [safeReload, proceed] {
        if (safeReload) {
            safeReload->kill();
        }
        proceed();
    });
    QObject::connect(reload, &QProcess::errorOccurred, reload,
                     [proceed](QProcess::ProcessError) { proceed(); });
    QObject::connect(reload, &QProcess::finished, reload,
                     [proceed](int, QProcess::ExitStatus) { proceed(); });
    timer->start(4000);
    reload->start(systemctl, {QStringLiteral("--user"), QStringLiteral("daemon-reload")});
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

QString ServiceControl::parseExecStartExecutable(const QString &execStart)
{
    const QString trimmed = execStart.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }

    // Format 1: systemctl show -p ExecStart --value
    // Example: { path=/opt/my dir/khatd ; argv[]=/opt/my dir/khatd --foreground ; ... }
    const QString pathMarker = QStringLiteral("path=");
    const int pathIdx = trimmed.indexOf(pathMarker);
    if (trimmed.startsWith(QLatin1Char('{')) && pathIdx >= 0) {
        const int start = pathIdx + pathMarker.size();
        const int end = trimmed.indexOf(QStringLiteral(" ;"), start);
        const QString rawPath = (end >= 0 ? trimmed.mid(start, end - start)
                                          : trimmed.mid(start).section(QLatin1Char('}'), 0, 0))
                                    .trimmed();
        return unescapeSystemdToken(rawPath);
    }

    // Format 2: unit file ExecStart= value (quoted or unquoted first token).
    int pos = 0;
    while (pos < trimmed.size()) {
        const QChar ch = trimmed.at(pos);
        if (ch == QLatin1Char('-') || ch == QLatin1Char('@') || ch == QLatin1Char('!')
            || ch == QLatin1Char('+') || ch == QLatin1Char(':')) {
            ++pos;
        } else {
            break;
        }
    }
    QString token;
    if (pos < trimmed.size() && trimmed.at(pos) == QLatin1Char('"')) {
        ++pos;
        while (pos < trimmed.size()) {
            const QChar ch = trimmed.at(pos++);
            if (ch == QLatin1Char('\\') && pos < trimmed.size()) {
                token += QLatin1Char('\\');
                token += trimmed.at(pos++);
            } else if (ch == QLatin1Char('"')) {
                break;
            } else {
                token += ch;
            }
        }
    } else {
        while (pos < trimmed.size() && !trimmed.at(pos).isSpace()) {
            token += trimmed.at(pos++);
        }
    }
    return unescapeSystemdToken(token);
}

bool ServiceControl::unitMatchesExecutable(const ServiceStatus &status,
                                           const QString &expectedExecutable) const
{
    if (!status.unitInstalled || expectedExecutable.isEmpty()) {
        return false;
    }
    const QString parsed = parseExecStartExecutable(status.execStart);
    if (parsed.isEmpty()) {
        return false;
    }
    return canonicalOrClean(parsed) == canonicalOrClean(expectedExecutable);
}

bool ServiceControl::ownsUnit(const ServiceStatus &status, const QString &daemonExe,
                              const QString &legacyCliExe) const
{
    if (unitMatchesExecutable(status, daemonExe))
        return true;
    static const QRegularExpression background(QStringLiteral(R"(\s--background(?:\s|$))"));
    return unitMatchesExecutable(status, legacyCliExe)
        && background.match(status.execStart).hasMatch();
}
