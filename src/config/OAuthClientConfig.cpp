#include "config/OAuthClientConfig.h"

#include "config/AppConfig.h"

#include <QSet>
#include <QStringList>

namespace {
constexpr auto kGmailReadonlyScope = "https://www.googleapis.com/auth/gmail.readonly";
constexpr auto kBuiltInClientId =
    "1020255544070-eti08cr15cmopt133vcrbshtce89erfc.apps.googleusercontent.com";
// Desktop client secrets are non-confidential by design (Google ships them in
// installed applications). User tokens never live here.
constexpr auto kBuiltInClientSecret = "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";

bool isSecureEndpoint(const QUrl &url)
{
    if (!url.isValid() || url.host().isEmpty()) {
        return false;
    }
    if (url.scheme() == QStringLiteral("https")) {
        return true;
    }
    // Loopback HTTP is only tolerated for local test servers.
    return url.scheme() == QStringLiteral("http")
        && (url.host() == QStringLiteral("127.0.0.1")
            || url.host() == QStringLiteral("localhost"));
}
} // namespace

OAuthClientConfig defaultOAuthClientConfig()
{
    OAuthClientConfig config;
    config.authUri = QUrl(QStringLiteral("https://accounts.google.com/o/oauth2/v2/auth"));
    config.tokenUri = QUrl(QStringLiteral("https://oauth2.googleapis.com/token"));
    config.revokeUri = QUrl(QStringLiteral("https://oauth2.googleapis.com/revoke"));
    config.scope = QString::fromLatin1(kGmailReadonlyScope);
    return config;
}

OAuthClientConfig builtInOAuthClientConfig()
{
    OAuthClientConfig config = defaultOAuthClientConfig();
    config.clientId = QString::fromLatin1(kBuiltInClientId);
    config.clientSecret = QString::fromLatin1(kBuiltInClientSecret);
#ifdef KHAT_DEFAULT_PUBSUB_PROJECT_ID
    config.projectId = QStringLiteral(KHAT_DEFAULT_PUBSUB_PROJECT_ID).trimmed();
#endif
#ifdef KHAT_DEFAULT_RELAY_URL
    config.pubsubRelayUrl = QStringLiteral(KHAT_DEFAULT_RELAY_URL).trimmed();
#endif
#ifdef KHAT_DEFAULT_PUBSUB_TOPIC
    config.pubsubTopic = QStringLiteral(KHAT_DEFAULT_PUBSUB_TOPIC).trimmed();
#endif
    return config;
}

bool isPlaceholderValue(const QString &value)
{
    const QString upper = value.toUpper();
    return value.trimmed().isEmpty()
        || upper.contains(QStringLiteral("REPLACE"))
        || upper.contains(QStringLiteral("YOUR_"))
        || upper.contains(QStringLiteral("CHANGEME"))
        || upper.contains(QStringLiteral("PLACEHOLDER"))
        || upper.contains(QStringLiteral("EXAMPLE_CLIENT"));
}

QStringList validateOAuthClientConfig(const OAuthClientConfig &config)
{
    QStringList errors;

    if (isPlaceholderValue(config.clientId)) {
        errors << QStringLiteral("client_id is missing or still a placeholder.");
    } else if (!config.clientId.endsWith(QStringLiteral(".apps.googleusercontent.com"))) {
        errors << QStringLiteral("client_id must be a Google OAuth client ID ending in "
                                 ".apps.googleusercontent.com.");
    }

    if (isPlaceholderValue(config.clientSecret)) {
        errors << QStringLiteral("client_secret is missing or still a placeholder.");
    }

    if (!isSecureEndpoint(config.authUri)) {
        errors << QStringLiteral("auth_uri must be an HTTPS URL (or loopback HTTP for tests).");
    }
    if (!isSecureEndpoint(config.tokenUri)) {
        errors << QStringLiteral("token_uri must be an HTTPS URL (or loopback HTTP for tests).");
    }
    if (!isSecureEndpoint(config.revokeUri)) {
        errors << QStringLiteral("revoke_uri must be an HTTPS URL (or loopback HTTP for tests).");
    }

    const QStringList parts = config.scope.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const QSet<QString> allowed{
        QString::fromLatin1(kGmailReadonlyScope),
        QStringLiteral("openid"),
        QStringLiteral("email"),
    };
    bool hasGmailReadonly = false;
    bool scopeValid = !parts.isEmpty();
    for (const QString &part : parts) {
        if (!allowed.contains(part)) {
            scopeValid = false;
            break;
        }
        if (part == QLatin1String(kGmailReadonlyScope)) {
            hasGmailReadonly = true;
        }
    }
    if (!scopeValid || !hasGmailReadonly) {
        errors << QStringLiteral("scope must be exactly %1 (optionally with openid email); "
                                 "broader Gmail scopes are not permitted.")
                      .arg(QString::fromLatin1(kGmailReadonlyScope));
    }

    if (!config.projectId.isEmpty() && !isValidPubSubProjectId(config.projectId)) {
        errors << QStringLiteral("project_id must be a valid Google Cloud project ID.");
    }
    if (!config.pubsubRelayUrl.isEmpty() && !isSecureRelayUrl(config.pubsubRelayUrl)) {
        errors << QStringLiteral(
            "pubsub_relay_url must be an HTTPS URL (or loopback HTTP for tests).");
    }
    if (!config.pubsubTopic.isEmpty() && !isValidPubSubTopic(config.pubsubTopic)) {
        errors << QStringLiteral("pubsub_topic must be a valid Google Cloud Pub/Sub topic.");
    }

    return errors;
}
