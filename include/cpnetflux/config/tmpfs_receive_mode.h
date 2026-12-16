#pragma once

namespace cpnetflux::config {

// Isolated CLI experiments. Off preserves automatic readv and its safe fallback.
enum class TmpfsReceiveMode { Off, WorkerReadv, InlineCopy, QueuedCopy, QueuedPwrite };

constexpr const char* tmpfsReceiveName(TmpfsReceiveMode mode) {
    switch (mode) {
        case TmpfsReceiveMode::WorkerReadv: return "tmpfs_worker_readv";
        case TmpfsReceiveMode::InlineCopy: return "tmpfs_inline_copy";
        case TmpfsReceiveMode::QueuedCopy: return "tmpfs_queued_copy";
        case TmpfsReceiveMode::QueuedPwrite: return "tmpfs_queued_pwrite";
        default: return "off";
    }
}

}  // namespace cpnetflux::config
