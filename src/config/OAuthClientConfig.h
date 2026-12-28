#pragma once

#include <QString>
#include <QUrl>

struct OAuthClientConfig
{
    QString clientId;
    QString clientSecret;
    QUrl authUri;
    QUrl tokenUri;
    QUrl revokeUri;
    QString scope;
    // Optional GCP project ID (also populated from Google's downloaded JSON).
    QString projectId;
    // Optional production Mode A push relay URL and default watch topic.
    QString pubsubRelayUrl;
    QString pubsubTopic;
};

OAuthClientConfig defaultOAuthClientConfig();

// Public Desktop OAuth client for the khat application. Google treats client
// secrets for installed applications as non-confidential; they identify the
// app, not the user. Authorization still requires explicit PKCE consent and
// tokens are stored only in the user's keyring. A local
// ~/.config/khat/oauth-client.json can override this client for forks or
// custom Google Cloud projects.
OAuthClientConfig builtInOAuthClientConfig();

// Returns an empty list when the configuration is valid.
QStringList validateOAuthClientConfig(const OAuthClientConfig &config);

bool isPlaceholderValue(const QString &value);
