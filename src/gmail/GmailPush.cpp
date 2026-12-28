#include "gmail/GmailPush.h"

#include "config/AppConfig.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <cmath>
#include <utility>

namespace {
constexpr int maxBytes = 256 * 1024;
constexpr int maxPayloadBytes = 4096;
constexpr int batchSize = 16;
constexpr qint64 day = 86400000;

qint64 integer(const QJsonValue &value)
{
    return value.isString() ? value.toString().toLongLong() : value.toInteger();
}

bool positiveHistoryId(const QJsonValue &value, qint64 *historyId)
{
    if (value.isString()) {
        const QString text = value.toString();
        if (text.isEmpty() || text.size() > 19 || text.at(0) == QLatin1Char('0')) {
            return false;
        }
        for (const QChar character : text) {
            if (character < QLatin1Char('0') || character > QLatin1Char('9')) {
                return false;
            }
        }
        bool ok = false;
        const qint64 parsed = text.toLongLong(&ok);
        if (!ok || parsed <= 0) {
            return false;
        }
        *historyId = parsed;
        return true;
    }
    if (value.isDouble()) {
        const double raw = value.toDouble();
        if (!std::isfinite(raw) || raw <= 0 || raw > 9007199254740991.0
            || std::floor(raw) != raw) {
            return false;
        }
        *historyId = static_cast<qint64>(raw);
        return true;
    }
    return false;
}

QByteArray decodeData(const QString &encoded)
{
    if (encoded.isEmpty() || encoded.size() > maxPayloadBytes) {
        return {};
    }
    const QByteArray raw = encoded.toLatin1();
    if (raw.size() != encoded.size()) {
        return {};
    }
    const auto flags = QByteArray::AbortOnBase64DecodingErrors;
    QByteArray decoded = QByteArray::fromBase64(raw, flags);
    if (decoded.isEmpty()) {
        decoded = QByteArray::fromBase64(raw, flags | QByteArray::Base64UrlEncoding);
    }
    return decoded;
}
} // namespace

GmailPush::GmailPush(QNetworkAccessManager *network, QString email,
                     QString topic, QString subscription, QObject *parent)
    : PushListener(parent)
    , m_network(network)
    , m_email(std::move(email))
    , m_topic(std::move(topic))
    , m_subscription(subscription.isEmpty() ? defaultPubSubSubscription(m_topic)
                                            : std::move(subscription))
    , m_subscriptionUrl(QStringLiteral("https://pubsub.googleapis.com/v1/") + m_subscription)
    , m_valid(isValidPubSubTopic(m_topic) && isValidPubSubSubscription(m_subscription))
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &GmailPush::next);
}

GmailPush::~GmailPush()
{
    cancel();
}

void GmailPush::cancel()
{
    m_timer.stop();
    if (auto *reply = std::exchange(m_reply, nullptr)) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
}

void GmailPush::setToken(const QString &token)
{
    if (m_token == token)
        return;
    cancel();
    m_token = token;
    m_backoff.reset();
    if (m_token.isEmpty()) {
        setStatus(QStringLiteral("Paused"));
        return;
    }
    if (m_online)
        next();
}

void GmailPush::setOnline(bool online)
{
    if (m_online == online)
        return;
    m_online = online;
    if (online) {
        next();
    } else {
        cancel();
        setStatus(QStringLiteral("Paused"));
    }
}

void GmailPush::setStatus(const QString &status)
{
    if (status != m_status) {
        m_status = status;
        emit statusChanged();
    }
    const bool healthy = m_status == QStringLiteral("Listening");
    if (healthy != m_healthy) {
        m_healthy = healthy;
        emit healthChanged(m_healthy);
    }
}

void GmailPush::next()
{
    if (!m_online || m_reply || m_token.isEmpty())
        return;
    if (!m_valid) {
        setStatus(QStringLiteral("Invalid Pub/Sub configuration"));
        return;
    }
    if (QDateTime::currentMSecsSinceEpoch() >= m_renewAt) {
        if (!m_renewAt)
            setStatus(QStringLiteral("Connecting"));
        post(Operation::Watch, {{"topicName", m_topic}, {"labelIds", QJsonArray{"INBOX"}},
                               {"labelFilterBehavior", "include"}});
    } else {
        // Leave returnImmediately unset. Google holds the request for new mail.
        post(Operation::Pull, {{"maxMessages", batchSize}});
    }
}

void GmailPush::post(Operation op, const QJsonObject &body)
{
    const auto url = op == Operation::Watch
        ? QStringLiteral("https://gmail.googleapis.com/gmail/v1/users/me/watch")
        : m_subscriptionUrl + (op == Operation::Pull ? ":pull" : ":acknowledge");
    QNetworkRequest request{QUrl(url)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    // Google may hold an idle long-poll for up to 90 seconds. Leave headroom
    // before treating a silent network request as a failure.
    request.setTransferTimeout(op == Operation::Pull ? 120000 : 20000);
    auto *reply = m_network->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    m_reply = reply;
    reply->setReadBufferSize(maxBytes + 1);
    connect(reply, &QNetworkReply::readyRead, this, [reply] {
        if (reply->bytesAvailable() > maxBytes)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, op, reply] {
        m_reply = nullptr;
        reply->deleteLater();
        finished(op, reply);
    });
}

void GmailPush::retry(int status, int retryAfter)
{
    if (m_backoff.failureCount() == 0)
        qWarning() << "Gmail events unavailable. Polling continues. HTTP" << status;
    if (status == 401 || status == 403 || status == 404)
        retryAfter = qMax(60, retryAfter);
    m_timer.start(m_backoff.nextDelayMs(retryAfter));
    if (status == 403) {
        setStatus(QStringLiteral("Retrying, polling active (IAM 403)"));
    } else if (status == 404) {
        setStatus(QStringLiteral("Retrying, polling active (missing 404)"));
    } else if (status == 401) {
        setStatus(QStringLiteral("Retrying, polling active (auth 401)"));
    } else {
        setStatus(QStringLiteral("Retrying, polling active"));
    }
}

void GmailPush::isolationFailure()
{
    if (m_backoff.failureCount() == 0) {
        qWarning() << "Pub/Sub event isolation check failed; polling fallback active.";
    }
    m_timer.start(m_backoff.nextDelayMs(0));
    setStatus(QStringLiteral("Isolation error, polling active"));
}

void GmailPush::finished(Operation op, QNetworkReply *reply)
{
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || status != 200
        || reply->bytesAvailable() > maxBytes) {
        retry(status, reply->rawHeader("Retry-After").toInt());
        return;
    }
    const auto bytes = reply->readAll();
    const auto doc = QJsonDocument::fromJson(bytes);
    if (!doc.isObject() && !(op == Operation::Acknowledge && bytes.isEmpty())) {
        retry(status);
        return;
    }
    const auto root = doc.object();
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (op == Operation::Watch) {
        const auto expiry = integer(root.value("expiration"));
        const auto history = integer(root.value("historyId"));
        if (expiry <= now + 60000 || history <= 0) {
            retry(status);
            return;
        }
        m_renewAt = qMin(now + day, expiry - 30000);
        qInfo("Gmail watch registered");
        // An already-healthy listener renewing its watch stays in fallback-only
        // mode; only the initial registration needs to wait for a pull first.
        if (!m_healthy)
            setStatus(QStringLiteral("Watch registered"));
        next();
        return;
    }
    if (op == Operation::Acknowledge) {
        m_backoff.reset();
        if (m_pendingHint && !m_confirmed) {
            m_confirmed = true;
            qInfo() << "Gmail event acknowledged. Publish to acknowledgement (ms)"
                    << (m_firstPublished > 0 ? now - m_firstPublished : -1);
        }
        m_timer.start(200);
        setStatus(QStringLiteral("Listening"));
        return;
    }

    const auto entries = root.value("receivedMessages");
    if ((!entries.isUndefined() && !entries.isArray()) || entries.toArray().size() > batchSize) {
        retry(status);
        return;
    }
    const auto messages = entries.toArray();
    if (messages.isEmpty()) {
        // Some servers return an empty response early. Bound retry frequency.
        m_backoff.reset();
        m_timer.start(1000);
        setStatus(QStringLiteral("Listening"));
        return;
    }

    QJsonArray ids;
    qint64 pendingHint = 0;
    qint64 firstPublished = 0;
    const QString normalizedEmail = m_email.trimmed().toCaseFolded();
    for (const auto &entry : messages) {
        if (!entry.isObject()) {
            isolationFailure();
            return;
        }
        const auto envelope = entry.toObject();
        const auto id = envelope.value("ackId").toString();
        if (id.isEmpty() || id.size() > 4096) {
            retry(status);
            return;
        }
        const auto messageValue = envelope.value("message");
        if (!messageValue.isObject()) {
            isolationFailure();
            return;
        }
        const auto message = messageValue.toObject();
        const auto dataValue = message.value("data");
        if (!dataValue.isString()) {
            isolationFailure();
            return;
        }
        const auto decoded = decodeData(dataValue.toString());
        if (decoded.isEmpty()) {
            isolationFailure();
            return;
        }
        QJsonParseError parseError;
        const auto hintDocument = QJsonDocument::fromJson(decoded, &parseError);
        if (parseError.error != QJsonParseError::NoError || !hintDocument.isObject()) {
            isolationFailure();
            return;
        }
        const auto hint = hintDocument.object();
        const auto address = hint.value("emailAddress");
        if (!address.isString() || address.toString().trimmed().isEmpty()
            || address.toString().trimmed().toCaseFolded() != normalizedEmail) {
            // Never acknowledge or wake on another mailbox's event. A shared
            // subscription is a configuration error, not a hint source.
            isolationFailure();
            return;
        }
        qint64 history = 0;
        if (!positiveHistoryId(hint.value("historyId"), &history)) {
            isolationFailure();
            return;
        }
        if (history > pendingHint) {
            pendingHint = history;
            firstPublished = QDateTime::fromString(
                message.value("publishTime").toString(), Qt::ISODateWithMs).toMSecsSinceEpoch();
        }
        ids.append(id);
    }
    if (ids.isEmpty()) {
        isolationFailure();
        return;
    }
    // Only verified messages for this exact account are acknowledged.
    m_pendingHint = pendingHint;
    m_firstPublished = firstPublished;
    post(Operation::Acknowledge, {{"ackIds", ids}});
    if (pendingHint)
        emit mailboxChanged(pendingHint);
}
