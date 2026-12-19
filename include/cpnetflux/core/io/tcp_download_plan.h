#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

#include "cpnetflux/core/io/tapered_ranges.h"

namespace cpnetflux::core::io {

// Hints only. Never change a checksum, durability mode, lease or resume map.
enum class TcpDownloadPlan { Compatible, Inline, Striped, Scheduled };

constexpr std::string_view planName(TcpDownloadPlan plan) {
    if (plan == TcpDownloadPlan::Inline) return "service-inline";
    if (plan == TcpDownloadPlan::Striped) return "taper-overlap6";
    if (plan == TcpDownloadPlan::Scheduled) return "scheduled";
    return "compatible";
}

constexpr std::string_view batchSuffix(TcpDownloadPlan plan) {
    if (plan == TcpDownloadPlan::Inline) return ":s1";
    if (plan == TcpDownloadPlan::Striped) return ":d1";
    if (plan == TcpDownloadPlan::Scheduled) return ":q2";
    return "";
}

constexpr bool supportedDownloadSize(std::uint64_t bytes, unsigned lanes = 8) {
    return eligibleTaperSize(bytes, lanes);
}

constexpr bool matchesDownloadLease(std::uint64_t bytes, std::uint64_t index,
                                    std::uint64_t count, std::uint64_t offset, std::uint64_t length,
                                    unsigned lanes = 8) {
    return count == taperedRangeCount(bytes, lanes) && index && index <= count &&
           length && offset < bytes && length <= bytes - offset &&
           offset == taperedBoundary(bytes, index - 1, lanes) &&
           length == taperedBoundary(bytes, index, lanes) - offset;
}

// Linux quota limits are in 1 KiB blocks, current usage in bytes.
// Zero hard limit means unlimited. A soft limit is not a hard denial.
constexpr std::uint64_t remainingHardQuota(std::uint64_t blocks, std::uint64_t used) {
    if (!blocks || blocks > UINT64_MAX / 1024) return UINT64_MAX;
    const auto limit = blocks * 1024;
    return used >= limit ? 0 : limit - used;
}

struct DownloadChoice {
    TcpDownloadPlan plan = TcpDownloadPlan::Compatible;
    const char* reason = "profile";
};

constexpr DownloadChoice chooseDownload(unsigned nodes, std::uint64_t freeBytes,
                                       std::uint64_t availableBytes, std::uint64_t units,
                                       std::uint64_t bytes, unsigned lanes) {
    if (!supportedDownloadSize(bytes, lanes)) return {TcpDownloadPlan::Compatible, "work-window"};
    if (freeBytes < bytes || freeBytes - bytes < std::max<std::uint64_t>(64ULL << 20, bytes / 32))
        return {TcpDownloadPlan::Compatible, "space-headroom"};
    if (availableBytes < bytes || availableBytes - bytes < std::max<std::uint64_t>(256ULL << 20, bytes / 8))
        return {TcpDownloadPlan::Compatible, "memory-headroom"};
    const auto pages = 1 + (bytes - 1) / (2ULL << 20);
    if (units < pages - pages / 4) return {TcpDownloadPlan::Compatible, "folio-supply"};
    if (nodes == 1) return {TcpDownloadPlan::Inline, "single-node"};
    if (nodes == 2) return {TcpDownloadPlan::Striped, "dual-node"};
    return {TcpDownloadPlan::Compatible, "topology"};
}

}  // namespace cpnetflux::core::io
