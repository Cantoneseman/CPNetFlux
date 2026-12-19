#pragma once

#include <atomic>
#include <array>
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
    std::uint64_t preferredBatches = 0, redirectedBatches = 0;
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
    std::uint64_t hostLossWindows = 0, scarceWindows = 0, hostKnownWindows = 0;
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
    bool preferred = false, limited = false, redirected = false;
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

// One shared, read-only observation per file per 50 ms. A competing
// receiver uses the last complete sample without waiting for an ioctl.
class ReceivePressure {
 public:
    enum : unsigned { Scarce = 1, Loss = 2, Known = 4, Physical = 8, Monitored = 16 };
    // Deltas are for the interface, not attributed to an individual socket.
    static unsigned classify(std::uint64_t initial, std::uint64_t current,
                             std::uint64_t initialDrops, std::uint64_t drops) {
        if (current < initial || drops < initialDrops) return 0;
        if (drops > initialDrops) return Monitored | Physical;
        return Monitored;
    }
    struct Reading {
        bool fresh = false;
        std::uint64_t oob = 0, physical = 0;
        int queued = -1;  // Bytes on just the lane that took this sample.
    };
    unsigned poll(int socket, Reading* reading = nullptr) noexcept;
 private:
    void discover(int socket);
    unsigned sample(int socket);
    std::mutex mutex_;
    std::chrono::steady_clock::time_point next_{};
    std::atomic<unsigned> last_{0};
    bool tried_ = false, haveCount_ = false;
    unsigned index_ = 0, count_ = 0, discards_ = UINT32_MAX;
    std::uint64_t initial_ = 0, initialDrops_ = 0;
    std::uint64_t previous_ = 0, drops_ = 0;
    char device_[64]{};
    std::vector<std::uint64_t> values_;
};

// Decision state belongs to one V3 lease. A transient rejection may skip
// 32 then 64 MiB, never borrow a different lease or spin on the same extent.
class ExtentControl {
 public:
    void start(bool overlap) noexcept { overlap_ = overlap; }
    bool overlap() const noexcept { return overlap_; }
    bool ready(std::uint64_t pos) const noexcept { return !paused_ || pos >= resume_; }
    bool paused() const noexcept { return paused_; }
    bool retry() const noexcept { return attempts_ < 2; }
    void resume() noexcept { paused_ = false; ++attempts_; }
    void pause(std::uint64_t next) noexcept {
        paused_ = true;
        const auto gap = attempts_ == 0 ? (32ULL << 20) : (64ULL << 20);
        resume_ = !retry() || next > UINT64_MAX-gap ? UINT64_MAX : next+gap;
    }
    void observe(double seconds, double stall, bool pressure, bool backlog, bool scarce,
                 std::uint64_t next) noexcept;
 private:
    std::uint64_t resume_ = 0;
    unsigned attempts_ = 0, slow_ = 0, quiet_ = 0;
    bool overlap_ = false, paused_ = false;
};

// A per-file budget, independent of the order in which leases run.
// The budget only affects the hint for a future extent. It never requests
// migration of already allocated pages or a different socket owner.
class PlacementBudget {
 public:
    // Missing either node restores the normal absolute-offset stripe.
    bool initialize(unsigned long mask, std::uint64_t first, std::uint64_t second) noexcept;
    void discover(unsigned long mask);
    int next(int preferred, int stripe) noexcept;
 private:
    std::mutex mutex_;
    std::array<int,2> nodes_{-1,-1};
    std::array<std::uint64_t,2> left_{};
    std::array<std::uint64_t,2> hints_{};
};

struct PreparationWindow {
    unsigned elapsedMs = 0, permits = 0, frames = 0, jobs = 0, meanUs = 0;
    int queued = -1;
    std::uint64_t oob = 0, physical = 0;
};

struct PreparationFeedback {
    std::array<PreparationWindow, 128> windows{};
    unsigned recorded = 0;
    unsigned samples = 0, down = 0, up = 0, minimum = 0, limit = 0, suppressed = 0;
    unsigned late = 0;
    std::uint64_t oob = 0, physical = 0;
    const char* stop = nullptr;
};

// Per-file admission of 2 MiB page work. Never hold a permit for TCP,
// checksum or publication. Existing jobs drain even when the limit falls.
class PreparationGuard {
 public:
    PreparationGuard(bool striped, bool performance, unsigned lanes = 8);
    void observe(unsigned flags, ReceivePressure::Reading reading);
    void acquire();
    void release(double elapsed);
    // Delay submission within the current extent. The next job always owns
    // exactly one aligned 2 MiB extent, regardless of the lead distance.
    static constexpr unsigned leadFrames(unsigned limit) {
        return limit >= 6 ? 8 : limit == 5 ? 6 : limit == 4 ? 4 : 2;
    }
    unsigned leadFrames();
    PreparationFeedback snapshot() const;
 private:
    const bool striped_, performance_;
    const unsigned maximum_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    PreparationFeedback state_;
    unsigned active_ = 0, quiet_ = 0, jobs_ = 0, slow_ = 0;
    unsigned frames_ = 2, calm_ = 0, intervalJobs_ = 0;
    double intervalWork_ = 0;
    const std::chrono::steady_clock::time_point epoch_ = std::chrono::steady_clock::now();
    unsigned currentLead() const {
        return !striped_ ? 0 : performance_ ? leadFrames(state_.limit) : frames_;
    }
    double work_ = 0;
    bool costly_ = false;
    std::uint64_t prior_ = 0, priorDrops_ = 0;
};

class PageFile {
    friend class PageWorkers;
 public:
    explicit PageFile(unsigned fixed, bool trial = false, bool rangeScopedGuard = false,
                      CollapsePage collapse = nullptr, bool stripe = false);
    void enableBudget() {
        if (stripeNodes_) {
            budget_=std::make_unique<PlacementBudget>();
            budget_->discover(stripeNodes_);
        }
    }
    void enablePressure() { hostPressure_ = std::make_unique<ReceivePressure>(); }
    unsigned pressure(int socket) const noexcept { return hostPressure_ ? hostPressure_->poll(socket) : 0; }
    // Construct before sharing the file with any receiver.
    void enableOrdinaryProbe() {
        if (!largeFolio() && control_.limit() == 8 && !ordinaryProbe_)
            ordinaryProbe_ = std::make_unique<OrdinaryProbe>();
    }
    void setPreparationGuard(bool striped, bool performance) {
        guard_ = std::make_unique<PreparationGuard>(striped, performance);
    }
    void guardPreparation(int socket, bool striped, bool performance, unsigned lanes = 8) {
        guard_ = std::make_unique<PreparationGuard>(striped, performance, lanes);
        enablePressure();
        checkNetwork(socket);
    }
    void checkNetwork(int socket);
    unsigned leadFrames() { return guard_ ? guard_->leadFrames() : 8; }
    PreparationFeedback feedback() const {
        return guard_ ? guard_->snapshot() : PreparationFeedback{};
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
                           bool allowRetry = false, bool pressured = false, int consumer = -1);
 private:
    std::unique_ptr<PreparationGuard> guard_;
    std::mutex sampling_;
    std::unique_ptr<PlacementBudget> budget_;
    std::unique_ptr<ReceivePressure> hostPressure_;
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

// Per-lease short-read history. Never wait beyond the validated DATA
// payload. The next group is a new readv probe even on a persistently
// starved connection. A full socket queue cancels the extra wait.
class FrameDrain {
 public:
    bool wait() const noexcept { return wait_; }
    bool due() const noexcept { return frames_==31 && !wait_; }
    void observe(bool shortRead, bool available) noexcept {
        short_+=shortRead;
        if (++frames_<32) return;
        wait_=!wait_ && available && short_>=8;
        frames_=short_=0;
    }
    void complete(int socket, bool shortRead, PagePreparationStats& stats);
 private:
    bool wait_=false;
    unsigned frames_=0, short_=0;
};

// An occupied queue or low window restores immediate readv.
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

// A live mapping owns at most one outstanding job.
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
                                          std::size_t bytes, std::uint64_t offset,
                                          bool transient = false, int consumer = -1);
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
        bool extent = false, transient = false;
        int consumer = -1;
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
