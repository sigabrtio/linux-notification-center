// AutostartFile: the .desktop files snapd reads at login.
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

#include "backend/autostart_file.hpp"

namespace {

    QByteArray contents(const QString& path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

}  // namespace

class AutostartFileTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void does_nothing_without_a_path();
    void writes_and_removes_the_file();
    void replaces_a_file_with_other_contents();
    void reports_a_file_it_cannot_write();
};

void AutostartFileTest::does_nothing_without_a_path() {
    const ncc::app::AutostartFile file(QString(), QStringLiteral("App"), QStringLiteral("app"));
    QVERIFY(!file.available());
    QCOMPARE(file.set_enabled(true), QString());
    QCOMPARE(file.set_enabled(false), QString());
}

void AutostartFileTest::writes_and_removes_the_file() {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("config/autostart/app.desktop"));
    const ncc::app::AutostartFile file(path, QStringLiteral("App"), QStringLiteral("app --hidden"));
    QVERIFY(file.available());

    QCOMPARE(file.set_enabled(true), QString());
    QCOMPARE(contents(path),
             QByteArray("[Desktop Entry]\nType=Application\nName=App\nNoDisplay=true\nExec=app --hidden\n"));

    QCOMPARE(file.set_enabled(false), QString());
    QVERIFY(!QFile::exists(path));
    QCOMPARE(file.set_enabled(false), QString());  // Already gone.
}

void AutostartFileTest::replaces_a_file_with_other_contents() {
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("app.desktop"));
    QCOMPARE(ncc::app::AutostartFile(path, QStringLiteral("App"), QStringLiteral("old")).set_enabled(true), QString());
    QCOMPARE(ncc::app::AutostartFile(path, QStringLiteral("App"), QStringLiteral("new")).set_enabled(true), QString());
    QVERIFY(contents(path).endsWith("\nExec=new\n"));
}

void AutostartFileTest::reports_a_file_it_cannot_write() {
    const ncc::app::AutostartFile file(QStringLiteral("/proc/nowhere/app.desktop"), QStringLiteral("App"),
                                       QStringLiteral("app"));
    QVERIFY(!file.set_enabled(true).isEmpty());
}

QTEST_GUILESS_MAIN(AutostartFileTest)
#include "autostart_file_test.moc"
