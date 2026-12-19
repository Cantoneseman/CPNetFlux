#pragma once

#include <cstdint>

namespace cpnetflux::core::io {

// V3 file offsets must fit signed off_t. Require at least a scheduling
// window per lane. The smallest tail in each layout spans at least 2 MiB.
constexpr unsigned taperedRangeCount(std::uint64_t bytes, unsigned lanes = 8) noexcept {
    if (lanes < 2 || lanes > 8 || bytes > INT64_MAX || bytes <= lanes * (16ULL << 20)) return 0;
    const auto share = bytes / lanes;
    return lanes * (share < (128ULL << 20) ? 2 : share < (256ULL << 20) ? 3 : 4);
}

constexpr bool eligibleTaperSize(std::uint64_t bytes, unsigned lanes = 8) noexcept {
    return taperedRangeCount(bytes, lanes) != 0;
}

// Align cumulative boundaries, never individual lengths. Divide before
// multiplying to keep the calculation exact even at the V3 offset limit.
constexpr std::uint64_t taperedBoundary(std::uint64_t bytes, unsigned index, unsigned lanes = 8) noexcept {
    if (!index) return 0;
    const auto count = taperedRangeCount(bytes, lanes);
    if (index >= count) return bytes;
    const auto waves = count / lanes;
    const unsigned denominator = (waves == 2 ? 4 : waves == 3 ? 10 : 16) * lanes;
    unsigned weight = denominator - (count - index);
    if (index <= lanes) weight = index * (waves == 2 ? 3 : waves == 3 ? 6 : 10);
    else if (index <= 2 * lanes && waves > 2)
        weight = waves == 3 ? 6 * lanes + 3 * (index - lanes) : 10 * lanes + 4 * (index - lanes);
    const auto boundary = bytes / denominator * weight + bytes % denominator * weight / denominator;
    return boundary & ~((2ULL << 20) - 1);
}

}  // namespace cpnetflux::core::io
