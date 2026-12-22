#pragma once

#include <QString>
#include <QUrl>

namespace ncc::app {

    // text as a URL worth opening from a notification, or an invalid QUrl: only http and https
    // (with a host), and, if allow_files, file URLs. Anything else (a custom scheme handler, a
    // script URL, a relative path) could do more than show something.
    QUrl openable_url(const QString& text, bool allow_files);

    // Decodes the character references notification markup uses: &amp; &lt; &gt; &quot; &apos;,
    // numeric ones (&#38; &#x26;), &nbsp; and common typographic ones (&mdash; &hellip; &rsquo;
    // ...). Others are left as they are.
    QString decode_entities(const QString& text);

    // A notification body (the spec's markup: <b> <i> <u> <a href> <img>, entities, and \n for
    // line breaks) as safe Qt StyledText for Text.StyledText:
    //   - <b>, <i>, <u> and <br> are kept;
    //   - <a href> is kept for openable_url() web links, without its other attributes;
    //   - <img> is replaced by its alt text: loading it could fetch a remote image, telling
    //     the sender the notification was read;
    //   - any other tag is dropped, keeping its text;
    //   - all text is escaped again, and \n becomes <br>.
    QString body_markup(const QString& body);

}
