#pragma once

#include <QString>
#include <QStringList>
#include <QUrl>

#include "notification_center_client/models.hpp"

namespace ncc::app {

    // Where clicking a notification takes the user. The app that sent it would know exactly
    // (its "default" action), but only the desktop's notification server can ask it, and only
    // while the notification is still shown; so this is the best guess from what was recorded.
    struct ClickTarget {
        QUrl url;               // If valid: open this file or page ...
        QString desktop_entry;  // ... otherwise start or raise this app, by its .desktop file name ...
        QString app_name;       // ... or, when that is empty, the app whose Name= is this.
    };

    // In order of preference:
    //   1. the first of urls (the x-kde-urls hint) that is a file, http or https URL: what the
    //      notification is about, such as a screenshot or a download;
    //   2. the first http or https link in the body's markup (<a href="...">);
    //   3. the sending app.
    ClickTarget click_target(const QStringList& urls, const QString& body, const QString& desktop_entry,
                             const QString& app_name);

    // click_target() of a notification as the daemon recorded it.
    ClickTarget click_target(const ncc::Notification& notification);

    // What a click opens, in a few words for a tooltip ("Open %1"): a file's name, a web page's
    // host, or the app's name (app_name, as the notification gave it).
    QString describe(const ClickTarget& target, const QString& app_name);

}
