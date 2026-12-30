#include "gmail/RelayPush.h"

#include "config/AppConfig.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <cmath>
#include <utility>

namespace {
constexpr int kMaxControlBytes = 64 * 1024;
constexpr int kMaxSseBufferBytes = 64 * 1024;
constexpr qint64 kDayMs = 86400000;

qint64 parseInt(const QJsonValue &value)
{
    return value.isString() ? value.toString().toLongLong() : value.toInteger();
}

bool parsePositiveHistoryId(const QJsonValue &value, qint64 *out)
{
    if (value.isString()) {
        const QString text = value.toString();
        if (text.isEmpty() || text.size() > 19 || text.at(0) == QLatin1Char('0')) {
            return false;
        }
        for (const QChar ch : text) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) {
                return false;
            }
        }
        bool ok = false;
        const qint64 parsed = text.toLongLong(&ok);
        if (!ok || parsed <= 0) {
            return false;
        }
        *out = parsed;
        return true;
    }
    if (value.isDouble()) {
        const double raw = value.toDouble();
        if (!std::isfinite(raw) || raw <= 0 || raw > 9007199254740991.0
            || std::floor(raw) != raw) {
            return false;
        }
        *out = static_cast<qint64>(raw);
        return true;
    }
    return false;
}
} // namespace

RelayPush::RelayPush(QNetworkAccessManager *network,
                     QString email,
                     QString relayUrl,
                     QString watchTopic,
                     QUrl gmailApiBaseUrl,
                     QObject *parent)
    : PushListener(parent)
    , m_network(network)
    , m_email(std::move(email))
    , m_relayUrl(relayUrl.trimmed())
    , m_watchTopic(watchTopic.trimmed())
    , m_gmailApiBaseUrl(std::move(gmailApiBaseUrl))
    , m_valid(isSecureRelayUrl(m_relayUrl)
              && (m_watchTopic.isEmpty() || isValidPubSubTopic(m_watchTopic)))
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &RelayPush::next);
    m_watchTimer.setSingleShot(true);
    connect(&m_watchTimer, &QTimer::timeout, this, [this] {
        if (m_online && !m_token.isEmpty() && !m_watchTopic.isEmpty() && !m_watchReply) {
            startWatch();
        }
    });
}

RelayPush::~RelayPush()
{
    cancel();
}

QString RelayPush::normalizedRelayBase() const
{
    QString base = m_relayUrl;
    while (base.endsWith(QLatin1Char('/'))) {
        base.chop(1);
    }
    return base;
}

QUrl RelayPush::watchEndpoint() const
{
    QUrl url = m_gmailApiBaseUrl;
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    url.setPath(path + QStringLiteral("/users/me/watch"));
    return url;
}

void RelayPush::cancel()
{
    m_timer.stop();
    m_watchTimer.stop();
    m_sseBuffer.clear();
    if (auto *reply = std::exchange(m_reply, nullptr)) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (auto *watchReply = std::exchange(m_watchReply, nullptr)) {
        watchReply->disconnect(this);
        watchReply->abort();
        watchReply->deleteLater();
    }
}

void RelayPush::setToken(const QString &token)
{
    if (m_token == token) {
        return;
    }
    m_token = token;
    if (m_token.isEmpty()) {
        cancel();
        setStatus(QStringLiteral("Paused"));
        return;
    }
    if (m_online && !m_reply) {
        m_backoff.reset();
        next();
    }
}

void RelayPush::setIdentityToken(const QString &idToken)
{
    if (m_idToken == idToken) {
        return;
    }
    m_idToken = idToken;
    m_sessionToken.clear();
    m_sessionExpiresAt = 0;
    if (m_online && !m_token.isEmpty()) {
        cancel();
        m_backoff.reset();
        next();
    }
}

void RelayPush::setOnline(bool online)
{
    if (m_online == online) {
        return;
    }
    m_online = online;
    if (online) {
        next();
    } else {
        cancel();
        setStatus(QStringLiteral("Paused"));
    }
}

void RelayPush::setStatus(const QString &status)
{
    if (status != m_status) {
        m_status = status;
        emit statusChanged();
    }
    const bool healthy = (m_status == QLatin1String("Listening"));
    if (healthy != m_healthy) {
        m_healthy = healthy;
        emit healthChanged(m_healthy);
    }
}

void RelayPush::next()
{
    if (!m_online || !m_network || m_reply || m_watchReply || m_token.isEmpty()) {
        return;
    }
    if (!m_valid) {
        setStatus(QStringLiteral("Invalid relay configuration, polling active"));
        return;
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_sessionToken.isEmpty() || (m_sessionExpiresAt > 0 && now >= m_sessionExpiresAt - 60000)) {
        if (m_idToken.isEmpty()) {
            setStatus(QStringLiteral("Reauthorize for push relay, polling active"));
            return;
        }
        startSession();
        return;
    }
    if (now >= m_renewAt) {
        startWatch();
        return;
    }
    // Going offline or rotating credentials stops the renewal timer. A
    // still-valid watch needs its original deadline restored on reconnect.
    m_watchTimer.start(static_cast<int>(qMin(kDayMs, m_renewAt - now)));
    startStream();
}

void RelayPush::startSession()
{
    setStatus(QStringLiteral("Connecting"));
    QNetworkRequest request{QUrl(normalizedRelayBase() + QStringLiteral("/v1/session"))};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setTransferTimeout(20000);
    // Only send the Google OIDC identity token, never the Gmail access token.
    const QJsonObject body{
        {QStringLiteral("idToken"), m_idToken},
        {QStringLiteral("email"), m_email},
    };
    auto *reply = m_network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_reply = reply;
    reply->setReadBufferSize(kMaxControlBytes + 1);
    connect(reply, &QNetworkReply::readyRead, this, [reply] {
        if (reply->bytesAvailable() > kMaxControlBytes) {
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        m_reply = nullptr;
        reply->deleteLater();
        handleReplyFinished(Operation::Session, reply);
    });
}

void RelayPush::startWatch()
{
    if (!isValidPubSubTopic(m_watchTopic)) {
        retry(0, 60, QStringLiteral("Invalid relay watch topic"));
        return;
    }
    QNetworkRequest request{watchEndpoint()};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setTransferTimeout(20000);
    const QJsonObject body{
        {QStringLiteral("topicName"), m_watchTopic},
        {QStringLiteral("labelIds"), QJsonArray{QStringLiteral("INBOX")}},
        {QStringLiteral("labelFilterBehavior"), QStringLiteral("include")},
    };
    m_renewAt = 0;
    auto *reply = m_network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_watchReply = reply;
    reply->setReadBufferSize(kMaxControlBytes + 1);
    connect(reply, &QNetworkReply::readyRead, this, [reply] {
        if (reply->bytesAvailable() > kMaxControlBytes)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        m_watchReply = nullptr;
        reply->deleteLater();
        handleReplyFinished(Operation::Watch, reply);
    });
}

void RelayPush::startStream()
{
    m_sseBuffer.clear();
    QNetworkRequest request{QUrl(normalizedRelayBase() + QStringLiteral("/v1/stream"))};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Authorization", "Bearer " + m_sessionToken.toUtf8());
    request.setRawHeader("Accept", "text/event-stream");
    request.setTransferTimeout(120000);
    auto *reply = m_network->get(request);
    m_reply = reply;
    reply->setReadBufferSize(kMaxSseBufferBytes + 1);
    connect(reply, &QNetworkReply::metaDataChanged, this, [this, reply] {
        if (m_reply != reply) {
            return;
        }
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (code == 200) {
            m_backoff.reset();
            setStatus(QStringLiteral("Listening"));
        }
    });
    connect(reply, &QNetworkReply::readyRead, this, [this, reply] {
        if (m_reply == reply) {
            handleStreamReadyRead(reply);
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        m_reply = nullptr;
        reply->deleteLater();
        handleReplyFinished(Operation::Stream, reply);
    });
}

void RelayPush::handleStreamReadyRead(QNetworkReply *reply)
{
    const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (code != 200) {
        return;
    }
    const QByteArray chunk = reply->readAll();
    if (chunk.isEmpty()) {
        return;
    }
    m_backoff.reset();
    setStatus(QStringLiteral("Listening"));
    m_sseBuffer.append(chunk);
    if (m_sseBuffer.size() > kMaxSseBufferBytes) {
        reply->abort();
        return;
    }
    m_sseBuffer.replace("\r\n", "\n");
    while (true) {
        const int sep = m_sseBuffer.indexOf("\n\n");
        if (sep < 0) {
            break;
        }
        const QByteArray block = m_sseBuffer.left(sep);
        m_sseBuffer.remove(0, sep + 2);
        consumeSseBlock(block);
    }
}

void RelayPush::consumeSseBlock(const QByteArray &block)
{
    if (block.isEmpty()) {
        return;
    }
    QString eventType;
    QByteArray data;
    for (const QByteArray &rawLine : block.split('\n')) {
        if (rawLine.isEmpty() || rawLine.startsWith(':')) {
            continue;
        }
        if (rawLine.startsWith("event:")) {
            eventType = QString::fromUtf8(rawLine.mid(6)).trimmed();
        } else if (rawLine.startsWith("data:")) {
            QByteArray part = rawLine.mid(5);
            if (part.startsWith(' ')) {
                part.remove(0, 1);
            }
            if (!data.isEmpty()) {
                data.append('\n');
            }
            data.append(part);
        }
    }
    if (eventType == QLatin1String("ready")) {
        m_backoff.reset();
        setStatus(QStringLiteral("Listening"));
        return;
    }
    if (eventType != QLatin1String("mailbox") || data.isEmpty()) {
        return;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return;
    }
    const QJsonObject obj = doc.object();
    const QJsonValue addressVal = obj.value(QStringLiteral("emailAddress"));
    if (!addressVal.isUndefined()) {
        if (!addressVal.isString()
            || addressVal.toString().trimmed().toCaseFolded()
                != m_email.trimmed().toCaseFolded()) {
            return;
        }
    }
    qint64 historyId = 0;
    if (!parsePositiveHistoryId(obj.value(QStringLiteral("historyId")), &historyId)) {
        return;
    }
    emit mailboxChanged(historyId);
}

void RelayPush::retry(int httpStatus, int retryAfter, const QString &reason)
{
    // A failed renewal can leave a live stream. Its keepalives must not
    // restore health or prevent the retry timer from registering a new watch.
    cancel();
    if (m_backoff.failureCount() == 0) {
        qWarning() << "Push relay unavailable. Polling continues. HTTP" << httpStatus << reason;
    }
    if (httpStatus == 401 || httpStatus == 403 || httpStatus == 404) {
        retryAfter = qMax(60, retryAfter);
    }
    m_timer.start(m_backoff.nextDelayMs(retryAfter));
    if (!reason.isEmpty()) {
        setStatus(QStringLiteral("Retrying relay, polling active (%1)").arg(reason));
    } else if (httpStatus > 0) {
        setStatus(QStringLiteral("Retrying relay, polling active (HTTP %1)").arg(httpStatus));
    } else {
        setStatus(QStringLiteral("Retrying relay, polling active"));
    }
}

void RelayPush::handleReplyFinished(Operation op, QNetworkReply *reply)
{
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    if (op == Operation::Session) {
        if (reply->error() != QNetworkReply::NoError || status != 200) {
            retry(status, reply->rawHeader("Retry-After").toInt());
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        const QJsonObject root = doc.object();
        const QString session = root.value(QStringLiteral("sessionToken")).toString().trimmed();
        if (!doc.isObject() || session.isEmpty()) {
            retry(status, 0, QStringLiteral("invalid session"));
            return;
        }
        if (m_watchTopic.isEmpty()) {
            const QString topic = root.value(QStringLiteral("watchTopic")).toString().trimmed();
            if (!isValidPubSubTopic(topic)) {
                retry(status, 60, QStringLiteral("invalid watch topic"));
                return;
            }
            m_watchTopic = topic;
        }
        const qint64 expiresInSec = parseInt(root.value(QStringLiteral("expiresIn")));
        if (expiresInSec > 0 && expiresInSec <= 60) {
            retry(status, 60, QStringLiteral("session expires too soon"));
            return;
        }
        m_sessionToken = session;
        m_sessionExpiresAt = now + (expiresInSec > 0 ? qMin<qint64>(expiresInSec, 86400) : 3600) * 1000;
        m_backoff.reset();
        next();
        return;
    }

    if (op == Operation::Watch) {
        if (reply->error() != QNetworkReply::NoError || status != 200) {
            retry(status, reply->rawHeader("Retry-After").toInt(), QStringLiteral("watch failed"));
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        const QJsonObject root = doc.object();
        const qint64 expiry = parseInt(root.value(QStringLiteral("expiration")));
        const qint64 history = parseInt(root.value(QStringLiteral("historyId")));
        if (!doc.isObject() || expiry <= now + 60000 || history <= 0) {
            retry(status, 0, QStringLiteral("invalid watch"));
            return;
        }
        const qint64 renewInMs = qBound<qint64>(60000, qMin(kDayMs, expiry - now - 30000), kDayMs);
        m_renewAt = now + renewInMs;
        m_watchTimer.start(static_cast<int>(renewInMs));
        qInfo("Gmail watch registered via relay");
        if (!m_reply) {
            startStream();
        }
        return;
    }

    // Stream ended or failed.
    if (status == 401) {
        m_sessionToken.clear();
        m_sessionExpiresAt = 0;
        retry(401, 0, QStringLiteral("session expired"));
        return;
    }
    if (m_online) {
        retry(status, reply->rawHeader("Retry-After").toInt());
    }
}
