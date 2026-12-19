#pragma once

#include "cpnetflux/config/tmpfs_receive_mode.h"
#include "cpnetflux/core/io/receive_handoff.h"
#include "cpnetflux/core/io/tcp_download_plan.h"

#include <functional>
#include <span>
#include "cpnetflux/checkpoint/manifest_save_stats.h"
#include "cpnetflux/core/session/verified_chunk_record_stats.h"
#include "cpnetflux/config/file_transfer_options.h"
#include <memory>
#include <cstdint>
#include <vector>
#include <optional>
#include <iosfwd>
#include "cpnetflux/storage/file_io.h"
#include "cpnetflux/storage/mapped_file_window.h"
#include "cpnetflux/core/io/dynamic_file_queue.h"
#include "cpnetflux/core/io/member_work_profile.h"
#include "cpnetflux/core/io/sender_work_profile.h"
#include "cpnetflux/core/io/persistent_data_session.h"
#include "cpnetflux/core/tree/tree_scan.h"

namespace cpnetflux::core::io {
struct PersistentDirectoryTransfer;
struct PersistentTransferLimits {
    SocketDeadline taskDeadline;
    std::chrono::milliseconds resultTimeout = std::chrono::minutes(5);
};
struct PersistentTransferPolicy {
    config::FileTransferOptions options;
    std::string outputPath;
    std::function<common::Status()> authorizePublication;
    // Internal policy override; 0 selects the tested default/environment setting.
    std::uint32_t rangeCheckpointBatchChunks = 0;
    // Internal S2 experiment; 0 keeps the existing direct/explicit file-IO policy.
    std::uint64_t rangeWriteBatchBytes = 0;
    bool automaticTcpDownload = false;
    bool performanceDownload = false;
    unsigned downloadChannels = 0;
    TcpDownloadPlan downloadPlan = TcpDownloadPlan::Compatible;
    bool autoTmpfsHandoff = false; // Known single-file CLI transfer, no override.
    std::uint64_t receiveHandoffIntervalBytes = 4ULL << 20;
    std::uint64_t receiveHandoffReprobeIntervalBytes = 0;
    config::TmpfsReceiveMode tmpfsMode = config::TmpfsReceiveMode::Off;
    bool experimentalMappedDownload = false;
    PersistentTransferLimits limits;
};
struct PersistentTransferContext;
struct PersistentTreeChunkCrc {
    std::string relativePath;
    std::uint64_t totalSize = 0, offset = 0, length = 0;
    std::uint32_t crc32c = 0;
};
struct PersistentTreeFileMetadata {
    std::string relativePath;
    std::uint64_t size = 0, device = 0, inode = 0;
    std::int64_t mtimeNanoseconds = 0, ctimeNanoseconds = 0;
};
[[nodiscard]] std::shared_ptr<PersistentTransferContext> makePersistentTransferContext(
    const PersistentTransferPolicy& policy = {});
[[nodiscard]] common::Status verifyCommittedPersistentOutputs(
    const std::shared_ptr<PersistentTransferContext>& context);
[[nodiscard]] std::vector<PersistentTreeFileMetadata> persistentTreePublishedFiles(
    const std::shared_ptr<PersistentTransferContext>& context);
inline constexpr std::uint32_t kPersistentTreeMaxChannels = 10;
inline constexpr std::uint32_t kUnifiedFileMaxChannels = 64;
inline constexpr std::uint32_t kUnknownPersistentFileCount = UINT32_MAX;

[[nodiscard]] inline bool persistentFileAssignedToChannel(
    std::uint32_t fileId, std::uint32_t channelIndex, std::uint32_t channelCount) noexcept {
    return fileId != 0 && channelCount != 0 && channelIndex < channelCount &&
        (fileId - 1) % channelCount == channelIndex;
}

struct RangeObservation {
    std::uint64_t dataFrameCount = 0, effectiveDataBytes = 0;
    std::uint64_t rangeWriteBatchBytes = 0;
    std::uint64_t entryLockCalls = 0, offsetWriteCalls = 0, chunkFlushCalls = 0;
    std::uint64_t parallelDirectWriteCalls = 0, reclaimWaitCalls = 0;
    std::uint64_t serializedDirectWriteCalls = 0, boundedDirectWriteCalls = 0;
    std::uint32_t directWriteConcurrency = 0;
    double directWriteWaitSeconds = 0, reclaimWaitSeconds = 0;
    std::uint64_t writerCallCount = 0, dataFlushCalls = 0;
    std::uint64_t recordUpdateCalls = 0, checkpointManifestFlushCalls = 0;
    double entryLockWaitSeconds = 0, entryLockHoldSeconds = 0;
    double offsetWriteSeconds = 0, chunkFlushSeconds = 0, chunkChecksumSeconds = 0;
    double writerCallSeconds = 0, dataFlushSeconds = 0;
    double recordUpdateSeconds = 0, checkpointManifestFlushSeconds = 0;
    double checkpointSeconds = 0;
    double backgroundCheckpointCpuSeconds = 0; // separate thread; attributed at receiver boundaries
    storage::FileWriteObservation fileWrite;
    checkpoint::ManifestSaveStats manifestSave;
};
struct WholeFileObservation {
    checkpoint::ManifestSaveStats manifestSave;
    session::VerifiedChunkRecordStats records;
};
struct ReceiverPayloadObservation {
    std::uint64_t dataFrameCount = 0, framePayloadAllocations = 0;
    std::uint64_t framePayloadBytes = 0, framePayloadCapacityBytes = 0;
    std::uint64_t framePayloadReuses = 0, framePayloadAllocatedCapacityBytes = 0;
    std::uint64_t framePayloadPeakCapacityBytes = 0;
    std::uint64_t logicalBufferAllocations = 0, logicalCopyBytes = 0;
    std::uint64_t prefixShiftCalls = 0, prefixShiftBytes = 0;
    std::uint64_t decompressionCalls = 0, frameCrcBytes = 0;
    double logicalCopySeconds = 0, prefixShiftSeconds = 0;
    double decompressionSeconds = 0, frameCrcSeconds = 0;
    storage::FileWriteObservation wholeFileWrite;
};
struct SenderCpuObservation {
    bool enabled = false;
    std::uint64_t readCalls = 0, readBytes = 0, checksumCalls = 0, checksumBytes = 0;
    std::uint64_t pushCalls = 0, pushBytes = 0, popCalls = 0;
    std::uint64_t leaseStartCalls = 0, leaseFinishCalls = 0, socketCalls = 0, socketLogicalBytes = 0;
    double readCpuSeconds = 0, checksumCpuSeconds = 0, pushCpuSeconds = 0, popCpuSeconds = 0;
    double prepareCpuSeconds = 0, leaseCpuSeconds = 0, socketCpuSeconds = 0;
};
struct ReceiverCpuObservation {
    bool enabled = false;
    bool localWorkExecutor = false;
    std::uint64_t socketReadCalls = 0, crcCalls = 0, crcBytes = 0, stateCalls = 0;
    std::uint64_t leaseStartCalls = 0, leaseFinishCalls = 0;
    std::uint64_t writeCalls = 0, writeLogicalBytes = 0, rangeCalls = 0;
    std::uint64_t physicalWriteCalls = 0, physicalWriteBytes = 0, pushCalls = 0, popCalls = 0;
    TcpReadStats headerIo, directIo;
    double headerCpuSeconds = 0, directCpuSeconds = 0, bufferedCpuSeconds = 0;
    double crcCpuSeconds = 0, stateCpuSeconds = 0;
    double leaseCpuSeconds = 0, writeCpuSeconds = 0, rangeCpuSeconds = 0;
    double physicalWriteCpuSeconds = 0, pushCpuSeconds = 0, popCpuSeconds = 0;
};
struct TmpfsProgressWindow {
    std::uint64_t node0 = 0, node1 = 0, other = 0;
    double elapsed = 0;
};
struct TmpfsTimeBucket {
    static constexpr std::uint64_t intervalMs = 50;
    std::uint64_t tick = 0, node0 = 0, node1 = 0, other = 0;
    double readSeconds = 0, crcSeconds = 0, spanSeconds = 0;
    std::uint64_t minor = 0, collapsed = 0;
    unsigned queuePeak = 0;
};
struct PersistentFileTiming {
    std::uint32_t receivePoolWorkers = 0;
    receive_locality::IdleNodes idleNodes;
    unsigned executionNodeChanges = 0;
    unsigned receiveHandoffs = 0;
    unsigned receiveHandoffLocalityMissSamples = 0;
    unsigned receiveHandoffLocalityStopEvents = 0;
    unsigned receiveHandoffLocalityReprobeAttempts = 0;
    unsigned receiveHandoffLocalityReprobeSuccesses = 0;
    unsigned receiveHandoffLocalityReprobeFailures = 0;
    unsigned receiveHandoffLocalityReprobeConsecutiveFailures = 0;
    unsigned receiveHandoffLocalityReprobeEventsDropped = 0;
    bool receiveHandoffLocalityReprobeDisabled = false;
    std::vector<receive_locality::HandoffEvent> receiveHandoffLocalityEvents;
    bool receiveHandoffLocalityStopped = false;
    bool receiveHandoffLocalityCoolingDown = false;
    int receivePreferredNode = -1, receivePoolNode = -1, receiveDeviceNode = -1;
    bool receiveDeviceUsed = false, receiveDeviceBusy = false, receiveDeviceStopped = false;
    double receivePoolWaitSeconds = 0;
    bool tmpfsTimeOverflow = false;
    std::uint64_t tmpfsOriginNs = 0;
    std::vector<TmpfsTimeBucket> tmpfsTime;
    int receiveWorkerTid = 0;
    double receiveWorkerCpuSeconds = 0;
    bool receivePageFaultProfileEnabled = false;
    std::uint64_t receiveWorkerMinorFaults = 0, receiveWorkerMajorFaults = 0;
    std::vector<TmpfsProgressWindow> tmpfsProgress;
    PersistentFileIdentity file;
    std::uint32_t channel = 0;
    int laneTid = 0, producerTid = 0;
    std::uint64_t directNode0 = 0, directNode1 = 0, directNodeOther = 0;
    bool sender = false;
    SenderCpuObservation senderCpuObservation;
    ReceiverCpuObservation receiverCpuObservation;
    bool rangeObservationEnabled = false;
    bool wholeFileObservationEnabled = false;
    WholeFileObservation wholeFileObservation;
    bool receiverPayloadObservationEnabled = false;
    ReceiverPayloadObservation receiverPayloadObservation;
    bool rdmaReceiveObservationAvailable = false;
    RdmaTransportStats rdmaTransportStats;
    RangeObservation rangeObservation;
    std::uint32_t stageReadConcurrency = 0, stageWriteConcurrency = 0, stageNetworkLanes = 0;
    std::uint64_t stageBufferBudgetBytes = 0, stageOwnershipBoundBytes = 0;
    std::uint64_t stageReadCalls = 0, stageWriteCalls = 0;
    double stageReadWaitSeconds = 0, stageWriteWaitSeconds = 0;
    bool stageWritePool = false;
    double stageWritePoolCpuSeconds = 0;
    std::uint32_t payloadPipelineDepth = 0;
    bool senderInlinePayload = false;
    bool receiverInlinePayload = false;
    bool receiverMappedPayload = false;
    bool receiverTmpfsDirect = false;
    config::TmpfsReceiveMode tmpfsMode = config::TmpfsReceiveMode::Off;
    std::uint64_t bufferedNode0 = 0, bufferedNode1 = 0, bufferedNodeOther = 0;
    storage::MappedWriteStats mappedWrite;
    bool receiverEmptyQueueWake = false;
    std::uint32_t receiverWriteBatchLimit = 1;
    // Actual two-frame wrapper attempts; may include failed writes, never certified bytes.
    std::uint64_t gatheredWriteCalls = 0, gatheredWriteFrames = 0, gatheredWriteBytes = 0;
    std::uint64_t pipelineBudgetBytes = 0, pipelineHighWatermarkBytes = 0;
    std::uint64_t payloadBufferAllocations = 0, payloadBufferReuses = 0;
    std::uint64_t payloadBufferAllocatedCapacityBytes = 0, payloadBufferOwnershipBudgetBytes = 0;
    std::uint64_t pipelineProducerWaits = 0, pipelineConsumerWaits = 0;
    double pipelineProducerWaitSeconds = 0, pipelineConsumerWaitSeconds = 0;
    double producerThreadCpuSeconds = 0, laneThreadCpuSeconds = 0, receiverWriterThreadCpuSeconds = 0;
    // Whole-file receiver begin only; included in file wall and lane CPU totals.
    std::uint64_t preallocateCalls = 0, preallocateRequestedBytes = 0;
    double preallocateSeconds = 0, preallocateCpuSeconds = 0;
    double framePrepareSeconds = 0, socketWriteSeconds = 0;
    std::uint64_t socketWriteCalls = 0;
    std::optional<double> queueWaitSeconds, firstPayloadSeconds;
    double readSeconds = 0, writeSeconds = 0, payloadIoSeconds = 0;
    double fileResultSeconds = 0, manifestSeconds = 0, checksumSeconds = 0,
        finalizeSeconds = 0, wallSeconds = 0;
    std::uint64_t compressionAttempts = 0, compressedFrames = 0;
    std::uint64_t rawFallbackFrames = 0, compressionFailures = 0;
};
void appendPersistentFileTimings(std::ostream& out, const std::vector<PersistentFileTiming>& files);
void appendRangeObservationContract(std::ostream& out);
struct DownloadPlanStats {
    std::uint64_t leases = 0, cached = 0, packed = 0, attempts = 0, collapsed = 0, failures = 0;
    std::uint64_t frames = 0, frameFailures = 0, ahead = 0;
    std::uint64_t direct = 0, scheduled = 0;
    storage::PreparationFeedback feedback{};
    int error = 0;
    const char* fallback = nullptr;

    void add(const DownloadPlanStats& lane) {
        if (lane.feedback.samples > feedback.samples) feedback = lane.feedback;
        direct += lane.direct;
        scheduled += lane.scheduled;
        leases += lane.leases;
        cached += lane.cached;
        packed += lane.packed;
        attempts += lane.attempts;
        collapsed += lane.collapsed;
        failures += lane.failures;
        frames += lane.frames;
        frameFailures += lane.frameFailures;
        ahead += lane.ahead;
        if (!error) error = lane.error;
        if (!fallback) fallback = lane.fallback;
    }
};

struct PersistentTreeStats {
    DownloadPlanStats planStats;
    bool phaseTiming = false;
    MemberWorkProfile memberWorkProfile;
    SenderWorkProfile senderWorkProfile;
    std::vector<PersistentFileTiming> fileTimings;
    std::uint64_t files = 0;
    std::uint64_t rangeCompletions = 0;
    std::uint32_t receiverRangeCheckpointBatchChunks = 0; // 0 means no range observed.
    std::uint64_t bytes = 0;
    std::uint64_t bufferedTmpfsBytes = 0, workerReadvBytes = 0, poolReadvBytes = 0;
    std::uint64_t handoffReadvBytes = 0, handoffCopyBytes = 0;
    std::uint64_t payloadBytes = 0, skippedBytes = 0, loadedVerifiedChunks = 0, removedCorruptChunks = 0;
    storage::FileIoStats fileIoStats;
    std::vector<PersistentTreeChunkCrc> verifiedChunkCrcs;
    std::vector<PersistentTreeFileMetadata> verifiedFileMetadata;
    TransferRuntimeMetrics runtime;
    std::uint64_t wireBytes = 0;  // Application frames, both directions; excludes TCP/IP.
    double completeWaitSeconds = 0;
    double queueWaitSeconds = 0;
    std::uint32_t pendingWindow = 1;
    std::uint32_t pendingHighWatermark = 0;
    std::uint64_t payloadPipelineBudgetBytes = 0;
    std::uint64_t payloadPipelineHighWatermarkBytes = 0;
    std::uint64_t payloadPipelineProducerWaits = 0;
    std::uint64_t payloadPipelineConsumerWaits = 0;
    std::uint64_t compressionWorkersObserved = 0;
    std::uint64_t compressionMaxInFlightJobsObserved = 0;
    std::uint64_t compressionMaxInFlightBytesObserved = 0;
};
using PersistentFileCallback = std::function<common::Status(
    const PersistentFileIdentity&, const common::Status&, bool complete)>;

[[nodiscard]] common::Result<std::vector<tree::TreeFileInfo>> scanPersistentTree(const std::string& root, bool managedSite = false);
[[nodiscard]] common::Result<std::vector<PersistentFileIdentity>> expandPersistentFileRanges(
    const std::vector<PersistentFileIdentity>& files, std::uint32_t channelCount,
    std::uint32_t rangesPerChannel = 2, bool taperedTail = false);

// Input is grouped by file from expandPersistentFileRanges. Interleave at
// most one channel group to bound simultaneously open transactions.
void interleaveDownloadRanges(std::vector<PersistentFileIdentity>& work, std::uint32_t channels);

// Called by the writer after a data credit becomes available. Empty means explicit end.
using PersistentFileSource = std::function<common::Result<std::optional<PersistentFileIdentity>>()>;

// Optional immutable source for one in-memory object. All ranges must
// match its base identity. The caller owns the bytes until every lane returns.
struct PersistentMemorySource {
    PersistentFileIdentity file;
    std::span<const std::uint8_t> bytes;
};

[[nodiscard]] common::Status sendPersistentTree(FramedDataSocket* socket,
    const std::string& root, const std::vector<PersistentFileIdentity>& files,
    PersistentTreeStats* stats, const PersistentFileCallback& callback = {},
    std::uint32_t pendingWindow = 1, std::uint32_t channelIndex = 0,
    std::uint32_t channelCount = 1, DynamicFileQueue* ready = nullptr,
    const config::FileTransferOptions* options = nullptr,
    bool continueAfterFileFailure = false, std::uint32_t maxRetries = 3,
    const PersistentTransferLimits& limits = {},
    const PersistentDirectoryTransfer* directories = nullptr,
    const PersistentFileSource& onlineFiles = {}, const PersistentMemorySource* memory = nullptr);
[[nodiscard]] common::Status receivePersistentTree(FramedDataSocket* socket,
    const std::string& root, bool download, const std::string& remoteRoot,
    PersistentTreeStats* stats, const PersistentFileCallback& callback = {},
    std::uint32_t pendingWindow = 1, std::uint32_t channelIndex = 0,
    std::uint32_t channelCount = 1,
    std::uint32_t expectedFileCount = kUnknownPersistentFileCount, bool dynamic = false,
    bool resume = false, std::shared_ptr<PersistentTransferContext> context = {},
    DynamicFileQueue* ready = nullptr, std::uint32_t maxRetries = 3,
    const PersistentDirectoryTransfer* directories = nullptr);
}  // namespace cpnetflux::core::io
