#include "backend/daemon_launcher.hpp"

#include <chrono>

#include <QProcess>

// File-local helpers (internal linkage).
namespace {

    constexpr std::chrono::seconds kRetryInterval(10);

}  // namespace

ncc::app::DaemonLauncher::DaemonLauncher(const QProcessEnvironment& environment)
    : command(QProcess::splitCommand(environment.value(QStringLiteral("NCC_DAEMON_COMMAND")))),
      // No arguments in Exec: snapd would pass them on, and the daemon refuses ones it doesn't know.
      autostart(command.isEmpty() ? QString() : environment.value(QStringLiteral("NCC_DAEMON_AUTOSTART_FILE")),
                QStringLiteral("Notification Center service"), QStringLiteral("notification-centerd")),
      next_start(0),
      replaced(false) {}

bool ncc::app::DaemonLauncher::run(const QStringList& extra_arguments) {
    next_start.setRemainingTime(kRetryInterval);
    return QProcess::startDetached(command.first(), command.mid(1) + extra_arguments);
}

bool ncc::app::DaemonLauncher::can_start_at_login() const {
    return autostart.available();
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
    return autostart.set_enabled(enabled);
}
