#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include "cpnetflux/checkpoint/manifest_save_stats.h"
#include <vector>

#include "cpnetflux/checkpoint/transfer_manifest.h"
#include "cpnetflux/checksum/checksum.h"
#include "cpnetflux/common/status.h"
#include "cpnetflux/core/chunk/range_list.h"

namespace cpnetflux::checkpoint {

inline constexpr std::uint32_t kDownloadManifestSchemaVersion = 1;

struct DownloadManifest {
    std::uint32_t version = kDownloadManifestSchemaVersion;
    std::string transferId;
    std::string sourcePath;
    std::string targetPath;
    std::string tempPath;
    std::uint64_t totalSize = 0;
    std::uint64_t chunkSize = 0;
    checksum::ChecksumAlgorithm checksumAlgorithm = checksum::ChecksumAlgorithm::Crc32c;
    std::uint64_t createdAtUnixNanos = 0;
    std::uint64_t updatedAtUnixNanos = 0;
    ManifestState state = ManifestState::Created;
    std::vector<core::chunk::CompletedRange> completedRanges;
    std::vector<ChunkChecksumRecord> verifiedChunks;
};

// Owned by a single checkpoint writer. Cache entries are only an encoding shortcut.
class DownloadManifestRecordCache {
 public:
    DownloadManifestRecordCache() = default;
    explicit DownloadManifestRecordCache(bool packed) : packed_(packed) {}
    void appendBlocks(std::string& body, const std::vector<ChunkChecksumRecord>& ordered);
    bool packed() const noexcept { return packed_; }
    void append(std::string& output, const ChunkChecksumRecord& record);

 private:
    struct Entry {
        ChunkChecksumRecord record{};
        std::string text;
    };
    static constexpr std::size_t kMaxEntries = 8192;
    std::vector<Entry> entries_;
    // Only canonical contiguous 1 MiB CRC32C blocks are eligible. The
    // position supplies the offset. Check IDs and CRCs even on a cache hit.
    static constexpr std::size_t kBlock = 32;
    struct Block {
        std::array<std::uint64_t, kBlock> ids{};
        std::array<std::uint32_t, kBlock> crcs{};
        std::string text;
    };
    bool packed_ = false;
    std::vector<Block> blocks_;
};

[[nodiscard]] std::string downloadManifestPathForOutput(const std::string& outputPath);
[[nodiscard]] std::string downloadTempPathForOutput(const std::string& outputPath,
                                                    const std::string& transferId);

[[nodiscard]] common::Result<std::string> serializeDownloadManifest(
    const DownloadManifest& manifest, ManifestSaveStats* stats = nullptr,
    DownloadManifestRecordCache* cache = nullptr);
[[nodiscard]] common::Result<DownloadManifest> parseDownloadManifest(const std::string& text);
[[nodiscard]] common::Status saveDownloadManifestAtomic(const std::string& path,
                                                        const DownloadManifest& manifest,
                                                        ManifestSaveStats* stats = nullptr,
                                                        DownloadManifestRecordCache* cache = nullptr);
[[nodiscard]] common::Result<DownloadManifest> loadDownloadManifest(const std::string& path);

}  // namespace cpnetflux::checkpoint
