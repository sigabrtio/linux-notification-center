// click_target(): where clicking a notification takes the user.
#include <QTest>

#include "backend/click_target.hpp"

class ClickTargetTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void the_url_hint_comes_first();
    void a_web_link_in_the_body_is_next();
    void the_app_is_the_last_resort();
    void only_safe_urls_are_opened();
    void a_notification_uses_its_recorded_fields();
    void the_description_names_what_opens();
};

void ClickTargetTest::the_url_hint_comes_first() {
    const auto target = ncc::app::click_target({QStringLiteral("file:///home/u/Pictures/shot.png")},
                                               QStringLiteral(R"x(<a href="https://example.org">see</a>)x"),
                                               QStringLiteral("org.kde.spectacle"), QStringLiteral("Spectacle"));
    QCOMPARE(target.url, QUrl(QStringLiteral("file:///home/u/Pictures/shot.png")));
    QVERIFY(target.desktop_entry.isEmpty());
    QVERIFY(target.app_name.isEmpty());
}

void ClickTargetTest::a_web_link_in_the_body_is_next() {
    // Single or double quotes, other attributes first, entities decoded.
    auto target = ncc::app::click_target({}, QStringLiteral(R"x(New reply <A class='x' HREF='https://example.org/t?a=1&amp;b=2'>here</A>)x"),
                                         QStringLiteral("firefox"), QStringLiteral("Firefox"));
    QCOMPARE(target.url, QUrl(QStringLiteral("https://example.org/t?a=1&b=2")));
    // The first usable link wins.
    target = ncc::app::click_target({}, QStringLiteral(R"x(<a href="mailto:a@b.c">x</a> <a href="http://one.example">1</a> <a href="http://two.example">2</a>)x"),
                                    QString(), QString());
    QCOMPARE(target.url, QUrl(QStringLiteral("http://one.example")));
}

void ClickTargetTest::the_app_is_the_last_resort() {
    auto target = ncc::app::click_target({}, QStringLiteral("plain text, https://not-a-link.example"),
                                         QStringLiteral("org.kde.kmail2"), QStringLiteral("KMail"));
    QVERIFY(!target.url.isValid());
    QCOMPARE(target.desktop_entry, QStringLiteral("org.kde.kmail2"));
    QVERIFY(target.app_name.isEmpty());

    // No .desktop file name: look the app up by its name.
    target = ncc::app::click_target({}, QString(), QString(), QStringLiteral("Thunderbird"));
    QVERIFY(!target.url.isValid());
    QVERIFY(target.desktop_entry.isEmpty());
    QCOMPARE(target.app_name, QStringLiteral("Thunderbird"));
}

void ClickTargetTest::only_safe_urls_are_opened() {
    // Other schemes, relative and malformed URLs are skipped, in the hint and in the body.
    const QStringList urls{QStringLiteral("javascript:alert(1)x"), QStringLiteral("relative/path.txt"),
                           QStringLiteral("myapp://do-something"), QStringLiteral("http://")};
    auto target = ncc::app::click_target(urls, QStringLiteral(R"x(<a href="javascript:alert(1)">x</a> <a href="file:///etc/passwd">y</a>)x"),
                                         QStringLiteral("app"), QString());
    QVERIFY(!target.url.isValid());
    QCOMPARE(target.desktop_entry, QStringLiteral("app"));
    // A file is fine in the hint (it is what the notification is about).
    target = ncc::app::click_target({QStringLiteral("myapp://x"), QStringLiteral("file:///tmp/a.iso")}, QString(), QString(), QString());
    QCOMPARE(target.url, QUrl(QStringLiteral("file:///tmp/a.iso")));
}

void ClickTargetTest::a_notification_uses_its_recorded_fields() {
    ncc::Notification notification;
    notification.app_name = "Downloads";
    notification.body = "file.iso";
    notification.desktop_entry = "org.kde.dolphin";
    QCOMPARE(ncc::app::click_target(notification).desktop_entry, QStringLiteral("org.kde.dolphin"));
    notification.urls = {"file:///home/u/Downloads/file.iso"};
    QCOMPARE(ncc::app::click_target(notification).url, QUrl(QStringLiteral("file:///home/u/Downloads/file.iso")));
}

void ClickTargetTest::the_description_names_what_opens() {
    const QString app = QStringLiteral("Firefox");
    QCOMPARE(ncc::app::describe({QUrl(QStringLiteral("file:///home/u/a%20b.png")), QString(), QString()}, app),
             QStringLiteral("a b.png"));
    QCOMPARE(ncc::app::describe({QUrl(QStringLiteral("https://www.example.org/x")), QString(), QString()}, app),
             QStringLiteral("www.example.org"));
    QCOMPARE(ncc::app::describe({QUrl(), QStringLiteral("firefox_firefox"), QString()}, app), app);
    QCOMPARE(ncc::app::describe({QUrl(), QStringLiteral("firefox_firefox"), QString()}, QString()),
             QStringLiteral("firefox_firefox"));
}

QTEST_GUILESS_MAIN(ClickTargetTest)
#include "click_target_test.moc"
