// DaemonLauncher: starting notification-centerd, now and at login.
#include <QFile>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QTest>

#include "backend/daemon_launcher.hpp"

namespace {

    QByteArray contents(const QString& path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    // A "daemon" that writes its arguments to a file, one run a line.
    QProcessEnvironment environment_for(const QTemporaryDir& dir) {
        QFile script(dir.filePath(QStringLiteral("daemon.sh")));
        if (script.open(QIODevice::WriteOnly)) {
            script.write("#!/bin/sh\necho \"run $*\" >> \"$(dirname \"$0\")/runs\"\n");
        }
        script.close();
        script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QProcessEnvironment environment;
        environment.insert(QStringLiteral("NCC_DAEMON_COMMAND"), script.fileName() + QStringLiteral(" serve"));
        environment.insert(QStringLiteral("NCC_AUTOSTART_FILE"),
                           dir.filePath(QStringLiteral("config/autostart/daemon.desktop")));
        return environment;
    }

}  // namespace

class DaemonLauncherTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void does_nothing_unless_the_package_asks_for_it();
    void starts_the_daemon_but_not_again_right_away();
    void replaces_a_running_daemon_once();
    void writes_and_removes_the_autostart_file();
    void reports_an_autostart_file_it_cannot_write();
};

void DaemonLauncherTest::does_nothing_unless_the_package_asks_for_it() {
    ncc::app::DaemonLauncher launcher{QProcessEnvironment()};
    QVERIFY(!launcher.can_start_at_login());
    QVERIFY(!launcher.start());
    QVERIFY(!launcher.replace());
    QCOMPARE(launcher.set_start_at_login(true), QString());
}

void DaemonLauncherTest::starts_the_daemon_but_not_again_right_away() {
    QTemporaryDir dir;
    ncc::app::DaemonLauncher launcher(environment_for(dir));
    QVERIFY(launcher.start());
    QVERIFY(!launcher.start());
    QTRY_COMPARE(contents(dir.filePath(QStringLiteral("runs"))), QByteArray("run serve\n"));
}

void DaemonLauncherTest::replaces_a_running_daemon_once() {
    QTemporaryDir dir;
    ncc::app::DaemonLauncher launcher(environment_for(dir));
    QVERIFY(launcher.replace());
    QVERIFY(!launcher.replace());
    QTRY_COMPARE(contents(dir.filePath(QStringLiteral("runs"))), QByteArray("run serve --replace\n"));
}

void DaemonLauncherTest::writes_and_removes_the_autostart_file() {
    QTemporaryDir dir;
    const QProcessEnvironment environment = environment_for(dir);
    const QString file = environment.value(QStringLiteral("NCC_AUTOSTART_FILE"));
    ncc::app::DaemonLauncher launcher(environment);
    QVERIFY(launcher.can_start_at_login());

    QCOMPARE(launcher.set_start_at_login(true), QString());
    QVERIFY(contents(file).startsWith("[Desktop Entry]\n"));
    // No arguments: snapd passes them on to the daemon, which would refuse to start.
    QVERIFY(contents(file).contains("\nExec=notification-centerd\n"));

    QCOMPARE(launcher.set_start_at_login(false), QString());
    QVERIFY(!QFile::exists(file));
    QCOMPARE(launcher.set_start_at_login(false), QString());  // Already gone.
}

void DaemonLauncherTest::reports_an_autostart_file_it_cannot_write() {
    QTemporaryDir dir;
    QProcessEnvironment environment = environment_for(dir);
    environment.insert(QStringLiteral("NCC_AUTOSTART_FILE"), QStringLiteral("/proc/nowhere/daemon.desktop"));
    QVERIFY(!ncc::app::DaemonLauncher(environment).set_start_at_login(true).isEmpty());
}

QTEST_GUILESS_MAIN(DaemonLauncherTest)
#include "daemon_launcher_test.moc"
