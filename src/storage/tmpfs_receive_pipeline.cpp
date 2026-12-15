#include "cpnetflux/storage/tmpfs_receive_pipeline.h"

#include <algorithm>
#include <cerrno>
#include <ctime>
#include <climits>
#ifdef __linux__
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <linux/mempolicy.h>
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
double cpuSeconds() {
    timespec ts{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts)) return 0;
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif

PageBatch populate(void* address, std::size_t length) {
    PageBatch result;
    result.length = length;
#if defined(__linux__) && defined(MADV_POPULATE_WRITE)
    const auto started = Clock::now();
    const auto cpu = cpuSeconds();
    // Fault writable pages without storing any byte or changing the file size.
    if (::madvise(address, length, MADV_POPULATE_WRITE) != 0) result.error = errno;
    result.cpuSeconds = std::max(0., cpuSeconds() - cpu);
    result.seconds = std::chrono::duration<double>(Clock::now() - started).count();
#ifdef SYS_get_mempolicy
    // Query only the first page. Unavailable NUMA information stays unknown.
    int node = -1;
    if (!result.error && ::syscall(SYS_get_mempolicy, &node, nullptr, 0UL, address,
                                    MPOL_F_ADDR | MPOL_F_NODE) == 0)
        result.node = node;
#endif
#else
    result.error = ENOTSUP;
#endif
    return result;
}
}  // namespace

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
    return common::Status::invalidArgument("CPNETFLUX_TMPFS_PREPARE must be off, adaptive, local, local_adaptive or 1..8");
}

void PageConcurrency::update(double rate, bool starved, bool pressure) noexcept {
    if (fixed_ || rate <= 0) return;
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
}

PageFile::PageFile(unsigned fixed) : control_(fixed), since_(Clock::now()) {}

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
    Job job{std::move(file), start, bytes, {}};
    auto future = job.done.get_future();
    {
        std::lock_guard lock(mutex_);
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
        auto batch = populate(job.start, job.length);
        batch.peak = concurrent;
        batch.preferred = preference.active();
        lock.lock();
        --job.file->active_;
        job.done.set_value(batch);
        // A file that was at its limit may now have an eligible job.
        // This worker immediately scans the queue again.
    }
}

void PageWorkers::observe(PageFile& file, std::uint64_t received, double waited,
                          int socket, PagePreparationStats& stats) {
    bool low = false, backlog = false;
#ifdef __linux__
    if (socket >= 0) {
        tcp_info info{};
        socklen_t length = sizeof(info);
        if (::getsockopt(socket, IPPROTO_TCP, TCP_INFO, &info, &length) == 0)
            low = lowWindow(info, length);
        int queued = 0;
        backlog = ::ioctl(socket, FIONREAD, &queued) == 0 && queued >= 256 * 1024;
    }
#endif
    ++stats.samples;
    stats.lowWindow += low;
    stats.backlog += backlog;
    std::lock_guard lock(mutex_);
    file.received_ += received;
    ++file.samples_;
    file.stalled_ += waited >= 0.00005;
    file.pressure_ += low || backlog;
    const auto old = file.control_.limit();
    if (file.received_ >= (128U << 20)) {
        const auto now = Clock::now();
        const auto seconds = std::chrono::duration<double>(now - file.since_).count();
        if (seconds > 0)
            file.control_.update(file.received_ / seconds, file.stalled_ * 4 >= file.samples_,
                                file.pressure_ * 4 >= file.samples_);
        file.received_ = 0;
        file.samples_ = file.stalled_ = file.pressure_ = 0;
        file.since_ = now;
        if (old != file.control_.limit()) ++stats.adjustments;
        if (old < file.control_.limit()) changed_.notify_one();
    }
    stats.limit = file.control_.limit();
}
}  // namespace cpnetflux::storage
