#pragma once

#include <cstdint>
#include <string_view>

#include "cpnetflux/core/io/tapered_ranges.h"

namespace cpnetflux::core::io {

// Hints only. Never change a checksum, durability mode, lease or resume map.
enum class TcpDownloadPlan { Compatible, Inline, Striped };

constexpr std::string_view planName(TcpDownloadPlan plan) {
    if (plan == TcpDownloadPlan::Inline) return "service-inline";
    if (plan == TcpDownloadPlan::Striped) return "taper-overlap6";
    return "compatible";
}

constexpr std::string_view batchSuffix(TcpDownloadPlan plan) {
    if (plan == TcpDownloadPlan::Inline) return ":s1";
    if (plan == TcpDownloadPlan::Striped) return ":d1";
    return "";
}

constexpr bool supportedDownloadSize(std::uint64_t bytes) {
    return bytes >= (23ULL << 30) && bytes <= (24ULL << 30);
}

constexpr bool matchesDownloadLease(std::uint64_t bytes, std::uint64_t index,
                                    std::uint64_t count, std::uint64_t offset, std::uint64_t length) {
    return supportedDownloadSize(bytes) && count == 32 && index && index <= count &&
           offset == taperedBoundary(bytes, index - 1) &&
           length == taperedBoundary(bytes, index) - offset;
}

struct DownloadChoice {
    TcpDownloadPlan plan = TcpDownloadPlan::Compatible;
    const char* reason = "profile";
};

constexpr DownloadChoice chooseDownload(unsigned nodes, std::uint64_t freeBytes,
                                       std::uint64_t availableBytes, std::uint64_t units) {
    // The peer has not scanned the source yet. Reserve for the upper bound.
    if (freeBytes < (26ULL << 30) || availableBytes < (29ULL << 30))
        return {TcpDownloadPlan::Compatible, "memory-headroom"};
    if (units < 9216) return {TcpDownloadPlan::Compatible, "folio-supply"};
    if (nodes == 1) return {TcpDownloadPlan::Inline, "single-node"};
    if (nodes == 2) return {TcpDownloadPlan::Striped, "dual-node"};
    return {TcpDownloadPlan::Compatible, "topology"};
}

}  // namespace cpnetflux::core::io
