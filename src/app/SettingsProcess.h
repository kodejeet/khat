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
    bool running() const { return m_child.state() != QProcess::NotRunning; }

private:
    void publish();
    void readCommands();
    AppController *m_controller;
    QProcess m_child;
    QTimer m_update;
    bool m_dirty = false;
    bool m_activate = false;
};
