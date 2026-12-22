#include "gmail/GmailPush.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <utility>

namespace {
constexpr int maxBytes = 256 * 1024;
constexpr int batchSize = 16;
constexpr qint64 day = 86400000;
qint64 integer(const QJsonValue &value)
{
    return value.isString() ? value.toString().toLongLong() : value.toInteger();
}
}

GmailPush::GmailPush(QNetworkAccessManager *network, QString email,
                     QString topic, QObject *parent)
    : QObject(parent), m_network(network), m_email(std::move(email)), m_topic(std::move(topic))
    , m_subscription(QStringLiteral("https://pubsub.googleapis.com/v1/")
                     + QString(m_topic).replace("/topics/", "/subscriptions/") + "-sub")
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
    if (m_online && !m_token.isEmpty())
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
}

void GmailPush::next()
{
    if (!m_online || m_reply || m_token.isEmpty())
        return;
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
        : m_subscription + (op == Operation::Pull ? ":pull" : ":acknowledge");
    QNetworkRequest request{QUrl(url)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setTransferTimeout(op == Operation::Pull ? 90000 : 20000);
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
    setStatus(QStringLiteral("Retrying, polling active"));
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
        if (expiry <= now + 60000 || integer(root.value("historyId")) <= 0) {
            retry(status);
            return;
        }
        m_renewAt = qMin(now + day, expiry - 30000);
        qInfo("Gmail watch registered");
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
    m_pendingHint = 0;
    m_firstPublished = 0;
    for (const auto &entry : messages) {
        const auto envelope = entry.toObject();
        const auto id = envelope.value("ackId").toString();
        if (id.isEmpty() || id.size() > 4096) {
            retry(status);
            return;
        }
        ids.append(id);
        // Acknowledge poison messages on this private subscription. Only a
        // matching account and valid history ID are allowed to wake up sync.
        const auto message = envelope.value("message").toObject();
        const auto data = message.value("data").toString().toLatin1();
        if (data.isEmpty() || data.size() > 4096)
            continue;
        const auto flags = QByteArray::AbortOnBase64DecodingErrors;
        auto decoded = QByteArray::fromBase64(data, flags);
        if (decoded.isEmpty())
            decoded = QByteArray::fromBase64(data, flags | QByteArray::Base64UrlEncoding);
        const auto hint = QJsonDocument::fromJson(decoded).object();
        if (hint.value("emailAddress").toString().compare(m_email, Qt::CaseInsensitive) != 0)
            continue;
        const auto history = integer(hint.value("historyId"));
        if (history > m_pendingHint) {
            m_pendingHint = history;
            m_firstPublished = QDateTime::fromString(
                message.value("publishTime").toString(), Qt::ISODateWithMs).toMSecsSinceEpoch();
        }
    }
    post(Operation::Acknowledge, {{"ackIds", ids}});
    if (m_pendingHint)
        emit mailboxChanged(m_pendingHint);
}
