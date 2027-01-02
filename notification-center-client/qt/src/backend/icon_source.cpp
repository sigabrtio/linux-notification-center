#include "backend/icon_source.hpp"

#include <QHash>
#include <QStandardPaths>
#include <QUrl>

#include <KDesktopFile>

QString ncc::app::icon_source(const QString& app_icon, const QString& desktop_entry, const QString& app_name) {
    if (app_icon.startsWith(QLatin1String("file://"))) {
        return app_icon;
    }
    if (app_icon.startsWith(QLatin1Char('/'))) {
        return QUrl::fromLocalFile(app_icon).toString(QUrl::FullyEncoded);
    }
    if (!app_icon.isEmpty()) {
        return app_icon;  // An icon theme name.
    }
    const QString from_desktop_file = ncc::app::desktop_entry_icon(desktop_entry);
    if (from_desktop_file.startsWith(QLatin1Char('/'))) {
        return QUrl::fromLocalFile(from_desktop_file).toString(QUrl::FullyEncoded);
    }
    if (!from_desktop_file.isEmpty()) {
        return from_desktop_file;
    }
    if (!app_name.isEmpty()) {
        return app_name.toLower();
    }
    // Kirigami.Icon draws nothing for an empty source, not even its fallback.
    return QStringLiteral("preferences-desktop-notification-bell");
}

QString ncc::app::desktop_entry_icon(const QString& desktop_entry) {
    // The hint comes from whichever app sent the notification: only accept a plain file name.
    if (desktop_entry.isEmpty() || desktop_entry.contains(QLatin1Char('/'))) {
        return QString();
    }

    static QHash<QString, QString> cache;
    const auto cached = cache.constFind(desktop_entry);
    if (cached != cache.constEnd()) {
        return *cached;
    }

    QString icon;
    const QString path =
        QStandardPaths::locate(QStandardPaths::ApplicationsLocation, desktop_entry + QLatin1String(".desktop"));
    if (!path.isEmpty()) {
        icon = KDesktopFile(path).readIcon();
    }
    cache.insert(desktop_entry, icon);
    return icon;
}
