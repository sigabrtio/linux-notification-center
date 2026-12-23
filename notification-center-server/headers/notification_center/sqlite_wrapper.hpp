#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

#include "cgrapht/models.hpp"

#include <sqlite3.h>

namespace nc {
    enum class SqliteError {
        CONNECTION_ERROR,
        INVALID_ARGUMENT,  // Parameter count mismatch, or parameters given with several statements.
        UNKNOWN_ERROR
    };
    struct StatementDeleter {
        void operator()(sqlite3_stmt* stmt) const { sqlite3_finalize(stmt); }
    };
    using Statement = std::unique_ptr<sqlite3_stmt, StatementDeleter>;

    // A value bound to a placeholder (?, ?NNN, :name, @name, $name), in order of position.
    // nullptr binds SQL NULL. Narrowing conversions (e.g. std::uint64_t) do not compile: cast explicitly.
    using SqliteValue = std::variant<std::nullptr_t, std::int64_t, double, std::string>;
    using SqliteParams = std::vector<SqliteValue>;

    // One SQLite connection, safe to share between threads: every call holds `mutex` for its
    // duration, and transaction() holds it from BEGIN to COMMIT, so statements from other threads
    // never land inside a transaction.
    class SqliteWrapper {
    private:
        sqlite3* db = nullptr;
        // Recursive: transaction() holds it while its body calls update() and query().
        mutable std::recursive_mutex mutex;

        // Prepares exactly one statement and binds params to it.
        cgrapht::Result<Statement, SqliteError> prepare_single(const std::string& query_str,
                                                               const SqliteParams& params);

    public:
        // Opens (or creates) the database at db_path (":memory:" for in-memory) and runs
        // init_script, which may hold several statements. Throws std::runtime_error on failure.
        SqliteWrapper(const std::string& db_path, const std::string& init_script);
        ~SqliteWrapper();

        // Un-copyable
        SqliteWrapper(const SqliteWrapper&) = delete;
        SqliteWrapper(SqliteWrapper&&) = delete;
        SqliteWrapper& operator=(const SqliteWrapper&) = delete;

        // Returns the number of rows changed.
        // With empty params ({}), runs every statement in query_str.
        // With non-empty params, query_str must hold exactly one statement, with one placeholder per param.
        cgrapht::Result<std::uint64_t, SqliteError> update(const std::string& query_str, const SqliteParams& params);

        // Runs the single statement in query_str with params bound, and maps each result row with row_mapper.
        template <typename T, typename F>
            requires std::is_invocable_r_v<T, F, std::unique_ptr<sqlite3_stmt, StatementDeleter>&>
        cgrapht::Result<std::vector<T>, SqliteError> query(const std::string& query_str, const F& row_mapper,
                                                           const SqliteParams& params);

        // Runs body between BEGIN IMMEDIATE and COMMIT, with this connection to itself. body uses
        // update() and query() as usual and returns true to commit, false to roll back. If body
        // throws, the transaction is rolled back and the exception rethrown. Returns whether it
        // committed, or an error if BEGIN or COMMIT failed (INVALID_ARGUMENT when called from
        // inside another transaction: they do not nest).
        template <typename F>
            requires std::is_invocable_r_v<bool, F>
        cgrapht::Result<bool, SqliteError> transaction(const F& body);
    };

}

// Template member: must be defined in the header so each caller can instantiate it.
template <typename T, typename F>
    requires std::is_invocable_r_v<T, F, std::unique_ptr<sqlite3_stmt, nc::StatementDeleter>&>
cgrapht::Result<std::vector<T>, nc::SqliteError> nc::SqliteWrapper::query(const std::string& query_str,
                                                                          const F& row_mapper,
                                                                          const nc::SqliteParams& params) {
    using QueryResult = cgrapht::Result<std::vector<T>, nc::SqliteError>;
    const std::lock_guard<std::recursive_mutex> lock(mutex);

    auto prepared = prepare_single(query_str, params);
    if (!prepared.is_ok()) {
        return QueryResult::error(prepared.get_error());
    }
    nc::Statement stmt = std::move(prepared).consume_ok();

    std::vector<T> rows;
    int rc = SQLITE_OK;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        rows.push_back(static_cast<T>(std::invoke(row_mapper, stmt)));
    }
    if (rc != SQLITE_DONE) {
        return QueryResult::error(nc::SqliteError::UNKNOWN_ERROR);
    }
    return QueryResult::success(std::move(rows));
}

template <typename F>
    requires std::is_invocable_r_v<bool, F>
cgrapht::Result<bool, nc::SqliteError> nc::SqliteWrapper::transaction(const F& body) {
    using TransactionResult = cgrapht::Result<bool, nc::SqliteError>;
    const std::lock_guard<std::recursive_mutex> lock(mutex);
    if (db == nullptr) {
        return TransactionResult::error(nc::SqliteError::CONNECTION_ERROR);
    }
    if (sqlite3_get_autocommit(db) == 0) {
        return TransactionResult::error(nc::SqliteError::INVALID_ARGUMENT);  // Already in one.
    }
    if (sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) != SQLITE_OK) {
        return TransactionResult::error(nc::SqliteError::UNKNOWN_ERROR);
    }
    bool commit = false;
    try {
        commit = std::invoke(body);
    } catch (...) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
    if (!commit) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        return TransactionResult::success(false);
    }
    if (sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        return TransactionResult::error(nc::SqliteError::UNKNOWN_ERROR);
    }
    return TransactionResult::success(true);
}
