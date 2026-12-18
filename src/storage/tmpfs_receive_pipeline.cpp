#include "cpnetflux/storage/tmpfs_receive_pipeline.h"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <ctime>
#include <climits>
#ifdef __linux__
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <linux/mempolicy.h>
#include <sys/resource.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace cpnetflux::storage {
namespace {
using Clock = std::chrono::steady_clock;
#ifdef __linux__
template <typename Info>
bool lowWindow(const Info& info, socklen_t length) {
    if constexpr (requires { info.tcpi_rcv_wnd; }) {
        return length >= offsetof(Info, tcpi_rcv_wnd) + sizeof(info.tcpi_rcv_wnd) &&
            info.tcpi_rcv_wnd < 256U * 1024;
    }
    return false;
}
// Incoming out-of-order packets are a local pressure signal. The sender's
// retransmission count is not available in the receiving socket's TCP_INFO.
template <typename Info>
std::uint32_t incomingReordering(const Info& info, socklen_t length, std::uint32_t* prior) {
    if constexpr (requires { info.tcpi_rcv_ooopack; }) {
        if (prior && length >= offsetof(Info, tcpi_rcv_ooopack) + sizeof(info.tcpi_rcv_ooopack)) {
            const auto count = info.tcpi_rcv_ooopack;
            const auto delta = *prior == UINT32_MAX || count < *prior ? 0U : count - *prior;
            *prior = count;
            return delta;
        }
    }
    return 0;
}

double cpuSeconds() {
    timespec ts{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) return 0;
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif

PageBatch populate(void* address, std::size_t length, CollapsePage collapse = nullptr) {
    PageBatch result;
    result.length = length;
#if defined(__linux__) && defined(MADV_POPULATE_WRITE)
    rusage faultsBefore{}, faultsAfter{};
    const bool haveFaultsBefore = ::getrusage(RUSAGE_THREAD, &faultsBefore) == 0;
    const auto started = Clock::now();
    const auto cpu = cpuSeconds();
    // Fault writable pages without storing any byte or changing the file size.
    if (collapse) {
        if (reinterpret_cast<std::uintptr_t>(address) % kFolioBytes != 0) {
            result.error = EADDRNOTAVAIL;
        } else {
            // A partial tail belongs to the normal direct receiver.
            while (length - result.collapsedBytes >= kFolioBytes) {
                ++result.collapseAttempts;
                result.error = collapse(static_cast<std::uint8_t*>(address) + result.collapsedBytes,
                                        kFolioBytes);
                if (result.error) break;
                result.collapsedBytes += kFolioBytes;
            }
        }
    } else if (::madvise(address, length, MADV_POPULATE_WRITE) != 0) {
        result.error = errno;
    }
    result.cpuSeconds = std::max(0., cpuSeconds() - cpu);
    const auto ended = Clock::now();
    result.seconds = std::chrono::duration<double>(ended - started).count();
    if (collapse && result.error)
        result.rejectNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            ended.time_since_epoch()).count();
    if (haveFaultsBefore && ::getrusage(RUSAGE_THREAD, &faultsAfter) == 0 &&
        faultsAfter.ru_minflt >= faultsBefore.ru_minflt && faultsAfter.ru_majflt >= faultsBefore.ru_majflt) {
        result.minorFaults = static_cast<std::uint64_t>(faultsAfter.ru_minflt - faultsBefore.ru_minflt);
        result.majorFaults = static_cast<std::uint64_t>(faultsAfter.ru_majflt - faultsBefore.ru_majflt);
    }
#ifdef SYS_get_mempolicy
    // Query only the first page. Unavailable NUMA information stays unknown.
    int node = -1;
    if (!result.error && (!collapse || result.collapsedBytes) &&
        ::syscall(SYS_get_mempolicy, &node, nullptr, 0UL, address,
                                    MPOL_F_ADDR | MPOL_F_NODE) == 0)
        result.node = node;
#endif
#else
    result.error = ENOTSUP;
#endif
    return result;
}
}  // namespace

int collapseTmpfsPage(void* start, std::size_t length) {
#if defined(__linux__) && defined(MADV_POPULATE_WRITE)
    if (length != kFolioBytes || reinterpret_cast<std::uintptr_t>(start) % kFolioBytes)
        return EINVAL;
    // Ask the kernel to fault a writable seed. Do not store a byte, even on retry.
    static const long page = ::sysconf(_SC_PAGESIZE);
    if (page != 4096) return ENOTSUP;
    if (::madvise(start, page, MADV_POPULATE_WRITE) != 0) return errno;
#ifdef MADV_COLLAPSE
    constexpr int advice = MADV_COLLAPSE;
#else
    constexpr int advice = 25;  // Linux UAPI with older libc headers.
#endif
    if (::madvise(start, length, advice) != 0) return errno;
    return 0;
#else
    return ENOTSUP;
#endif
}

unsigned long PagePreference::allowedNodes() noexcept {
#if defined(__linux__) && defined(SYS_get_mempolicy)
    unsigned long allowed = 0;
    if (::syscall(SYS_get_mempolicy, nullptr, &allowed, sizeof(allowed) * CHAR_BIT,
                  nullptr, MPOL_F_MEMS_ALLOWED) == 0) return allowed;
#endif
    return 0;
}

int PagePreference::stripeNode(unsigned long allowed, std::uint64_t offset) noexcept {
    if (std::popcount(allowed) != 2) return -1;
    if ((offset / kFolioBytes) % 2) allowed &= allowed - 1;
    return std::countr_zero(allowed);
}

int PagePreference::chooseNode() noexcept {
#if defined(__linux__) && defined(SYS_get_mempolicy) && defined(SYS_getcpu)
    unsigned long allowed = 0;
    constexpr auto bits = sizeof(allowed) * CHAR_BIT;
    unsigned node = 0;
    if (::syscall(SYS_get_mempolicy, nullptr, &allowed, bits, nullptr, MPOL_F_MEMS_ALLOWED) ||
        !(allowed & (allowed - 1)) || ::syscall(SYS_getcpu, nullptr, &node, nullptr) ||
        node >= bits || !(allowed & (1UL << node))) return -1;
    return static_cast<int>(node);
#else
    return -1;
#endif
}

PagePreference::PagePreference(int node) noexcept {
#if defined(__linux__) && defined(SYS_get_mempolicy) && defined(SYS_set_mempolicy)
    constexpr auto bits = sizeof(unsigned long) * CHAR_BIT;
    if (node < 0 || static_cast<unsigned>(node) >= bits) return;
    int mode = -1;
    if (::syscall(SYS_get_mempolicy, &mode, nullptr, 0UL, nullptr, 0) || mode != MPOL_DEFAULT)
        return;
    const unsigned long mask = 1UL << node;
    active_ = ::syscall(SYS_set_mempolicy, MPOL_PREFERRED, &mask, bits) == 0;
#endif
}

PagePreference::~PagePreference() {
#if defined(__linux__) && defined(SYS_set_mempolicy)
    if (active_) (void)::syscall(SYS_set_mempolicy, MPOL_DEFAULT, nullptr, 0UL);
#endif
}

common::Result<unsigned> PageWorkers::parseLimit(std::string_view setting) {
    if (setting == "adaptive") return 0U;
    if (setting.size() == 1 && setting[0] >= '1' && setting[0] <= '8')
        return static_cast<unsigned>(setting[0] - '0');
    return common::Status::invalidArgument("CPNETFLUX_TMPFS_PREPARE must be off, adaptive, probe, local, local_adaptive, inline1..inline8 or 1..8");
}

namespace {
std::uint32_t pageGuardReason(double rate, double previousRate, bool starved,
                              bool pressure, double cpuPerGiB, bool reordered) noexcept {
    const bool expensive = cpuPerGiB >= 0.75;
    const bool regressed = previousRate > 0 && rate < previousRate * 0.90;
    std::uint32_t reason = 0;
    if (starved && pressure && (expensive || regressed)) {
        if (expensive) reason |= PageGuardPressureCpu;
        if (regressed) reason |= PageGuardPressureRegression;
    }
    if (reordered && (expensive || starved)) {
        if (expensive) reason |= PageGuardReorderedCpu;
        if (starved) reason |= PageGuardReorderedStarved;
    }
    return reason;
}
}  // namespace

PageGuardDecision PageConcurrency::update(double rate, bool starved, bool pressure,
                                                   double cpuPerGiB, bool reordered,
                                                   bool stopOnSlow) noexcept {
    PageGuardDecision decision{0, stopReasonMask_, slowWindows_, limit_, limit_, stopped_};
    if (fixed_ || stopped_ || rate <= 0) return decision;
    const auto priorLimit = limit_;
    const auto reason = pageGuardReason(rate, previousRate_, starved, pressure,
                                        cpuPerGiB, reordered);
    if (reason) {
        if (slowWindows_ < 2) ++slowWindows_;
        stopReasonMask_ |= reason;
        if (stopOnSlow && slowWindows_ >= 2) {
            stopped_ = true;
            return {reason, stopReasonMask_, slowWindows_, priorLimit, limit_, true};
        }
    } else {
        slowWindows_ = 0;
        stopReasonMask_ = 0;
    }
    if (hold_) {
        --hold_;
    } else if (previousLimit_) {
        // Keep a probe only if throughput improved. Back off after a loss.
        if (rate < previousRate_ * 1.03) {
            limit_ = previousLimit_;
            hold_ = 3;
        }
        previousLimit_ = 0;
    } else if (starved && pressure && limit_ < PageWorkers::kMaximum) {
        previousLimit_ = limit_;
        ++limit_;
    } else if (!starved && !pressure && limit_ > 2) {
        previousLimit_ = limit_;
        --limit_;
    }
    previousRate_ = rate;
    return {reason, stopReasonMask_, slowWindows_, priorLimit, limit_, stopped_};
}

PageGuardDecision PageGuardTracker::update(double rate, bool starved, bool pressure,
                                           double cpuPerGiB, bool reordered,
                                           unsigned sharedLimit) noexcept {
    if (stopped_ || rate <= 0)
        return {0, stopReasonMask_, slowWindows_, sharedLimit, sharedLimit, stopped_};
    const auto reason = pageGuardReason(rate, previousRate_, starved, pressure,
                                        cpuPerGiB, reordered);
    if (reason) {
        if (slowWindows_ < 2) ++slowWindows_;
        stopReasonMask_ |= reason;
        if (slowWindows_ >= 2) stopped_ = true;
    } else {
        slowWindows_ = 0;
        stopReasonMask_ = 0;
    }
    previousRate_ = rate;
    return {reason, stopReasonMask_, slowWindows_, sharedLimit, sharedLimit, stopped_};
}

void PageTrial::sample(std::uint64_t received, int node, double cpu, double seconds,
                       std::uint32_t reordered, PagePreparationStats& stats) {
    if (!received || state_ == State::Stopped) return;
    bytes_ += received;
    elapsed_ += seconds;
    cpu_ += cpu;
    reorder_ += reordered;
    if (node >= 0 && state_ == State::Direct) {
        if (firstNode_ < 0) firstNode_ = node;
        (node == firstNode_ ? same_ : other_) += received;
    }
    if (bytes_ < interval) return;
    const double rate = elapsed_ > 0 ? bytes_ * 8e-9 / elapsed_ : 0;
    if (state_ == State::Direct) {
        baseline_ = stats.baselineGbps = rate;
        // Avoid probing when execution is already concentrated or fast.
        if (rate > 0 && rate < 42 && std::min(same_, other_) >= bytes_ / 8) {
            state_ = State::Prepared;
            ++stats.probeStarts;
        } else {
            state_ = State::Stopped;
        }
    } else {
        ++stats.probeWindows;
        stats.probeGbps = rate;
        if (rate < baseline_ * 1.05 || cpu_ * (1ULL << 30) / bytes_ > 1.6 ||
            (reorder_ >= 1024 && rate < baseline_ * 1.20))
            state_ = State::Stopped;
    }
    if (state_ == State::Stopped) ++stats.exits;
    bytes_ = reorder_ = 0;
    elapsed_ = cpu_ = 0;
}

PageFile::PageFile(unsigned fixed, bool trial, bool rangeScopedGuard, CollapsePage collapse, bool stripe)
    : permits_(std::clamp(fixed, 1U, PageWorkers::kMaximum)), trial_(trial),
      rangeScopedGuard_(rangeScopedGuard), collapse_(collapse),
      stripeNodes_(stripe && collapse ? PagePreference::allowedNodes() : 0),
      control_(fixed), since_(Clock::now()) {}

bool PageFile::samplePressure(int socket, std::uint32_t& prior, PagePreparationStats& stats) {
#ifdef __linux__
    tcp_info info{};
    socklen_t length = sizeof(info);
    int queued = 0;
    if (socket >= 0 && ::getsockopt(socket, IPPROTO_TCP, TCP_INFO, &info, &length) == 0 &&
        ::ioctl(socket, FIONREAD, &queued) == 0) {
        const auto reordered = incomingReordering(info, length, &prior);
        const bool low = lowWindow(info, length);
        const bool backlog = queued >= 256 * 1024;
        ++stats.samples;
        stats.reordered += reordered;
        stats.lowWindow += low;
        stats.backlog += backlog;
        return conserve(reordered, low, backlog);
    }
#endif
    return false;
}

bool ReadFeedback::coalesce(int socket, std::size_t bytes, PagePreparationStats& stats) {
    if (remaining_ == 0) {
        const bool previous = hold_ != 0;
        bool updated = false;
#ifdef __linux__
        tcp_info info{};
        socklen_t length = sizeof(info);
        int queued = 0;
        if (socket >= 0 && ::getsockopt(socket, IPPROTO_TCP, TCP_INFO, &info, &length) == 0 &&
            ::ioctl(socket, FIONREAD, &queued) == 0) {
            const auto delta = incomingReordering(info, length, &prior_);
            const bool backlog = queued >= 256 * 1024;
            ++stats.feedbackSamples;
            stats.feedbackReordered += delta;
            stats.feedbackBacklog += backlog;
            update(delta >= 8, backlog || lowWindow(info, length));
            updated = true;
        }
#endif
        if (!updated) {
            prior_ = UINT32_MAX;
            hold_ = 0;
        }
        stats.feedbackChanges += previous != (hold_ != 0);
        remaining_ = 4U << 20;
    }
    remaining_ -= std::min(remaining_, bytes);
    stats.feedbackFrames += hold_ != 0;
    return hold_ != 0;
}

void OrdinaryProbe::observe(Stage entered, PageBatch& batch, double wait, double now,
                            std::counting_semaphore<8>& permits) {
    std::lock_guard lock(mutex_);
    if (entered != stage() || entered == Done) return;
    const auto finish = [&](Exit why) {
        batch.probeExit = why;
        ++batch.probeTransitions;
        stage_.store(Done, std::memory_order_release);
        if (entered == Six) permits.release(2);
    };
    if (batch.error || !batch.length) return finish(Error);
    if (!bytes_) start_ = now - batch.seconds - wait;
    bytes_ += batch.length;
    cpu_ += batch.cpuSeconds;
    elapsed_ += batch.seconds;
    waits_ += wait;
    peak_ = std::max(peak_,batch.peak);
    if (bytes_ < window) return;
    if (now <= start_ || cpu_ <= 0) return finish(Error);
    const auto rate = bytes_ / (now - start_);
    const auto cost = cpu_ / bytes_;
    if (entered == Baseline) {
        // Different leases reach the ordinary tail at different times.
        // Wait for enough lanes, without counting sparse startup against
        // a later six-permit interval.
        if (peak_ <= 6) {
            if (++quietWindows_ == 8) return finish(NoPressure);
            bytes_ = peak_ = 0;
            cpu_ = elapsed_ = waits_ = 0;
            return;
        }
        // Only retire spare permits. Never wait for another holder while
        // shrinking, and undo a partial acquisition before returning.
        const bool acquired = permits.try_acquire();
        if (!acquired || !permits.try_acquire()) {
            if (acquired) permits.release();
            if (++attempts_ >= 64) finish(Busy);
            return;
        }
        baselineRate_ = rate;
        baselineCost_ = cost;
        ++batch.probeTransitions;
        stage_.store(Six,std::memory_order_release);
    } else {
        if (waits_ > 0.10 * elapsed_) return finish(Wait);
        if (rate < 0.98 * baselineRate_) return finish(Slower);
        if (cost > 0.95 * baselineCost_) return finish(Cost);
    }
    bytes_ = peak_ = 0;
    cpu_ = elapsed_ = waits_ = 0;
}

PageBatch PageFile::populateHere(void* start, std::size_t length, double& wait,
                                std::uint64_t offset, bool allowRetry, bool pressured) {
    const auto t = Clock::now();
    if (pressured) pressurePermits_.acquire();
    permits_.acquire();
    wait = std::chrono::duration<double>(Clock::now() - t).count();
    const auto active = ++populating_;
    const auto entered = ordinaryProbe_ ? ordinaryProbe_->stage() : OrdinaryProbe::Done;
    // Rotate the seed's preferred node independently of the receiving
    // CPU. Restore the worker policy before returning to socket I/O.
    auto batch = [&] {
#ifdef __linux__
        if (!stripeNodes_) return populate(start, length, collapse_);
        const auto started = Clock::now();
        const auto cpu = cpuSeconds();
        PageBatch result;
        {
            PagePreference preference(PagePreference::stripeNode(stripeNodes_, offset));
            result = populate(start, length, collapse_);
        }
        result.cpuSeconds = std::max(0., cpuSeconds() - cpu);
        result.seconds = std::chrono::duration<double>(Clock::now() - started).count();
        return result;
#else
        return populate(start, length, collapse_);
#endif
    }();
    if (collapse_ && batch.error && !(allowRetry && (batch.error == ENOMEM || batch.error == EAGAIN)))
        bypass_.store(true, std::memory_order_release);
    batch.peak = active;
    --populating_;
    permits_.release();
    if (pressured) pressurePermits_.release();
    if (entered != OrdinaryProbe::Done) {
        batch.limited = entered == OrdinaryProbe::Six;
        ordinaryProbe_->observe(entered, batch, wait,
            std::chrono::duration<double>(Clock::now().time_since_epoch()).count(), permits_);
    }
    return batch;
}

PageWorkers::PageWorkers(int preferredNode) {
    try {
        for (unsigned i = 0; i < kMaximum; ++i) threads_.emplace_back([this, preferredNode] { run(preferredNode); });
    } catch (...) {
        stop();
        throw;
    }
}

PageWorkers::~PageWorkers() { stop(); }

void PageWorkers::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    for (auto& thread : threads_) thread.join();
}

std::future<PageBatch> PageWorkers::schedule(std::shared_ptr<PageFile> file,
                                            void* start, std::size_t bytes) {
    return enqueue(Job{std::move(file), start, bytes, {}});
}

std::future<PageBatch> PageWorkers::scheduleExtent(std::shared_ptr<PageFile> file,
                                                   void* start, std::size_t bytes,
                                                   std::uint64_t offset) {
    return enqueue(Job{std::move(file), start, bytes, {}, 0, offset, true});
}

std::future<PageBatch> PageWorkers::enqueue(Job job) {
    auto future = job.done.get_future();
    {
        std::lock_guard lock(mutex_);
        if (job.file->bypass()) return {};
        job.queueDepth = static_cast<unsigned>(queue_.size() + 1);
        queue_.push_back(std::move(job));
    }
    changed_.notify_one();
    return future;
}

void PageWorkers::run(int preferredNode) {
    PagePreference preference(preferredNode);
    std::unique_lock lock(mutex_);
    for (;;) {
        auto it = std::find_if(queue_.begin(), queue_.end(), [](const Job& job) {
            return job.file->active_ < job.file->control_.limit();
        });
        if (it == queue_.end()) {
            if (stopping_ && queue_.empty()) {
                changed_.notify_all();
                return;
            }
            changed_.wait(lock);
            continue;
        }
        auto job = std::move(*it);
        queue_.erase(it);
        const auto concurrent = ++job.file->active_;
        lock.unlock();
        // Extents use the same absolute-offset placement and per-file
        // permits as the inline path, including concurrent first batches.
        double permitWait = 0;
        auto batch = job.extent
            ? job.file->populateHere(job.start, job.length, permitWait, job.offset)
            : populate(job.start, job.length, job.file->collapse_);
        batch.peak = concurrent;
        batch.queueDepth = job.queueDepth;
        batch.preferred = preference.active();
        lock.lock();
        // Stop submitting speculative work for this inode after a rejection.
        // Queued jobs still own their spans and must be drained before unmap.
        if (batch.error && job.file->largeFolio())
            job.file->bypass_.store(true, std::memory_order_release);
        --job.file->active_;
        job.done.set_value(batch);
        // A file that was at its limit may now have an eligible job.
        // This worker immediately scans the queue again.
    }
}

bool PageWorkers::directBlock(PageFile& file, std::uint64_t received, double cpu, int socket,
                              std::uint32_t& prior, PagePreparationStats& stats) {
    int node = -1;
    std::uint32_t reordered = 0;
#ifdef __linux__
#ifdef SYS_getcpu
    unsigned current = 0;
    if (::syscall(SYS_getcpu, nullptr, &current, nullptr) == 0) node = static_cast<int>(current);
#endif
    tcp_info info{};
    socklen_t length = sizeof(info);
    if (socket >= 0 && ::getsockopt(socket, IPPROTO_TCP, TCP_INFO, &info, &length) == 0)
        reordered = incomingReordering(info, length, &prior);
#endif
    stats.reordered += reordered;
    std::lock_guard lock(mutex_);
    if (file.bypass()) return false;
    const auto now = Clock::now();
    if (!file.samples_++) file.since_ = now;
    if (received) {
        file.probe_.sample(received, node, cpu, std::chrono::duration<double>(now-file.since_).count(),
                           reordered, stats);
        file.since_ = now;
    }
    if (file.probe_.state() == PageTrial::State::Stopped)
        file.bypass_.store(true, std::memory_order_release);
    return file.probe_.state() == PageTrial::State::Direct;
}

void PageWorkers::observe(PageFile& file, std::uint64_t received, double waited,
                          int socket, PagePreparationStats& stats, double cpu,
                          std::uint32_t* previousOutOfOrder,
                          PageGuardRangeState* rangeGuard) {
    std::uint32_t reordered = 0;
    bool low = false, backlog = false;
#ifdef __linux__
    if (socket >= 0) {
        tcp_info info{};
        socklen_t length = sizeof(info);
        if (::getsockopt(socket, IPPROTO_TCP, TCP_INFO, &info, &length) == 0) {
            low = lowWindow(info, length);
            reordered = incomingReordering(info, length, previousOutOfOrder);
        }
        int queued = 0;
        backlog = ::ioctl(socket, FIONREAD, &queued) == 0 && queued >= 256 * 1024;
    }
#endif
    observeBatch(file, received, waited, stats, cpu, low, backlog, reordered, rangeGuard);
}

void PageWorkers::observeBatch(PageFile& file, std::uint64_t received, double waited,
                               PagePreparationStats& stats, double cpu, bool low,
                               bool backlog, std::uint32_t reordered,
                               PageGuardRangeState* rangeGuard) {
    stats.reordered += reordered;
    ++stats.samples;
    stats.lowWindow += low;
    stats.backlog += backlog;
    std::lock_guard lock(mutex_);
    if (file.control_.stopped()) return;
    file.cpu_ += cpu;
    file.reordered_ += reordered;
    file.received_ += received;
    ++file.samples_;
    file.stalled_ += waited >= 0.00005;
    file.pressure_ += low || backlog;
    file.waitSeconds_ += waited;
    const auto old = file.control_.limit();
    const bool rangeScoped = file.rangeScopedGuard_ && rangeGuard;
    if (file.received_ >= (128U << 20)) {
        const auto now = Clock::now();
        const auto seconds = std::chrono::duration<double>(now - file.since_).count();
        PageGuardDecision decision{0, file.control_.stopReasonMask(), 0, old, old,
                                   file.control_.stopped()};
        const bool starved = file.stalled_ * 4 >= file.samples_;
        const bool pressure = file.pressure_ * 4 >= file.samples_;
        const bool reorderedWindow = file.reordered_ >= 32;
        const double cpuPerGiB = file.received_
            ? file.cpu_ * (1ULL << 30) / file.received_ : 0;
        if (seconds > 0) {
            decision = file.control_.update(file.received_ / seconds, starved, pressure,
                                            cpuPerGiB, reorderedWindow, !rangeScoped);
        }
        if (!rangeScoped && decision.reasonMask) {
            PageGuardWindow event{file.received_, file.received_ * 8e-9 / seconds,
                                  cpuPerGiB, file.waitSeconds_, decision.reasonMask,
                                  decision.slowWindows, decision.priorLimit,
                                  decision.currentLimit, starved, pressure, reorderedWindow,
                                  decision.stopped};
            if (stats.guardWindows.size() < PagePreparationStats::maxGuardWindows) {
                try { stats.guardWindows.push_back(event); }
                catch (...) { ++stats.guardWindowsDropped; }
            } else {
                ++stats.guardWindowsDropped;
            }
        }
        if (decision.stopped) {
            file.bypass_.store(true, std::memory_order_release);
            ++stats.exits;
            stats.guardStopReasonMask |= decision.stopReasonMask;
            stats.guardStopAfterSlowWindows = decision.slowWindows;
            stats.guardStopLimit = decision.currentLimit;
        }
        file.cpu_ = 0;
        file.waitSeconds_ = 0;
        file.reordered_ = 0;
        file.received_ = 0;
        file.samples_ = file.stalled_ = file.pressure_ = 0;
        file.since_ = now;
        if (old != file.control_.limit()) ++stats.adjustments;
        if (old < file.control_.limit()) changed_.notify_one();
    }

    if (rangeScoped && !rangeGuard->guard.stopped()) {
        const auto now = Clock::now();
        rangeGuard->cpu += cpu;
        rangeGuard->reordered += reordered;
        rangeGuard->received += received;
        ++rangeGuard->samples;
        rangeGuard->stalled += waited >= 0.00005;
        rangeGuard->pressure += low || backlog;
        rangeGuard->waitSeconds += waited;
        if (rangeGuard->received >= (128U << 20)) {
            const auto seconds = std::chrono::duration<double>(now - rangeGuard->since).count();
            const bool starved = rangeGuard->stalled * 4 >= rangeGuard->samples;
            const bool pressure = rangeGuard->pressure * 4 >= rangeGuard->samples;
            const bool reorderedWindow = rangeGuard->reordered >= 32;
            const double cpuPerGiB = rangeGuard->received
                ? rangeGuard->cpu * (1ULL << 30) / rangeGuard->received : 0;
            const auto sharedLimit = file.control_.limit();
            PageGuardDecision decision{0, rangeGuard->guard.stopReasonMask(), 0,
                                       sharedLimit, sharedLimit,
                                       rangeGuard->guard.stopped()};
            if (seconds > 0) {
                decision = rangeGuard->guard.update(
                    rangeGuard->received / seconds, starved, pressure, cpuPerGiB,
                    reorderedWindow, sharedLimit);
            }
            if (decision.reasonMask) {
                PageGuardWindow event{rangeGuard->received,
                    rangeGuard->received * 8e-9 / seconds, cpuPerGiB,
                    rangeGuard->waitSeconds, decision.reasonMask, decision.slowWindows,
                    sharedLimit, sharedLimit, starved, pressure, reorderedWindow,
                    decision.stopped};
                if (stats.guardWindows.size() < PagePreparationStats::maxGuardWindows) {
                    try { stats.guardWindows.push_back(event); }
                    catch (...) { ++stats.guardWindowsDropped; }
                } else {
                    ++stats.guardWindowsDropped;
                }
            }
            if (decision.stopped) {
                ++stats.exits;
                stats.guardStopReasonMask |= decision.stopReasonMask;
                stats.guardStopAfterSlowWindows = decision.slowWindows;
                stats.guardStopLimit = sharedLimit;
            }
            rangeGuard->cpu = 0;
            rangeGuard->waitSeconds = 0;
            rangeGuard->reordered = 0;
            rangeGuard->received = 0;
            rangeGuard->samples = rangeGuard->stalled = rangeGuard->pressure = 0;
            rangeGuard->since = now;
        }
    }
    stats.limit = file.control_.limit();
}
}  // namespace cpnetflux::storage
