#include "notify/FreedesktopNotificationBackend.h"

#include <QDBusMessage>
#include <QDBusServiceWatcher>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QStringList>
#include <QVariantMap>

namespace {
constexpr int kCallTimeoutMs = 5000;
constexpr int kDefaultTimeoutMs = -1;
constexpr auto kInterface = "org.freedesktop.Notifications";

QDBusMessage buildNotifyMessage(const QString &serviceName, const QString &objectPath,
                                const QString &appName, uint replacesId,
                                const QString &summary, const QString &body,
                                const QStringList &actions, int urgency,
                                const QString &desktopEntry, const QString &soundName,
                                bool autoStart)
{
    QDBusMessage message = QDBusMessage::createMethodCall(
        serviceName, objectPath, QString::fromLatin1(kInterface), QStringLiteral("Notify"));

    QVariantMap hints;
    hints.insert(QStringLiteral("urgency"),
                 QVariant::fromValue<uchar>(static_cast<uchar>(qBound(0, urgency, 2))));
    hints.insert(QStringLiteral("category"), QStringLiteral("email"));
    hints.insert(QStringLiteral("desktop-entry"), desktopEntry);
    if (!soundName.isEmpty()) {
        hints.insert(QStringLiteral("sound-name"), soundName);
    }

    // Leave banner lifetime and history to the desktop. Closing the D-Bus
    // notification also deletes its drawer entry and its click action.
    message << appName << replacesId << QStringLiteral("khat")
            << summary << body << actions << hints << kDefaultTimeoutMs;
    message.setAutoStartService(autoStart);
    return message;
}
} // namespace

FreedesktopNotificationBackend::FreedesktopNotificationBackend(QObject *parent)
    : FreedesktopNotificationBackend(QDBusConnection::sessionBus(), true, parent)
{
}

FreedesktopNotificationBackend::FreedesktopNotificationBackend(
    const QDBusConnection &connection, bool autoStartService, QObject *parent)
    : NotificationBackend(parent)
    , m_connection(connection)
    , m_autoStartService(autoStartService)
{
    connectToServer();
}

FreedesktopNotificationBackend::~FreedesktopNotificationBackend() = default;

void FreedesktopNotificationBackend::connectToServer()
{
    if (!m_connection.isConnected()) {
        return;
    }

    auto *owners = new QDBusServiceWatcher(m_serviceName, m_connection,
        QDBusServiceWatcher::WatchForOwnerChange, this);
    connect(owners, &QDBusServiceWatcher::serviceOwnerChanged, this,
            [this](const QString &, const QString &oldOwner, const QString &) {
                if (!oldOwner.isEmpty()) {
                    ++m_generation;
                    m_urls.clear();
                }
            });
    m_connection.connect(m_serviceName, m_objectPath, QString::fromLatin1(kInterface),
                         QStringLiteral("ActionInvoked"), this,
                         SLOT(handleActionInvoked(uint, QString)));
    m_connection.connect(m_serviceName, m_objectPath, QString::fromLatin1(kInterface),
                         QStringLiteral("NotificationClosed"), this,
                         SLOT(handleNotificationClosed(uint, uint)));
}

bool FreedesktopNotificationBackend::notify(const NotificationContent &content,
                                            QString *error)
{
    auto fail = [error](const QString &message) {
        if (error) {
            *error = message;
        }
        return false;
    };

    if (!m_connection.isConnected()) {
        return fail(QStringLiteral("The session D-Bus is not available."));
    }
    if (content.summary.isEmpty()) {
        return fail(QStringLiteral("Notification summary is empty."));
    }
    if (content.url.isEmpty()) {
        return fail(QStringLiteral("Notification has no Gmail URL."));
    }

    const int urgency = qBound(0, content.urgency, 2);
    const QString appName = content.appName.isEmpty() ? QStringLiteral("khat") : content.appName;
    const QString desktopEntry =
        content.desktopEntry.isEmpty() ? QStringLiteral("khat") : content.desktopEntry;
    const QString actionLabel = content.actionLabel.isEmpty()
        ? QStringLiteral("Open in Gmail")
        : content.actionLabel;
    const QStringList actions{QStringLiteral("default"), actionLabel};

    const QDBusMessage message = buildNotifyMessage(
        m_serviceName, m_objectPath, appName, 0u, content.summary, content.body,
        actions, urgency, desktopEntry, content.soundName, m_autoStartService);

    const QString url = content.url;
    auto *watcher =
        new QDBusPendingCallWatcher(m_connection.asyncCall(message, kCallTimeoutMs), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, watcher, url, receipt = content.receipt, generation = m_generation] {
                QDBusPendingReply<uint> reply(*watcher);
                watcher->deleteLater();
                if (generation != m_generation) {
                    emit resolved(receipt, false, false);
                    return;
                }
                if (reply.isError()) {
                    // A timeout could mean the desktop already displayed it.
                    const auto type = reply.error().type();
                    emit resolved(receipt, false, type == QDBusError::ServiceUnknown
                                  || type == QDBusError::NoServer
                                  || type == QDBusError::Disconnected);
                    emit failed(QStringLiteral("Notification server rejected the message: %1")
                                    .arg(reply.error().message()));
                    return;
                }

                const uint id = reply.value();
                if (!id) {
                    emit resolved(receipt, false, false);
                    emit failed(QStringLiteral("Notification server returned an invalid ID."));
                    return;
                }
                m_urls.insert(id, url);
                emit resolved(receipt, true, false);
                emit notificationSent(id);
            });

    return true;
}

void FreedesktopNotificationBackend::handleActionInvoked(uint id, const QString &action)
{
    if (action != QStringLiteral("default")) {
        return;
    }
    const QString url = m_urls.take(id);
    if (!url.isEmpty()) {
        emit activated(url);
    }
}

void FreedesktopNotificationBackend::handleNotificationClosed(uint id, uint)
{
    m_urls.remove(id);
}
