#include "ipc/IpcProtocol.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>

#include <sys/un.h>

namespace Ipc {

QString instanceSocketPath(const QString &runtimeDir)
{
    return QDir::cleanPath(runtimeDir) + QStringLiteral("/instance.sock");
}

bool isValidSocketPath(const QString &socketPath)
{
    if (socketPath.isEmpty()) {
        return false;
    }
    const QByteArray encoded = QFile::encodeName(socketPath);
    constexpr size_t kMaxSunPath = sizeof(sockaddr_un::sun_path) - 1;
    return static_cast<size_t>(encoded.size()) <= kMaxSunPath;
}

QString sanitizeLineText(const QString &text, int maxLength)
{
    QString clean = text;
    clean.replace(QLatin1Char('\r'), QLatin1Char(' '));
    clean.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (maxLength > 0 && clean.size() > maxLength) {
        clean = clean.left(maxLength);
    }
    return clean.trimmed();
}

QByteArray encodeIpcRequest(const IpcRequest &request)
{
    QJsonObject object;
    object.insert(QStringLiteral("v"), request.version);
    object.insert(QStringLiteral("id"), request.id);
    object.insert(QStringLiteral("cmd"), request.cmd);
    if (!request.args.isEmpty()) {
        object.insert(QStringLiteral("args"), request.args);
    }
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

bool decodeIpcRequest(const QByteArray &line, IpcRequest *out, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) {
            *error = message;
        }
        return false;
    };

    if (line.isEmpty() || line.size() > kMaxCliRequestBytes) {
        return fail(QStringLiteral("IPC request is empty or exceeds size limit."));
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return fail(QStringLiteral("IPC request is not a valid JSON object."));
    }

    const QJsonObject root = doc.object();
    const QJsonValue versionVal = root.value(QStringLiteral("v"));
    if (!versionVal.isDouble() || versionVal.toInt(-1) != kProtocolVersion) {
        return fail(QStringLiteral("Unsupported IPC protocol version."));
    }
    const QJsonValue idVal = root.value(QStringLiteral("id"));
    if (!idVal.isDouble() || idVal.toInteger(-1) < 0) {
        return fail(QStringLiteral("IPC request requires a non-negative integer id."));
    }
    const QJsonValue cmdVal = root.value(QStringLiteral("cmd"));
    if (!cmdVal.isString()) {
        return fail(QStringLiteral("IPC request requires a string command."));
    }
    const QString cmd = cmdVal.toString().trimmed();
    if (cmd.isEmpty() || cmd.size() > 64) {
        return fail(QStringLiteral("IPC command name is invalid."));
    }
    QJsonObject args;
    const QJsonValue argsVal = root.value(QStringLiteral("args"));
    if (!argsVal.isUndefined()) {
        if (!argsVal.isObject()) {
            return fail(QStringLiteral("IPC args must be a JSON object."));
        }
        args = argsVal.toObject();
    }

    if (out) {
        out->version = kProtocolVersion;
        out->id = idVal.toInteger();
        out->cmd = cmd;
        out->args = args;
    }
    return true;
}

QByteArray encodeIpcReply(qint64 id, bool ok, int code, const QJsonObject &data,
                          const QString &message, const QString &error)
{
    QJsonObject object;
    object.insert(QStringLiteral("v"), kProtocolVersion);
    object.insert(QStringLiteral("id"), id);
    object.insert(QStringLiteral("ok"), ok);
    object.insert(QStringLiteral("code"), code);
    if (!data.isEmpty()) {
        object.insert(QStringLiteral("data"), data);
    }
    if (!message.isEmpty()) {
        object.insert(QStringLiteral("message"), message);
    }
    if (!error.isEmpty()) {
        object.insert(QStringLiteral("error"), error);
    }
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

QByteArray encodeIpcEvent(qint64 id, const QString &event, const QJsonObject &data)
{
    QJsonObject object;
    object.insert(QStringLiteral("v"), kProtocolVersion);
    object.insert(QStringLiteral("id"), id);
    object.insert(QStringLiteral("event"), event);
    if (!data.isEmpty()) {
        object.insert(QStringLiteral("data"), data);
    }
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

bool decodeIpcMessage(const QByteArray &line, IpcMessage *out, QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) {
            *error = message;
        }
        return false;
    };

    if (line.isEmpty()) {
        return fail(QStringLiteral("IPC message is empty."));
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        return fail(QStringLiteral("IPC message is not a valid JSON object."));
    }

    const QJsonObject root = doc.object();
    const QJsonValue versionVal = root.value(QStringLiteral("v"));
    if (!versionVal.isDouble() || versionVal.toInt(-1) != kProtocolVersion) {
        return fail(QStringLiteral("Unsupported IPC protocol version."));
    }
    const QJsonValue idVal = root.value(QStringLiteral("id"));
    if (!idVal.isDouble() || idVal.toInteger(-1) < 0) {
        return fail(QStringLiteral("IPC message requires a non-negative integer id."));
    }

    IpcMessage parsed;
    parsed.version = kProtocolVersion;
    parsed.id = idVal.toInteger();

    const QJsonValue eventVal = root.value(QStringLiteral("event"));
    if (!eventVal.isUndefined()) {
        if (!eventVal.isString() || eventVal.toString().isEmpty()) {
            return fail(QStringLiteral("IPC event name is invalid."));
        }
        parsed.isEvent = true;
        parsed.event = eventVal.toString();
        if (root.value(QStringLiteral("data")).isObject()) {
            parsed.data = root.value(QStringLiteral("data")).toObject();
        }
    } else {
        const QJsonValue okVal = root.value(QStringLiteral("ok"));
        if (!okVal.isBool()) {
            return fail(QStringLiteral("IPC reply missing boolean ok field."));
        }
        parsed.isEvent = false;
        parsed.ok = okVal.toBool();
        parsed.code = root.value(QStringLiteral("code")).toInt(
            parsed.ok ? static_cast<int>(ExitCode::Ok) : static_cast<int>(ExitCode::Error));
        if (root.value(QStringLiteral("data")).isObject()) {
            parsed.data = root.value(QStringLiteral("data")).toObject();
        }
        parsed.message = root.value(QStringLiteral("message")).toString();
        parsed.error = root.value(QStringLiteral("error")).toString();
    }

    if (out) {
        *out = parsed;
    }
    return true;
}

} // namespace Ipc
