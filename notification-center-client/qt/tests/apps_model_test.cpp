// AppsModel: the Apps grid's list, from GET /v1/apps.
#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTest>

#include "backend/apps_model.hpp"

class AppsModelTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void lists_apps_with_notifications_in_order();
    void changed_counts_update_rows_in_place();
    void a_different_set_of_apps_resets();
};

void AppsModelTest::lists_apps_with_notifications_in_order() {
    ncc::app::AppsModel model(nullptr);
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
    model.update({ncc::App{"Alpha", "alpha-icon", "", 1, 2, 3, 1, 1}, ncc::App{"cleared", "", "", 1, 2, 0, 0, 0},
                  ncc::App{"Mail", "", "org.kde.kmail2", 1, 2, 5, 0, 0}});

    QCOMPARE(model.count(), 2);  // "cleared" has no notifications left.
    const auto names = model.roleNames();
    QCOMPARE(model.data(model.index(0), names.key("appName")).toString(), QStringLiteral("Alpha"));
    QCOMPARE(model.data(model.index(0), names.key("iconSource")).toString(), QStringLiteral("alpha-icon"));
    QCOMPARE(model.data(model.index(0), names.key("unreadCount")).toInt(), 2);  // Open plus expired.
    QCOMPARE(model.data(model.index(0), names.key("totalCount")).toInt(), 3);
    QCOMPARE(model.data(model.index(1), names.key("appName")).toString(), QStringLiteral("Mail"));
    QCOMPARE(model.data(model.index(1), names.key("unreadCount")).toInt(), 0);
}

void AppsModelTest::changed_counts_update_rows_in_place() {
    ncc::app::AppsModel model(nullptr);
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
    model.update({ncc::App{"A", "", "", 0, 0, 1, 1, 0}, ncc::App{"B", "", "", 0, 0, 1, 1, 0}});
    QSignalSpy reset(&model, &QAbstractItemModel::modelReset);
    QSignalSpy changed(&model, &QAbstractItemModel::dataChanged);

    model.update({ncc::App{"A", "", "", 0, 0, 1, 1, 0}, ncc::App{"B", "", "", 0, 0, 2, 2, 0}});
    QCOMPARE(reset.count(), 0);
    QCOMPARE(changed.count(), 1);  // Only B.
    QCOMPARE(changed.at(0).at(0).value<QModelIndex>().row(), 1);
    QCOMPARE(model.data(model.index(1), model.roleNames().key("unreadCount")).toInt(), 2);
}

void AppsModelTest::a_different_set_of_apps_resets() {
    ncc::app::AppsModel model(nullptr);
    QAbstractItemModelTester tester(&model, QAbstractItemModelTester::FailureReportingMode::QtTest);
    model.update({ncc::App{"A", "", "", 0, 0, 1, 1, 0}});
    QSignalSpy count_changed(&model, &ncc::app::AppsModel::countChanged);

    model.update({ncc::App{"A", "", "", 0, 0, 1, 1, 0}, ncc::App{"New", "", "", 0, 0, 1, 1, 0}});
    QCOMPARE(model.count(), 2);
    QCOMPARE(count_changed.count(), 1);
    model.update({});
    QCOMPARE(model.count(), 0);
    QCOMPARE(count_changed.count(), 2);
}

QTEST_GUILESS_MAIN(AppsModelTest)
#include "apps_model_test.moc"
