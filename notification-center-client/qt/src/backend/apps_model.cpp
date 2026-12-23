#include "backend/apps_model.hpp"

#include <algorithm>
#include <limits>

#include "backend/icon_source.hpp"

ncc::app::AppsModel::AppsModel(QObject* parent) : QAbstractListModel(parent) {}

int ncc::app::AppsModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : count();
}

int ncc::app::AppsModel::count() const {
    return static_cast<int>(apps.size());
}

QVariant ncc::app::AppsModel::data(const QModelIndex& index, int role) const {
    if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid)) {
        return {};
    }
    const ncc::App& app = apps[static_cast<std::size_t>(index.row())];
    const auto clamped = [](std::uint64_t value) {
        return static_cast<int>(std::min<std::uint64_t>(value, std::numeric_limits<int>::max()));
    };
    switch (role) {
        case Qt::DisplayRole:
        case kAppNameRole:
            return QString::fromStdString(app.app_name);
        case kIconSourceRole:
            return ncc::app::icon_source(QString::fromStdString(app.app_icon),
                                         QString::fromStdString(app.desktop_entry),
                                         QString::fromStdString(app.app_name));
        case kUnreadCountRole:
            return clamped(app.open + app.expired);
        case kTotalCountRole:
            return clamped(app.total);
        default:
            return {};
    }
}

QHash<int, QByteArray> ncc::app::AppsModel::roleNames() const {
    return {
        {kAppNameRole, "appName"},
        {kIconSourceRole, "iconSource"},
        {kUnreadCountRole, "unreadCount"},
        {kTotalCountRole, "totalCount"},
    };
}

void ncc::app::AppsModel::update(const std::vector<ncc::App>& latest) {
    std::vector<ncc::App> shown;
    std::copy_if(latest.begin(), latest.end(), std::back_inserter(shown),
                 [](const ncc::App& app) { return app.total > 0; });

    const bool same_apps = std::equal(shown.begin(), shown.end(), apps.begin(), apps.end(),
                                      [](const ncc::App& a, const ncc::App& b) { return a.app_name == b.app_name; });
    if (!same_apps) {
        const int count_before = count();
        beginResetModel();
        apps = std::move(shown);
        endResetModel();
        if (count() != count_before) {
            Q_EMIT countChanged();
        }
        return;
    }
    for (std::size_t i = 0; i < shown.size(); ++i) {
        if (!(shown[i] == apps[i])) {
            apps[i] = shown[i];
            const QModelIndex changed = index(static_cast<int>(i));
            Q_EMIT dataChanged(changed, changed);
        }
    }
}
