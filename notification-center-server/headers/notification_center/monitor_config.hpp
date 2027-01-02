#pragma once

#include <string>

namespace nc {

    // Which notification sources to record. The configuration file is JSON; a setting left out keeps
    // its built-in value, shown here:
    //
    //   {"portal_enabled": true, "notify_enabled": true}
    struct MonitorConfig {
        // org.freedesktop.impl.portal.Notification.AddNotification: apps using the desktop portal
        // (Flatpaks, and snaps whose libnotify switches to it).
        bool portal_enabled = true;
        // org.freedesktop.Notifications.Notify: most apps.
        bool notify_enabled = true;

        // The built-in configuration with the file's settings applied. Throws std::runtime_error,
        // naming the file, if it cannot be read or is not valid (unknown settings included, so that a
        // typing mistake does not go unnoticed).
        static MonitorConfig from_file(const std::string& path);
        // The same, from the file's text. Errors do not name a file.
        static MonitorConfig from_json(const std::string& text);
        // $XDG_CONFIG_HOME/notification-center/config.json, or under ~/.config. Empty if neither
        // XDG_CONFIG_HOME nor HOME is set.
        static std::string default_path();
    };

}  // namespace nc
