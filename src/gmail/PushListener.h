#pragma once

#include <QObject>
#include <QString>

// Common interface for Gmail push notification transports:
// - RelayPush (Mode A production default): connects to the khat push relay
//   over HTTPS SSE using a short-lived identity-verified session token.
// - GmailPush (Mode B BYOK override): pulls directly from a user-owned
//   dedicated Google Cloud Pub/Sub subscription.
//
// In both modes, a hint never advances the durable history cursor; only
// SyncService commits successfully fetched mail.
class PushListener : public QObject
{
    Q_OBJECT

public:
    using QObject::QObject;
    ~PushListener() override = default;

    virtual void setToken(const QString &token) = 0;
    virtual void setIdentityToken(const QString &idToken) { Q_UNUSED(idToken) }
    virtual void setOnline(bool online) = 0;
    virtual QString status() const = 0;
    virtual bool isHealthy() const = 0;
    virtual QString email() const = 0;
    virtual QString transportName() const = 0;
    virtual QString topic() const = 0;
    virtual QString subscription() const { return QString(); }
    virtual QString relayUrl() const { return QString(); }

signals:
    void mailboxChanged(qint64 historyId);
    void statusChanged();
    void healthChanged(bool healthy);
};
