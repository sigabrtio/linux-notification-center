#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nc {

    // A D-Bus interface through which notifications reach the desktop.
    enum class NotificationSource {
        kNotify,  // org.freedesktop.Notifications.Notify: most apps.
        kPortal,  // org.freedesktop.impl.portal.Notification.AddNotification: apps using the desktop
                  // portal (Flatpaks, and snaps whose libnotify switches to it).
    };

    // "notify", "portal": the names used in the configuration file.
    std::string_view to_string(NotificationSource source);
    std::optional<NotificationSource> notification_source_from_string(std::string_view value);

    // Which sources to record on which desktop. The configuration file is JSON:
    //
    //   {"monitor": {"default": ["notify"], "KDE": ["notify", "portal"]}}
    //
    // Keys are desktop names (as in XDG_CURRENT_DESKTOP, any case), plus "default" for desktops not
    // listed. Entries in the file replace the built-in entry of the same name (shown above); the
    // other built-in entries stay.
    class MonitorConfig {
    private:
        std::map<std::string, std::vector<NotificationSource>> sources_by_desktop_;  // Lower-case names.

    public:
        // The built-in configuration.
        MonitorConfig();

        // The built-in configuration with the file's entries applied. Throws std::runtime_error,
        // naming the file, if it cannot be read or is not valid (unknown names included, so that a
        // typing mistake does not go unnoticed).
        static MonitorConfig from_file(const std::string& path);
        // The same, from the file's text. Errors do not name a file.
        static MonitorConfig from_json(const std::string& text);
        // $XDG_CONFIG_HOME/notification-center/config.json, or under ~/.config. Empty if neither
        // XDG_CONFIG_HOME nor HOME is set.
        static std::string default_path();

        // The sources for a desktop: a colon-separated list, most specific first (XDG_CURRENT_DESKTOP,
        // e.g. "ubuntu:GNOME"). The first name with an entry decides, else "default".
        const std::vector<NotificationSource>& sources_for(std::string_view desktop) const;
        // Whether any desktop has this source.
        bool uses(NotificationSource source) const;
    };

    // The desktop this user is running: XDG_CURRENT_DESKTOP, else what the login manager (logind)
    // says of their graphical session. nullopt while there is none: a service started at login
    // runs before the desktop, and without its environment.
    std::optional<std::string> current_desktop();

}  // namespace nc
