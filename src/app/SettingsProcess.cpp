#include "app/SettingsProcess.h"

#include "app/AppController.h"

#include <QCoreApplication>
#include <QJsonDocument>

SettingsProcess::SettingsProcess(AppController *controller)
    : m_controller(controller)
{
    m_child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    m_child.setReadChannel(QProcess::StandardOutput);
    connect(&m_child, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            m_closeTimeout.stop();
            m_closing = m_reopen = false;
        }
        qWarning("Settings helper failed: %s", qPrintable(m_child.errorString()));
    });
    connect(&m_child, &QProcess::readyReadStandardOutput, this, &SettingsProcess::readCommands);
    connect(controller, &AppController::stopping, this, &SettingsProcess::close);
    m_closeTimeout.setSingleShot(true);
    connect(&m_closeTimeout, &QTimer::timeout, &m_child, &QProcess::kill);
    connect(&m_child, &QProcess::finished, this, [this] {
        m_closeTimeout.stop();
        m_update.stop();
        m_closing = m_dirty = m_activate = false;
        // Only an explicit open request can launch another helper. A crashed
        // window must never trigger an automatic restart loop.
        if (m_reopen) {
            QTimer::singleShot(0, this, [this] {
                if (m_reopen)
                    open();
            });
        }
    });
    m_update.setSingleShot(true);
    connect(&m_update, &QTimer::timeout, this, &SettingsProcess::publish);
    const auto changed = [this] {
        if (running() && !m_closing && !m_update.isActive())
            m_update.start(0);
    };
    connect(controller, &AppController::settingsChanged, this, changed);
    connect(controller->scheduler(), &SyncScheduler::scheduleChanged, this, changed);
    connect(controller->scheduler(), &SyncScheduler::runningChanged, this, changed);
    connect(controller->scheduler(), &SyncScheduler::checkStarted, this, changed);
    connect(controller->scheduler(), &SyncScheduler::checkFinished, this, changed);
    connect(controller->connectivityMonitor(), &ConnectivityMonitor::stateChanged, this, changed);
    connect(&m_child, &QProcess::bytesWritten, this, [this] {
        if (m_child.bytesToWrite() == 0 && m_dirty)
            m_update.start(0);
    });
}

SettingsProcess::~SettingsProcess()
{
    close();
    if (running()) {
        if (!m_child.waitForFinished(500)) {
            m_child.kill();
            m_child.waitForFinished(500);
        }
    }
}

bool SettingsProcess::open()
{
    if (!m_controller->isInitialized())
        return false;
    if (m_closing) {
        m_reopen = true;
        return true;
    }
    m_reopen = false;
    if (!running()) {
        const auto program = QCoreApplication::applicationDirPath() + "/khat-settings";
        m_child.start(program, {QStringLiteral("--pipe")});
        if (!m_child.waitForStarted(1000)) {
            close();
            return false;
        }
    }
    ++m_activation;
    m_activate = true;
    publish();
    return true;
}

void SettingsProcess::close()
{
    m_reopen = false;
    m_update.stop();
    m_activate = m_dirty = false;
    if (!running() || m_closing)
        return;
    m_closing = true;
    // EOF asks the child to exit, including when a modal dialog is open.
    m_child.closeWriteChannel();
    m_closeTimeout.start(3000);
}

void SettingsProcess::publish()
{
    if (!running() || m_closing || !m_controller->isInitialized())
        return;
    // Coalesce changes while a slow child is catching up.
    m_dirty = m_child.bytesToWrite() > 0;
    if (m_dirty)
        return;
    auto snapshot = m_controller->settingsSnapshot();
    snapshot.insert("activate", m_activate);
    if (m_activate)
        snapshot.insert("activation", m_activation);
    m_activate = false;
    m_child.write(QJsonDocument(snapshot).toJson(QJsonDocument::Compact) + '\n');
}

void SettingsProcess::readCommands()
{
    while (m_child.canReadLine()) {
        const auto line = m_child.readLine(8193);
        if (!line.endsWith('\n')) {
            m_child.kill();
            return;
        }
        const auto request = QJsonDocument::fromJson(line);
        if (!request.isObject())
            continue;
        const auto command = request.object();
        if (command.value("action") == "closed") {
            if (!m_closing) {
                // A new click can arrive after the user closed the window
                // but before QProcess has observed its exit.
                const auto shown = command.value("activation").toInteger(-1);
                close();
                m_reopen = shown >= 0 && shown < m_activation;
            }
        } else {
            m_controller->handleSettingsCommand(command);
        }
    }
    if (m_child.bytesAvailable() > 8192)
        m_child.kill();
}
