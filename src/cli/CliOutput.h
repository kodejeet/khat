#pragma once

#include "ipc/IpcProtocol.h"

#include <QJsonObject>
#include <QString>

namespace CliOutput {

void printJson(const QJsonObject &object);
void printError(const QString &message, bool json, Ipc::ExitCode code = Ipc::ExitCode::Error);
void printMessage(const QString &message, bool json, const QJsonObject &extra = {});

void printStatus(const QJsonObject &status, bool running, bool json);
void printAccounts(const QJsonObject &status, bool running, bool json);
void printNotifications(const QJsonObject &config, bool json);
void printConfig(const QJsonObject &config, const QString &path, bool json);
void printOAuthStatus(const QJsonObject &payload, bool running, bool json);
void printAutostart(const QJsonObject &autostart, bool json);
void printPrivacy(bool json);
void printVersion(bool json);
void printShortStatus(const QString &version, bool running, bool hasGui);
void printHelp(const QString &topic = {});

QString formatTimestamp(qint64 epochSeconds);
QString formatInterval(int minutes);

} // namespace CliOutput
