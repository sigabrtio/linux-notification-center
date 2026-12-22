// NotificationSection and section_filter: what each list of the UI asks the daemon for.
#include <QDateTime>
#include <QSignalSpy>
#include <QTest>

#include <cstdint>
#include <string>
#include <vector>

#include "backend/notification_section.hpp"

// File-local helpers (internal linkage).
namespace {

    const QDate kToday(2026, 12, 20);

    std::int64_t midnight(const QDate& day) {
        return day.startOfDay().toSecsSinceEpoch();
    }

    ncc::Notification notification(std::int64_t id) {
        return ncc::Notification{id, static_cast<std::uint32_t>(id), "app", "s", "b", 1797726000 + id,
                                 ncc::NotificationStatus::kOpen, "", "", 0, {}, {}};
    }

}  // namespace

class NotificationSectionTest : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void categories_map_to_statuses();
    void days_map_to_local_midnights();
    void unknown_categories_and_days_are_refused();
    void update_and_remove_keep_the_total();
    void a_new_filter_empties_the_list();
};

void NotificationSectionTest::categories_map_to_statuses() {
    using ncc::NotificationStatus;
    QCOMPARE(ncc::app::section_filter("live", "", kToday)->statuses, std::vector<NotificationStatus>{NotificationStatus::kOpen});
    QCOMPARE(ncc::app::section_filter("expired", "", kToday)->statuses,
             std::vector<NotificationStatus>{NotificationStatus::kExpired});
    QCOMPARE(ncc::app::section_filter("dismissed", "", kToday)->statuses,
             (std::vector<NotificationStatus>{NotificationStatus::kDismissed, NotificationStatus::kClosedByApp,
                                              NotificationStatus::kClosedUndefined}));
    // No day: no bounds.
    const auto all = ncc::app::section_filter("expired", "", kToday);
    QVERIFY(!all->created_at_gte.has_value());
    QVERIFY(!all->created_at_lt.has_value());
}

void NotificationSectionTest::days_map_to_local_midnights() {
    const auto today = ncc::app::section_filter("expired", "today", kToday);
    QCOMPARE(today->created_at_gte, std::optional<std::int64_t>(midnight(kToday)));
    QVERIFY(!today->created_at_lt.has_value());  // Includes clock skew into tomorrow.

    const auto yesterday = ncc::app::section_filter("expired", "yesterday", kToday);
    QCOMPARE(yesterday->created_at_gte, std::optional<std::int64_t>(midnight(kToday.addDays(-1))));
    QCOMPARE(yesterday->created_at_lt, std::optional<std::int64_t>(midnight(kToday)));

    const auto older = ncc::app::section_filter("dismissed", "older", kToday);
    QVERIFY(!older->created_at_gte.has_value());
    QCOMPARE(older->created_at_lt, std::optional<std::int64_t>(midnight(kToday.addDays(-1))));
}

void NotificationSectionTest::unknown_categories_and_days_are_refused() {
    QVERIFY(!ncc::app::section_filter("all", "", kToday).has_value());
    QVERIFY(!ncc::app::section_filter("live", "tomorrow", kToday).has_value());
}

void NotificationSectionTest::update_and_remove_keep_the_total() {
    ncc::app::NotificationSection section("expired", "today", nullptr);
    QSignalSpy total_changed(&section, &ncc::app::NotificationSection::totalChanged);

    section.update({notification(2), notification(1)}, 37);  // The first 2 of 37.
    QCOMPARE(section.total(), 37);
    QCOMPARE(section.notifications()->count(), 2);
    QCOMPARE(total_changed.count(), 1);

    QVERIFY(section.remove(1));
    QCOMPARE(section.total(), 36);
    QVERIFY(!section.remove(1));
    QCOMPARE(section.total(), 36);

    section.update({notification(2)}, 36);  // Same total: no signal.
    QCOMPARE(total_changed.count(), 2);
}

void NotificationSectionTest::a_new_filter_empties_the_list() {
    ncc::app::NotificationSection section("live", "", nullptr);
    section.update({notification(1)}, 1);
    QSignalSpy filter_changed(&section, &ncc::app::NotificationSection::filterChanged);

    section.set_filter("dismissed", "older");
    QCOMPARE(section.category(), QStringLiteral("dismissed"));
    QCOMPARE(section.day(), QStringLiteral("older"));
    QCOMPARE(section.notifications()->count(), 0);
    QCOMPARE(section.total(), 0);
    QCOMPARE(filter_changed.count(), 1);

    section.set_filter("dismissed", "older");  // The same: nothing to do.
    QCOMPARE(filter_changed.count(), 1);
}

QTEST_GUILESS_MAIN(NotificationSectionTest)
#include "notification_section_test.moc"
