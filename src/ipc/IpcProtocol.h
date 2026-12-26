#pragma once

#include <QJsonObject>
#include <QString>

namespace Ipc {

inline constexpr int kProtocolVersion = 2;
inline constexpr int kMaxCliRequestBytes = 16 * 1024;
inline constexpr int kMaxCliResponseBytes = 64 * 1024;
inline constexpr int kMaxCliStatusResponseBytes = 512 * 1024;
inline constexpr int kMaxUiSnapshotBytes = 1024 * 1024;
inline constexpr int kDefaultTimeoutMs = 5000;
inline constexpr int kClientIdleTimeoutMs = 5000;
inline constexpr int kMaxConcurrentClients = 32;

inline constexpr auto kPrivacyPolicyUrl = "https://kodejeet.github.io/khat/privacy.html";
inline constexpr auto kTermsUrl = "https://kodejeet.github.io/khat/terms.html";
inline constexpr auto kSupportUrl = "https://kodejeet.github.io/khat/support.html";
inline constexpr auto kDocsUrl = "https://github.com/kodejeet/khat#documentation";
inline constexpr auto kGooglePermissionsUrl = "https://myaccount.google.com/permissions";

enum class ExitCode : int
{
    Ok = 0,
    Error = 1,
    Usage = 2,
    ConfigError = 3,
    Unavailable = 4,
    AuthRequired = 5,
    Offline = 6,
    Busy = 7,
    NotInstalled = 8,
    Interrupted = 130,
};

struct IpcRequest
{
    int version = kProtocolVersion;
    qint64 id = 0;
    QString cmd;
    QJsonObject args;
};

struct IpcMessage
{
    int version = kProtocolVersion;
    qint64 id = 0;
    bool isEvent = false;
    QString event;
    bool ok = false;
    int code = static_cast<int>(ExitCode::Ok);
    QJsonObject data;
    QString message;
    QString error;
};

QString instanceSocketPath(const QString &runtimeDir);
bool isValidSocketPath(const QString &socketPath);
QString sanitizeLineText(const QString &text, int maxLength = 1024);

QByteArray encodeIpcRequest(const IpcRequest &request);
bool decodeIpcRequest(const QByteArray &line, IpcRequest *out, QString *error = nullptr);

QByteArray encodeIpcReply(qint64 id, bool ok, int code, const QJsonObject &data = {},
                          const QString &message = {}, const QString &error = {});
QByteArray encodeIpcEvent(qint64 id, const QString &event, const QJsonObject &data = {});
bool decodeIpcMessage(const QByteArray &line, IpcMessage *out, QString *error = nullptr);

} // namespace Ipc
