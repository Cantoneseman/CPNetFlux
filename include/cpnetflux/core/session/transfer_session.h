#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "cpnetflux/checkpoint/manifest_save_stats.h"

#include "cpnetflux/checkpoint/transfer_manifest.h"
#include "cpnetflux/checksum/checksum.h"
#include "cpnetflux/common/status.h"
#include "cpnetflux/core/chunk/range_list.h"
#include "cpnetflux/core/metrics/transfer_phase_stats.h"
#include "cpnetflux/core/session/manifest_flush_policy.h"
#include "cpnetflux/core/session/transfer_session_config.h"
#include "cpnetflux/core/session/verified_chunk_record_stats.h"
#include "cpnetflux/core/session/verified_chunk_append_watermark.h"
#include "cpnetflux/storage/posix_file.h"

namespace cpnetflux::core::session {

struct TransferSessionStats {
    std::uint64_t loadedVerifiedChunks = 0;
    std::uint64_t removedCorruptChunks = 0;
    std::uint64_t missingChunks = 0;
    std::uint64_t skippedBytes = 0;
    std::uint64_t resentBytes = 0;
    std::uint64_t verifiedBytes = 0;
    std::uint64_t manifestFlushCount = 0;
};

class TransferSession {
   public:
    TransferSession() = default;

    [[nodiscard]] static common::Result<TransferSession> createNew(
        const std::string& outputPath, const std::string& transferId, std::uint64_t totalSize,
        std::uint64_t chunkSize, checksum::ChecksumAlgorithm checksumAlgorithm,
        checksum::ChecksumBackend checksumBackend = checksum::ChecksumBackend::Auto,
        ManifestFlushPolicy manifestFlushPolicy = ManifestFlushPolicy::EveryNChunks,
        std::uint64_t manifestFlushIntervalChunks = kDefaultManifestFlushIntervalChunks);
    [[nodiscard]] static common::Result<TransferSession> resume(
        const std::string& outputPath, const std::string& transferId, std::uint64_t totalSize,
        std::uint64_t chunkSize, checksum::ChecksumAlgorithm checksumAlgorithm,
        checksum::ChecksumBackend checksumBackend = checksum::ChecksumBackend::Auto,
        ManifestFlushPolicy manifestFlushPolicy = ManifestFlushPolicy::EveryNChunks,
        std::uint64_t manifestFlushIntervalChunks = kDefaultManifestFlushIntervalChunks);

    [[nodiscard]] common::Status save();
    [[nodiscard]] common::Status flushManifest();
    // Persist pending verified records without rewriting an already-current manifest.
    [[nodiscard]] common::Status flushManifestIfDirty();
    [[nodiscard]] common::Status recordCompletedRange(std::uint64_t offset, std::uint64_t length);
    // A batching owner may defer autosave; it must flush before acknowledging completion.
    [[nodiscard]] common::Status recordVerifiedChunk(std::uint64_t chunkId, std::uint64_t offset,
                                                     std::uint64_t length,
                                                     checksum::ChecksumValue checksumValue,
                                                     bool deferManifestFlush = false);
    // Serialized caller query, not a reservation; UINT64_MAX means exhausted.
    [[nodiscard]] std::uint64_t nextVerifiedChunkId() const noexcept;
    [[nodiscard]] common::Status verifyTempChunks(const storage::PosixFile& tempFile);
    [[nodiscard]] common::Status markFailed();
    [[nodiscard]] common::Status markCommitted();

    [[nodiscard]] std::vector<chunk::CompletedRange> missingChunks() const;
    [[nodiscard]] std::vector<chunk::CompletedRange> missingRanges() const;
    [[nodiscard]] std::uint64_t bytesCompleted() const noexcept;
    [[nodiscard]] const TransferSessionStats& stats() const noexcept;
    [[nodiscard]] checksum::ChecksumBackend checksumBackend() const noexcept;
    [[nodiscard]] ManifestFlushPolicy manifestFlushPolicy() const noexcept;
    [[nodiscard]] std::uint64_t manifestFlushIntervalChunks() const noexcept;
    [[nodiscard]] const checkpoint::TransferManifest& manifest() const noexcept;
    [[nodiscard]] const std::string& manifestPath() const noexcept;
    void setManifestSaveStats(checkpoint::ManifestSaveStats* stats) noexcept { manifestSaveStats_ = stats; }
    void setRecordStats(VerifiedChunkRecordStats* stats) noexcept { recordStats_ = stats; }
    void setPhaseStats(metrics::TransferPhaseStats* phaseStats) noexcept;

   private:
    checkpoint::TransferManifest manifest_;
    chunk::RangeList completed_;
    VerifiedChunkAppendWatermark recordWatermark_;
    std::string manifestPath_;
    checksum::ChecksumBackend checksumBackend_ = checksum::ChecksumBackend::Software;
    ManifestFlushPolicy manifestFlushPolicy_ = ManifestFlushPolicy::EveryNChunks;
    std::uint64_t manifestFlushIntervalChunks_ = kDefaultManifestFlushIntervalChunks;
    std::uint64_t dirtyVerifiedChunks_ = 0;
    TransferSessionStats stats_;
    metrics::TransferPhaseStats* phaseStats_ = nullptr;
    checkpoint::ManifestSaveStats* manifestSaveStats_ = nullptr;
    VerifiedChunkRecordStats* recordStats_ = nullptr;
};

}  // namespace cpnetflux::core::session
