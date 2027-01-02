#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <stdlib.h>

#include "notification_center/sqlite_wrapper.hpp"
#include "notification_center/utils.hpp"

namespace {

    constexpr const char* kInit = R"sql(
        CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT NOT NULL);
        INSERT INTO items (name) VALUES ('alpha'), ('beta');
    )sql";

    std::string column_text(sqlite3_stmt* stmt, int column) {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, column));
        return text ? std::string(text, sqlite3_column_bytes(stmt, column)) : std::string();
    }

}  // namespace

TEST_CASE("Init script runs and query maps rows") {
    nc::SqliteWrapper db(":memory:", kInit);

    auto result = db.query<std::pair<std::int64_t, std::string>>(
        "SELECT id, name FROM items ORDER BY id",
        [](nc::Statement& stmt) { return std::pair{sqlite3_column_int64(stmt.get(), 0), column_text(stmt.get(), 1)}; },
        {});

    REQUIRE(result.is_ok());
    const auto& rows = result.get_ok();
    REQUIRE(rows.size() == 2);
    CHECK(rows[0] == std::pair<std::int64_t, std::string>{1, "alpha"});
    CHECK(rows[1] == std::pair<std::int64_t, std::string>{2, "beta"});
}

TEST_CASE("Query with no matching rows returns an empty vector") {
    nc::SqliteWrapper db(":memory:", kInit);
    auto result = db.query<std::string>("SELECT name FROM items WHERE id = 99",
                                        [](nc::Statement& stmt) { return column_text(stmt.get(), 0); }, {});
    REQUIRE(result.is_ok());
    CHECK(result.get_ok().empty());
}

TEST_CASE("update returns the number of changed rows") {
    nc::SqliteWrapper db(":memory:", kInit);

    auto updated = db.update("UPDATE items SET name = upper(name)", {});
    REQUIRE(updated.is_ok());
    CHECK(updated.get_ok() == 2);

    auto none = db.update("DELETE FROM items WHERE id = 99", {});
    REQUIRE(none.is_ok());
    CHECK(none.get_ok() == 0);
}

TEST_CASE("update runs every statement and sums their changes") {
    nc::SqliteWrapper db(":memory:", kInit);

    auto result = db.update("INSERT INTO items (name) VALUES ('gamma'); DELETE FROM items WHERE id = 1;", {});
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == 2);

    auto count = db.query<std::int64_t>("SELECT count(*) FROM items",
                                        [](nc::Statement& stmt) { return sqlite3_column_int64(stmt.get(), 0); }, {});
    REQUIRE(count.is_ok());
    CHECK(count.get_ok().at(0) == 2);
}

TEST_CASE("Invalid SQL returns UNKNOWN_ERROR") {
    nc::SqliteWrapper db(":memory:", kInit);

    auto bad_update = db.update("UPDATE no_such_table SET x = 1", {});
    REQUIRE_FALSE(bad_update.is_ok());
    CHECK(bad_update.get_error() == nc::SqliteError::UNKNOWN_ERROR);

    auto bad_query = db.query<int>("SELEKT 1", [](nc::Statement&) { return 0; }, {});
    REQUIRE_FALSE(bad_query.is_ok());
    CHECK(bad_query.get_error() == nc::SqliteError::UNKNOWN_ERROR);
}

TEST_CASE("Constraint violations return UNKNOWN_ERROR") {
    nc::SqliteWrapper db(":memory:", kInit);
    auto result = db.update("INSERT INTO items (id, name) VALUES (1, 'duplicate')", {});
    REQUIRE_FALSE(result.is_ok());
    CHECK(result.get_error() == nc::SqliteError::UNKNOWN_ERROR);
}

TEST_CASE("Constructor throws on a bad path or a bad init script") {
    CHECK_THROWS_AS(nc::SqliteWrapper("/nonexistent-dir/x/y.db", ""), std::runtime_error);
    CHECK_THROWS_AS(nc::SqliteWrapper(":memory:", "CREATE TABLE ("), std::runtime_error);
}

// ---- Parameters ------------------------------------------------------------

namespace {

    std::vector<std::string> all_names(nc::SqliteWrapper& db) {
        auto result = db.query<std::string>("SELECT name FROM items ORDER BY id",
                                            [](nc::Statement& stmt) { return column_text(stmt.get(), 0); }, {});
        REQUIRE(result.is_ok());
        return result.get_ok();
    }

}  // namespace

// Integer types that fit in int64 convert implicitly; ones that could narrow must be cast.
static_assert(std::is_constructible_v<nc::SqliteValue, int>);
static_assert(std::is_constructible_v<nc::SqliteValue, std::uint32_t>);
static_assert(!std::is_constructible_v<nc::SqliteValue, std::uint64_t>);

TEST_CASE("update binds parameters") {
    nc::SqliteWrapper db(":memory:", kInit);

    auto result = db.update("UPDATE items SET name = ? WHERE id = ?", {"renamed", 2});
    REQUIRE(result.is_ok());
    CHECK(result.get_ok() == 1);
    CHECK(all_names(db) == std::vector<std::string>{"alpha", "renamed"});
}

TEST_CASE("Parameter values are data, never SQL") {
    nc::SqliteWrapper db(":memory:", kInit);
    const std::string hostile = "x'); DROP TABLE items; --";

    REQUIRE(db.update("INSERT INTO items (name) VALUES (?)", {hostile}).is_ok());
    CHECK(all_names(db) == std::vector<std::string>{"alpha", "beta", hostile});
}

TEST_CASE("query binds parameters, including numbered and named placeholders") {
    nc::SqliteWrapper db(":memory:", kInit);
    auto by_name = [](nc::Statement& stmt) { return column_text(stmt.get(), 0); };

    auto positional = db.query<std::string>("SELECT name FROM items WHERE id = ?", by_name, {2});
    REQUIRE(positional.is_ok());
    CHECK(positional.get_ok() == std::vector<std::string>{"beta"});

    auto numbered = db.query<std::string>("SELECT name FROM items WHERE id >= ?1 AND name != ?2 ORDER BY id", by_name,
                                          {1, "alpha"});
    REQUIRE(numbered.is_ok());
    CHECK(numbered.get_ok() == std::vector<std::string>{"beta"});

    auto named = db.query<std::string>("SELECT name FROM items WHERE name = :name", by_name, {"alpha"});
    REQUIRE(named.is_ok());
    CHECK(named.get_ok() == std::vector<std::string>{"alpha"});
}

TEST_CASE("NULL and double parameters bind") {
    nc::SqliteWrapper db(":memory:", "CREATE TABLE t (a REAL, b TEXT);");
    REQUIRE(db.update("INSERT INTO t (a, b) VALUES (?, ?)", {2.5, nullptr}).is_ok());

    auto rows = db.query<std::pair<double, bool>>("SELECT a, b IS NULL FROM t",
                                                  [](nc::Statement& stmt) {
                                                      return std::pair{sqlite3_column_double(stmt.get(), 0),
                                                                       sqlite3_column_int(stmt.get(), 1) != 0};
                                                  },
                                                  {});
    REQUIRE(rows.is_ok());
    CHECK(rows.get_ok().at(0) == std::pair{2.5, true});
}

TEST_CASE("Wrong parameter count returns INVALID_ARGUMENT") {
    nc::SqliteWrapper db(":memory:", kInit);

    auto too_few = db.update("UPDATE items SET name = ? WHERE id = ?", {"x"});
    REQUIRE_FALSE(too_few.is_ok());
    CHECK(too_few.get_error() == nc::SqliteError::INVALID_ARGUMENT);

    auto too_many = db.query<int>("SELECT 1 WHERE ? = 1", [](nc::Statement&) { return 1; }, {1, 2});
    REQUIRE_FALSE(too_many.is_ok());
    CHECK(too_many.get_error() == nc::SqliteError::INVALID_ARGUMENT);

    // A placeholder with no parameters at all would otherwise silently bind NULL.
    auto missing = db.update("DELETE FROM items WHERE id = ?", {});
    REQUIRE_FALSE(missing.is_ok());
    CHECK(missing.get_error() == nc::SqliteError::INVALID_ARGUMENT);
    CHECK(all_names(db).size() == 2);
}

TEST_CASE("Parameters with several statements return INVALID_ARGUMENT and run nothing") {
    nc::SqliteWrapper db(":memory:", kInit);

    auto result = db.update("DELETE FROM items WHERE id = ?; DELETE FROM items;", {1});
    REQUIRE_FALSE(result.is_ok());
    CHECK(result.get_error() == nc::SqliteError::INVALID_ARGUMENT);
    CHECK(all_names(db).size() == 2);

    // Trailing whitespace and comments are fine.
    CHECK(db.update("DELETE FROM items WHERE id = ?;  -- done\n", {1}).is_ok());
    CHECK(all_names(db) == std::vector<std::string>{"beta"});
}

namespace {

    std::int64_t item_count(nc::SqliteWrapper& db) {
        auto rows = db.query<std::int64_t>("SELECT COUNT(*) FROM items",
                                           [](nc::Statement& stmt) { return sqlite3_column_int64(stmt.get(), 0); }, {});
        REQUIRE(rows.is_ok());
        return rows.get_ok().at(0);
    }

}  // namespace

TEST_CASE("transaction commits when the body returns true") {
    nc::SqliteWrapper db(":memory:", kInit);
    auto result = db.transaction([&db] {
        REQUIRE(db.update("INSERT INTO items (name) VALUES (?1)", {std::string("gamma")}).is_ok());
        REQUIRE(db.update("INSERT INTO items (name) VALUES (?1)", {std::string("delta")}).is_ok());
        return true;
    });
    REQUIRE(result.is_ok());
    CHECK(result.get_ok());
    CHECK(item_count(db) == 4);
}

TEST_CASE("transaction rolls back everything when the body returns false or throws") {
    nc::SqliteWrapper db(":memory:", kInit);

    auto declined = db.transaction([&db] {
        REQUIRE(db.update("INSERT INTO items (name) VALUES ('gamma')", {}).is_ok());
        return false;
    });
    REQUIRE(declined.is_ok());
    CHECK_FALSE(declined.get_ok());
    CHECK(item_count(db) == 2);

    CHECK_THROWS_AS(db.transaction([&db]() -> bool {
        REQUIRE(db.update("INSERT INTO items (name) VALUES ('gamma')", {}).is_ok());
        throw std::runtime_error("second step failed");
    }),
                    std::runtime_error);
    CHECK(item_count(db) == 2);

    // The connection is usable again afterwards.
    CHECK(db.transaction([] { return true; }).is_ok());
}

TEST_CASE("transactions do not nest") {
    nc::SqliteWrapper db(":memory:", kInit);
    auto outer = db.transaction([&db] {
        auto inner = db.transaction([] { return true; });
        REQUIRE_FALSE(inner.is_ok());
        CHECK(inner.get_error() == nc::SqliteError::INVALID_ARGUMENT);
        return true;
    });
    CHECK(outer.is_ok());
}

TEST_CASE("another thread's statement waits until the transaction ends") {
    nc::SqliteWrapper db(":memory:", kInit);
    std::thread other;
    bool other_ok = false;  // Checked on this thread: Catch2 assertions are not thread-safe.
    auto result = db.transaction([&] {
        REQUIRE(db.update("INSERT INTO items (name) VALUES ('inside')", {}).is_ok());
        // This insert blocks on the connection lock: if it ran now, the rollback below would
        // also undo it.
        other = std::thread(
            [&db, &other_ok] { other_ok = db.update("INSERT INTO items (name) VALUES ('outside')", {}).is_ok(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        return false;
    });
    other.join();
    CHECK(other_ok);
    REQUIRE(result.is_ok());
    auto names = db.query<std::string>("SELECT name FROM items ORDER BY id",
                                       [](nc::Statement& stmt) { return column_text(stmt.get(), 0); }, {});
    REQUIRE(names.is_ok());
    CHECK(names.get_ok() == std::vector<std::string>{"alpha", "beta", "outside"});
}

TEST_CASE("A private database file and its WAL files are only for the user") {
    namespace fs = std::filesystem;
    char dir_template[] = "/tmp/nc-private-db-XXXXXX";
    REQUIRE(mkdtemp(dir_template) != nullptr);
    const std::string path = std::string(dir_template) + "/test.db";
    const fs::perms user_only = fs::perms::owner_read | fs::perms::owner_write;

    SECTION("new") {}
    SECTION("created earlier with a wider mode") {
        std::ofstream(path).close();
        fs::permissions(path, user_only | fs::perms::group_read | fs::perms::others_read);
    }

    nc::utils::ensure_private_file(path);
    {
        nc::SqliteWrapper db(path, std::string("PRAGMA journal_mode = WAL;") + kInit);
        CHECK(fs::status(path).permissions() == user_only);
        CHECK(fs::status(path + "-wal").permissions() == user_only);
        CHECK(fs::status(path + "-shm").permissions() == user_only);
    }
    fs::remove_all(dir_template);
}
