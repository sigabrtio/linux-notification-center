#pragma once

#include <vector>

#include <QAbstractListModel>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include "notification_center_client/models.hpp"

namespace ncc::app {

    // The apps that have notifications, for the Apps grid: from GET /v1/apps, in its order
    // (alphabetical), leaving out apps with no notifications stored (their history was cleared).
    class AppsModel : public QAbstractListModel {
        Q_OBJECT
        QML_ELEMENT
        QML_UNCREATABLE("Provided by NotificationBackend")

        Q_PROPERTY(int count READ count NOTIFY countChanged)

    private:
        std::vector<ncc::App> apps;

    public:
        enum Role {
            kAppNameRole = Qt::UserRole + 1,
            kIconSourceRole,   // icon_source() of its icon, desktop entry and name.
            kUnreadCountRole,  // Open plus expired: the badge.
            kTotalCountRole,
        };
        Q_ENUM(Role)

        explicit AppsModel(QObject* parent);

        // Un-copyable
        AppsModel(const AppsModel&) = delete;
        AppsModel(AppsModel&&) = delete;
        AppsModel& operator=(const AppsModel&) = delete;

        int rowCount(const QModelIndex& parent) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

        int count() const;

        // Makes the model hold latest (minus apps with no notifications). If the same apps are
        // listed, only their changed rows are announced, so the grid keeps its delegates.
        void update(const std::vector<ncc::App>& latest);

    Q_SIGNALS:
        void countChanged();
    };

}
