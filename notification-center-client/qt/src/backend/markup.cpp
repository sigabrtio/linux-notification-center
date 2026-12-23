#include "markup.hpp"

#include <QRegularExpression>

namespace {

    // An attribute's value in a tag's attributes: name="value" or name='value'.
    QString attribute(const QString& attributes, const QString& name) {
        const QRegularExpression pattern(QStringLiteral(R"x((?:^|\s)%1\s*=\s*(?:"([^"]*)"|'([^']*)'))x").arg(name),
                                         QRegularExpression::CaseInsensitiveOption);
        const auto match = pattern.match(attributes);
        if (!match.hasMatch()) {
            return QString();
        }
        return match.captured(1).isNull() ? match.captured(2) : match.captured(1);
    }

    // Text between tags, made safe: decoded, escaped again, \n as <br>.
    QString escaped_text(const QString& text) {
        QString safe = ncc::app::decode_entities(text).toHtmlEscaped();
        safe.replace(QStringLiteral("\n"), QStringLiteral("<br>"));
        return safe;
    }

}  // namespace

QUrl ncc::app::openable_url(const QString& text, bool allow_files) {
    const QUrl url(text.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.isRelative()) {
        return QUrl();
    }
    const QString scheme = url.scheme().toLower();
    const bool web = (scheme == QStringLiteral("http") || scheme == QStringLiteral("https")) && !url.host().isEmpty();
    const bool file = allow_files && scheme == QStringLiteral("file") && !url.path().isEmpty();
    return web || file ? url : QUrl();
}

QString ncc::app::decode_entities(const QString& text) {
    static const QRegularExpression entity(QStringLiteral(R"x(&(#[0-9]{1,7}|#[xX][0-9a-fA-F]{1,6}|[a-zA-Z]+);)x"));
    QString decoded;
    qsizetype last = 0;
    for (auto matches = entity.globalMatch(text); matches.hasNext();) {
        const auto match = matches.next();
        const QString name = match.captured(1);
        QString replacement;
        if (name.startsWith(QLatin1Char('#'))) {
            bool ok = false;
            const bool hex = name.size() > 1 && (name[1] == QLatin1Char('x') || name[1] == QLatin1Char('X'));
            const uint code = hex ? name.mid(2).toUInt(&ok, 16) : name.mid(1).toUInt(&ok, 10);
            // Only real characters: not NUL, surrogates or beyond Unicode.
            if (ok && code != 0 && code <= 0x10FFFF && (code < 0xD800 || code > 0xDFFF)) {
                const char32_t character = code;
                replacement = QString::fromUcs4(&character, 1);
            }
        } else {
            static const QHash<QString, QString> named = {
                {QStringLiteral("amp"), QStringLiteral("&")},
                {QStringLiteral("lt"), QStringLiteral("<")},
                {QStringLiteral("gt"), QStringLiteral(">")},
                {QStringLiteral("quot"), QStringLiteral("\"")},
                {QStringLiteral("apos"), QStringLiteral("'")},
                {QStringLiteral("nbsp"), QString(QChar(0x00A0))},
                // Common in text from web pages, though the spec only promises the ones above.
                {QStringLiteral("mdash"), QString(QChar(0x2014))},
                {QStringLiteral("ndash"), QString(QChar(0x2013))},
                {QStringLiteral("hellip"), QString(QChar(0x2026))},
                {QStringLiteral("middot"), QString(QChar(0x00B7))},
                {QStringLiteral("bull"), QString(QChar(0x2022))},
                {QStringLiteral("copy"), QString(QChar(0x00A9))},
                {QStringLiteral("reg"), QString(QChar(0x00AE))},
                {QStringLiteral("trade"), QString(QChar(0x2122))},
                {QStringLiteral("euro"), QString(QChar(0x20AC))},
                {QStringLiteral("lsquo"), QString(QChar(0x2018))},
                {QStringLiteral("rsquo"), QString(QChar(0x2019))},
                {QStringLiteral("ldquo"), QString(QChar(0x201C))},
                {QStringLiteral("rdquo"), QString(QChar(0x201D))},
                {QStringLiteral("laquo"), QString(QChar(0x00AB))},
                {QStringLiteral("raquo"), QString(QChar(0x00BB))},
            };
            // Names are case-sensitive in HTML, but &AMP; and the like are common enough.
            replacement = named.value(name.toLower());
        }
        if (replacement.isNull()) {
            continue;  // Unknown: stays as written.
        }
        decoded += text.mid(last, match.capturedStart() - last) + replacement;
        last = match.capturedEnd();
    }
    return decoded + text.mid(last);
}

QString ncc::app::body_markup(const QString& body) {
    static const QRegularExpression tag(QStringLiteral(R"x(<\s*(/?)\s*([a-zA-Z][a-zA-Z0-9]*)([^<>]*)>)x"));
    QString markup;
    qsizetype last = 0;
    bool in_link = false;  // Inside an <a> that was kept, so its </a> is kept too.
    for (auto matches = tag.globalMatch(body); matches.hasNext();) {
        const auto match = matches.next();
        markup += escaped_text(body.mid(last, match.capturedStart() - last));
        last = match.capturedEnd();

        const bool closing = !match.captured(1).isEmpty();
        const QString name = match.captured(2).toLower();
        const QString attributes = match.captured(3);
        if (name == QStringLiteral("b") || name == QStringLiteral("i") || name == QStringLiteral("u")) {
            markup += (closing ? QStringLiteral("</") : QStringLiteral("<")) + name + QStringLiteral(">");
        } else if (name == QStringLiteral("br")) {
            markup += QStringLiteral("<br>");
        } else if (name == QStringLiteral("a")) {
            if (closing) {
                if (in_link) {
                    markup += QStringLiteral("</a>");
                }
                in_link = false;
            } else {
                if (in_link) {
                    markup += QStringLiteral("</a>");  // Links don't nest.
                }
                const QUrl url = openable_url(decode_entities(attribute(attributes, QStringLiteral("href"))), false);
                in_link = url.isValid();
                if (in_link) {
                    markup += QStringLiteral("<a href=\"") + url.toString(QUrl::FullyEncoded).toHtmlEscaped() +
                              QStringLiteral("\">");
                }
            }
        } else if (name == QStringLiteral("img") && !closing) {
            markup += escaped_text(attribute(attributes, QStringLiteral("alt")));
        }
        // Any other tag: dropped.
    }
    markup += escaped_text(body.mid(last));
    if (in_link) {
        markup += QStringLiteral("</a>");
    }
    return markup;
}
