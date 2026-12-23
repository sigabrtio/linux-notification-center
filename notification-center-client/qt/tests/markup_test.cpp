// body_markup() and its helpers: notification body markup made safe for Text.StyledText.
#include <QTest>

#include "backend/markup.hpp"

class MarkupTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void formatting_tags_are_kept();
    void web_links_are_kept_and_others_dropped();
    void images_become_their_alt_text();
    void other_tags_are_dropped_keeping_their_text();
    void text_is_escaped_again();
    void entities_are_decoded();
    void only_web_and_file_urls_are_openable();
};

void MarkupTest::formatting_tags_are_kept() {
    QCOMPARE(ncc::app::body_markup(QStringLiteral("<b>sam</b>\nna 1 all")), QStringLiteral("<b>sam</b><br>na 1 all"));
    QCOMPARE(ncc::app::body_markup(QStringLiteral("<I>a</I> <u>b</u><br/>c< B >d</ b >")),
             QStringLiteral("<i>a</i> <u>b</u><br>c<b>d</b>"));
}

void MarkupTest::web_links_are_kept_and_others_dropped() {
    // Only href survives; entities in it are decoded, then the URL is escaped again.
    QCOMPARE(ncc::app::body_markup(QStringLiteral(
                 "see <a target=\"_blank\" href='https://example.org/t?a=1&amp;b=2' onclick=\"x\">here</a>!")),
             QStringLiteral("see <a href=\"https://example.org/t?a=1&amp;b=2\">here</a>!"));
    // Other schemes: the text stays, the link goes (and so does its </a>).
    QCOMPARE(ncc::app::body_markup(
                 QStringLiteral("<a href=\"javascript:void\">x</a> <a href=\"file:///etc/passwd\">y</a> <a>z</a>")),
             QStringLiteral("x y z"));
    // An unclosed link is closed; links don't nest.
    QCOMPARE(ncc::app::body_markup(QStringLiteral("<a href=\"http://a.example\">1 <a href=\"http://b.example\">2")),
             QStringLiteral("<a href=\"http://a.example\">1 </a><a href=\"http://b.example\">2</a>"));
}

void MarkupTest::images_become_their_alt_text() {
    QCOMPARE(ncc::app::body_markup(QStringLiteral(
                 "Look <img src=\"https://tracker.example/p.png\" alt=\"a cat\"/> and <img src=\"x.png\">")),
             QStringLiteral("Look a cat and "));
}

void MarkupTest::other_tags_are_dropped_keeping_their_text() {
    QCOMPARE(ncc::app::body_markup(
                 QStringLiteral("<font color=\"red\"><span style=\"x\">hi</span></font><script>s</script>")),
             QStringLiteral("his"));
}

void MarkupTest::text_is_escaped_again() {
    // Text that is not a tag stays text; a decoded &lt;b&gt; must not become a tag.
    QCOMPARE(ncc::app::body_markup(QStringLiteral("1 < 2 & 3 > 2, &lt;b&gt;not bold&lt;/b&gt;")),
             QStringLiteral("1 &lt; 2 &amp; 3 &gt; 2, &lt;b&gt;not bold&lt;/b&gt;"));
    QCOMPARE(ncc::app::body_markup(QStringLiteral("\"quoted\"")), QStringLiteral("&quot;quoted&quot;"));
}

void MarkupTest::entities_are_decoded() {
    QCOMPARE(ncc::app::decode_entities(QStringLiteral("&amp;&lt;&gt;&quot;&apos;&#38;&#x26;&AMP;")),
             QStringLiteral("&<>\"'&&&"));
    QCOMPARE(ncc::app::decode_entities(QStringLiteral("a&nbsp;b")), QStringLiteral("a\u00A0b"));
    QCOMPARE(ncc::app::decode_entities(QStringLiteral("&#x1F600;")), QString::fromUtf8("\xF0\x9F\x98\x80"));
    QCOMPARE(ncc::app::decode_entities(QStringLiteral("a &mdash; b&hellip; it&rsquo;s")),
             QStringLiteral("a \u2014 b\u2026 it\u2019s"));
    // Unknown names, NUL, surrogates and incomplete references stay as written.
    QCOMPARE(ncc::app::decode_entities(QStringLiteral("&zwsp; &#0; &#xD800; &amp")),
             QStringLiteral("&zwsp; &#0; &#xD800; &amp"));
}

void MarkupTest::only_web_and_file_urls_are_openable() {
    QVERIFY(ncc::app::openable_url(QStringLiteral("https://example.org"), false).isValid());
    QVERIFY(ncc::app::openable_url(QStringLiteral(" http://example.org/x "), false).isValid());
    QVERIFY(!ncc::app::openable_url(QStringLiteral("file:///tmp/a"), false).isValid());
    QVERIFY(ncc::app::openable_url(QStringLiteral("file:///tmp/a"), true).isValid());
    QVERIFY(!ncc::app::openable_url(QStringLiteral("http://"), true).isValid());
    QVERIFY(!ncc::app::openable_url(QStringLiteral("mailto:a@b.c"), true).isValid());
    QVERIFY(!ncc::app::openable_url(QStringLiteral("relative/path"), true).isValid());
}

QTEST_GUILESS_MAIN(MarkupTest)
#include "markup_test.moc"
