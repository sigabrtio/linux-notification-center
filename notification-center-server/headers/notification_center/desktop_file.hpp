#pragma once

#include <string>

namespace nc {

    // The name of the app with this id (its desktop file's name without ".desktop", e.g.
    // "clion_clion"): "Name" from <data dir>/applications/<app_id>.desktop, looked for in
    // $XDG_DATA_HOME and $XDG_DATA_DIRS (or their defaults). Not translated, so that an app keeps one
    // name. Returns app_id itself if there is no such file, or it has no name.
    std::string app_name_for_id(const std::string& app_id);

}  // namespace nc
