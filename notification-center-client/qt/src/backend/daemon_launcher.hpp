#pragma once

#include <QDeadlineTimer>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include "autostart_file.hpp"

namespace ncc::app {

    // Starts notification-centerd, now and at login, where the package leaves that to the app. The
    // snap does: snapd's own user services are experimental, and off unless the user turns them on.
    //
    // The package says so with two environment variables (see snap/snapcraft.yaml):
    //   NCC_DAEMON_COMMAND         the command that runs the daemon;
    //   NCC_DAEMON_AUTOSTART_FILE  the .desktop file that makes snapd start it at login.
    // Without them (a build from source, or a systemd unit) this class does nothing.
    class DaemonLauncher {
    private:
        QStringList command;  // Empty: not ours to start.
        AutostartFile autostart;
        QDeadlineTimer next_start;
        bool replaced;

        bool run(const QStringList& extra_arguments);

    public:
        explicit DaemonLauncher(const QProcessEnvironment& environment);

        // Un-copyable
        DaemonLauncher(const DaemonLauncher&) = delete;
        DaemonLauncher(DaemonLauncher&&) = delete;
        DaemonLauncher& operator=(const DaemonLauncher&) = delete;

        bool can_start_at_login() const;

        // Starts the daemon, which keeps running when the app quits. Returns whether it was started:
        // not if that isn't ours to do, or within 10 seconds of the last try (it may be starting still,
        // or fail every time).
        bool start();

        // Starts the daemon in place of the one running (left over from before an update). Once at
        // most: if the versions still differ then, another try would not help.
        bool replace();

        // Makes the daemon start at login, or not. Returns an error message, empty on success.
        QString set_start_at_login(bool enabled) const;
    };

}
