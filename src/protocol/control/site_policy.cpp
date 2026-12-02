#include "cpnetflux/protocol/control/site_policy.h"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <iomanip>
#include <sstream>

#include "cpnetflux/core/io/socket_utils.h"

namespace cpnetflux::protocol::control {
namespace {

constexpr std::size_t kPolicyLimit = 1024 * 1024;
constexpr std::string_view kLetters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";

bool isHex(const std::string& value, std::size_t length) {
    return value.size() == length && value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

common::Result<std::string> readPolicy(const std::string& path) {
    const auto lockPath = std::filesystem::path(path).parent_path() / ".lock";
    core::io::UniqueFd lock(::open(lockPath.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat lockInfo{};
    if (!lock.isValid() || ::fstat(lock.get(), &lockInfo) != 0 || !S_ISREG(lockInfo.st_mode) ||
        lockInfo.st_uid != ::geteuid() || (lockInfo.st_mode & 07777) != 0600 ||
        ::flock(lock.get(), LOCK_SH) != 0)
        return common::Status::invalidArgument("V3 site policy lock unavailable");
    core::io::UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW));
    struct stat info{};
    if (!fd.isValid() || ::fstat(fd.get(), &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_uid != ::geteuid() || (info.st_mode & 07777) != 0600 ||
        info.st_size <= 0 || info.st_size > kPolicyLimit)
        return common::Status::invalidArgument("V3 site policy unavailable");
    std::string result(static_cast<std::size_t>(info.st_size), '\0');
    std::size_t offset = 0;
    while (offset < result.size()) {
        const auto count = ::read(fd.get(), result.data() + offset, result.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return common::Status::invalidArgument("V3 site policy read failed");
        offset += static_cast<std::size_t>(count);
    }
    if (result.back() != '\n')
        return common::Status::invalidArgument("invalid V3 site policy");
    return result;
}

common::Result<SiteGrant> lookup(const std::string& path, const std::string& pin,
                                const char* direction, const std::string& alias) {
    auto snapshot = readPolicy(path);
    if (!snapshot.isOk()) return snapshot.status();
    std::istringstream input(std::move(snapshot.value()));
    std::string line;
    std::getline(input, line);
    const auto invalid = common::Status::invalidArgument("invalid V3 site policy");
    if (line != "CPNETFLUX_SITE_POLICY 1") return invalid;
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    bool matched = false, approved = false, grantFound = false;
    SiteGrant grant;
    while (std::getline(input, line)) {
        std::istringstream fields(line);
        std::string type, identity, extra;
        std::int64_t expiry = 0;
        if (!(fields >> type >> identity >> expiry) || !isHex(identity, 64) || expiry <= 0)
            return invalid;
        if (type == "peer") {
            if (fields >> extra) return invalid;
            if (identity == pin) {
                if (matched) return invalid;
                matched = true;
                approved = expiry > now;
            }
        } else if (type == "grant") {
            std::string operation, name, revision, root;
            int overwrite = -1;
            if (!(fields >> operation >> name >> revision >> overwrite) ||
                (operation != "upload" && operation != "download") || !validSiteAlias(name) ||
                !isHex(revision, 32) || (overwrite != 0 && (overwrite != 1 || operation != "upload")))
                return invalid;
            fields >> std::ws;
            if (fields.peek() != '"' || !(fields >> std::quoted(root)) || root.empty() || root.front() != '/' ||
                root.find('\0') != std::string::npos || (fields >> extra))
                return invalid;
            if (direction && identity == pin && operation == direction && name == alias) {
                if (grantFound) return invalid;
                grantFound = true;
                if (expiry > now) grant = {std::move(root), std::move(revision), overwrite == 1};
            }
        } else {
            return invalid;
        }
    }
    if (!approved || (direction && grant.root.empty()))
        return common::Status::invalidArgument("V3 site authorization denied");
    return grant;
}

}  // namespace

bool validSiteAlias(const std::string& alias) noexcept {
    return !alias.empty() && alias.size() <= 63 && kLetters.find(alias.front()) != std::string_view::npos &&
        std::all_of(alias.begin(), alias.end(), [](char c) {
            return kLetters.find(c) != std::string_view::npos || c == '_' || c == '-' || c == '.';
        });
}

common::Status checkSitePeer(const std::string& path, const std::string& pin) {
    return lookup(path, pin, nullptr, {}).status();
}

common::Result<SiteGrant> findSiteGrant(const std::string& path, const std::string& pin, bool upload,
                                      const std::string& alias, const std::string& allowedRoot) {
    if (!validSiteAlias(alias))
        return common::Status::invalidArgument("invalid V3 site alias");
    auto grant = lookup(path, pin, upload ? "upload" : "download", alias);
    if (!grant.isOk()) return grant.status();
    std::error_code error;
    const auto root = std::filesystem::canonical(grant.value().root, error);
    const std::filesystem::path boundary(allowedRoot);
    if (error || root != std::filesystem::path(grant.value().root) ||
        !std::filesystem::is_directory(root, error) || error ||
        std::mismatch(boundary.begin(), boundary.end(), root.begin(), root.end()).first != boundary.end())
        return common::Status::invalidArgument("V3 site grant root unavailable");
    return grant;
}

}  // namespace cpnetflux::protocol::control
