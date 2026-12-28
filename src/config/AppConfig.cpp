#include "config/AppConfig.h"

#include <QRegularExpression>
#include <QSet>
#include <QUrl>

namespace {
const QRegularExpression &projectIdPattern()
{
    static const QRegularExpression pattern(QStringLiteral(
        R"(\A[a-z][a-z0-9-]{4,28}[a-z0-9]\z)"));
    return pattern;
}

const QRegularExpression &topicPrefixPattern()
{
    static const QRegularExpression pattern(QStringLiteral(
        R"(\A[a-zA-Z][a-zA-Z0-9._~-]{0,120}\z)"));
    return pattern;
}

const QRegularExpression &topicPattern()
{
    static const QRegularExpression pattern(QStringLiteral(
        R"(\Aprojects/([a-z][a-z0-9-]{4,28}[a-z0-9])/topics/[a-zA-Z][a-zA-Z0-9._~-]{2,250}\z)"));
    return pattern;
}

const QRegularExpression &subscriptionPattern()
{
    static const QRegularExpression pattern(QStringLiteral(
        R"(\Aprojects/([a-z][a-z0-9-]{4,28}[a-z0-9])/subscriptions/[a-zA-Z][a-zA-Z0-9._~-]{2,250}\z)"));
    return pattern;
}

QString sanitizeAccountSlug(const QString &accountId)
{
    QString slug;
    slug.reserve(12);
    for (const QChar ch : accountId) {
        if ((ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
            || (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z'))
            || (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))) {
            slug.append(ch.toLower());
            if (slug.size() >= 12) {
                break;
            }
        }
    }
    return slug;
}

QString buildDefaultRelayUrl()
{
#ifdef KHAT_DEFAULT_RELAY_URL
    return QStringLiteral(KHAT_DEFAULT_RELAY_URL).trimmed();
#else
    return QString();
#endif
}

QString buildDefaultProjectId()
{
#ifdef KHAT_DEFAULT_PUBSUB_PROJECT_ID
    return QStringLiteral(KHAT_DEFAULT_PUBSUB_PROJECT_ID).trimmed();
#else
    return QString();
#endif
}
} // namespace

AppConfig defaultAppConfig()
{
    AppConfig config;
    config.schemaVersion = 1;
    config.notifications.enabled = true;
    config.notifications.pollingEnabled = true;
    config.notifications.pollIntervalMinutes = kDefaultPollIntervalMinutes;
    config.notifications.includeUpdates = true;
    config.notifications.showPreview = true;
    config.notifications.priorityAlerts = false;
    config.pubsub.enabled = true;
    config.pubsub.mode = PubSubMode::Auto;
    config.pubsub.topicPrefix = QStringLiteral("khat-");
    return config;
}

QString pubSubModeToString(PubSubMode mode)
{
    switch (mode) {
    case PubSubMode::Auto:
        return QStringLiteral("auto");
    case PubSubMode::Relay:
        return QStringLiteral("relay");
    case PubSubMode::Byok:
        return QStringLiteral("byok");
    case PubSubMode::Off:
        return QStringLiteral("off");
    }
    return QStringLiteral("auto");
}

bool pubSubModeFromString(const QString &value, PubSubMode *out)
{
    const QString lowered = value.trimmed().toLower();
    PubSubMode mode = PubSubMode::Auto;
    if (lowered == QLatin1String("auto")) {
        mode = PubSubMode::Auto;
    } else if (lowered == QLatin1String("relay")) {
        mode = PubSubMode::Relay;
    } else if (lowered == QLatin1String("byok")) {
        mode = PubSubMode::Byok;
    } else if (lowered == QLatin1String("off")) {
        mode = PubSubMode::Off;
    } else {
        return false;
    }
    if (out) {
        *out = mode;
    }
    return true;
}

bool isValidPubSubProjectId(const QString &projectId)
{
    return projectIdPattern().match(projectId).hasMatch();
}

bool isValidPubSubTopicPrefix(const QString &prefix)
{
    return topicPrefixPattern().match(prefix).hasMatch();
}

bool isSecureRelayUrl(const QString &raw)
{
    const QUrl url(raw.trimmed());
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return false;
    }
    if (url.scheme() == QLatin1String("https")) {
        return true;
    }
    return url.scheme() == QLatin1String("http")
        && (url.host() == QLatin1String("127.0.0.1") || url.host() == QLatin1String("localhost"));
}

bool isValidPubSubTopic(const QString &topic)
{
    return topicPattern().match(topic).hasMatch();
}

bool isValidPubSubSubscription(const QString &subscription)
{
    return subscriptionPattern().match(subscription).hasMatch();
}

QString defaultPubSubSubscription(const QString &topic)
{
    QString subscription = topic;
    subscription.replace(QStringLiteral("/topics/"), QStringLiteral("/subscriptions/"));
    return subscription + QStringLiteral("-sub");
}

QString defaultPubSubTopicForAccount(const QString &projectId,
                                     const QString &topicPrefix,
                                     const QString &accountId)
{
    if (!isValidPubSubProjectId(projectId)) {
        return QString();
    }
    const QString prefix = topicPrefix.trimmed().isEmpty()
        ? QStringLiteral("khat-")
        : topicPrefix.trimmed();
    if (!isValidPubSubTopicPrefix(prefix)) {
        return QString();
    }
    const QString slug = sanitizeAccountSlug(accountId);
    if (slug.size() < 2) {
        return QString();
    }
    const QString topic = QStringLiteral("projects/%1/topics/%2%3").arg(projectId, prefix, slug);
    return isValidPubSubTopic(topic) ? topic : QString();
}

QString effectivePubSubProjectId(const AppConfig &config, const QString &clientProjectId)
{
    if (!config.pubsub.projectId.trimmed().isEmpty()) {
        return config.pubsub.projectId.trimmed();
    }
    if (!clientProjectId.trimmed().isEmpty()) {
        return clientProjectId.trimmed();
    }
    return buildDefaultProjectId();
}

QString effectivePubSubRelayUrl(const AppConfig &config, const QString &clientRelayUrl)
{
    if (!config.pubsub.relayUrl.trimmed().isEmpty()) {
        return config.pubsub.relayUrl.trimmed();
    }
    if (!clientRelayUrl.trimmed().isEmpty()) {
        return clientRelayUrl.trimmed();
    }
    return buildDefaultRelayUrl();
}

PubSubMode resolvedPubSubMode(const AppConfig &config,
                              const AccountConfig &account,
                              const QString &clientRelayUrl,
                              const QString &clientProjectId)
{
    if (!config.pubsub.enabled || config.pubsub.mode == PubSubMode::Off) {
        return PubSubMode::Off;
    }
    const QString relayUrl = effectivePubSubRelayUrl(config, clientRelayUrl);
    const QString projectId = effectivePubSubProjectId(config, clientProjectId);
    if (config.pubsub.mode == PubSubMode::Relay) {
        return !relayUrl.isEmpty() ? PubSubMode::Relay : PubSubMode::Off;
    }
    if (config.pubsub.mode == PubSubMode::Byok) {
        return (!account.pubsubTopic.isEmpty() || !projectId.isEmpty())
            ? PubSubMode::Byok
            : PubSubMode::Off;
    }
    // Auto mode: explicit per-account BYOK overrides take precedence; otherwise
    // prefer the production push relay when configured, then auto-derived BYOK.
    if (!account.pubsubTopic.isEmpty()) {
        return PubSubMode::Byok;
    }
    if (!relayUrl.isEmpty()) {
        return PubSubMode::Relay;
    }
    if (!projectId.isEmpty()) {
        return PubSubMode::Byok;
    }
    return PubSubMode::Off;
}

QString resolvedPubSubTopic(const AppConfig &config,
                            const AccountConfig &account,
                            const QString &clientProjectId,
                            const QString &defaultRelayTopic)
{
    if (!account.pubsubTopic.isEmpty()) {
        return account.pubsubTopic;
    }
    const PubSubMode mode = resolvedPubSubMode(config, account, QString(), clientProjectId);
    if (mode == PubSubMode::Relay && !defaultRelayTopic.isEmpty()) {
        return defaultRelayTopic;
    }
    const QString projectId = effectivePubSubProjectId(config, clientProjectId);
    if (!projectId.isEmpty()) {
        return defaultPubSubTopicForAccount(projectId, config.pubsub.topicPrefix, account.id);
    }
    return QString();
}

QString resolvedPubSubSubscription(const AccountConfig &account)
{
    if (account.pubsubTopic.isEmpty()) {
        return QString();
    }
    return account.pubsubSubscription.isEmpty()
        ? defaultPubSubSubscription(account.pubsubTopic)
        : account.pubsubSubscription;
}

QString resolvedPubSubSubscription(const AppConfig &config,
                                   const AccountConfig &account,
                                   const QString &clientProjectId)
{
    if (!account.pubsubSubscription.isEmpty()) {
        return account.pubsubSubscription;
    }
    const QString topic = account.pubsubTopic.isEmpty()
        ? defaultPubSubTopicForAccount(
              effectivePubSubProjectId(config, clientProjectId),
              config.pubsub.topicPrefix,
              account.id)
        : account.pubsubTopic;
    return topic.isEmpty() ? QString() : defaultPubSubSubscription(topic);
}

QStringList validateAppConfig(const AppConfig &config)
{
    QStringList errors;

    if (config.schemaVersion != 1) {
        errors << QStringLiteral("Unsupported schema_version %1 (expected 1).")
                      .arg(config.schemaVersion);
    }

    const int interval = config.notifications.pollIntervalMinutes;
    if (interval < kMinPollIntervalMinutes || interval > kMaxPollIntervalMinutes) {
        errors << QStringLiteral("poll_interval_minutes must be between %1 and %2.")
                      .arg(kMinPollIntervalMinutes)
                      .arg(kMaxPollIntervalMinutes);
    }

    if (!config.pubsub.projectId.isEmpty() && !isValidPubSubProjectId(config.pubsub.projectId)) {
        errors << QStringLiteral("pubsub.project_id must be a valid Google Cloud project ID.");
    }
    if (!config.pubsub.topicPrefix.isEmpty()
        && !isValidPubSubTopicPrefix(config.pubsub.topicPrefix)) {
        errors << QStringLiteral("pubsub.topic_prefix contains unsupported characters.");
    }
    if (!config.pubsub.relayUrl.isEmpty() && !isSecureRelayUrl(config.pubsub.relayUrl)) {
        errors << QStringLiteral(
            "pubsub.relay_url must be an HTTPS URL (or loopback HTTP for tests).");
    }

    static const QRegularExpression idPattern(QStringLiteral("^[A-Za-z0-9._-]{1,128}$"));
    static const QRegularExpression emailPattern(
        QStringLiteral("^[^@\\s]+@[^@\\s]+\\.[^@\\s]+$"));
    QSet<QString> topics;
    QSet<QString> subscriptions;
    QSet<QString> ids;
    QSet<QString> emails;
    for (const AccountConfig &account : config.accounts) {
        if (!idPattern.match(account.id).hasMatch()) {
            errors << QStringLiteral("Account id is empty or contains unsupported characters.");
        } else if (ids.contains(account.id)) {
            errors << QStringLiteral("Duplicate account id: %1").arg(account.id);
        }
        ids.insert(account.id);

        if (account.email.size() > 320 || !emailPattern.match(account.email).hasMatch()) {
            errors << QStringLiteral("Account %1 has an invalid email address.").arg(account.id);
        }
        const QString normalizedEmail = account.email.toCaseFolded();
        if (emails.contains(normalizedEmail)) {
            errors << QStringLiteral("Duplicate account email: %1").arg(account.email);
        }
        emails.insert(normalizedEmail);

        if (!account.pubsubSubscription.isEmpty() && account.pubsubTopic.isEmpty()) {
            errors << QStringLiteral(
                "pubsub_subscription requires pubsub_topic on the same account.");
        }
        if (!account.pubsubTopic.isEmpty()) {
            const auto topicMatch = topicPattern().match(account.pubsubTopic);
            const QString topicKey = account.pubsubTopic.toCaseFolded();
            if (!topicMatch.hasMatch() || topics.contains(topicKey)) {
                errors << QStringLiteral("Each Pub/Sub account needs a valid, dedicated topic.");
            }
            topics.insert(topicKey);

            const QString subscription = resolvedPubSubSubscription(account);
            const QString subscriptionKey = subscription.toCaseFolded();
            const auto subscriptionMatch = subscriptionPattern().match(subscription);
            const bool validSubscription =
                subscriptionMatch.hasMatch()
                && topicMatch.hasMatch()
                && subscriptionMatch.captured(1) == topicMatch.captured(1)
                && !subscriptions.contains(subscriptionKey);
            if (!validSubscription) {
                errors << QStringLiteral(
                    "Each Pub/Sub account needs a valid, dedicated subscription in the same "
                    "project as its topic.");
            }
            subscriptions.insert(subscriptionKey);
        }
        if (account.displayName.size() > 256) {
            errors << QStringLiteral("Account %1 display_name is too long.").arg(account.id);
        }
    }

    return errors;
}
