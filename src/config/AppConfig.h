#pragma once

#include <QList>
#include <QString>
#include <QStringList>

struct AccountConfig
{
    QString id;
    QString email;
    QString displayName;
    bool enabled = true;
    // Optional private topic. Each account needs its own topic and pull
    // subscription; when pubsubSubscription is empty, <topic>-sub is used.
    QString pubsubTopic;
    QString pubsubSubscription;
};

struct NotificationConfig
{
    bool enabled = true;
    int pollIntervalMinutes = 180;
    bool includeUpdates = true;
    bool showPreview = true;
};

struct AppConfig
{
    int schemaVersion = 1;
    QList<AccountConfig> accounts;
    NotificationConfig notifications;
    bool runInBackground = true;
};

constexpr int kDefaultPollIntervalMinutes = 180;
constexpr int kMinPollIntervalMinutes = 5;
constexpr int kMaxPollIntervalMinutes = 24 * 60;

AppConfig defaultAppConfig();

bool isValidPubSubTopic(const QString &topic);
bool isValidPubSubSubscription(const QString &subscription);
QString defaultPubSubSubscription(const QString &topic);
QString resolvedPubSubSubscription(const AccountConfig &account);

// Returns an empty list when the configuration is valid.
QStringList validateAppConfig(const AppConfig &config);
