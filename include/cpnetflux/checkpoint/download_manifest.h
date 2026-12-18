#pragma once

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
    bool packed() const noexcept { return packed_; }
    void append(std::string& output, const ChunkChecksumRecord& record);

 private:
    struct Entry {
        ChunkChecksumRecord record{};
        std::string text;
    };
    static constexpr std::size_t kMaxEntries = 8192;
    std::vector<Entry> entries_;
    // Index by file position so the final offset-ordered scan is sequential.
    // A slot is valid only when all input fields match, including the chunk ID.
    struct PackedEntry {
        ChunkChecksumRecord record{};
        char text[56];
        unsigned char size = 0;
    };
    bool packed_ = false;
    std::vector<PackedEntry> slots_;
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
