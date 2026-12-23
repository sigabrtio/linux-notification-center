// NotificationModel: the rows QML sees, their order and groups, and the change signals views rely
// on to keep their state.
#include <QAbstractItemModelTester>
#include <QDateTime>
#include <QSignalSpy>
#include <QTest>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "backend/notification_model.hpp"

// File-local helpers (internal linkage).
namespace {

    // The reference day of the tests, and a time on it.
    const QDate kToday(2026, 12, 20);

    std::int64_t at(const QDate& day, int hour) {
        return QDateTime(day, QTime(hour, 0)).toSecsSinceEpoch();
    }

    ncc::Notification notification(std::int64_t id, const std::string& app, std::int64_t created_at) {
        return ncc::Notification{id,
                                 static_cast<std::uint32_t>(id),
                                 app,
                                 "summary " + std::to_string(id),
                                 "body",
                                 created_at,
                                 ncc::NotificationStatus::kOpen,
                                 "",
                                 "",
                                 created_at,
                                 {},
                                 {}};
    }

    // Today at 1:00 + id minutes: later ids are newer.
    ncc::Notification notification(std::int64_t id, const std::string& summary) {
        ncc::Notification n = notification(id, "app", at(kToday, 1) + id * 60);
        n.summary = summary;
        return n;
    }

    ncc::app::NotificationModel* make_model(ncc::app::Grouping grouping) {
        auto* model = new ncc::app::NotificationModel(grouping, nullptr);
        model->set_today(kToday);
        return model;
    }

    std::vector<std::int64_t> ids(const ncc::app::NotificationModel& model) {
        std::vector<std::int64_t> result;
        for (int row = 0; row < model.rowCount(QModelIndex()); ++row) {
            result.push_back(
                model.data(model.index(row), ncc::app::NotificationModel::kNotificationIdRole).toLongLong());
        }
        return result;
    }

    // One string per row: its id, then "D:<day>" if it starts a day group, "A:<count>" if it
    // starts an app group, "E" if it ends one.
    QStringList layout(const ncc::app::NotificationModel& model) {
        QStringList result;
        for (int row = 0; row < model.rowCount(QModelIndex()); ++row) {
            const QModelIndex index = model.index(row);
            QString line =
                QString::number(model.data(index, ncc::app::NotificationModel::kNotificationIdRole).toLongLong());
            if (model.data(index, ncc::app::NotificationModel::kStartsDayRole).toBool()) {
                line += QStringLiteral(" D:") + model.data(index, ncc::app::NotificationModel::kGroupRole).toString();
            }
            if (model.data(index, ncc::app::NotificationModel::kStartsAppRole).toBool()) {
                line += QStringLiteral(" A:") +
                        QString::number(model.data(index, ncc::app::NotificationModel::kAppCountRole).toInt());
            }
            if (model.data(index, ncc::app::NotificationModel::kEndsAppRole).toBool()) {
                line += QStringLiteral(" E");
            }
            result.append(line);
        }
        return result;
    }

    // What a view knows of the model: rows read when inserted or changed, and moved or removed as
    // the signals say. After each update it must match layout(model), or a view shows stale
    // headers or counts.
    class ViewMirror {
    private:
        QStringList lines;

    public:
        explicit ViewMirror(const ncc::app::NotificationModel& model) {
            const auto read = [&model](int row) { return layout(model).at(row); };
            QObject::connect(&model, &QAbstractItemModel::rowsInserted, &model,
                             [this, read](const QModelIndex&, int first, int last) {
                                 for (int row = first; row <= last; ++row) {
                                     lines.insert(row, read(row));
                                 }
                             });
            QObject::connect(
                &model, &QAbstractItemModel::rowsRemoved, &model,
                [this](const QModelIndex&, int first, int last) { lines.remove(first, last - first + 1); });
            QObject::connect(&model, &QAbstractItemModel::rowsMoved, &model,
                             [this](const QModelIndex&, int start, int end, const QModelIndex&, int destination) {
                                 QVERIFY(start == end);  // The model moves one row at a time.
                                 lines.move(start, destination > start ? destination - 1 : destination);
                             });
            QObject::connect(&model, &QAbstractItemModel::dataChanged, &model,
                             [this, read](const QModelIndex& top_left, const QModelIndex& bottom_right) {
                                 for (int row = top_left.row(); row <= bottom_right.row(); ++row) {
                                     lines[row] = read(row);
                                 }
                             });
            QObject::connect(&model, &QAbstractItemModel::modelReset, &model,
                             [this, &model]() { lines = layout(model); });
        }

        const QStringList& seen() const { return lines; }
    };

    QList<int> group_roles() {
        return {ncc::app::NotificationModel::kGroupRole, ncc::app::NotificationModel::kStartsDayRole,
                ncc::app::NotificationModel::kStartsAppRole, ncc::app::NotificationModel::kAppCountRole,
                ncc::app::NotificationModel::kEndsAppRole};
    }

}  // namespace

class NotificationModelTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void exposes_every_field_under_its_role_name();
    void applies_inserts_removals_and_changes_without_a_reset();
    void an_identical_update_emits_nothing();
    void arranges_rows_newest_first_whatever_the_input_order();
    void groups_by_day();
    void groups_by_app_newest_app_first();
    void groups_by_day_then_app();
    void a_new_notification_moves_its_app_group_up_without_a_reset();
    void remove_takes_out_one_row_and_updates_its_group();
    void day_group_boundaries();
    void midnight_regroups_rows();
};

void NotificationModelTest::exposes_every_field_under_its_role_name() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByApp));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    model->update({ncc::Notification{
        7, 54, "mail", "New message", "Hi", at(kToday, 9), ncc::NotificationStatus::kOpen, "", "", 0, {}, {}}});

    const QModelIndex row = model->index(0);
    const auto names = model->roleNames();
    QCOMPARE(model->data(row, names.key("notificationId")).toLongLong(), 7);
    QCOMPARE(model->data(row, names.key("appName")).toString(), QStringLiteral("mail"));
    // No link or .desktop file: a click opens the app, by its name.
    QCOMPARE(model->data(row, names.key("opens")).toString(), QStringLiteral("mail"));
    QCOMPARE(model->data(row, names.key("bodyMarkup")).toString(), QStringLiteral("Hi"));
    QCOMPARE(model->data(row, names.key("status")).toString(), QStringLiteral("open"));

    // A status can change in place (a dismissal in a list that keeps dismissed ones).
    QSignalSpy changed(model.get(), &QAbstractItemModel::dataChanged);
    QVERIFY(model->set_status(7, ncc::NotificationStatus::kDismissed));
    QCOMPARE(model->data(row, names.key("status")).toString(), QStringLiteral("dismissed"));
    QCOMPARE(changed.count(), 1);
    QVERIFY(model->set_status(7, ncc::NotificationStatus::kDismissed));  // The same: no signal.
    QCOMPARE(changed.count(), 1);
    QVERIFY(!model->set_status(99, ncc::NotificationStatus::kDismissed));
    QCOMPARE(model->data(row, names.key("summary")).toString(), QStringLiteral("New message"));
    QCOMPARE(model->data(row, names.key("body")).toString(), QStringLiteral("Hi"));
    QCOMPARE(model->data(row, names.key("createdAt")).toDateTime(), QDateTime::fromSecsSinceEpoch(at(kToday, 9)));
    QCOMPARE(model->data(row, names.key("group")).toString(), QStringLiteral("today"));
    QCOMPARE(model->data(row, names.key("startsDay")).toBool(), false);  // Not grouped by day.
    QCOMPARE(model->data(row, names.key("startsApp")).toBool(), true);
    QCOMPARE(model->data(row, names.key("appCount")).toInt(), 1);
    QCOMPARE(model->data(row, names.key("endsApp")).toBool(), true);
    QCOMPARE(model->data(row, Qt::DisplayRole).toString(), QStringLiteral("New message"));
    QCOMPARE(model->property("count").toInt(), 1);
}

void NotificationModelTest::applies_inserts_removals_and_changes_without_a_reset() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByDay));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    ViewMirror view(*model);
    model->update({notification(5, "e"), notification(4, "d"), notification(3, "c"), notification(1, "a")});

    QSignalSpy resets(model.get(), &QAbstractItemModel::modelReset);
    QSignalSpy inserted(model.get(), &QAbstractItemModel::rowsInserted);
    QSignalSpy removed(model.get(), &QAbstractItemModel::rowsRemoved);
    QSignalSpy changed(model.get(), &QAbstractItemModel::dataChanged);
    QSignalSpy count_changed(model.get(), &ncc::app::NotificationModel::countChanged);

    // New 6 on top, 2 in the middle; 4 and 1 gone; 3's summary changed.
    model->update({notification(6, "f"), notification(5, "e"), notification(3, "C"), notification(2, "b")});

    QCOMPARE(ids(*model), (std::vector<std::int64_t>{6, 5, 3, 2}));
    QCOMPARE(model->data(model->index(2), ncc::app::NotificationModel::kSummaryRole).toString(), QStringLiteral("C"));
    QCOMPARE(resets.count(), 0);
    QCOMPARE(inserted.count(), 2);
    QCOMPARE(removed.count(), 2);
    // 3's content, and 5's group roles: 6 now starts the day instead.
    QCOMPARE(changed.count(), 2);
    QCOMPARE(count_changed.count(), 0);  // Still four rows.
    QCOMPARE(view.seen(), layout(*model));
}

void NotificationModelTest::an_identical_update_emits_nothing() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByDayThenApp));
    const std::vector<ncc::Notification> rows{notification(2, "b"), notification(1, "a")};
    model->update(rows);

    QSignalSpy any_change(model.get(), &QAbstractItemModel::dataChanged);
    QSignalSpy inserted(model.get(), &QAbstractItemModel::rowsInserted);
    QSignalSpy removed(model.get(), &QAbstractItemModel::rowsRemoved);
    QSignalSpy moved(model.get(), &QAbstractItemModel::rowsMoved);
    QSignalSpy resets(model.get(), &QAbstractItemModel::modelReset);
    model->update(rows);

    QCOMPARE(any_change.count() + inserted.count() + removed.count() + moved.count() + resets.count(), 0);
}

void NotificationModelTest::arranges_rows_newest_first_whatever_the_input_order() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByDay));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    model->update({notification(1, "a"), notification(3, "c"), notification(2, "b")});
    QCOMPARE(ids(*model), (std::vector<std::int64_t>{3, 2, 1}));

    // Same time: the larger id first.
    model->update({notification(10, "x", at(kToday, 5)), notification(11, "x", at(kToday, 5))});
    QCOMPARE(ids(*model), (std::vector<std::int64_t>{11, 10}));
}

void NotificationModelTest::groups_by_day() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByDay));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    ViewMirror view(*model);
    model->update({
        notification(1, "a", at(kToday.addDays(-9), 8)),
        notification(2, "b", at(kToday.addDays(-1), 8)),
        notification(3, "a", at(kToday.addDays(-1), 9)),
        notification(4, "b", at(kToday, 8)),
        notification(5, "a", at(kToday.addDays(-2), 8)),
    });

    // No app groups: apps stay interleaved, newest first.
    QCOMPARE(layout(*model), (QStringList{"4 D:today", "3 D:yesterday", "2", "5 D:older", "1"}));
    QCOMPARE(view.seen(), layout(*model));
}

void NotificationModelTest::groups_by_app_newest_app_first() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByApp));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    ViewMirror view(*model);
    model->update({
        notification(1, "Firefox", at(kToday, 8)),
        notification(2, "Mail", at(kToday, 9)),
        notification(3, "Firefox", at(kToday.addDays(-3), 10)),
        notification(4, "Firefox", at(kToday, 11)),
        notification(5, "Chat", at(kToday, 10)),
    });

    // Firefox has the newest (4), then Chat (5), then Mail (2). No day groups, whatever the days.
    QCOMPARE(layout(*model), (QStringList{"4 A:3", "1", "3 E", "5 A:1 E", "2 A:1 E"}));
    // Every row knows its group's size, not only the first.
    QCOMPARE(model->data(model->index(2), ncc::app::NotificationModel::kAppCountRole).toInt(), 3);
    QCOMPARE(view.seen(), layout(*model));
}

void NotificationModelTest::groups_by_day_then_app() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByDayThenApp));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    ViewMirror view(*model);
    model->update({
        notification(1, "Firefox", at(kToday, 8)),
        notification(2, "Mail", at(kToday, 9)),
        notification(3, "Firefox", at(kToday.addDays(-1), 10)),
        notification(4, "Firefox", at(kToday, 7)),
        notification(5, "Mail", at(kToday.addDays(-1), 9)),
        notification(6, "Firefox", at(kToday.addDays(-5), 9)),
    });

    QCOMPARE(layout(*model), (QStringList{
                                 "2 D:today A:1 E",
                                 "1 A:2",
                                 "4 E",
                                 "3 D:yesterday A:1 E",
                                 "5 A:1 E",
                                 "6 D:older A:1 E",
                             }));
    QCOMPARE(view.seen(), layout(*model));
}

void NotificationModelTest::a_new_notification_moves_its_app_group_up_without_a_reset() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByApp));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    ViewMirror view(*model);
    std::vector<ncc::Notification> rows{
        notification(1, "Firefox", at(kToday, 8)),
        notification(2, "Mail", at(kToday, 9)),
        notification(3, "Firefox", at(kToday, 10)),
        notification(4, "Chat", at(kToday, 11)),
    };
    model->update(rows);
    QCOMPARE(layout(*model), (QStringList{"4 A:1 E", "3 A:2", "1 E", "2 A:1 E"}));

    QSignalSpy resets(model.get(), &QAbstractItemModel::modelReset);
    QSignalSpy moved(model.get(), &QAbstractItemModel::rowsMoved);
    QSignalSpy changed(model.get(), &QAbstractItemModel::dataChanged);
    rows.push_back(notification(5, "Mail", at(kToday, 12)));
    model->update(rows);

    // Mail jumps to the top with both its notifications; the others keep their rows' state.
    QCOMPARE(layout(*model), (QStringList{"5 A:2", "2 E", "4 A:1 E", "3 A:2", "1 E"}));
    QCOMPARE(resets.count(), 0);
    QCOMPARE(moved.count(), 1);
    // 5 was inserted alone (count 1) before 2 moved up beside it, and 2 no longer starts Mail's
    // group: both are told, and only their group roles.
    QCOMPARE(changed.count(), 2);
    QCOMPARE(changed.at(0).at(2).value<QList<int>>(), group_roles());
    QCOMPARE(changed.at(1).at(2).value<QList<int>>(), group_roles());
    QCOMPARE(view.seen(), layout(*model));
}

void NotificationModelTest::remove_takes_out_one_row_and_updates_its_group() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByApp));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    ViewMirror view(*model);
    model->update({
        notification(1, "Firefox", at(kToday, 8)),
        notification(2, "Firefox", at(kToday, 9)),
        notification(3, "Mail", at(kToday, 7)),
    });
    QSignalSpy count_changed(model.get(), &ncc::app::NotificationModel::countChanged);
    QSignalSpy changed(model.get(), &QAbstractItemModel::dataChanged);

    QVERIFY(model->remove(2));
    QCOMPARE(layout(*model), (QStringList{"1 A:1 E", "3 A:1 E"}));
    QCOMPARE(count_changed.count(), 1);
    QCOMPARE(changed.count(), 1);  // 1 now starts Firefox's group.
    QCOMPARE(model->ids(), (std::vector<std::int64_t>{1, 3}));

    QVERIFY(!model->remove(2));
    QCOMPARE(count_changed.count(), 1);
    QCOMPARE(view.seen(), layout(*model));
}

void NotificationModelTest::day_group_boundaries() {
    QCOMPARE(ncc::app::day_group(kToday.addDays(1), kToday), QStringLiteral("today"));  // Clock skew.
    QCOMPARE(ncc::app::day_group(kToday, kToday), QStringLiteral("today"));
    QCOMPARE(ncc::app::day_group(kToday.addDays(-1), kToday), QStringLiteral("yesterday"));
    QCOMPARE(ncc::app::day_group(kToday.addDays(-2), kToday), QStringLiteral("older"));
    QCOMPARE(ncc::app::day_group(kToday.addDays(-400), kToday), QStringLiteral("older"));
    // Across a year boundary.
    QCOMPARE(ncc::app::day_group(QDate(2026, 12, 31), QDate(2027, 1, 1)), QStringLiteral("yesterday"));
}

void NotificationModelTest::midnight_regroups_rows() {
    std::unique_ptr<ncc::app::NotificationModel> model(make_model(ncc::app::Grouping::kByDayThenApp));
    QAbstractItemModelTester tester(model.get(), QAbstractItemModelTester::FailureReportingMode::QtTest);
    ViewMirror view(*model);
    model->update({
        notification(1, "Firefox", at(kToday, 8)),
        notification(2, "Mail", at(kToday.addDays(-1), 9)),
        notification(3, "Firefox", at(kToday.addDays(-1), 10)),
    });
    QCOMPARE(layout(*model), (QStringList{"1 D:today A:1 E", "3 D:yesterday A:1 E", "2 A:1 E"}));

    QSignalSpy resets(model.get(), &QAbstractItemModel::modelReset);
    model->set_today(kToday.addDays(1));  // Midnight passed: today's rows are yesterday's now.
    QCOMPARE(layout(*model), (QStringList{"1 D:yesterday A:1 E", "3 D:older A:1 E", "2 A:1 E"}));
    model->set_today(kToday.addDays(2));
    QCOMPARE(layout(*model), (QStringList{"1 D:older A:2", "3 E", "2 A:1 E"}));
    QCOMPARE(resets.count(), 0);

    QSignalSpy changed(model.get(), &QAbstractItemModel::dataChanged);
    model->set_today(kToday.addDays(2));  // Same day again: nothing to tell.
    QCOMPARE(changed.count(), 0);
    QCOMPARE(view.seen(), layout(*model));
}

QTEST_GUILESS_MAIN(NotificationModelTest)
#include "notification_model_test.moc"
