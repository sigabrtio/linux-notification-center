#include "notification_center/version.hpp"

#include <sqlite3.h>

namespace nc {

    std::string_view version() {
        return "0.1.0";
    }

    std::string_view sqlite_version() {
        return sqlite3_libversion();
    }

}  // namespace nc
