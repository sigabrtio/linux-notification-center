#include "backend/notification_section.hpp"

#include <algorithm>
#include <limits>

#include <QDateTime>

std::optional<ncc::NotificationFilter> ncc::app::section_filter(const QString& category, const QString& day,
                                                                const QDate& today) {
    ncc::NotificationFilter filter;
    if (category == QStringLiteral("live")) {
        filter.statuses = {ncc::NotificationStatus::kOpen};
    } else if (category == QStringLiteral("expired")) {
        filter.statuses = {ncc::NotificationStatus::kExpired};
    } else if (category == QStringLiteral("dismissed")) {
        filter.statuses = {ncc::NotificationStatus::kDismissed, ncc::NotificationStatus::kClosedByApp,
                           ncc::NotificationStatus::kClosedUndefined};
    } else if (category == QStringLiteral("all")) {
        filter.statuses = {};  // No status parameter: every status.
    } else {
        return std::nullopt;
    }

    // Local midnights, as Unix seconds.
    const std::int64_t today_start = today.startOfDay().toSecsSinceEpoch();
    const std::int64_t yesterday_start = today.addDays(-1).startOfDay().toSecsSinceEpoch();
    if (day == QStringLiteral("today")) {
        filter.created_at_gte = today_start;
    } else if (day == QStringLiteral("yesterday")) {
        filter.created_at_gte = yesterday_start;
        filter.created_at_lt = today_start;
    } else if (day == QStringLiteral("older")) {
        filter.created_at_lt = yesterday_start;
    } else if (!day.isEmpty()) {
        return std::nullopt;
    }
    return filter;
}

ncc::app::NotificationSection::NotificationSection(const QString& category, const QString& day, QObject* parent)
    : QObject(parent),
      category_name(category),
      day_name(day),
      model(ncc::app::Grouping::kByApp, this),
      total_count(0) {}

QString ncc::app::NotificationSection::category() const {
    return category_name;
}

QString ncc::app::NotificationSection::day() const {
    return day_name;
}

QString ncc::app::NotificationSection::app_name() const {
    return app;
}

ncc::app::NotificationModel* ncc::app::NotificationSection::notifications() {
    return &model;
}

int ncc::app::NotificationSection::total() const {
    return total_count;
}

void ncc::app::NotificationSection::set_filter(const QString& category, const QString& day, const QString& app_name) {
    if (category == category_name && day == day_name && app_name == app) {
        return;
    }
    category_name = category;
    day_name = day;
    app = app_name;
    clear();
    Q_EMIT filterChanged();
}

void ncc::app::NotificationSection::update(const std::vector<ncc::Notification>& rows, std::uint64_t total) {
    model.update(rows);
    const int new_total = static_cast<int>(std::min<std::uint64_t>(total, std::numeric_limits<int>::max()));
    if (new_total != total_count) {
        total_count = new_total;
        Q_EMIT totalChanged();
    }
}

bool ncc::app::NotificationSection::remove(std::int64_t id) {
    if (!model.remove(id)) {
        return false;
    }
    if (total_count > 0) {
        --total_count;
        Q_EMIT totalChanged();
    }
    return true;
}

void ncc::app::NotificationSection::clear() {
    update({}, 0);
}
