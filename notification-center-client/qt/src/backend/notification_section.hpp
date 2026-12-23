#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include <QtQml/qqmlregistration.h>
#include <QDate>
#include <QObject>
#include <QString>

#include "notification_center_client/models.hpp"
#include "notification_model.hpp"

namespace ncc::app {

    // The daemon query for a category ("live", "expired", "dismissed" or "all") and a day
    // ("today", "yesterday", "older", or empty for any day), with days in local time as seen
    // from `today`. nullopt for an unknown category or day.
    //
    //   live      OPEN                                            (still showing)
    //   expired   EXPIRED                                         (timed out, never dismissed)
    //   dismissed DISMISSED, CLOSED_BY_APP, CLOSED_UNDEFINED      (acted on)
    //   all       every status (an empty status list)
    std::optional<ncc::NotificationFilter> section_filter(const QString& category, const QString& day,
                                                          const QDate& today);

    // One list of notifications the UI shows, e.g. "expired, today", or every notification of
    // one app (category "all" with an app name), with how many match in all (the list may hold
    // only the first ones). Its rows are grouped by app.
    class NotificationSection : public QObject {
        Q_OBJECT
        QML_ELEMENT
        QML_UNCREATABLE("Provided by NotificationBackend")

        Q_PROPERTY(QString category READ category NOTIFY filterChanged)
        Q_PROPERTY(QString day READ day NOTIFY filterChanged)
        // Only this app's notifications; empty for every app's.
        Q_PROPERTY(QString appName READ app_name NOTIFY filterChanged)
        Q_PROPERTY(ncc::app::NotificationModel* notifications READ notifications CONSTANT)
        Q_PROPERTY(int total READ total NOTIFY totalChanged)

    private:
        QString category_name;
        QString day_name;
        QString app;
        NotificationModel model;
        int total_count;

    public:
        NotificationSection(const QString& category, const QString& day, QObject* parent);

        // Un-copyable
        NotificationSection(const NotificationSection&) = delete;
        NotificationSection(NotificationSection&&) = delete;
        NotificationSection& operator=(const NotificationSection&) = delete;

        QString category() const;
        QString day() const;
        QString app_name() const;
        NotificationModel* notifications();
        int total() const;

        // Shows another category, day or app (and empties the list until the next update).
        void set_filter(const QString& category, const QString& day, const QString& app_name);
        // The latest rows and total from the daemon.
        void update(const std::vector<ncc::Notification>& rows, std::uint64_t total);
        // Takes a notification out at once (e.g. dismissed); false if it isn't listed.
        bool remove(std::int64_t id);
        void clear();

    Q_SIGNALS:
        void filterChanged();
        void totalChanged();
    };

}
