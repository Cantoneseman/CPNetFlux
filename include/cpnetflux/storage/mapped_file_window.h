#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <semaphore>

#include "cpnetflux/common/status.h"
#include "cpnetflux/storage/tmpfs_receive_pipeline.h"

namespace cpnetflux::storage {
#ifdef __linux__
namespace detail {
// Aligned shared mapping for full folios. The caller owns munmap.
void* mapFolioWindow(int fd, std::int64_t offset, std::size_t length);
}
#endif
using FrameGate = std::counting_semaphore<4>;

struct MappedWriteProfile {
    bool enabled = false;
    std::uint64_t copyCalls = 0, copyBytes = 0, errors = 0;
    std::uint64_t copyMinorFaults = 0, copyMajorFaults = 0;
    double mapCpuSeconds = 0, mapWallSeconds = 0;
    double unmapCpuSeconds = 0, unmapWallSeconds = 0;
    double copyCpuSeconds = 0, copyWallSeconds = 0;
};
struct MappedWriteStats {
    std::uint64_t mapCalls = 0, mapFailures = 0, unmapCalls = 0;
    std::uint64_t writeCalls = 0, writtenBytes = 0;
    std::uint64_t directReceiveCalls = 0, directReceivedBytes = 0;
    std::uint64_t activeMappedBytes = 0, peakMappedBytes = 0;
    MappedWriteProfile profile;
    PagePreparationStats pages;
};

// Strict alignment is diagnostic-only. The opt-in folio path can fall back.
enum class MappedWindowAlignment { Default, HugePage2MiB };

// One range attempt owns this object; its writing pin protects the borrowed fd.
class MappedFileWindow {
 public:
    static constexpr std::uint64_t kWindowBytes = 64ULL * 1024 * 1024;
    MappedFileWindow(int fd, std::uint64_t fileSize, bool profile = false,
                     MappedWindowAlignment alignment = MappedWindowAlignment::Default,
                     bool diagnoseWindows = false)
        : fd_(fd), fileSize_(fileSize), alignment_(alignment), diagnoseWindows_(diagnoseWindows) {
        stats_.profile.enabled = profile || diagnoseWindows;
    }
    ~MappedFileWindow();
    MappedFileWindow(const MappedFileWindow&) = delete;
    MappedFileWindow& operator=(const MappedFileWindow&) = delete;
    common::Status write(std::uint64_t offset, std::span<const std::uint8_t> bytes);
    // Tentative writable storage, not certified bytes. At most one64MiB mapping.
    // View ends at a window boundary and expires on next borrow/write/close.
    // Caller holds the attempt writing pin/IO lease until network IO and CRC end.
    common::Result<std::span<std::uint8_t>> writableSpan(std::uint64_t offset, std::size_t requested);
    void prepareAhead(std::shared_ptr<PageWorkers> workers, std::shared_ptr<PageFile> file,
                      std::uint64_t rangeEnd, int socket);
    void prepareInline(std::shared_ptr<PageFile> file, std::uint64_t rangeEnd);
    // Applies only to a frame without a prepared large extent.
    void guardInline(int socket) noexcept { guardSocket_ = socket; }
    void enableBoundedRetry() noexcept { retry_ = true; }
    void enablePressureSampling(int socket) noexcept { pressureSocket_ = socket; }
    void limitFramePopulation(std::shared_ptr<FrameGate> gate) { frameGate_ = std::move(gate); }
    void enableFramePopulation() noexcept { populateFrame_ = true; }
    void measureOrdinaryCost() noexcept { measureOrdinary_ = true; }
    // Only for fresh, sequential inline folios with frame population.
    void enableTransition(std::shared_ptr<PageWorkers> pool,
                          std::shared_ptr<PageFile> ordinary, bool overlapFolio);
    void enableBlend(int socket, bool overlap) noexcept {
        if (!overlapFolio_ || !extentPool_ || ordinary_) return;
        blend_ = true;
        pressureSocket_ = socket;
        control_.start(overlap);
    }
    void preferConsumer() noexcept { consumer_ = true; }
    // Reorder hints only inside the current writable mapping and live lease.
    enum class Order { Off, Block, Interleave, Local };
    void setPartitionOrder(Order value) noexcept { order_ = value; }
    // Diagnostic cutoff is a file offset, never an allocation failure.
    void setOrdinaryTail(std::uint64_t offset, bool ahead, bool demand = false) noexcept {
        if (!ordinary_ || !offset || offset % kFolioBytes || (ahead && (!extentPool_ || demand))) return;
        demand_ = demand;
        stats_.pages.plannedBaseOffset = offset;
        ordinaryAhead_ = ahead;
    }
    void recordDirectReceive(std::size_t bytes) {
        if (bypassed_ && directOffset_ >= readyEnd_) stats_.pages.bypassBytes += bytes;
        // A rejected folio may have been accounted before any data arrived.
        // Only the successful direct-receive callback credits demand bytes.
        if (demand_ && bypassed_) stats_.pages.demandBytes += bytes;
        if (baseline_) stats_.pages.baselineBytes += bytes;
        if (workers_) received_ += bytes;
        ++stats_.directReceiveCalls;
        stats_.directReceivedBytes += bytes;
    }
    common::Status close();
    const MappedWriteStats& stats() const { return stats_; }
 private:
    common::Status ensureMapped(std::uint64_t offset);
    void observeWindow() const;
    common::Status prepare(std::uint64_t offset, std::size_t count);
    int drainPageJob(bool consume);
    std::shared_ptr<PageWorkers> workers_;
    std::shared_ptr<PageFile> pageFile_;
    PageGuardRangeState rangeGuard_;
    std::future<PageBatch> job_;
    std::uint64_t rangeEnd_ = 0, readyEnd_ = 0, submittedEnd_ = 0, received_ = 0;
    std::uint32_t previousOutOfOrder_ = UINT32_MAX;
    bool bypassed_ = false, baseline_ = false, populateFrame_ = false;
    bool retry_ = false, pressured_ = false, measureOrdinary_ = false;
    int pressureSocket_ = -1, guardSocket_ = -1;
    std::uint64_t retryAt_ = 0;
    void accountCollapse(const PageBatch& result);
    void transition(std::uint64_t offset, std::size_t count);
    void consumeExtent(const PageBatch& batch, double waited, bool folio, bool ahead);
    std::shared_ptr<PageWorkers> extentPool_;
    std::shared_ptr<PageFile> ordinary_;
    std::shared_ptr<FrameGate> frameGate_;
    std::future<PageBatch> extent_;
    std::uint64_t extentEnd_ = 0;
    std::uint64_t deferredAt_ = 0;
    bool consumer_ = false, blend_ = false;
    ExtentControl control_;
    unsigned measured_ = 0;
    double work_ = 0, stall_ = 0;
    Order order_ = Order::Off;
    bool extentFolio_ = false, overlapFolio_ = false, ordinaryAhead_ = true, demand_ = false;
    double batchCpu_ = 0;
    std::uint64_t directOffset_ = 0;
    int socket_ = -1;
    int fd_;
    std::uint64_t fileSize_, base_ = 0;
    void* mapping_ = nullptr;
    bool mapped_ = false;
    MappedWindowAlignment alignment_;
    bool diagnoseWindows_;
    struct WindowObservation {
        MappedWriteProfile start;
        std::uint64_t firstMinorFaults = 0;
        bool firstCopyObserved = false;
    } window_;
    MappedWriteStats stats_;
};
}  // namespace cpnetflux::storage
