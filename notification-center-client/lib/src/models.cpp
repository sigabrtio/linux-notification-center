#include "notification_center_client/models.hpp"

#include <algorithm>
#include <cctype>
#include <string>

const std::vector<ncc::NotificationStatus>& ncc::all_notification_statuses() {
    static const std::vector<ncc::NotificationStatus> statuses = {
        ncc::NotificationStatus::kOpen,
        ncc::NotificationStatus::kDismissed,
        ncc::NotificationStatus::kExpired,
        ncc::NotificationStatus::kClosedByApp,
        ncc::NotificationStatus::kClosedUndefined,
    };
    return statuses;
}

std::string_view ncc::to_string(ncc::NotificationStatus status) {
    switch (status) {
        case ncc::NotificationStatus::kOpen:
            return "OPEN";
        case ncc::NotificationStatus::kDismissed:
            return "DISMISSED";
        case ncc::NotificationStatus::kExpired:
            return "EXPIRED";
        case ncc::NotificationStatus::kClosedByApp:
            return "CLOSED_BY_APP";
        case ncc::NotificationStatus::kClosedUndefined:
            return "CLOSED_UNDEFINED";
    }
    return "UNKNOWN";
}

std::optional<ncc::NotificationStatus> ncc::status_from_string(std::string_view value) {
    std::string upper(value);
    std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return std::toupper(c); });
    for (const ncc::NotificationStatus status : ncc::all_notification_statuses()) {
        if (upper == ncc::to_string(status)) {
            return status;
        }
    }
    return std::nullopt;
}

std::string_view ncc::to_string(ncc::ErrorKind kind) {
    switch (kind) {
        case ncc::ErrorKind::kNoSocketPath:
            return "no socket path";
        case ncc::ErrorKind::kConnection:
            return "connection error";
        case ncc::ErrorKind::kServer:
            return "server error";
        case ncc::ErrorKind::kProtocol:
            return "protocol error";
    }
    return "unknown error";
}
