#include "config/AppConfig.h"

#include <QRegularExpression>
#include <QSet>

namespace {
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
} // namespace

AppConfig defaultAppConfig()
{
    AppConfig config;
    config.schemaVersion = 1;
    config.notifications.enabled = true;
    config.notifications.pollIntervalMinutes = kDefaultPollIntervalMinutes;
    config.notifications.includeUpdates = true;
    config.notifications.showPreview = true;
    return config;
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

QString resolvedPubSubSubscription(const AccountConfig &account)
{
    if (account.pubsubTopic.isEmpty()) {
        return QString();
    }
    return account.pubsubSubscription.isEmpty()
        ? defaultPubSubSubscription(account.pubsubTopic)
        : account.pubsubSubscription;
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
