#include "config/ConfigStore.h"

#include "config/JsonFile.h"

#include <QJsonArray>
#include <QJsonValue>

#include <utility>

namespace {
bool readString(const QJsonObject &object, const QString &key, QString *value,
                QStringList *errors)
{
    const QJsonValue json = object.value(key);
    if (json.isUndefined()) {
        return true;
    }
    if (!json.isString()) {
        if (errors) {
            *errors << QStringLiteral("%1 must be a string.").arg(key);
        }
        return false;
    }
    *value = json.toString();
    return true;
}

bool readBool(const QJsonObject &object, const QString &key, bool *value, QStringList *errors)
{
    const QJsonValue json = object.value(key);
    if (json.isUndefined()) {
        return true;
    }
    if (!json.isBool()) {
        if (errors) {
            *errors << QStringLiteral("%1 must be a boolean.").arg(key);
        }
        return false;
    }
    *value = json.toBool();
    return true;
}

bool readInt(const QJsonObject &object, const QString &key, int *value, QStringList *errors)
{
    const QJsonValue json = object.value(key);
    if (json.isUndefined()) {
        return true;
    }
    if (!json.isDouble()) {
        if (errors) {
            *errors << QStringLiteral("%1 must be an integer.").arg(key);
        }
        return false;
    }
    const double raw = json.toDouble();
    if (raw != static_cast<double>(static_cast<int>(raw))) {
        if (errors) {
            *errors << QStringLiteral("%1 must be an integer.").arg(key);
        }
        return false;
    }
    *value = static_cast<int>(raw);
    return true;
}
} // namespace

bool appConfigFromJson(const QJsonObject &object, AppConfig *config, QStringList *errors)
{
    QStringList localErrors;
    AppConfig parsed = defaultAppConfig();

    readInt(object, QStringLiteral("schema_version"), &parsed.schemaVersion, &localErrors);

    const QJsonValue accountsValue = object.value(QStringLiteral("accounts"));
    if (!accountsValue.isUndefined()) {
        if (!accountsValue.isArray()) {
            localErrors << QStringLiteral("accounts must be an array.");
        } else {
            const QJsonArray accounts = accountsValue.toArray();
            for (const QJsonValue &entry : accounts) {
                if (!entry.isObject()) {
                    localErrors << QStringLiteral("Each account must be an object.");
                    continue;
                }
                const QJsonObject accountObject = entry.toObject();
                AccountConfig account;
                readString(accountObject, QStringLiteral("id"), &account.id, &localErrors);
                readString(accountObject, QStringLiteral("email"), &account.email, &localErrors);
                readString(accountObject, QStringLiteral("display_name"), &account.displayName,
                           &localErrors);
                readBool(accountObject, QStringLiteral("enabled"), &account.enabled, &localErrors);
                readString(accountObject, QStringLiteral("pubsub_topic"), &account.pubsubTopic,
                           &localErrors);
                readString(accountObject, QStringLiteral("pubsub_subscription"),
                           &account.pubsubSubscription, &localErrors);
                parsed.accounts.append(account);
            }
        }
    }

    const QJsonValue notificationsValue = object.value(QStringLiteral("notifications"));
    if (!notificationsValue.isUndefined()) {
        if (!notificationsValue.isObject()) {
            localErrors << QStringLiteral("notifications must be an object.");
        } else {
            const QJsonObject notifications = notificationsValue.toObject();
            readBool(notifications, QStringLiteral("enabled"), &parsed.notifications.enabled,
                     &localErrors);
            readBool(notifications, QStringLiteral("polling_enabled"),
                     &parsed.notifications.pollingEnabled, &localErrors);
            readInt(notifications, QStringLiteral("poll_interval_minutes"),
                    &parsed.notifications.pollIntervalMinutes, &localErrors);
            readBool(notifications, QStringLiteral("include_updates"),
                     &parsed.notifications.includeUpdates, &localErrors);
            readBool(notifications, QStringLiteral("show_preview"),
                     &parsed.notifications.showPreview, &localErrors);
            readBool(notifications, QStringLiteral("priority_alerts"),
                     &parsed.notifications.priorityAlerts, &localErrors);
        }
    }

    const QJsonValue pubsubValue = object.value(QStringLiteral("pubsub"));
    if (!pubsubValue.isUndefined()) {
        if (!pubsubValue.isObject()) {
            localErrors << QStringLiteral("pubsub must be an object.");
        } else {
            const QJsonObject pubsub = pubsubValue.toObject();
            readBool(pubsub, QStringLiteral("enabled"), &parsed.pubsub.enabled, &localErrors);
            QString modeStr;
            if (readString(pubsub, QStringLiteral("mode"), &modeStr, &localErrors)
                && !modeStr.isEmpty()) {
                if (!pubSubModeFromString(modeStr, &parsed.pubsub.mode)) {
                    localErrors << QStringLiteral(
                        "pubsub.mode must be auto, relay, byok, or off.");
                }
            }
            if (readString(pubsub, QStringLiteral("relay_url"), &parsed.pubsub.relayUrl,
                           &localErrors)) {
                parsed.pubsub.relayUrl = parsed.pubsub.relayUrl.trimmed();
            }
            if (readString(pubsub, QStringLiteral("project_id"), &parsed.pubsub.projectId,
                           &localErrors)) {
                parsed.pubsub.projectId = parsed.pubsub.projectId.trimmed();
            }
            if (readString(pubsub, QStringLiteral("topic_prefix"), &parsed.pubsub.topicPrefix,
                           &localErrors)) {
                parsed.pubsub.topicPrefix = parsed.pubsub.topicPrefix.trimmed();
                if (parsed.pubsub.topicPrefix.isEmpty()) {
                    parsed.pubsub.topicPrefix = QStringLiteral("khat-");
                }
            }
        }
    }

    readBool(object, QStringLiteral("run_in_background"), &parsed.runInBackground, &localErrors);

    localErrors += validateAppConfig(parsed);
    if (!localErrors.isEmpty()) {
        if (errors) {
            *errors = localErrors;
        }
        return false;
    }

    *config = parsed;
    return true;
}

QJsonObject appConfigToJson(const AppConfig &config)
{
    QJsonObject root;
    root.insert(QStringLiteral("schema_version"), config.schemaVersion);

    QJsonArray accounts;
    for (const AccountConfig &account : config.accounts) {
        QJsonObject object;
        object.insert(QStringLiteral("id"), account.id);
        object.insert(QStringLiteral("email"), account.email);
        object.insert(QStringLiteral("display_name"), account.displayName);
        object.insert(QStringLiteral("enabled"), account.enabled);
        if (!account.pubsubTopic.isEmpty())
            object.insert(QStringLiteral("pubsub_topic"), account.pubsubTopic);
        if (!account.pubsubSubscription.isEmpty())
            object.insert(QStringLiteral("pubsub_subscription"), account.pubsubSubscription);
        accounts.append(object);
    }
    root.insert(QStringLiteral("accounts"), accounts);

    QJsonObject notifications;
    notifications.insert(QStringLiteral("enabled"), config.notifications.enabled);
    if (!config.notifications.pollingEnabled) {
        notifications.insert(QStringLiteral("polling_enabled"), false);
    }
    notifications.insert(QStringLiteral("poll_interval_minutes"),
                         config.notifications.pollIntervalMinutes);
    notifications.insert(QStringLiteral("include_updates"), config.notifications.includeUpdates);
    notifications.insert(QStringLiteral("show_preview"), config.notifications.showPreview);
    if (config.notifications.priorityAlerts) {
        notifications.insert(QStringLiteral("priority_alerts"), true);
    }
    root.insert(QStringLiteral("notifications"), notifications);

    const bool defaultPubSub = config.pubsub.enabled
        && config.pubsub.mode == PubSubMode::Auto
        && config.pubsub.relayUrl.isEmpty()
        && config.pubsub.projectId.isEmpty()
        && (config.pubsub.topicPrefix.isEmpty()
            || config.pubsub.topicPrefix == QStringLiteral("khat-"));
    if (!defaultPubSub) {
        QJsonObject pubsub;
        pubsub.insert(QStringLiteral("enabled"), config.pubsub.enabled);
        pubsub.insert(QStringLiteral("mode"), pubSubModeToString(config.pubsub.mode));
        if (!config.pubsub.relayUrl.isEmpty()) {
            pubsub.insert(QStringLiteral("relay_url"), config.pubsub.relayUrl);
        }
        if (!config.pubsub.projectId.isEmpty()) {
            pubsub.insert(QStringLiteral("project_id"), config.pubsub.projectId);
        }
        if (!config.pubsub.topicPrefix.isEmpty()
            && config.pubsub.topicPrefix != QStringLiteral("khat-")) {
            pubsub.insert(QStringLiteral("topic_prefix"), config.pubsub.topicPrefix);
        }
        root.insert(QStringLiteral("pubsub"), pubsub);
    }

    root.insert(QStringLiteral("run_in_background"), config.runInBackground);

    return root;
}

ConfigStore::ConfigStore(QString path)
    : m_path(std::move(path))
{
}

bool ConfigStore::load(QString *error)
{
    QJsonObject object;
    const JsonReadResult readResult = readJsonObjectFile(m_path, &object, error);
    if (readResult == JsonReadResult::Missing) {
        m_config = defaultAppConfig();
        return true;
    }
    if (readResult == JsonReadResult::Error) {
        return false;
    }

    AppConfig parsed;
    QStringList errors;
    if (!appConfigFromJson(object, &parsed, &errors)) {
        if (error) {
            *error = errors.join(QStringLiteral(" "));
        }
        return false;
    }

    m_config = parsed;
    return true;
}

bool ConfigStore::save(const AppConfig &config, QString *error)
{
    const QStringList errors = validateAppConfig(config);
    if (!errors.isEmpty()) {
        if (error) {
            *error = errors.join(QStringLiteral(" "));
        }
        return false;
    }
    if (!writeJsonObjectFile(m_path, appConfigToJson(config), error)) {
        return false;
    }
    m_config = config;
    return true;
}
