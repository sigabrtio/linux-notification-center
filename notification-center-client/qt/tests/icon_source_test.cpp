// icon_source(): which icon a notification gets, from what the app sent.
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "backend/icon_source.hpp"

class IconSourceTest : public QObject {
    Q_OBJECT

private:
    QTemporaryDir data_home;  // Stands in for ~/.local/share, holding applications/*.desktop.

    void write_desktop_file(const QString& name, const QString& icon) {
        QFile file(data_home.path() + QStringLiteral("/applications/") + name + QStringLiteral(".desktop"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("[Desktop Entry]\nType=Application\nName=Test\nIcon=" + icon.toUtf8() + "\n");
    }

private Q_SLOTS:
    void initTestCase();
    void app_icon_wins();
    void desktop_entry_icon_is_next();
    void nothing_known_is_the_bell();
    void app_name_is_the_last_resort();
    void desktop_entry_names_cannot_reach_other_directories();
};

void IconSourceTest::initTestCase() {
    QVERIFY(data_home.isValid());
    QVERIFY(QDir(data_home.path()).mkpath(QStringLiteral("applications")));
    // Only our directory: the user's real .desktop files must not affect the results.
    qputenv("XDG_DATA_HOME", data_home.path().toUtf8());
    qputenv("XDG_DATA_DIRS", data_home.path().toUtf8());
    write_desktop_file(QStringLiteral("org.example.named"), QStringLiteral("example-icon"));
    write_desktop_file(QStringLiteral("org.example.pathed"), QStringLiteral("/opt/example/icon.png"));
}

void IconSourceTest::app_icon_wins() {
    const QString entry = QStringLiteral("org.example.named");
    QCOMPARE(ncc::app::icon_source(QStringLiteral("mail-unread"), entry, QStringLiteral("Mail")),
             QStringLiteral("mail-unread"));
    QCOMPARE(ncc::app::icon_source(QStringLiteral("/tmp/avatar one.png"), entry, QStringLiteral("Mail")),
             QStringLiteral("file:///tmp/avatar%20one.png"));
    QCOMPARE(ncc::app::icon_source(QStringLiteral("file:///tmp/avatar.png"), entry, QStringLiteral("Mail")),
             QStringLiteral("file:///tmp/avatar.png"));
}

void IconSourceTest::nothing_known_is_the_bell() {
    QCOMPARE(ncc::app::icon_source(QString(), QString(), QString()),
             QStringLiteral("preferences-desktop-notification-bell"));
}

void IconSourceTest::desktop_entry_icon_is_next() {
    QCOMPARE(ncc::app::icon_source(QString(), QStringLiteral("org.example.named"), QStringLiteral("Whatever")),
             QStringLiteral("example-icon"));
    QCOMPARE(ncc::app::icon_source(QString(), QStringLiteral("org.example.pathed"), QStringLiteral("Whatever")),
             QStringLiteral("file:///opt/example/icon.png"));
}

void IconSourceTest::app_name_is_the_last_resort() {
    QCOMPARE(ncc::app::icon_source(QString(), QString(), QStringLiteral("Firefox")), QStringLiteral("firefox"));
    QCOMPARE(ncc::app::icon_source(QString(), QStringLiteral("org.example.missing"), QStringLiteral("Firefox")),
             QStringLiteral("firefox"));
}

void IconSourceTest::desktop_entry_names_cannot_reach_other_directories() {
    QCOMPARE(ncc::app::desktop_entry_icon(QStringLiteral("../applications/org.example.named")), QString());
    QCOMPARE(ncc::app::desktop_entry_icon(QStringLiteral("/etc/passwd")), QString());
}

QTEST_GUILESS_MAIN(IconSourceTest)
#include "icon_source_test.moc"
