#pragma once

#include <QProcess>
#include <QTimer>

class AppController;

// The daemon owns state. Its single settings child only receives a display
// snapshot and returns commands over anonymous pipes.
class SettingsProcess final : public QObject
{
public:
    explicit SettingsProcess(AppController *controller);
    ~SettingsProcess() override;
    bool open();
    void close();
    qint64 processId() const { return m_child.processId(); }
    bool running() const { return m_child.state() != QProcess::NotRunning; }

private:
    void publish();
    void readCommands();
    AppController *m_controller;
    QProcess m_child;
    QTimer m_update;
    QTimer m_closeTimeout;
    qint64 m_activation = 0;
    bool m_closing = false;
    bool m_reopen = false;
    bool m_dirty = false;
    bool m_activate = false;
};
