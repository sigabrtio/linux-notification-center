#include "click_target.hpp"

#include <QRegularExpression>

namespace {

    // A URL worth opening, or an invalid one. Only these schemes: anything else (a custom
    // scheme handler, a script URL) could do more than show something.
    QUrl openable(const QString& text, bool allow_files) {
        const QUrl url(text.trimmed(), QUrl::StrictMode);
        if (!url.isValid() || url.isRelative()) {
            return QUrl();
        }
        const QString scheme = url.scheme().toLower();
        const bool web = (scheme == QStringLiteral("http") || scheme == QStringLiteral("https")) && !url.host().isEmpty();
        const bool file = allow_files && scheme == QStringLiteral("file") && !url.path().isEmpty();
        return web || file ? url : QUrl();
    }

    // The body's markup escapes & in attribute values; the few entities a URL may contain.
    QString unescape(QString text) {
        text.replace(QStringLiteral("&quot;"), QStringLiteral("\""));
        text.replace(QStringLiteral("&apos;"), QStringLiteral("'"));
        text.replace(QStringLiteral("&lt;"), QStringLiteral("<"));
        text.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
        text.replace(QStringLiteral("&amp;"), QStringLiteral("&"));
        return text;
    }

}  // namespace

ncc::app::ClickTarget ncc::app::click_target(const QStringList& urls, const QString& body,
                                             const QString& desktop_entry, const QString& app_name) {
    for (const QString& text : urls) {
        const QUrl url = openable(text, true);
        if (url.isValid()) {
            return ClickTarget{url, QString(), QString()};
        }
    }
    // Links in the body: only web pages. A file link in a message's text is less likely to be
    // what it is about, and the body can come from anywhere (a web page's notification).
    static const QRegularExpression link(QStringLiteral(R"x(<a\s[^>]*?href\s*=\s*(?:"([^"]*)"|'([^']*)'))x"),
                                         QRegularExpression::CaseInsensitiveOption);
    for (auto match = link.globalMatch(body); match.hasNext();) {
        const auto found = match.next();
        const QString href = found.captured(1).isNull() ? found.captured(2) : found.captured(1);
        const QUrl url = openable(unescape(href), false);
        if (url.isValid()) {
            return ClickTarget{url, QString(), QString()};
        }
    }
    return ClickTarget{QUrl(), desktop_entry, desktop_entry.isEmpty() ? app_name : QString()};
}

ncc::app::ClickTarget ncc::app::click_target(const ncc::Notification& notification) {
    QStringList urls;
    for (const std::string& url : notification.urls) {
        urls.append(QString::fromStdString(url));
    }
    return click_target(urls, QString::fromStdString(notification.body), QString::fromStdString(notification.desktop_entry),
                        QString::fromStdString(notification.app_name));
}

QString ncc::app::describe(const ClickTarget& target, const QString& app_name) {
    if (target.url.isValid()) {
        const QString name = target.url.isLocalFile() ? target.url.fileName() : target.url.host();
        return name.isEmpty() ? target.url.toDisplayString() : name;
    }
    return app_name.isEmpty() ? target.desktop_entry : app_name;
}
