#pragma once

#include <QByteArray>
#include <QString>

namespace ncc::app {

    // A .desktop file that makes one of the snap's programs start at login, or not when it is missing.
    //
    // snapd reads the file at login and runs the snap's app whose "autostart" (snap/snapcraft.yaml) names
    // it, with the arguments in Exec; the program in Exec is ignored.
    class AutostartFile {
    private:
        QString path;  // Empty: the package doesn't leave starting at login to the app.
        QByteArray entry;

    public:
        // name: the entry's Name. exec: the program's name and its arguments.
        AutostartFile(const QString& path, const QString& name, const QString& exec);

        // Un-copyable
        AutostartFile(const AutostartFile&) = delete;
        AutostartFile(AutostartFile&&) = delete;
        AutostartFile& operator=(const AutostartFile&) = delete;

        // Whether starting at login is the app's to decide.
        bool available() const;

        // Writes or removes the file. Returns an error message, empty on success (or if not available).
        QString set_enabled(bool enabled) const;
    };

}
