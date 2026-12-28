#pragma once

#include <QList>
#include <QString>
#include <QStringList>

enum class PubSubMode
{
    Auto,
    Relay,
    Byok,
    Off,
};

struct PubSubConfig
{
    // On by default; automatically falls back to polling when unavailable or failing.
    bool enabled = true;
    PubSubMode mode = PubSubMode::Auto;
    QString relayUrl;
    QString projectId;
    QString topicPrefix = QStringLiteral("khat-");
};

struct AccountConfig
{
    QString id;
    QString email;
    QString displayName;
    bool enabled = true;
    // Optional explicit per-account BYOK overrides. When empty and a default
    // project_id is configured, topics/subscriptions derive automatically from
    // <topicPrefix><accountId12>.
    QString pubsubTopic;
    QString pubsubSubscription;
};

struct NotificationConfig
{
    bool enabled = true;
    bool pollingEnabled = true;
    int pollIntervalMinutes = 10;
    bool includeUpdates = true;
    bool showPreview = true;
    // Opt-in: send notifications with Freedesktop CRITICAL urgency via a
    // dedicated khat-priority desktop entry so they bypass GNOME Do Not Disturb.
    bool priorityAlerts = false;
};

struct AppConfig
{
    int schemaVersion = 1;
    QList<AccountConfig> accounts;
    NotificationConfig notifications;
    PubSubConfig pubsub;
    bool runInBackground = true;
};

constexpr int kDefaultPollIntervalMinutes = 10;
constexpr int kMinPollIntervalMinutes = 5;
constexpr int kMaxPollIntervalMinutes = 24 * 60;

AppConfig defaultAppConfig();

QString pubSubModeToString(PubSubMode mode);
bool pubSubModeFromString(const QString &value, PubSubMode *out);

bool isValidPubSubProjectId(const QString &projectId);
bool isValidPubSubTopicPrefix(const QString &prefix);
bool isSecureRelayUrl(const QString &url);
bool isValidPubSubTopic(const QString &topic);
bool isValidPubSubSubscription(const QString &subscription);
QString defaultPubSubSubscription(const QString &topic);
QString defaultPubSubTopicForAccount(const QString &projectId,
                                     const QString &topicPrefix,
                                     const QString &accountId);
QString effectivePubSubProjectId(const AppConfig &config,
                                 const QString &clientProjectId = QString());
QString effectivePubSubRelayUrl(const AppConfig &config,
                                const QString &clientRelayUrl = QString());
PubSubMode resolvedPubSubMode(const AppConfig &config,
                              const AccountConfig &account,
                              const QString &clientRelayUrl = QString(),
                              const QString &clientProjectId = QString());
QString resolvedPubSubTopic(const AppConfig &config,
                            const AccountConfig &account,
                            const QString &clientProjectId = QString(),
                            const QString &defaultRelayTopic = QString());
QString resolvedPubSubSubscription(const AccountConfig &account);
QString resolvedPubSubSubscription(const AppConfig &config,
                                   const AccountConfig &account,
                                   const QString &clientProjectId = QString());

// Returns an empty list when the configuration is valid.
QStringList validateAppConfig(const AppConfig &config);
