#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string_view>
#include <system_error>

namespace cpnetflux::config {

[[nodiscard]] inline std::optional<std::uint64_t> parseExperimentalHandoffIntervalMiB(
    std::string_view value) noexcept {
    if (value.empty()) return std::nullopt;
    std::uint32_t mib = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), mib);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
        (mib != 4 && mib != 16 && mib != 64))
        return std::nullopt;
    return static_cast<std::uint64_t>(mib) << 20;
}


// Isolated CLI experiments. Off preserves automatic readv and its safe fallback.
enum class TmpfsReceiveMode { Off, WorkerReadv, PoolReadv, HandoffReadv, InlineCopy, QueuedCopy, QueuedPwrite };

constexpr bool usesReceiveWorker(TmpfsReceiveMode mode) {
    return mode == TmpfsReceiveMode::WorkerReadv || mode == TmpfsReceiveMode::PoolReadv ||
           mode == TmpfsReceiveMode::HandoffReadv;
}

constexpr const char* tmpfsReceiveName(TmpfsReceiveMode mode) {
    switch (mode) {
        case TmpfsReceiveMode::WorkerReadv: return "tmpfs_worker_readv";
        case TmpfsReceiveMode::HandoffReadv: return "tmpfs_handoff_readv";
        case TmpfsReceiveMode::PoolReadv: return "tmpfs_pool_readv";
        case TmpfsReceiveMode::InlineCopy: return "tmpfs_inline_copy";
        case TmpfsReceiveMode::QueuedCopy: return "tmpfs_queued_copy";
        case TmpfsReceiveMode::QueuedPwrite: return "tmpfs_queued_pwrite";
        default: return "off";
    }
}

}  // namespace cpnetflux::config
