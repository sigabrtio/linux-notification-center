#include "notification_center/sqlite_wrapper.hpp"

#include <stdexcept>
#include <string>
#include <type_traits>

// File-local helpers (internal linkage).
namespace {

    int bind_value(sqlite3_stmt* stmt, int index, const nc::SqliteValue& value) {
        return std::visit(
            [&](const auto& v) -> int {
                using V = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<V, std::nullptr_t>) {
                    return sqlite3_bind_null(stmt, index);
                } else if constexpr (std::is_same_v<V, std::int64_t>) {
                    return sqlite3_bind_int64(stmt, index, v);
                } else if constexpr (std::is_same_v<V, double>) {
                    return sqlite3_bind_double(stmt, index, v);
                } else {
                    static_assert(std::is_same_v<V, std::string>);
                    return sqlite3_bind_text64(stmt, index, v.data(), v.size(), SQLITE_TRANSIENT, SQLITE_UTF8);
                }
            },
            value);
    }

    // Steps a statement to completion, discarding any rows (e.g. from INSERT ... RETURNING).
    bool run_to_completion(sqlite3_stmt* stmt) {
        int rc = SQLITE_OK;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        }
        return rc == SQLITE_DONE;
    }

}  // namespace

nc::SqliteWrapper::SqliteWrapper(const std::string& db_path, const std::string& init_script) {
    if (sqlite3_open(db_path.c_str(), &db) != SQLITE_OK) {
        std::string message = "failed to open database '" + db_path + "': " + sqlite3_errmsg(db);
        sqlite3_close(db);  // sqlite3_open allocates a handle even when it fails.
        db = nullptr;
        throw std::runtime_error(message);
    }

    char* error = nullptr;
    if (sqlite3_exec(db, init_script.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
        std::string message = std::string("init script failed: ") + (error ? error : sqlite3_errmsg(db));
        sqlite3_free(error);
        sqlite3_close(db);
        db = nullptr;
        throw std::runtime_error(message);
    }
}

nc::SqliteWrapper::~SqliteWrapper() {
    sqlite3_close(db);  // No-op on nullptr.
}

cgrapht::Result<nc::Statement, nc::SqliteError> nc::SqliteWrapper::prepare_single(const std::string& query_str,
                                                                                  const nc::SqliteParams& params) {
    using PrepareResult = cgrapht::Result<nc::Statement, nc::SqliteError>;
    if (db == nullptr) {
        return PrepareResult::error(nc::SqliteError::CONNECTION_ERROR);
    }

    const char* begin = query_str.c_str();
    const char* end = begin + query_str.size();

    sqlite3_stmt* raw = nullptr;
    const char* tail = nullptr;
    if (sqlite3_prepare_v2(db, begin, static_cast<int>(end - begin), &raw, &tail) != SQLITE_OK) {
        sqlite3_finalize(raw);
        return PrepareResult::error(nc::SqliteError::UNKNOWN_ERROR);
    }
    nc::Statement stmt(raw);
    if (!stmt) {
        return PrepareResult::error(nc::SqliteError::INVALID_ARGUMENT);  // Empty or comment-only SQL.
    }

    // Reject a second statement: it would not receive the parameters, and would silently not run.
    // Anything other than whitespace/comments in the tail either prepares to a statement or fails to prepare.
    if (tail != nullptr && tail < end) {
        sqlite3_stmt* extra = nullptr;
        const int rc = sqlite3_prepare_v2(db, tail, static_cast<int>(end - tail), &extra, nullptr);
        const bool has_extra = rc != SQLITE_OK || extra != nullptr;
        sqlite3_finalize(extra);
        if (has_extra) {
            return PrepareResult::error(nc::SqliteError::INVALID_ARGUMENT);
        }
    }

    if (static_cast<std::size_t>(sqlite3_bind_parameter_count(stmt.get())) != params.size()) {
        return PrepareResult::error(nc::SqliteError::INVALID_ARGUMENT);
    }
    for (std::size_t i = 0; i < params.size(); ++i) {
        if (bind_value(stmt.get(), static_cast<int>(i + 1), params[i]) != SQLITE_OK) {
            return PrepareResult::error(nc::SqliteError::UNKNOWN_ERROR);
        }
    }

    return PrepareResult::success(std::move(stmt));
}

cgrapht::Result<std::uint64_t, nc::SqliteError> nc::SqliteWrapper::update(const std::string& query_str,
                                                                          const nc::SqliteParams& params) {
    using UpdateResult = cgrapht::Result<std::uint64_t, nc::SqliteError>;
    const std::lock_guard<std::recursive_mutex> lock(mutex);
    if (db == nullptr) {
        return UpdateResult::error(nc::SqliteError::CONNECTION_ERROR);
    }

    const sqlite3_int64 changes_before = sqlite3_total_changes64(db);
    const auto changes = [&] {
        return UpdateResult::success(static_cast<std::uint64_t>(sqlite3_total_changes64(db) - changes_before));
    };

    if (!params.empty()) {
        auto prepared = prepare_single(query_str, params);
        if (!prepared.is_ok()) {
            return UpdateResult::error(prepared.get_error());
        }
        nc::Statement stmt = std::move(prepared).consume_ok();
        if (!run_to_completion(stmt.get())) {
            return UpdateResult::error(nc::SqliteError::UNKNOWN_ERROR);
        }
        return changes();
    }

    // No parameters: sqlite3_prepare_v2 compiles one statement at a time; walk the tail to run them all.
    const char* next = query_str.c_str();
    const char* end = next + query_str.size();
    while (next < end) {
        sqlite3_stmt* raw = nullptr;
        const char* tail = nullptr;
        if (sqlite3_prepare_v2(db, next, static_cast<int>(end - next), &raw, &tail) != SQLITE_OK) {
            sqlite3_finalize(raw);
            return UpdateResult::error(nc::SqliteError::UNKNOWN_ERROR);
        }
        nc::Statement stmt(raw);
        next = tail;
        if (!stmt) {
            continue;  // Whitespace or comment only.
        }
        if (sqlite3_bind_parameter_count(stmt.get()) != 0) {
            // A placeholder with no value would silently bind NULL.
            return UpdateResult::error(nc::SqliteError::INVALID_ARGUMENT);
        }
        if (!run_to_completion(stmt.get())) {
            return UpdateResult::error(nc::SqliteError::UNKNOWN_ERROR);
        }
    }

    return changes();
}
