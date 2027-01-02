#include "backend/daemon_launcher.hpp"

#include <chrono>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIODevice>
#include <QProcess>
#include <QSaveFile>

// File-local helpers (internal linkage).
namespace {

    constexpr std::chrono::seconds kRetryInterval(10);

    // For the snap, snapd reads this file at login and replaces the first word of Exec with the snap's
    // own command for the daemon.
    QByteArray autostart_entry(const QStringList& command) {
        return "[Desktop Entry]\n"
               "Type=Application\n"
               "Name=Notification Center service\n"
               "Comment=Records desktop notifications\n"
               "NoDisplay=true\n"
               "Exec=" +
               command.join(QLatin1Char(' ')).toUtf8() + "\n";
    }

}  // namespace

ncc::app::DaemonLauncher::DaemonLauncher(const QProcessEnvironment& environment)
    : command(QProcess::splitCommand(environment.value(QStringLiteral("NCC_DAEMON_COMMAND")))),
      autostart_file(command.isEmpty() ? QString() : environment.value(QStringLiteral("NCC_AUTOSTART_FILE"))),
      next_start(0),
      replaced(false) {}

bool ncc::app::DaemonLauncher::run(const QStringList& extra_arguments) {
    next_start.setRemainingTime(kRetryInterval);
    return QProcess::startDetached(command.first(), command.mid(1) + extra_arguments);
}

bool ncc::app::DaemonLauncher::can_start_at_login() const {
    return !autostart_file.isEmpty();
}

bool ncc::app::DaemonLauncher::start() {
    if (command.isEmpty() || !next_start.hasExpired()) {
        return false;
    }
    return run({});
}

bool ncc::app::DaemonLauncher::replace() {
    if (command.isEmpty() || replaced) {
        return false;
    }
    replaced = true;
    return run({QStringLiteral("--replace")});
}

QString ncc::app::DaemonLauncher::set_start_at_login(bool enabled) const {
    if (autostart_file.isEmpty()) {
        return QString();
    }
    QFile current(autostart_file);
    if (!enabled) {
        return !current.exists() || current.remove() ? QString() : current.errorString();
    }

    const QByteArray entry = autostart_entry(command);
    if (current.open(QIODevice::ReadOnly) && current.readAll() == entry) {
        return QString();
    }
    QDir().mkpath(QFileInfo(autostart_file).path());
    QSaveFile file(autostart_file);  // Replaces the file in one step, so it is never half written.
    if (!file.open(QIODevice::WriteOnly) || file.write(entry) != entry.size() || !file.commit()) {
        return file.errorString();
    }
    return QString();
}
