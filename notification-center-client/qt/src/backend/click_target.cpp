#include "click_target.hpp"

#include "markup.hpp"

#include <QRegularExpression>

ncc::app::ClickTarget ncc::app::click_target(const QStringList& urls, const QString& body, const QString& desktop_entry,
                                             const QString& app_name) {
    for (const QString& text : urls) {
        const QUrl url = ncc::app::openable_url(text, true);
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
        const QUrl url = ncc::app::openable_url(ncc::app::decode_entities(href), false);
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
    return click_target(urls, QString::fromStdString(notification.body),
                        QString::fromStdString(notification.desktop_entry),
                        QString::fromStdString(notification.app_name));
}

QString ncc::app::describe(const ClickTarget& target, const QString& app_name) {
    if (target.url.isValid()) {
        const QString name = target.url.isLocalFile() ? target.url.fileName() : target.url.host();
        return name.isEmpty() ? target.url.toDisplayString() : name;
    }
    return app_name.isEmpty() ? target.desktop_entry : app_name;
}
