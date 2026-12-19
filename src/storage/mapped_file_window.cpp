#include "cpnetflux/storage/mapped_file_window.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#ifdef __linux__
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <time.h>
#endif

namespace cpnetflux::storage {
#ifdef __linux__
namespace {
using Clock = std::chrono::steady_clock;

double threadCpu(MappedWriteProfile& profile) {
    timespec value{};
    if (::clock_gettime(CLOCK_THREAD_CPUTIME_ID, &value) != 0) {
        ++profile.errors;
        return -1;
    }
    return value.tv_sec + value.tv_nsec * 1e-9;
}

class Phase {
 public:
    Phase(MappedWriteProfile& profile, double& wall, double& cpu)
        : profile_(profile), wall_(wall), cpu_(cpu) {
        if (profile_.enabled) {
            started_ = Clock::now();
            cpuStarted_ = threadCpu(profile_);
        }
    }
    ~Phase() {
        if (!profile_.enabled) return;
        const int saved = errno;
        const auto ended = threadCpu(profile_);
        wall_ += std::chrono::duration<double>(Clock::now() - started_).count();
        if (cpuStarted_ >= 0 && ended >= cpuStarted_) cpu_ += ended - cpuStarted_;
        else if (ended >= 0) ++profile_.errors;
        errno = saved;
    }
 private:
    MappedWriteProfile& profile_;
    double &wall_, &cpu_;
    Clock::time_point started_{};
    double cpuStarted_ = -1;
};

void profiledCopy(MappedWriteProfile& profile, void* destination,
                  const void* source, std::size_t count) {
    rusage before{}, after{};
    ++profile.copyCalls;
    profile.copyBytes += count;
    const bool beforeValid = ::getrusage(RUSAGE_THREAD, &before) == 0;
    if (!beforeValid) ++profile.errors;
    {
        Phase phase(profile, profile.copyWallSeconds, profile.copyCpuSeconds);
        std::memcpy(destination, source, count);
    }
    if (::getrusage(RUSAGE_THREAD, &after) != 0) ++profile.errors;
    else if (beforeValid) {
        if (after.ru_minflt < before.ru_minflt || after.ru_majflt < before.ru_majflt)
            ++profile.errors;
        else {
            profile.copyMinorFaults += after.ru_minflt - before.ru_minflt;
            profile.copyMajorFaults += after.ru_majflt - before.ru_majflt;
        }
    }
}
struct VmaSample {
    long pmdKiB = -1, rssKiB = -1, kernelKiB = -1, mmuKiB = -1;
    long n0 = -1, n1 = -1, numaKernelKiB = -1;
};

VmaSample readVma(std::uintptr_t address, std::uint64_t offset, std::size_t length,
                  dev_t device, ino_t inode) noexcept {
    VmaSample sample;
    bool selected = false;
    char line[1024];
    if (auto* smaps = std::fopen("/proc/self/smaps", "r")) {
        while (std::fgets(line, sizeof(line), smaps)) {
            unsigned long start, end, fileOffset, fileInode;
            unsigned majorNumber, minorNumber;
            if (std::sscanf(line, "%lx-%lx %*4s %lx %x:%x %lu",
                            &start, &end, &fileOffset, &majorNumber, &minorNumber, &fileInode) == 6) {
                if (selected) break;
                selected = start == address && end - start == length && fileOffset == offset &&
                    majorNumber == major(device) && minorNumber == minor(device) && fileInode == inode;
            } else if (selected) {
                if (std::sscanf(line, "ShmemPmdMapped: %ld", &sample.pmdKiB) == 1) continue;
                if (std::sscanf(line, "Rss: %ld", &sample.rssKiB) == 1) continue;
                if (std::sscanf(line, "KernelPageSize: %ld", &sample.kernelKiB) == 1) continue;
                (void)std::sscanf(line, "MMUPageSize: %ld", &sample.mmuKiB);
            }
        }
        std::fclose(smaps);
    }
    if (!selected || sample.pmdKiB < 0) return sample;
    if (auto* numa = std::fopen("/proc/self/numa_maps", "r")) {
        while (std::fgets(line, sizeof(line), numa)) {
            unsigned long start;
            if (std::sscanf(line, "%lx", &start) != 1 || start != address) continue;
            sample.n0 = sample.n1 = 0;
            if (const char* node = std::strstr(line, " N0="))
                (void)std::sscanf(node, " N0=%ld", &sample.n0);
            if (const char* node = std::strstr(line, " N1="))
                (void)std::sscanf(node, " N1=%ld", &sample.n1);
            if (const char* page = std::strstr(line, " kernelpagesize_kB="))
                (void)std::sscanf(page, " kernelpagesize_kB=%ld", &sample.numaKernelKiB);
            break;
        }
        std::fclose(numa);
    }
    return sample;
}
}
#endif

void MappedFileWindow::observeWindow() const {
#ifdef __linux__
    const auto& profile = stats_.profile;
    if (!window_.firstCopyObserved) return;
    struct stat backing{};
    const auto started = Clock::now();
    if (::fstat(fd_, &backing) != 0) return;
    const auto address = reinterpret_cast<std::uintptr_t>(mapping_);
    const auto slot = base_ / kWindowBytes % 16;
    // Two live 64 MiB VMAs per selected range are walked after their last copy.
    const auto sample = (slot == 2 || slot == 12)
        ? readVma(address, base_, stats_.activeMappedBytes, backing.st_dev, backing.st_ino)
        : VmaSample{};
    const auto finished = Clock::now();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        started.time_since_epoch()).count();
    std::fprintf(stderr,
        "CPNETFLUX_RX_TARGET_VMA {\"tid\":%ld,\"offset\":%llu,\"address\":%llu,\"length\":%llu,"
        "\"device\":%llu,\"inode\":%llu,\"ns\":%lld,\"probe_seconds\":%.9f,"
        "\"copied_bytes\":%llu,\"first_copy_faults\":%llu,\"copy_faults\":%llu,"
        "\"copy_wall_seconds\":%.9f,\"copy_cpu_seconds\":%.9f,\"copy_profile_errors\":%llu,"
        "\"pmd_kib\":%ld,\"rss_kib\":%ld,\"kernel_kib\":%ld,\"mmu_kib\":%ld,"
        "\"n0_pages\":%ld,\"n1_pages\":%ld,\"numa_kernel_kib\":%ld}\n",
        static_cast<long>(::gettid()), static_cast<unsigned long long>(base_),
        static_cast<unsigned long long>(address), static_cast<unsigned long long>(stats_.activeMappedBytes),
        static_cast<unsigned long long>(backing.st_dev), static_cast<unsigned long long>(backing.st_ino),
        static_cast<long long>(ns), std::chrono::duration<double>(finished - started).count(),
        static_cast<unsigned long long>(profile.copyBytes - window_.start.copyBytes),
        static_cast<unsigned long long>(window_.firstMinorFaults),
        static_cast<unsigned long long>(profile.copyMinorFaults - window_.start.copyMinorFaults),
        profile.copyWallSeconds - window_.start.copyWallSeconds,
        profile.copyCpuSeconds - window_.start.copyCpuSeconds,
        static_cast<unsigned long long>(profile.errors - window_.start.errors),
        sample.pmdKiB, sample.rssKiB, sample.kernelKiB, sample.mmuKiB,
        sample.n0, sample.n1, sample.numaKernelKiB);
#endif
}

#ifdef __linux__
namespace detail {
// Replace only pages in our still-live, private reservation. Never use a
// guessed or previously unmapped address for MAP_FIXED. Ordinary mmap remains
// available on reservation failure; the worker checks alignment independently.
void* mapFolioWindow(int fd, std::int64_t offset, std::size_t length) {
    if (!length || length > SIZE_MAX - 4095 - kFolioBytes) return MAP_FAILED;
    const auto page = ::sysconf(_SC_PAGESIZE);
    if (page != 4096) return MAP_FAILED;
    const auto rounded = (length + page - 1) / page * page;
    const auto reserved = rounded + kFolioBytes;
    auto* region = ::mmap(nullptr, reserved, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (region == MAP_FAILED) return MAP_FAILED;
    const auto start = reinterpret_cast<std::uintptr_t>(region);
    const auto aligned = (start + kFolioBytes - 1) & ~(kFolioBytes - 1);
    auto* result = ::mmap(reinterpret_cast<void*>(aligned), length, PROT_READ | PROT_WRITE,
                          MAP_SHARED | MAP_FIXED, fd, offset);
    if (result == MAP_FAILED) {
        ::munmap(region, reserved);
        return MAP_FAILED;
    }
    if (aligned != start) ::munmap(region, aligned - start);
    ::munmap(reinterpret_cast<void*>(aligned + rounded), kFolioBytes - (aligned - start));
    return result;
}
}  // namespace
#endif

MappedFileWindow::~MappedFileWindow() { (void)close(); }

void MappedFileWindow::prepareAhead(std::shared_ptr<PageWorkers> workers,
                                    std::shared_ptr<PageFile> file,
                                    std::uint64_t rangeEnd, int socket) {
    workers_ = std::move(workers);
    pageFile_ = std::move(file);
    if (pageFile_->rangeScopedGuard()) rangeGuard_.since = Clock::now();
    rangeEnd_ = std::min(rangeEnd, fileSize_);
    socket_ = socket;
}

void MappedFileWindow::prepareInline(std::shared_ptr<PageFile> file, std::uint64_t rangeEnd) {
    pageFile_ = std::move(file);
    rangeEnd_ = std::min(rangeEnd, fileSize_);
}

void MappedFileWindow::accountCollapse(const PageBatch& result) {
    auto& pages = stats_.pages;
    pages.queuePeak = std::max(pages.queuePeak, result.queueDepth);
    if (result.rejectNs && !pages.firstRejectNs) pages.firstRejectNs = result.rejectNs;
    pages.collapseAttempts += result.collapseAttempts;
    pages.collapsedBytes += result.collapsedBytes;
    pages.bytes += result.collapsedBytes;
    pages.bypassBytes += result.length - result.collapsedBytes;
    if (result.error) {
        ++pages.failures;
        if (!pages.collapseError) pages.collapseError = result.error;
    }
}

void MappedFileWindow::enableTransition(std::shared_ptr<PageWorkers> pool,
                                         std::shared_ptr<PageFile> ordinary, bool overlapFolio) {
    if (!pageFile_ || !pageFile_->largeFolio() || workers_ || !populateFrame_ ||
        (ordinary && ordinary->largeFolio()) || (overlapFolio && !pool)) return;
    extentPool_ = std::move(pool);
    ordinary_ = std::move(ordinary);
    overlapFolio_ = overlapFolio;
}

void MappedFileWindow::consumeExtent(const PageBatch& batch, double waited,
                                     bool folio, bool ahead) {
    auto& p = stats_.pages;
    if (stats_.pages.plannedBaseOffset && !folio) p.ordinaryAhead += ahead;
    else p.aheadBatches += ahead;
    p.queuePeak = std::max(p.queuePeak, batch.queueDepth);
    if (folio) {
        accountCollapse(batch);
        ++p.batches;
        p.inlineBatches += !ahead;
        p.waitSeconds += waited;
        p.waits += waited >= 0.00005;
        p.prepareSeconds += batch.seconds;
        p.cpuSeconds += batch.cpuSeconds;
        p.minorFaults += batch.minorFaults;
        p.majorFaults += batch.majorFaults;
        p.peak = std::max(p.peak, batch.peak);
        p.preferredBatches += batch.preferred;
        p.redirectedBatches += batch.redirected;
        p.node0 += batch.node == 0;
        p.node1 += batch.node == 1;
    } else {
        ++p.frameAttempts;
        p.ordinaryPeak = std::max(p.ordinaryPeak, batch.peak);
        if (batch.limited) {
            ++p.limitedFrames;
            p.limitedPeak = std::max(p.limitedPeak, batch.peak);
        }
        p.probeTransitions += batch.probeTransitions;
        if (batch.probeExit) p.probeExit = batch.probeExit;
        p.ordinaryCpu += batch.cpuSeconds;
        p.ordinaryWall += batch.seconds;
        p.ordinaryWait += waited;
        if (!batch.error) p.frameBytes += batch.length;
        else ++p.frameFailures;
    }
}

void MappedFileWindow::transition(std::uint64_t offset, std::size_t count) {
    const auto end = std::min(rangeEnd_, base_ + stats_.activeMappedBytes);
    auto address = [&](std::uint64_t pos) {
        return static_cast<std::uint8_t*>(mapping_) + (pos - base_);
    };
    // A rejected extent is counted once by accountCollapse. Keep readyEnd_
    // for that accounting, independently of ordinary-page readiness.
    const auto cutoff = stats_.pages.plannedBaseOffset;
    auto& pages=stats_.pages;
    if (blend_ && control_.paused() && control_.ready(offset) && offset % kFolioBytes == 0 &&
        end-offset>=kFolioBytes && !pageFile_->bypass()) {
        control_.resume();
        ++pages.probeStarts;
        bypassed_=false;
    }
    const auto eligible = [&](std::uint64_t pos) {
        return !bypassed_ && (!blend_ || !control_.paused()) && (!cutoff || pos < cutoff) && !pageFile_->bypass() && pos % kFolioBytes == 0 &&
               end - pos >= kFolioBytes && count <= kFolioBytes;
    };
    const std::uint64_t ordinaryBytes = cutoff ? (256U << 10) : (1U << 20);
    if (extent_.valid() && offset != extentEnd_) {
        (void)extent_.get();
        extentEnd_ = 0;
    }
    for (;;) {
        const bool ahead = extent_.valid();
        const bool folio = ahead ? extentFolio_ : eligible(offset);
        if (!folio) {
            bypassed_ = true;
            if (demand_) {
                populateFrame_ = false;
                return;
            }
            if (!ordinary_) return;
        }
        if (!folio && !ahead && order_ != Order::Off && !ordinaryAhead_ &&
            count == (256U << 10) && offset % kFolioBytes == 0 && end-offset >= kFolioBytes) {
            // The caller holds the attempt pin. Limit synchronous hints to 32 MiB.
            // Only integral stripes. The existing path owns the short final stripe.
            constexpr std::uint64_t stripes = 16;
            const auto n = std::min<std::uint64_t>(stripes, (end-offset)/kFolioBytes);
            const auto node = order_ == Order::Local ? PagePreference::chooseNode() : -1;
            const auto mask = node >= 0 ? PagePreference::allowedNodes() : 0UL;
            const bool odd = node >= 0 && PagePreference::stripeNode(mask,offset+kFolioBytes)==node;
            const auto evenCount = (n+1)/2;
            for (std::uint64_t k=0;k<n;++k) {
                // Eight contiguous two-stripe subranges, or one stripe from
                // each subrange per pass. Prefer local stripe parity first.
                auto i = k;
                if (order_ == Order::Interleave || (order_ == Order::Local && node >= 0)) {
                    const auto j = odd ? (k+evenCount)%n : k;
                    i = j<evenCount ? 2*j : 2*(j-evenCount)+1;
                }
                for (std::uint64_t d=0;d<kFolioBytes;d+=count) {
                    const auto pos = offset+i*kFolioBytes+d;
                    double waited = 0;
                    const auto job=ordinary_->populateHere(address(pos),count,waited,pos);
                    consumeExtent(job,waited,false,false);
                    if (job.error) {
                        populateFrame_=false;
                        return;
                    }
                }
            }
            extentEnd_=offset+n*kFolioBytes;
            return;
        }
        const auto length = folio ? kFolioBytes :
            std::min(end - offset, std::max<std::uint64_t>(ordinaryBytes, count));
        double wait = 0;
        PageBatch batch;
        if (ahead) {
            const auto t = std::chrono::steady_clock::now();
            batch = extent_.get();
            wait = std::chrono::duration<double>(std::chrono::steady_clock::now()-t).count();
        } else {
            batch = (folio ? pageFile_ : ordinary_)->populateHere(address(offset), length, wait, offset,
                folio && blend_ && control_.retry(), false,
                folio && consumer_ ? PagePreference::chooseNode() : -1);
        }
        consumeExtent(batch, wait, folio, ahead);
        if (folio) readyEnd_ = offset + batch.length;
        if (batch.error) {
            if (!folio) {
                // A failed hint cannot certify a DATA byte. Restore demand faults.
                populateFrame_ = false;
                return;
            }
            if (blend_ && (batch.error==ENOMEM || batch.error==EAGAIN) && !pageFile_->bypass()) {
                control_.pause(readyEnd_);
                measured_=0;
                work_=stall_=0;
            }
            bypassed_ = true;
            continue;
        }
        extentEnd_ = offset + batch.length;
        if (folio && blend_) {
            work_+=batch.seconds;
            stall_+=wait;
            if (++measured_==16) {
                const auto blocked=pages.lowWindow+pages.backlog;
                const auto last=control_.overlap();
                const bool reordered=PageFile::samplePressure(pressureSocket_,previousOutOfOrder_,pages);
                const auto flags=pageFile_->pressure(pressureSocket_);
                pages.hostLossWindows+=!!(flags & ReceivePressure::Loss);
                pages.scarceWindows+=!!(flags & ReceivePressure::Scarce);
                pages.hostKnownWindows+=!!(flags & ReceivePressure::Known);
                control_.observe(work_/16,stall_/16,reordered || (flags & ReceivePressure::Loss),
                                 pages.lowWindow+pages.backlog!=blocked,flags & ReceivePressure::Scarce,extentEnd_);
                pages.adjustments+=last!=control_.overlap() || control_.paused();
                measured_=0;
                work_=stall_=0;
            }
        }
        break;
    }
    // One outstanding hint can overlap this batch's TCP and CRC work.
    // Never cross the 64 MiB mapping or the current V3 lease.
    if (!extentPool_ || extentEnd_ >= end) return;
    extentFolio_ = eligible(extentEnd_);
    if (extentFolio_ && overlapFolio_) {
        const auto frames = pageFile_->leadFrames();
        if (!frames) return;
        if (frames < 8) {
            deferredAt_ = extentEnd_ - (static_cast<std::uint64_t>(frames) << 18);
            return;
        }
    }
    if (extentFolio_ ? (!overlapFolio_ || (blend_ && !control_.overlap())) : (!ordinary_ || !ordinaryAhead_)) return;
    // A partial last frame uses the regular synchronous path. Do not
    // submit an operation the short-frame branch would only drain.
    if (!extentFolio_ && cutoff && end - extentEnd_ < ordinaryBytes) return;
    const auto bytes = extentFolio_ ? kFolioBytes : std::min(ordinaryBytes, end - extentEnd_);
    extent_ = extentPool_->scheduleExtent(extentFolio_ ? pageFile_ : ordinary_,
                                         address(extentEnd_), bytes, extentEnd_,
                                         extentFolio_ && blend_ && control_.retry(),
                                         extentFolio_ && consumer_ ? PagePreference::chooseNode() : -1);
}

int MappedFileWindow::drainPageJob(bool consume) {
    if (!job_.valid()) return 0;
    using namespace std::chrono;
    auto& pages = stats_.pages;
    const auto start = steady_clock::now();
    if (job_.wait_for(seconds(0)) != std::future_status::ready) ++pages.waits;
    const auto result = job_.get();
    const double wait = duration<double>(steady_clock::now() - start).count();
    pages.waitSeconds += wait;
    pages.prepareSeconds += result.seconds;
    pages.cpuSeconds += result.cpuSeconds;
    pages.minorFaults += result.minorFaults;
    pages.majorFaults += result.majorFaults;
    pages.peak = std::max(pages.peak, result.peak);
    ++pages.batches;
    if (pageFile_->largeFolio()) {
        accountCollapse(result);
    } else {
        if (result.error) {
            ++pages.failures;
            return result.error;
        }
        pages.bytes += result.length;
    }
    pages.preferredBatches += result.preferred;
    pages.node0 += result.node == 0;
    pages.node1 += result.node == 1;
    readyEnd_ = submittedEnd_;
    if (pageFile_->trial()) batchCpu_ = result.cpuSeconds;
    else if (consume) workers_->observe(*pageFile_, received_, wait, socket_, pages,
                                    result.cpuSeconds, &previousOutOfOrder_, &rangeGuard_);
    received_ = 0;
    return 0;
}

common::Status MappedFileWindow::prepare(std::uint64_t offset, std::size_t count) {
    if (offset >= rangeEnd_ || count > rangeEnd_ - offset)
        return common::Status::invalidArgument("tmpfs preparation outside range");
    const auto end = std::min(rangeEnd_, base_ + stats_.activeMappedBytes);
    if (!workers_) {
        // Populate only this lane's bounded partition. Never touch bytes beyond
        // the range end. No temporary file or final assembly pass.
        auto& pages = stats_.pages;
        const bool folio = pageFile_->largeFolio();
        // Prepare at most one owned extent. A transient rejection may only
        // be retried on a later untouched extent in the explicit trial.
        if (retryAt_ && offset < retryAt_) return common::Status::ok();
        if (folio && (pageFile_->bypass() || offset % kFolioBytes ||
                      end - offset < kFolioBytes || count > kFolioBytes)) {
            bypassed_ = true;
            pageFile_.reset();
            return common::Status::ok();
        }
        if (retryAt_) {
            ++pages.probeStarts;
            retryAt_ = 0;
            bypassed_ = false;
        }
        if (pressureSocket_ >= 0 && pages.batches % 8 == 0) {
            const bool next = PageFile::samplePressure(pressureSocket_, previousOutOfOrder_, pages);
            pages.adjustments += next != pressured_;
            pressured_ = next;
        }
        const auto length = folio ? kFolioBytes :
            std::min<std::uint64_t>(end - offset, std::max<std::size_t>(1U << 20, count));
        double wait = 0;
        const auto batch = pageFile_->populateHere(static_cast<std::uint8_t*>(mapping_) + (offset - base_),
                                                   length, wait, offset,
                                                   retry_ && pages.probeStarts < 2, pressured_);
        ++pages.inlineBatches;
        ++pages.batches;
        pages.waitSeconds += wait;
        pages.waits += wait >= 0.00005;
        pages.prepareSeconds += batch.seconds;
        pages.cpuSeconds += batch.cpuSeconds;
        pages.minorFaults += batch.minorFaults;
        pages.majorFaults += batch.majorFaults;
        pages.peak = std::max(pages.peak, batch.peak);
        if (folio) {
            accountCollapse(batch);
            pages.node0 += batch.node == 0;
            pages.node1 += batch.node == 1;
            readyEnd_ = offset + length;
            if (batch.error) {
                // accountCollapse already charged this entire rejected
                // extent as bypass. Count direct frames beyond it only.
                bypassed_ = true;
                if (retry_ && pages.probeStarts < 2 && !pageFile_->bypass() &&
                    (batch.error == EAGAIN || batch.error == ENOMEM)) {
                    // Advance on ordinary frames. Only try a future untouched
                    // aligned extent, at most twice per range, 32 then 64 MiB.
                    retryAt_ = offset + ((32ULL << 20) << pages.probeStarts);
                } else {
                    pageFile_.reset();
                }
            }
        } else if (batch.error) {
            ++pages.failures;
            if (batch.error != ENOTSUP && batch.error != EINVAL && batch.error != ENOSYS)
                return common::Status::systemError("inline tmpfs page preparation", batch.error);
            pageFile_.reset();
        } else {
            pages.bytes += length;
            pages.node0 += batch.node == 0;
            pages.node1 += batch.node == 1;
            readyEnd_ = offset + length;
        }
        return common::Status::ok();
    }
    if (pageFile_->trial()) {
        baseline_ = workers_->directBlock(*pageFile_, received_, batchCpu_, socket_,
                                          previousOutOfOrder_, stats_.pages);
        received_ = 0;
        batchCpu_ = 0;
        if (baseline_) {
            readyEnd_ = std::min<std::uint64_t>(end, offset + std::max(count, PageWorkers::kBatch));
            return common::Status::ok();
        }
    }
    auto schedule = [&](std::uint64_t begin) {
        const auto length = std::min<std::uint64_t>(end - begin, PageWorkers::kBatch);
        job_ = workers_->schedule(pageFile_, static_cast<std::uint8_t*>(mapping_) + (begin - base_), length);
        submittedEnd_ = begin + length;
    };
    // Sequential, fresh ranges only. The next batch is prepared while the
    // current one is receiving DATA, with no second mapping or payload copy.
    const auto rangeGuardStopped = [&] {
        return pageFile_->rangeScopedGuard() && rangeGuard_.guard.stopped();
    };
    while (offset + count > readyEnd_) {
        // Never skip an already submitted batch, even when another lane
        // tripped the guard. A real failure must reach the transaction.
        if (!job_.valid() && (pageFile_->bypass() || rangeGuardStopped())) break;
        if (!job_.valid()) schedule(std::max(readyEnd_, offset));
        if (const int error = drainPageJob(true)) {
            if (error == ENOTSUP || error == EINVAL || error == ENOSYS) {
                pageFile_.reset();
                workers_.reset();  // unchanged direct receive on unsupported kernels
                return common::Status::ok();
            }
            return common::Status::systemError("tmpfs page preparation", error);
        }
    }
    if (pageFile_->bypass() || rangeGuardStopped()) {
        bypassed_ = true;
        workers_.reset();
        pageFile_.reset();
    } else if (!job_.valid() && readyEnd_ < end) {
        schedule(readyEnd_);
    }
    return common::Status::ok();
}

common::Status MappedFileWindow::close() {
#ifdef __linux__
    if (mapped_) {
        // The worker borrows this mapping. Even a failed/abandoned frame must
        // drain its job before unmap, lease replacement or descriptor release.
        if (extent_.valid()) (void)extent_.get();
        extentEnd_ = deferredAt_ = 0;
        (void)drainPageJob(false);
        readyEnd_ = submittedEnd_ = 0;
        if (diagnoseWindows_) {
            const auto saved = errno;
            observeWindow();
            window_ = {};
            errno = saved;
        }
        int result;
        {
            Phase phase(stats_.profile, stats_.profile.unmapWallSeconds, stats_.profile.unmapCpuSeconds);
            result = ::munmap(mapping_, stats_.activeMappedBytes);
        }
        if (result != 0)
            return common::Status::systemError("experimental download write munmap", errno);
        ++stats_.unmapCalls;
        mapped_ = false;
        mapping_ = nullptr;
        stats_.activeMappedBytes = 0;
    }
#endif
    return common::Status::ok();
}

common::Status MappedFileWindow::ensureMapped(std::uint64_t offset) {
#ifndef __linux__
    return common::Status::invalidArgument("experimental download write requires Linux");
#else
        if (!mapped_ || offset < base_ || offset - base_ >= stats_.activeMappedBytes) {
            const auto retired = close();
            if (!retired.isOk()) return retired;
            base_ = offset / kWindowBytes * kWindowBytes;
            const auto length = std::min(kWindowBytes, fileSize_ - base_);
            ++stats_.mapCalls;
            void* mapping;
            {
                Phase phase(stats_.profile, stats_.profile.mapWallSeconds, stats_.profile.mapCpuSeconds);
                mapping = pageFile_ && pageFile_->largeFolio() && !pageFile_->bypass()
                    ? detail::mapFolioWindow(fd_, static_cast<off_t>(base_), length) : MAP_FAILED;
                if (mapping == MAP_FAILED)
                    mapping = ::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED,
                                     fd_, static_cast<off_t>(base_));
            }
            if (mapping == MAP_FAILED) {
                ++stats_.mapFailures;
                return common::Status::systemError("experimental download write mmap", errno);
            }
            auto rejectMapping = [&](void* candidate, int error, const char* operation) {
                mapping_ = candidate;
                mapped_ = true;
                stats_.activeMappedBytes = length;
                ++stats_.mapFailures;
                const auto cleanup = close();
                if (!cleanup.isOk()) return cleanup;
                return common::Status::systemError(operation, error);
            };
            auto validateBackingExtent = [&](void* candidate) {
                struct stat backing{};
                if (::fstat(fd_, &backing) != 0)
                    return rejectMapping(candidate, errno, "experimental download write fstat");
                if (backing.st_size < 0 ||
                    static_cast<std::uint64_t>(backing.st_size) < base_ + length)
                    return rejectMapping(candidate, EIO,
                                         "experimental download write backing file truncated");
                return common::Status::ok();
            };
            const auto backingStatus = validateBackingExtent(mapping);
            if (!backingStatus.isOk()) return backingStatus;
            mapping_ = mapping;
            mapped_ = true;
            stats_.activeMappedBytes = length;
            stats_.peakMappedBytes = std::max(stats_.peakMappedBytes, length);
            constexpr std::uintptr_t alignment = 2ULL * 1024 * 1024;
            if (alignment_ == MappedWindowAlignment::HugePage2MiB &&
                reinterpret_cast<std::uintptr_t>(mapping_) % alignment != 0) {
                // Non-fixed hint only: close first, never reserve extra address space
                // or replace mappings owned by another thread. The kernel may refuse.
                auto* hint = reinterpret_cast<void*>(
                    reinterpret_cast<std::uintptr_t>(mapping_) & ~(alignment - 1));
                const auto retired = close();
                if (!retired.isOk()) return retired;
                ++stats_.mapCalls;
                {
                    Phase phase(stats_.profile, stats_.profile.mapWallSeconds, stats_.profile.mapCpuSeconds);
                    mapping = ::mmap(hint, length, PROT_READ | PROT_WRITE, MAP_SHARED,
                                     fd_, static_cast<off_t>(base_));
                }
                if (mapping == MAP_FAILED) {
                    ++stats_.mapFailures;
                    return common::Status::systemError("diagnostic aligned mmap", errno);
                }
                const auto alignedBackingStatus = validateBackingExtent(mapping);
                if (!alignedBackingStatus.isOk()) return alignedBackingStatus;
                mapping_ = mapping;
                mapped_ = true;
                stats_.activeMappedBytes = length;
                if (reinterpret_cast<std::uintptr_t>(mapping_) % alignment != 0) {
                    ++stats_.mapFailures;
                    const auto rejected = close();
                    if (!rejected.isOk()) return rejected;
                    return common::Status::systemError("diagnostic mmap alignment hint not honored", EADDRNOTAVAIL);
                }
            }
        }
    return common::Status::ok();
#endif
}

common::Result<std::span<std::uint8_t>> MappedFileWindow::writableSpan(
    std::uint64_t offset, std::size_t requested) {
    if (!requested || offset >= fileSize_ || requested > fileSize_ - offset)
        return common::Status::invalidArgument("experimental writable span exceeds file boundary");
    const auto status = ensureMapped(offset);
    if (!status.isOk()) return status;
    const auto count = std::min<std::uint64_t>(requested, stats_.activeMappedBytes - (offset - base_));
    if (pageFile_ || bypassed_) directOffset_ = offset;
    if (rangeEnd_ && (offset >= rangeEnd_ || count > rangeEnd_ - offset))
        return common::Status::invalidArgument("tmpfs span outside range");
    // One lane claims a new sample at most every 50 ms. Check only
    // at aligned boundaries, before deciding whether to submit more work.
    if (guardSocket_ >= 0 && pageFile_ && offset % kFolioBytes == 0) {
        pageFile_->checkNetwork(guardSocket_);
        if (pageFile_->bypass() && pageFile_->feedback().stop) {
            // Retire the outstanding extent under its lease before disabling
            // frame hints. It must still contribute to the coverage counters.
            if (extent_.valid() && offset == extentEnd_) transition(offset, count);
            populateFrame_ = false;
            bypassed_ = true;
            guardSocket_ = -1;
        }
    }
    // Under pressure submit later in this already prepared extent. Never
    // leave a deferred pointer across a remap or an abandoned frame.
    if (deferredAt_) {
        if (offset >= deferredAt_ || count != (256U << 10) || requested != count ||
            offset % (256U << 10) || !pageFile_ || pageFile_->bypass()) {
            const auto end = std::min(rangeEnd_, base_ + stats_.activeMappedBytes);
            if (offset == deferredAt_ && count == (256U << 10) && count == requested &&
                extentEnd_ > offset && extentEnd_ <= end && end - extentEnd_ >= kFolioBytes &&
                pageFile_ && !pageFile_->bypass() && !extent_.valid()) {
                auto* next = static_cast<std::uint8_t*>(mapping_) + (extentEnd_ - base_);
                extent_ = extentPool_->scheduleExtent(pageFile_, next, kFolioBytes, extentEnd_, false);
            }
            deferredAt_ = 0;
        }
    }
    // The experiment assumes canonical frames. Drain before a short,
    // misaligned or noncanonical DATA frame and resume per-frame hints.
    if ((ordinary_ || overlapFolio_) && (count != (256U << 10) || offset % (256U << 10))) {
        if (extent_.valid()) (void)extent_.get();
        ordinary_.reset();
        if (demand_) populateFrame_ = false;
        overlapFolio_ = false;
        bypassed_ = true;
        pageFile_.reset();
    }
    const bool transitionEnabled = (ordinary_ || overlapFolio_) && count == requested;
    if (transitionEnabled && populateFrame_ && offset + count > extentEnd_) {
        transition(offset, count);
    } else if (!transitionEnabled && pageFile_ && count == requested && offset + count > readyEnd_) {
        const auto prepared = prepare(offset, count);
        if (!prepared.isOk()) return prepared;
    }
    auto* begin = static_cast<std::uint8_t*>(mapping_) + (offset - base_);
    if (populateFrame_ && count == requested && (!transitionEnabled || offset >= extentEnd_) &&
        (bypassed_ || !pageFile_ || offset >= readyEnd_)) {
        // A failed hint must never imply a successful DATA read. The plain
        // scatter read below remains responsible for every payload byte.
        auto& pages = stats_.pages;
        ++pages.frameAttempts;
#if defined(__linux__) && defined(MADV_POPULATE_WRITE)
        // Bound concurrent first-touch operations without increasing the
        // 256 KiB frame size or holding a permit while reading the socket.
        if (frameGate_) {
            const auto start = Clock::now();
            frameGate_->acquire();
            pages.ordinaryWait += std::chrono::duration<double>(Clock::now() - start).count();
        }
        // Controlled ordinary batches are already timed by populateHere.
        // Time only the synchronous fallback when the experiment needs it.
        const double before = measureOrdinary_ ? threadCpu(stats_.profile) : -1.;
        const bool populated = ::madvise(begin, count, MADV_POPULATE_WRITE) == 0;
        if (before >= 0) {
            const double after = threadCpu(stats_.profile);
            if (after >= before && populated) pages.ordinaryCpu += after - before;
        }
        if (frameGate_) frameGate_->release();
        if (populated)
            pages.frameBytes += count;
        else
#endif
        {
            ++pages.frameFailures;
            populateFrame_ = false;
        }
    }
    return std::span<std::uint8_t>(begin, count);
}

common::Status MappedFileWindow::write(std::uint64_t offset, std::span<const std::uint8_t> bytes) {
    if (offset > fileSize_ || bytes.size() > fileSize_ - offset)
        return common::Status::invalidArgument("experimental download write exceeds file boundary");
#ifndef __linux__
    return common::Status::invalidArgument("experimental download write requires Linux");
#else
    ++stats_.writeCalls;
    while (!bytes.empty()) {
        const auto status = ensureMapped(offset);
        if (!status.isOk()) return status;
        const auto count = std::min<std::uint64_t>(bytes.size(), stats_.activeMappedBytes - (offset - base_));
        auto& profile = stats_.profile;
        // SIGBUS is fatal to the isolated opt-in CLI; no shared-process recovery.
        auto* destination = static_cast<std::uint8_t*>(mapping_) + (offset - base_);
        const bool first = diagnoseWindows_ && !window_.firstCopyObserved;
        if (first) window_.start = profile;
        if (profile.enabled) profiledCopy(profile, destination, bytes.data(), count);
        else std::memcpy(destination, bytes.data(), count);
        if (first) {
            window_.firstCopyObserved = true;
            window_.firstMinorFaults = profile.copyMinorFaults - window_.start.copyMinorFaults;
        }
        stats_.writtenBytes += count;
        offset += count;
        bytes = bytes.subspan(count);
    }
    return common::Status::ok();
#endif
}
}  // namespace cpnetflux::storage
