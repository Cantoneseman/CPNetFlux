#pragma once

#include <cstdint>
#include <string>

#include "cpnetflux/common/status.h"

namespace cpnetflux::protocol::control {

struct SiteGrant {
    std::string root;
    std::string revision;
    bool overwrite = false;
};

[[nodiscard]] bool validSiteAlias(const std::string& alias) noexcept;
[[nodiscard]] common::Status checkSitePeer(const std::string& path, const std::string& pin);
[[nodiscard]] common::Result<SiteGrant> findSiteGrant(
    const std::string& path, const std::string& pin, bool upload, const std::string& alias,
    const std::string& allowedRoot);

}  // namespace cpnetflux::protocol::control
