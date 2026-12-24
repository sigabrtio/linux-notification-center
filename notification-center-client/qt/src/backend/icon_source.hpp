#pragma once

#include <QString>

namespace ncc::app {

    // What to show as a notification's icon, as a value for Kirigami.Icon's source: an icon theme
    // name or a file:// URL. In order of preference:
    //   1. app_icon, as the app sent it (an icon name, an absolute path or a file:// URI);
    //   2. the Icon= of the app's .desktop file, named by desktop_entry;
    //   3. app_name in lower case, which often matches an icon name ("Firefox" -> "firefox");
    //   4. the bell, when nothing is known.
    // The QML side falls back to a generic icon when the theme has none by that name.
    QString icon_source(const QString& app_icon, const QString& desktop_entry, const QString& app_name);

    // The Icon= of <desktop_entry>.desktop in the standard applications directories, or "" if there
    // is none. Results are cached for the life of the process (called on the UI thread only).
    QString desktop_entry_icon(const QString& desktop_entry);

}
