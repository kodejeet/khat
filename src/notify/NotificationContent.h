#pragma once

#include "model/MessageSummary.h"

#include <QString>

// Text shown in a GNOME notification. Only a short Gmail snippet is ever
// included; full message bodies are never fetched or displayed.
struct NotificationContent
{
    QString messageId;
    QString url;
    QString summary;
    QString body;
    QString actionLabel;
    QString appName;      // Empty defaults to "khat".
    QString desktopEntry; // Empty defaults to "khat".
    QString soundName;    // Optional freedesktop sound-name hint.
    quint64 receipt = 0; // Local correlation only. Never sent to D-Bus.
    int urgency = 1; // Freedesktop urgency: 0 low, 1 normal, 2 critical.
    // When true on a critical notification, close it after a fixed timeout so
    // it never stays pinned on screen (even when GNOME animations are disabled).
    bool autoCloseCritical = false;
};

constexpr auto kPriorityNotificationAppName = "khat (Priority)";
constexpr auto kPriorityNotificationDesktopEntry = "khat-priority";
constexpr auto kPriorityNotificationSoundName = "message-new-email";

void applyPriorityAlertMetadata(NotificationContent *content);

constexpr int kNotificationSenderLength = 120;
constexpr int kNotificationSubjectLength = 120;
constexpr int kNotificationPreviewLength = 160;

QString notificationSingleLine(const QString &text);
QString notificationDecodeHtmlEntities(const QString &text);
QString notificationTruncate(const QString &text, int maxLength);
// Sentence-aware variant for notification bodies: keeps whole sentences inside
// the limit and appends "…" only when text was actually cut.
QString notificationTruncateSentences(const QString &text, int maxLength);
QString notificationSenderDisplay(const QString &fromHeader);
QString notificationEscapeMarkup(const QString &text);

// `showAccount` is intended for configurations with more than one account.
NotificationContent buildNotificationContent(const MessageSummary &message,
                                             const QString &accountEmail,
                                             bool showPreview,
                                             bool showAccount,
                                             bool priorityAlerts = false);
