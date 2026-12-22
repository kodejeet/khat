#pragma once

#include <QProcess>
#include <QUrl>

inline bool openDesktopUrl(const QUrl &url)
{
    // One argument, no shell. GNOME handles the default browser selection.
    return url.isValid() && url.scheme() == QStringLiteral("https")
        && QProcess::startDetached(QStringLiteral("xdg-open"),
                                   {url.toString(QUrl::FullyEncoded)});
}
