#include "app/SettingsProcess.h"

#include "app/AppController.h"

#include <QCoreApplication>
#include <QJsonDocument>

SettingsProcess::SettingsProcess(AppController *controller)
    : m_controller(controller)
{
    m_child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    m_child.setReadChannel(QProcess::StandardOutput);
    connect(&m_child, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        qWarning("Settings helper failed: %s", qPrintable(m_child.errorString()));
    });
    connect(&m_child, &QProcess::readyReadStandardOutput, this, &SettingsProcess::readCommands);
    connect(controller, &AppController::stopping, this, [this] {
        if (running())
            m_child.closeWriteChannel();
    });
    m_update.setSingleShot(true);
    connect(&m_update, &QTimer::timeout, this, &SettingsProcess::publish);
    const auto changed = [this] {
        if (running() && !m_update.isActive())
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
    if (running()) {
        m_child.closeWriteChannel();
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
    if (!running()) {
        const auto program = QCoreApplication::applicationDirPath() + "/khat-settings";
        m_child.start(program, {QStringLiteral("--pipe")});
        if (!m_child.waitForStarted(1000))
            return false;
    }
    m_activate = true;
    publish();
    return true;
}

void SettingsProcess::publish()
{
    if (!running() || !m_controller->isInitialized())
        return;
    // Coalesce changes while a slow child is catching up.
    m_dirty = m_child.bytesToWrite() > 0;
    if (m_dirty)
        return;
    auto snapshot = m_controller->settingsSnapshot();
    snapshot.insert("activate", m_activate);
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
        if (request.isObject())
            m_controller->handleSettingsCommand(request.object());
    }
    if (m_child.bytesAvailable() > 8192)
        m_child.kill();
}
