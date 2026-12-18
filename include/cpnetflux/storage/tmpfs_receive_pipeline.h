#pragma once

#include <atomic>
#include <chrono>
#include <semaphore>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#include "cpnetflux/common/status.h"

namespace cpnetflux::storage {

// Scoped to a receive range or a preparation worker. Never overrides a
// non-default caller policy. No affinity, migration or process-wide policy.
class PagePreference {
 public:
    static int chooseNode() noexcept;
    static unsigned long allowedNodes() noexcept;
    static int stripeNode(unsigned long allowed, std::uint64_t offset) noexcept;
    explicit PagePreference(int node) noexcept;
    ~PagePreference();
    PagePreference(const PagePreference&) = delete;
    PagePreference& operator=(const PagePreference&) = delete;
    bool active() const noexcept { return active_; }
 private:
    bool active_ = false;
};

enum PageGuardReason : std::uint32_t {
    PageGuardPressureCpu = 1U << 0,
    PageGuardPressureRegression = 1U << 1,
    PageGuardReorderedCpu = 1U << 2,
    PageGuardReorderedStarved = 1U << 3,
};

struct PageGuardDecision {
    std::uint32_t reasonMask = 0, stopReasonMask = 0;
    std::uint32_t slowWindows = 0, priorLimit = 0, currentLimit = 0;
    bool stopped = false;
};

struct PageGuardWindow {
    std::uint64_t receivedBytes = 0;
    double receiveGbps = 0, cpuSecondsPerGiB = 0, waitSeconds = 0;
    std::uint32_t reasonMask = 0, slowWindows = 0, priorLimit = 0, currentLimit = 0;
    bool starved = false, pressure = false, reordered = false, stopped = false;
};

struct PagePreparationStats {
    static constexpr std::size_t maxGuardWindows = 16;
    std::vector<PageGuardWindow> guardWindows;
    std::uint32_t guardWindowsDropped = 0, guardStopReasonMask = 0;
    std::uint32_t guardStopAfterSlowWindows = 0, guardStopLimit = 0;
    std::uint64_t baselineBytes = 0, probeStarts = 0, probeWindows = 0;
    double baselineGbps = 0, probeGbps = 0;
    int preferredNode = -1;
    std::uint64_t preferredBatches = 0;
    std::uint64_t bypassBytes = 0, exits = 0, reordered = 0, inlineBatches = 0;
    std::uint64_t collapseAttempts = 0, collapsedBytes = 0;
    int collapseError = 0;
    std::uint64_t frameAttempts = 0, frameBytes = 0, frameFailures = 0;
    std::uint64_t firstRejectNs = 0;
    std::uint64_t aheadBatches = 0, feedbackFrames = 0, feedbackSamples = 0;
    std::uint64_t feedbackReordered = 0, feedbackBacklog = 0, feedbackChanges = 0;
    double ordinaryCpu = 0, ordinaryWall = 0, ordinaryWait = 0;
    std::uint64_t ordinaryAhead = 0, plannedBaseOffset = 0;
    std::uint64_t demandBytes = 0, limitedFrames = 0;
    unsigned ordinaryPeak = 0, limitedPeak = 0, probeTransitions = 0, probeExit = 0;
    unsigned queuePeak = 0;
    std::uint64_t batches = 0, bytes = 0, waits = 0, failures = 0;
    std::uint64_t minorFaults = 0, majorFaults = 0;
    std::uint64_t samples = 0, lowWindow = 0, backlog = 0, adjustments = 0;
    std::uint64_t node0 = 0, node1 = 0;
    std::uint32_t peak = 0, limit = 0;
    double waitSeconds = 0, prepareSeconds = 0, cpuSeconds = 0;
};

// One controller per destination inode. Only evaluate after a full interval
// of received bytes, not on completion of speculative work.
class PageConcurrency {
 public:
    explicit PageConcurrency(unsigned fixed) : fixed_(fixed), limit_(fixed ? fixed : 4) {}
    unsigned limit() const noexcept { return limit_; }
    PageGuardDecision update(double bytesPerSecond, bool starved, bool pressure,
                             double cpuPerGiB = 0, bool reordered = false,
                             bool stopOnSlow = true) noexcept;
    bool stopped() const noexcept { return stopped_; }
    std::uint32_t stopReasonMask() const noexcept { return stopReasonMask_; }
 private:
    unsigned fixed_, limit_;
    unsigned previousLimit_ = 0;
    double previousRate_ = 0;
    unsigned hold_ = 0, slowWindows_ = 0;
    std::uint32_t stopReasonMask_ = 0;
    bool stopped_ = false;
};

class PageGuardTracker {
 public:
    PageGuardDecision update(double bytesPerSecond, bool starved, bool pressure,
                             double cpuPerGiB, bool reordered,
                             unsigned sharedLimit) noexcept;
    bool stopped() const noexcept { return stopped_; }
    std::uint32_t stopReasonMask() const noexcept { return stopReasonMask_; }
 private:
    double previousRate_ = 0;
    std::uint32_t slowWindows_ = 0, stopReasonMask_ = 0;
    bool stopped_ = false;
};

struct PageGuardRangeState {
    PageGuardTracker guard;
    std::chrono::steady_clock::time_point since{};
    std::uint64_t received = 0, reordered = 0;
    double cpu = 0, waitSeconds = 0;
    unsigned samples = 0, stalled = 0, pressure = 0;
};

// An optional, errno-returning operation on a single aligned, owned extent.
using CollapsePage = int (*)(void*, std::size_t);
inline constexpr std::size_t kFolioBytes = 2U << 20;
int collapseTmpfsPage(void* start, std::size_t length);

struct PageBatch {
    std::size_t collapseAttempts = 0, collapsedBytes = 0;
    std::size_t length = 0;
    int error = 0;
    int node = -1;
    unsigned peak = 0, queueDepth = 0;
    std::uint64_t rejectNs = 0;
    bool preferred = false, limited = false;
    unsigned probeTransitions = 0, probeExit = 0;
    double seconds = 0, cpuSeconds = 0;
    std::uint64_t minorFaults = 0, majorFaults = 0;
};

// Called under the download worker mutex. Each window counts only
// completed direct DATA. Do not let a quick speculative batch count as IO.
class PageTrial {
 public:
    static constexpr std::uint64_t interval = 256ULL << 20;
    enum class State { Direct, Prepared, Stopped };
    State state() const noexcept { return state_; }
    void sample(std::uint64_t received, int node, double cpu, double seconds,
                std::uint32_t reordered, PagePreparationStats& stats);
 private:
    State state_ = State::Direct;
    std::uint64_t bytes_ = 0, same_ = 0, other_ = 0, reorder_ = 0;
    int firstNode_ = -1;
    double elapsed_ = 0, cpu_ = 0, baseline_ = 0;
};

// One optional, non-repeating concurrency trial per ordinary-page file.
// The owner serializes observations. The controller never holds an IO lease.
class OrdinaryProbe {
 public:
    static constexpr std::size_t window = 256U << 20;
    enum Stage : unsigned { Baseline, Six, Done };
    enum Exit : unsigned { None, NoPressure, Busy, Wait, Slower, Cost, Error };
    Stage stage() const noexcept { return stage_.load(std::memory_order_acquire); }
    // Charge complete batches only. Drain stale observations on a stage
    // change without crediting them to a different concurrency setting.
    void observe(Stage entered, PageBatch& batch, double wait, double now,
                 std::counting_semaphore<8>& permits);
 private:
    std::atomic<Stage> stage_{Baseline};
    std::mutex mutex_;
    std::size_t bytes_ = 0;
    unsigned peak_ = 0, attempts_ = 0, quietWindows_ = 0;
    double start_ = 0, cpu_ = 0, elapsed_ = 0, waits_ = 0;
    double baselineRate_ = 0, baselineCost_ = 0;
};

class PageFile {
    friend class PageWorkers;
 public:
    explicit PageFile(unsigned fixed, bool trial = false, bool rangeScopedGuard = false,
                      CollapsePage collapse = nullptr, bool stripe = false);
    // Construct before sharing the file with any receiver.
    void enableOrdinaryProbe() {
        if (!largeFolio() && control_.limit() == 8 && !ordinaryProbe_)
            ordinaryProbe_ = std::make_unique<OrdinaryProbe>();
    }
    bool largeFolio() const noexcept { return collapse_ != nullptr; }
    bool trial() const noexcept { return trial_; }
    bool rangeScopedGuard() const noexcept { return rangeScopedGuard_; }
    bool bypass() const noexcept { return bypass_.load(std::memory_order_acquire); }
    // Called synchronously by the receiving lane. The permit only covers the
    // kernel page operation, never socket I/O, CRC, a checkpoint or publication.
    static bool conserve(std::uint32_t reordered, bool low, bool backlog) noexcept {
        return reordered >= 8 && !low && !backlog;
    }
    static bool samplePressure(int socket, std::uint32_t& prior, PagePreparationStats& stats);
    PageBatch populateHere(void* start, std::size_t length, double& wait, std::uint64_t offset,
                           bool allowRetry = false, bool pressured = false);
 private:
    std::unique_ptr<OrdinaryProbe> ordinaryProbe_;
    std::counting_semaphore<8> permits_;
    std::counting_semaphore<4> pressurePermits_{4};
    std::atomic<unsigned> populating_{0};
    std::atomic<bool> bypass_{false};
    const bool trial_;
    const bool rangeScopedGuard_;
    const CollapsePage collapse_;
    const unsigned long stripeNodes_;
    PageTrial probe_;
    PageConcurrency control_;
    unsigned active_ = 0;
    std::uint64_t received_ = 0;
    double cpu_ = 0, waitSeconds_ = 0;
    std::uint64_t reordered_ = 0;
    unsigned samples_ = 0, stalled_ = 0, pressure_ = 0;
    std::chrono::steady_clock::time_point since_;
};

// Shared by all files in one transfer. Each live receive mapping owns at most
// one outstanding job. Workers never need a transaction or range lock.
// Only the payload already described by the validated DATA header may be
// coalesced. An occupied queue or low window always restores immediate readv.
class ReadFeedback {
 public:
    bool update(bool pressure, bool blocked) noexcept {
        hold_ = blocked ? 0 : pressure ? 2 : hold_ ? hold_ - 1 : 0;
        return hold_ != 0;
    }
    bool coalesce(int socket, std::size_t bytes, PagePreparationStats& stats);
 private:
    std::uint32_t prior_ = UINT32_MAX;
    unsigned hold_ = 0;
    std::size_t remaining_ = 0;
};

class PageWorkers {
 public:
    static constexpr unsigned kMaximum = 8;
    static constexpr std::size_t kBatch = 4U << 20;
    static common::Result<unsigned> parseLimit(std::string_view setting);
    explicit PageWorkers(int preferredNode = -1);
    ~PageWorkers();
    PageWorkers(const PageWorkers&) = delete;
    PageWorkers& operator=(const PageWorkers&) = delete;
    std::future<PageBatch> schedule(std::shared_ptr<PageFile> file, void* start, std::size_t bytes);
    std::future<PageBatch> scheduleExtent(std::shared_ptr<PageFile> file, void* start,
                                          std::size_t bytes, std::uint64_t offset);
    // True means receive the next block without preparation.
    bool directBlock(PageFile& file, std::uint64_t received, double cpu, int socket,
                     std::uint32_t& prior, PagePreparationStats& stats);
    void observe(PageFile& file, std::uint64_t received, double waited, int socket,
                 PagePreparationStats& stats, double cpu = 0,
                 std::uint32_t* previousOutOfOrder = nullptr,
                 PageGuardRangeState* rangeGuard = nullptr);
    void observeBatch(PageFile& file, std::uint64_t received, double waited,
                      PagePreparationStats& stats, double cpu, bool low, bool backlog,
                      std::uint32_t reordered, PageGuardRangeState* rangeGuard = nullptr);
 private:
    struct Job {
        std::shared_ptr<PageFile> file;
        void* start;
        std::size_t length;
        std::promise<PageBatch> done;
        unsigned queueDepth = 0;
        std::uint64_t offset = 0;
        bool extent = false;
    };
    std::future<PageBatch> enqueue(Job job);
    void run(int preferredNode);
    void stop();
    std::mutex mutex_;
    std::condition_variable changed_;
    bool stopping_ = false;
    std::deque<Job> queue_;
    std::vector<std::thread> threads_;
};
}  // namespace cpnetflux::storage
