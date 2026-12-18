#pragma once

#include <cstdint>

namespace cpnetflux::core::io {

// Preserve the earlier 8-16 GiB eligibility and exact aligned partition.
// For larger trials, round cumulative boundaries, never individual lengths.
// The final lease owns the remainder, including any partial checksum chunk.
constexpr bool eligibleTaperSize(std::uint64_t bytes) noexcept {
    return (bytes >= (8ULL << 30) && bytes <= (16ULL << 30) && bytes % (256ULL << 20) == 0) ||
           (bytes >= (17ULL << 30) && bytes <= (32ULL << 30));
}

constexpr std::uint64_t taperedBoundary(std::uint64_t bytes, unsigned index) noexcept {
    if (index >= 32) return bytes;
    const unsigned units = index < 8 ? 10 * index : index < 16 ? 80 + 4 * (index - 8)
                                                              : 112 + (index - 16);
    constexpr std::uint64_t alignment = 2ULL << 20;
    return (bytes * units / (128 * alignment)) * alignment;
}

}  // namespace cpnetflux::core::io
