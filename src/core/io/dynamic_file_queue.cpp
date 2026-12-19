#include "cpnetflux/core/io/dynamic_file_queue.h"
#include "cpnetflux/core/io/tapered_ranges.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include "cpnetflux/core/scheduler/work_item.h"
#include "cpnetflux/core/scheduler/work_item_planner.h"
#include "cpnetflux/core/scheduler/scheduler.h"
#include <unordered_set>
#include <string>
#include "cpnetflux/core/tree/tree_scan.h"

namespace cpnetflux::core::io {
bool samePersistentIdentity(const PersistentFileIdentity& a, const PersistentFileIdentity& b) noexcept {
    return a.fileId == b.fileId && a.generation == b.generation && a.totalSize == b.totalSize &&
        a.relativePath == b.relativePath && a.transferId == b.transferId &&
        a.chunkSize == b.chunkSize && a.mtimeUnixSeconds == b.mtimeUnixSeconds &&
        a.checksumAlgorithm == b.checksumAlgorithm &&
        a.rangeId == b.rangeId &&
        a.rangeOffset == b.rangeOffset && a.rangeLength == b.rangeLength &&
        a.rangeCount == b.rangeCount && a.attempt == b.attempt;
}
bool samePersistentRangeIdentity(const PersistentFileIdentity& a, const PersistentFileIdentity& b) noexcept {
    return samePersistentIdentity(a, b);
}
static bool samePersistentLeaseIdentity(const PersistentFileIdentity& a, const PersistentFileIdentity& b) noexcept {
    return samePersistentIdentity(a,b) && a.checksum.algorithm == b.checksum.algorithm &&
        a.checksum.value == b.checksum.value;
}
static std::string activeKey(const PersistentFileIdentity& file) {
    return std::to_string(file.fileId) + ":" + std::to_string(file.generation) + ":" +
        std::to_string(file.rangeId) + ":" + std::to_string(file.attempt) + ":" +
        std::to_string(file.transferId.size()) + ":" + file.transferId + ":" +
        std::to_string(file.relativePath.size()) + ":" + file.relativePath;
}

namespace {
std::uint64_t acquireLeaseId() {
    static std::atomic<std::uint64_t> next{1};
    auto id = next.load(std::memory_order_relaxed);
    while (id != UINT64_MAX) {
        if (next.compare_exchange_weak(id, id + 1, std::memory_order_relaxed)) return id;
    }
    return 0;
}
bool validWorkItem(const WorkItem& item) {
    const auto& file = item.file;
    if (item.kind == WorkKind::Directory && (file.totalSize || file.chunkSize != 1 ||
        file.rangeId || file.checksumAlgorithm != checksum::ChecksumAlgorithm::None || item.compressionCandidate)) return false;
    return !item.taskId.empty() && file.fileId && file.generation && file.chunkSize &&
        !file.transferId.empty() && tree::validateTreeRelativePath(file.relativePath).isOk() &&
        file.totalSize <= static_cast<std::uint64_t>(INT64_MAX) &&
        (file.checksumAlgorithm == checksum::ChecksumAlgorithm::None ||
         file.checksumAlgorithm == checksum::ChecksumAlgorithm::Crc32c) &&
        (file.rangeId ? file.rangeCount && file.rangeId <= file.rangeCount && file.rangeLength &&
            file.rangeOffset <= file.totalSize && file.rangeLength <= file.totalSize - file.rangeOffset :
            !file.rangeOffset && !file.rangeLength && !file.rangeCount);
}
std::vector<WorkItem> asWorkItems(std::vector<PersistentFileIdentity> files) {
    std::vector<WorkItem> work;
    work.reserve(files.size());
    for (auto& file : files) {
        auto task = file.transferId;
        work.push_back({std::move(file), std::move(task)});
    }
    return work;
}
bool deadlineFits(WorkClock::time_point now, std::chrono::milliseconds timeout) {
    return timeout.count() > 0 &&
        timeout <= std::chrono::duration_cast<std::chrono::milliseconds>(WorkClock::duration::max()) &&
        now <= WorkClock::time_point::max() - std::chrono::duration_cast<WorkClock::duration>(timeout);
}
common::Status mismatch() {
    return common::Status::invalidArgument("work lease identity/owner/epoch/state mismatch");
}
}
DynamicFileQueue::DynamicFileQueue(std::vector<PersistentFileIdentity> files,
    std::uint32_t channels, std::uint32_t window, std::size_t capacity, bool preserveReadyOrder,
    bool staticChannelAffinity, std::vector<std::string> workerLinkIds, bool rangeAffinity)
    : DynamicFileQueue(asWorkItems(std::move(files)), channels, window, capacity,
                       preserveReadyOrder, staticChannelAffinity, std::move(workerLinkIds),
                       rangeAffinity) {}

DynamicFileQueue::DynamicFileQueue(std::vector<WorkItem> files,
    std::uint32_t channels, std::uint32_t window, std::size_t capacity, bool preserveReadyOrder,
    bool staticChannelAffinity, std::vector<std::string> workerLinkIds, bool rangeAffinity)
    : files_(std::move(files)), window_(window), preserveReadyOrder_(preserveReadyOrder),
      workerLinkIds_(std::move(workerLinkIds)), rangeAffinity_(rangeAffinity),
      staticChannelAffinity_(staticChannelAffinity) {
    if (channels == 0 || channels > 64 || window == 0 || window > 16 ||
        capacity == 0 || capacity > 256) {
        status_ = common::Status::invalidArgument("invalid dynamic queue bounds");
        return;
    }
    if (!workerLinkIds_.empty() && workerLinkIds_.size() != channels) {
        status_ = common::Status::invalidArgument("worker link ID count must match channels");
        return;
    }
    if (workerLinkIds_.empty()) workerLinkIds_.assign(channels, "link0");
    for (const auto& linkId : workerLinkIds_) {
        if (linkId.empty()) {
            status_ = common::Status::invalidArgument("worker link IDs must be non-empty");
            return;
        }
    }
    ring_.resize(capacity);
    credits_.resize(channels);
    staticNextIndex_.resize(channels);
    for (std::uint32_t c = 0; c < channels; ++c)
        workers_.push_back({WorkerContext{c, workerLinkIds_[c]}});
    std::unordered_map<std::uint32_t, std::vector<PersistentFileIdentity>> groups;
    std::unordered_map<std::string, std::uint32_t> paths, transfers;
    std::unordered_map<std::uint32_t, std::string> taskIds;
    for (const auto& item : files_) {
        const auto& file = item.file;
        if (!validWorkItem(item) ||
            (paths.contains(file.relativePath) && paths[file.relativePath] != file.fileId) ||
            (transfers.contains(file.transferId) && transfers[file.transferId] != file.fileId) ||
            (taskIds.contains(file.fileId) && taskIds[file.fileId] != item.taskId)) {
            status_ = common::Status::invalidArgument("invalid or aliased dynamic work identity");
            return;
        }
        paths[file.relativePath] = transfers[file.transferId] = file.fileId;
        taskIds[file.fileId] = item.taskId;
        groups[file.fileId].push_back(file);
    }
    for (auto& [fileId, ranges] : groups) {
        auto base = ranges.front();
        base.rangeId = base.rangeOffset = base.rangeLength = base.rangeCount = base.attempt = 0;
        if (ranges.front().rangeId == 0) {
            if (ranges.size() != 1) {
                status_ = common::Status::invalidArgument("duplicate whole-file identity"); return;
            }
            continue;
        }
        std::sort(ranges.begin(), ranges.end(), [](const auto& a, const auto& b) {
            return a.rangeOffset < b.rangeOffset;
        });
        std::unordered_set<std::uint64_t> ids;
        std::uint64_t nextOffset = 0;
        for (const auto& file : ranges) {
            auto candidate = file;
            candidate.rangeId = candidate.rangeOffset = candidate.rangeLength =
                candidate.rangeCount = candidate.attempt = 0;
            if (!samePersistentLeaseIdentity(base, candidate) || !file.rangeId ||
                file.rangeCount != ranges.size() || file.rangeId > file.rangeCount ||
                !ids.insert(file.rangeId).second || !file.rangeLength ||
                file.rangeOffset != nextOffset || file.rangeOffset > file.totalSize ||
                file.rangeLength > file.totalSize - file.rangeOffset) {
                status_ = common::Status::invalidArgument("ranges do not partition one stable file"); return;
            }
            nextOffset += file.rangeLength;
        }
        if (nextOffset != base.totalSize) {
            status_ = common::Status::invalidArgument("incomplete range partition"); return;
        }
    }
    if (staticChannelAffinity_) {
        std::stable_sort(files_.begin(), files_.end(), [](const auto& a, const auto& b) {
            return a.file.fileId != b.file.fileId
                ? a.file.fileId < b.file.fileId
                : a.file.rangeId < b.file.rangeId;
        });
        high_ = files_.size();
    } else {
        if (!preserveReadyOrder_) {
            std::stable_sort(files_.begin(), files_.end(), [](const auto& a, const auto& b) {
                return a.file.totalSize != b.file.totalSize
                    ? a.file.totalSize > b.file.totalSize : a.file.fileId < b.file.fileId;
            });
        }
        fill();
    }
}
common::Status DynamicFileQueue::enableServiceAwareTail(bool forecast, bool delivery, bool traceDecisions) {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (leasesIssued_ || scheduler_ || staticChannelAffinity_ || rangeAffinity_ ||
        workers_.size() < 4 || workers_.size() > 8 || size_ != 4 * workers_.size() || files_.size() != size_ || !service_.empty())
        return mismatch();
    // The constructor already checked partition identity and coverage.
    for (std::size_t i = 0; i < size_; ++i) {
        const auto& f = ring_[i]->item.file;
        if (f.attempt || f.rangeCount != size_ || f.rangeId != i + 1 ||
            taperedRangeCount(f.totalSize, workers_.size()) != size_ ||
            f.rangeOffset != taperedBoundary(f.totalSize, i, workers_.size()) ||
            f.rangeLength != taperedBoundary(f.totalSize, i+1, workers_.size()) - f.rangeOffset)
            return mismatch();
    }
    service_.resize(workers_.size());
    tailStats_.enabled = true;
    forecast_ = forecast;
    delivery_ = delivery;
    traceDecisions_ = traceDecisions;
    return common::Status::ok();
}

bool DynamicFileQueue::observeDelivery(const WorkLease& lease, double rate) {
    std::lock_guard lock(mutex_);
    if ((!delivery_ && !traceDecisions_) || !(rate>0 && rate<=std::numeric_limits<double>::max()) || workEverRequeued_) return false;
    auto found=find(lease);
    if (!found.isOk()) return false;
    const auto& current=found.value()->lease;
    if (current.state!=WorkLeaseState::InFlight || current.file.rangeId > workers_.size() ||
        current.file.attempt || current.deadline<=WorkClock::now()) return false;
    auto& signal=service_[current.owner.workerId];
    if (signal.lease!=current.leaseId || signal.delivery!=0) return false;
    signal.delivery=rate;
    return true;
}

bool DynamicFileQueue::slowForTail(std::size_t worker) const {
    const auto cost = service_[worker].secondsPerByte;
    if (cost <= 0) return false;
    if (delivery_) {
        const auto& me=service_[worker];
        if (me.swapped || me.delivery<=0) return false;
        // Require independent corroboration, never use ACK timing alone.
        if (std::count_if(service_.begin(),service_.end(),[&](const auto& other) {
            return other.delivery>1.15*me.delivery;
        })<3) return false;
    }
    // Require three distinct, substantially faster observations. With at
    // most eight slots this is a bounded scan only at lease boundaries.
    if (forecast_) {
        if (service_[worker].swapped) return false;
        // Estimate the time to drain only the unissued queue. Assume an
        // unknown worker has this lane's speed. No change to active leases.
        double rate = 0;
        for (const auto& s : service_)
            rate += 1.0 / (s.secondsPerByte > 0 ? s.secondsPerByte : cost);
        const auto length = ring_[head_]->item.file.rangeLength;
        std::uint64_t waiting = 0;
        std::size_t shorter = 0;
        for (std::size_t i=0; i<size_; ++i) {
            const auto& ready = ring_[(head_+i)%ring_.size()];
            if (!ready) return false;
            waiting += ready->item.file.rangeLength;
            shorter += ready->item.file.rangeLength < length;
        }
        if (shorter <= workers_.size() || cost * length <= waiting / rate) return false;
    }
    return std::count_if(service_.begin(), service_.end(), [cost](const ServiceSample& s) {
        return s.secondsPerByte > 0 && cost > 1.15 * s.secondsPerByte;
    }) >= 3;
}

common::Status DynamicFileQueue::attachScheduler(scheduler::GlobalScheduler* scheduler) {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!scheduler || scheduler_ || leasesIssued_ || scheduler->config().maxConnections > workers_.size())
        return mismatch();
    if (rangeAffinity_) {
        for (const auto& worker : workers_) {
            if (scheduler->linkSet().profile(worker.context.linkId) == nullptr) {
                return common::Status::invalidArgument(
                    "scheduler LinkSet does not expose queue worker lane: " + worker.context.linkId);
            }
        }
    }
    scheduler_ = scheduler;
    workerLimit_ = scheduler->config().initialConnections;
    readyBytes_ = 0;
    for (std::size_t index = next_; index < files_.size(); ++index) {
        const auto& item = files_[index];
        const auto bytes = item.file.rangeId ? item.file.rangeLength : item.file.totalSize;
        if (readyBytes_ > UINT64_MAX - bytes) return mismatch();
        readyBytes_ += bytes;
    }
    // fill() moves admitted metadata, so count admitted entries as well.
    for (const auto& ready : ring_) if (ready) {
        const auto& file = ready->item.file;
        readyBytes_ += file.rangeId ? file.rangeLength : file.totalSize;
    }
    if (!rangeAffinity_ && scheduler->linkSet().size() == 1) {
        for (auto& worker : workers_) worker.context.linkId = scheduler->config().linkId;
    }
    return scheduler_->linkManager().setReadyBytes(scheduler_->config().linkId, readyBytes_);
}
std::string DynamicFileQueue::schedulerLinkId(const WorkerContext& owner) const {
    if (scheduler_ != nullptr && scheduler_->linkManager().link(owner.linkId) != nullptr) {
        return owner.linkId;
    }
    return scheduler_ == nullptr ? owner.linkId : scheduler_->config().linkId;
}
common::Status DynamicFileQueue::reserveLinkSetLease(Active& active) {
    if (scheduler_ == nullptr || active.linkSetReserved) {
        return active.linkSetReserved
            ? common::Status::invalidArgument("LinkSet lease is already reserved")
            : common::Status::ok();
    }
    const auto& lease = active.lease;
    const auto bytes = lease.file.rangeId ? lease.file.rangeLength : lease.file.totalSize;
    if (bytes == 0) {
        return common::Status::ok();
    }
    auto observed = scheduler_->linkSet().reserve(
        schedulerLinkId(lease.owner), std::to_string(lease.leaseId), bytes);
    if (observed.isOk()) {
        active.linkSetReserved = true;
    }
    return observed;
}
common::Status DynamicFileQueue::releaseLinkSetLease(Active& active) {
    if (scheduler_ == nullptr || !active.linkSetReserved) {
        return common::Status::ok();
    }
    const auto& lease = active.lease;
    const auto bytes = lease.file.rangeId ? lease.file.rangeLength : lease.file.totalSize;
    auto observed = scheduler_->linkSet().release(
        schedulerLinkId(lease.owner), std::to_string(lease.leaseId), bytes);
    if (observed.isOk()) {
        active.linkSetReserved = false;
    }
    return observed;
}
common::Status DynamicFileQueue::setConnectionEpoch(ConnectionEpoch epoch) {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!epoch.value || leasesIssued_ || claimsStopped_) return mismatch();
    for (auto& worker : workers_) worker.context.epoch = epoch;
    return common::Status::ok();
}

common::Status DynamicFileQueue::stopClaims() {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    claimsStopped_ = true;
    changed_.notify_all();
    return common::Status::ok();
}
common::Status DynamicFileQueue::schedulerEvent(const WorkLease& lease, const char* event) {
    if (!scheduler_) return common::Status::ok();
    const auto& file = lease.file;
    scheduler::SchedulerEventRecord record;
    record.event = event; record.taskId = scheduler_->taskId(); record.fileId = file.transferId;
    record.linkId = lease.owner.linkId; record.offset = file.rangeId ? file.rangeOffset : 0;
    record.length = file.rangeId ? file.rangeLength : file.totalSize;
    record.readyBytes = readyBytes_; record.targetConnections = workerLimit_;
    record.reason = std::string(event) == "workitem_reconciled"
        ? "manifest_confirmed_commit" : "shared_v3_executor";
    record.result = std::string(event) == "executor_failed" ? "fail" : "ok";
    record.leaseId = lease.leaseId; record.workerId = lease.owner.workerId;
    record.connectionEpoch = lease.owner.epoch.value; record.generation = file.generation;
    record.attempt = file.attempt;
    if (std::string(event) == "workitem_retry") return scheduler_->recordRetry(record);
    if (std::string(event) == "executor_failed") return scheduler_->recordFailed(record);
    if (std::string(event) == "executor_complete") return scheduler_->recordExecutorComplete(record);
    if (std::string(event) == "workitem_reconciled") return scheduler_->recordLinkEvent(record);
    return scheduler_->recordDispatch(record);
}
common::Status DynamicFileQueue::schedulerFeedback() {
    if (!scheduler_) return common::Status::ok();
    auto& manager = scheduler_->linkManager();
    const auto& id = scheduler_->config().linkId;
    auto updated = manager.setReadyBytes(id, readyBytes_); if (!updated.isOk()) return updated;
    auto* link = manager.link(id); if (!link) return mismatch();
    const auto decision = scheduler_->feedbackController().evaluate(*link, 0, 0, 0);
    workerLimit_ = decision.targetConnections;
    updated = manager.setTargetConnections(id, workerLimit_); if (!updated.isOk()) return updated;
    updated = manager.recordWatermarkHit(id, decision.queueLow, decision.queueHigh);
    if (!updated.isOk()) return updated;
    updated = manager.recordRamp(id, decision.rampUp, decision.rampDown);
    if (!updated.isOk()) return updated;
    changed_.notify_all();
    return common::Status::ok();
}
DynamicFileQueue::ReadyObservation DynamicFileQueue::observeReadyIgnoringCredit(const WorkerContext& owner) const {
    std::lock_guard lock(mutex_);
    if (!status_.isOk() || claimsStopped_ || workEverRequeued_ || scheduler_ ||
        staticChannelAffinity_ || rangeAffinity_ || !matchesWorker(owner) ||
        workers_[owner.workerId].state != WorkerState::Accepting) return {};
    return {true, size_ + files_.size() - next_};
}
void DynamicFileQueue::fill() {
    while (size_ < ring_.size() && next_ < files_.size()) {
        ring_[tail_] = Ready{std::move(files_[next_++]), WorkClock::now()};
        tail_ = (tail_ + 1) % ring_.size();
        ++size_;
        high_ = std::max(high_, size_);
    }
}
bool DynamicFileQueue::matchesWorker(const WorkerContext& worker) const {
    return worker.workerId < workers_.size() && workers_[worker.workerId].context == worker;
}
std::optional<std::size_t> DynamicFileQueue::preferredWorker(const WorkItem& item) const {
    if (!rangeAffinity_ || workers_.empty()) return std::nullopt;
    if (scheduler_ != nullptr) {
        scheduler::WorkItem projection;
        projection.taskId = item.taskId;
        projection.fileId = item.file.transferId;
        projection.relativePath = item.file.relativePath;
        projection.offset = item.file.rangeId ? item.file.rangeOffset : 0;
        projection.length = item.file.rangeId ? item.file.rangeLength : item.file.totalSize;
        auto chosen = scheduler_->linkSet().choose(projection);
        if (chosen.isOk()) {
            for (std::size_t index = 0; index < workers_.size(); ++index) {
                if (workers_[index].context.linkId == chosen.value()) return index;
            }
        }
    }
    const auto key = item.file.rangeId != 0 ? item.file.rangeId - 1 : item.file.fileId - 1;
    return static_cast<std::size_t>(key % workers_.size());
}
common::Result<const DynamicFileQueue::Active*> DynamicFileQueue::find(const WorkLease& lease) const {
    if (!status_.isOk()) return status_;
    const auto found = active_.find(activeKey(lease.file));
    if (!matchesWorker(lease.owner) || found == active_.end() || found->second.lease.leaseId != lease.leaseId ||
        found->second.lease.owner != lease.owner || found->second.lease.taskId != lease.taskId ||
        found->second.lease.kind != lease.kind ||
        !samePersistentLeaseIdentity(found->second.lease.file, lease.file)) return mismatch();
    return &found->second;
}
common::Result<DynamicFileQueue::Active*> DynamicFileQueue::find(const WorkLease& lease) {
    auto found = static_cast<const DynamicFileQueue*>(this)->find(lease);
    if (!found.isOk()) return found.status();
    return const_cast<Active*>(found.value());
}
common::Result<WorkerContext> DynamicFileQueue::worker(std::uint32_t channel) const {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (channel >= workers_.size()) return mismatch();
    return workers_[channel].context;
}
common::Result<std::optional<WorkLease>> DynamicFileQueue::claim(const WorkerContext& owner,
    WorkClock::time_point now, std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!matchesWorker(owner) || workers_[owner.workerId].state != WorkerState::Accepting ||
        !deadlineFits(now, timeout)) return mismatch();
    if (claimsStopped_) return std::optional<WorkLease>{};
    if (scheduler_ && owner.workerId >= workerLimit_ && (size_ || !retry_.empty())) {
        const auto admissionDeadline = WorkClock::now() + timeout;
        if (changed_.wait_until(lock, admissionDeadline, [&] { return !status_.isOk() || !matchesWorker(owner) ||
            workers_[owner.workerId].state != WorkerState::Accepting ||
            owner.workerId < workerLimit_ || (!size_ && retry_.empty()); }) == false)
            return common::Status::runtimeError("scheduler worker admission timed out");
        if (!status_.isOk()) return status_;
        if (!matchesWorker(owner) || workers_[owner.workerId].state != WorkerState::Accepting) return mismatch();
        now = WorkClock::now();
    }
    if (credits_[owner.workerId] >= window_) return common::Status::runtimeError("dynamic channel credit exhausted");
    if (!staticChannelAffinity_ && !size_ && retry_.empty())
        return std::optional<WorkLease>{};

    if (rangeAffinity_ && !staticChannelAffinity_) {
        const auto availableToOwner = [&](const Ready& candidate) {
            const auto preferred = preferredWorker(candidate.item);
            return preferred && (*preferred == owner.workerId ||
                workers_[*preferred].state != WorkerState::Accepting);
        };
        const auto hasAdmittedWork = [&] {
            if (std::any_of(retry_.begin(), retry_.end(), availableToOwner)) return true;
            for (std::size_t offset = 0; offset < size_; ++offset) {
                const auto& entry = ring_[(head_ + offset) % ring_.size()];
                if (entry && availableToOwner(*entry)) return true;
            }
            return false;
        };
        const auto admissionDeadline = WorkClock::now() + timeout;
        // A bounded ring can temporarily contain only sibling-owned work.
        // Do not turn that temporary absence into lane EOF while input remains.
        while (next_ < files_.size() && !hasAdmittedWork()) {
            if (changed_.wait_until(lock, admissionDeadline) == std::cv_status::timeout &&
                next_ < files_.size() && !hasAdmittedWork())
                return common::Status::runtimeError("lane work admission timed out");
            if (!status_.isOk()) return status_;
            if (!matchesWorker(owner) ||
                workers_[owner.workerId].state != WorkerState::Accepting) return mismatch();
            if (claimsStopped_) return std::optional<WorkLease>{};
        }
        if (credits_[owner.workerId] >= window_)
            return common::Status::runtimeError("dynamic channel credit exhausted");
    }

    Ready ready;
    if (staticChannelAffinity_) {
        const auto affinity = [&](const WorkItem& item) {
            const auto preferred = preferredWorker(item);
            return preferred ? *preferred : static_cast<std::size_t>((item.file.fileId - 1) % workers_.size());
        };
        auto retry = std::find_if(retry_.begin(), retry_.end(), [&](const Ready& candidate) {
            return affinity(candidate.item) == owner.workerId;
        });
        if (retry != retry_.end()) {
            ready = std::move(*retry);
            retry_.erase(retry);
        } else {
            auto& cursor = staticNextIndex_[owner.workerId];
            std::size_t selected = cursor;
            while (selected < files_.size() &&
                   affinity(files_[selected]) != owner.workerId) {
                ++selected;
            }
            if (selected == files_.size()) return std::optional<WorkLease>{};
            ready = Ready{std::move(files_[selected]), now};
            cursor = selected + 1;
        }
    } else {
        if (retry_.empty() && !size_) return std::optional<WorkLease>{};
        const auto leaseId = acquireLeaseId();
        if (!leaseId) return common::Status::runtimeError("work lease ID exhausted");
        auto retry = retry_.end();
        if (rangeAffinity_) {
            retry = std::find_if(retry_.begin(), retry_.end(), [&](const Ready& candidate) {
                const auto preferred = preferredWorker(candidate.item);
                return preferred && *preferred == owner.workerId;
            });
            if (retry == retry_.end()) {
                retry = std::find_if(retry_.begin(), retry_.end(), [&](const Ready& candidate) {
                    const auto preferred = preferredWorker(candidate.item);
                    return preferred && workers_[*preferred].state != WorkerState::Accepting;
                });
            }
        } else {
            retry = retry_.begin();
        }
        if (retry != retry_.end()) {
            ready = std::move(*retry);
            retry_.erase(retry);
        } else {
            std::size_t selected = head_;
            if (rangeAffinity_) {
                bool found = false;
                bool fallback = false;
                for (std::size_t offset = 0; offset < size_; ++offset) {
                    const auto candidate = (head_ + offset) % ring_.size();
                    if (!ring_[candidate]) return common::Status::runtimeError("dynamic ready ring is inconsistent");
                    const auto preferred = preferredWorker(ring_[candidate].value().item);
                    if (preferred && *preferred == owner.workerId) {
                        selected = candidate;
                        found = true;
                        break;
                    }
                    if (preferred && workers_[*preferred].state != WorkerState::Accepting) {
                        selected = candidate;
                        fallback = true;
                    }
                }
                if (!found && !fallback) return std::optional<WorkLease>{};
            }
            if (!service_.empty() && !scheduler_ && !workEverRequeued_ &&
                ring_[head_] && ring_[head_]->item.file.rangeId > workers_.size() &&
                ring_[head_]->item.file.rangeId <= 2 * workers_.size() &&
                slowForTail(owner.workerId)) {
                // Take the first shorter ready range, never the final range
                // early. Unissued medium work stays ahead of the small tail.
                const auto length = ring_[head_]->item.file.rangeLength;
                for (std::size_t i = 1; i + 1 < size_; ++i) {
                    const auto slot = (head_ + i) % ring_.size();
                    // At decimal object sizes adjacent medium ranges can differ
                    // by one alignment unit. Delivery only takes a true tail.
                    if (delivery_ && ring_[slot] && ring_[slot]->item.file.rangeId <= 2 * workers_.size()) continue;
                    if (ring_[slot] && ring_[slot]->item.file.rangeLength < length) {
                        if (std::getenv("CPNETFLUX_EXPERIMENTAL_SERVICE_TRACE"))
                            std::fprintf(stderr, "CPNETFLUX_TAIL lane=%u head=%llu selected=%llu\n",
                                owner.workerId, static_cast<unsigned long long>(ring_[head_]->item.file.rangeId),
                                static_cast<unsigned long long>(ring_[slot]->item.file.rangeId));
                        selected = slot;
                        ++tailStats_.changes;
                        tailStats_.bytes += ring_[slot]->item.file.rangeLength;
                        if (forecast_ || delivery_) service_[owner.workerId].swapped = true;
                        break;
                    }
                }
            }
            if (!ring_[selected]) return common::Status::runtimeError("dynamic ready ring is inconsistent");
            if (traceDecisions_ && !service_.empty() && !workEverRequeued_ &&
                ring_[head_] && ring_[head_]->item.file.rangeId > workers_.size() &&
                ring_[head_]->item.file.rangeId <= 2 * workers_.size()) {
                // Snapshot before removing any work. A receiver-side replay
                // cannot know which results were visible to this sender.
                const auto& me = service_[owner.workerId];
                unsigned complete = 0, faster = 0, ack = 0, ackFaster = 0;
                for (const auto& s : service_) {
                    complete += s.secondsPerByte > 0;
                    faster += s.secondsPerByte > 0 && me.secondsPerByte > 1.15*s.secondsPerByte;
                    ack += s.delivery > 0;
                    ackFaster += me.delivery > 0 && s.delivery > 1.15*me.delivery;
                }
                std::fprintf(stderr, "CPNETFLUX_DECISION %u %llu %llu %u %u %u %u %.0f %.0f %u\n",
                    owner.workerId, static_cast<unsigned long long>(ring_[head_]->item.file.rangeId),
                    static_cast<unsigned long long>(ring_[selected]->item.file.rangeId),
                    complete, faster, ack, ackFaster, me.secondsPerByte > 0 ? 1./me.secondsPerByte : 0.,
                    me.delivery, static_cast<unsigned>(size_));
            }
            if (selected != head_) std::swap(ring_[selected], ring_[head_]);
            ready = std::move(*ring_[head_]);
            ring_[head_].reset();
            head_ = (head_ + 1) % ring_.size();
            --size_;
        }
        WorkLease lease;
        static_cast<WorkItem&>(lease) = std::move(ready.item);
        lease.leaseId = leaseId;
        lease.owner = owner;
        lease.deadline = now + timeout;
        lease.queueWaitSeconds = std::max(
            0.0, std::chrono::duration<double>(WorkClock::now() - ready.admitted).count());
        const auto inserted =
            active_.emplace(activeKey(lease.file), Active{lease, timeout, false, false}).second;
        if (!inserted) return common::Status::runtimeError("duplicate active work item");
        ++credits_[owner.workerId];
        leasesIssued_ = true;
        fill();
        if (scheduler_) {
            const auto bytes = lease.file.rangeId ? lease.file.rangeLength : lease.file.totalSize;
            readyBytes_ -= bytes;
            auto active = active_.find(activeKey(lease.file));
            if (active == active_.end()) return mismatch();
            auto observed = reserveLinkSetLease(active->second);
            if (observed.isOk()) {
                observed = scheduler_->linkManager().addInflightBytes(
                    schedulerLinkId(lease.owner), bytes);
                if (observed.isOk()) active->second.schedulerInflight = true;
            }
            if (observed.isOk()) observed = schedulerEvent(lease, "workitem_dispatch");
            if (observed.isOk()) observed = schedulerFeedback();
            if (!observed.isOk()) {
                status_ = observed;
                changed_.notify_all();
                return observed;
            }
        }
        changed_.notify_all();
        return std::optional<WorkLease>{std::move(lease)};
    }
    const auto leaseId = acquireLeaseId();
    if (!leaseId) return common::Status::runtimeError("work lease ID exhausted");
    WorkLease lease;
    static_cast<WorkItem&>(lease) = std::move(ready.item);
    lease.leaseId = leaseId;
    lease.owner = owner;
    lease.deadline = now + timeout;
    // Admission uses wall-monotonic time even when a test supplies a logical deadline clock.
    lease.queueWaitSeconds = std::max(0.0, std::chrono::duration<double>(WorkClock::now() - ready.admitted).count());
    const auto inserted = active_.emplace(activeKey(lease.file), Active{lease, timeout, false, false}).second;
    if (!inserted) return common::Status::runtimeError("duplicate active work item");
    ++credits_[owner.workerId];
    leasesIssued_ = true;
    if (scheduler_) {
        const auto bytes = lease.file.rangeId ? lease.file.rangeLength : lease.file.totalSize;
        readyBytes_ -= bytes;
        auto active = active_.find(activeKey(lease.file));
        if (active == active_.end()) return mismatch();
        auto observed = reserveLinkSetLease(active->second);
        if (observed.isOk()) {
            observed = scheduler_->linkManager().addInflightBytes(
                schedulerLinkId(lease.owner), bytes);
            if (observed.isOk()) active->second.schedulerInflight = true;
        }
        if (observed.isOk()) observed = schedulerEvent(lease, "workitem_dispatch");
        if (observed.isOk()) observed = schedulerFeedback();
        if (!observed.isOk()) { status_ = observed; changed_.notify_all(); return observed; }
    }
    changed_.notify_all();
    return std::optional<WorkLease>{std::move(lease)};
}
common::Result<WorkLease> DynamicFileQueue::claimIncoming(const WorkerContext& owner,
    WorkItem item, WorkClock::time_point now, std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!validWorkItem(item) || !matchesWorker(owner) ||
        workers_[owner.workerId].state != WorkerState::Accepting ||
        claimsStopped_ || !deadlineFits(now, timeout) ||
        (staticChannelAffinity_ &&
         (item.file.fileId - 1) % workers_.size() != owner.workerId)) return mismatch();
    if (scheduler_ && owner.workerId >= workerLimit_) {
        const auto admissionDeadline = WorkClock::now() + timeout;
        if (changed_.wait_until(lock, admissionDeadline, [&] {
            return !status_.isOk() || !matchesWorker(owner) ||
                workers_[owner.workerId].state != WorkerState::Accepting ||
                owner.workerId < workerLimit_;
        }) == false)
            return common::Status::runtimeError("scheduler worker admission timed out");
        if (!status_.isOk()) return status_;
        if (!matchesWorker(owner) || workers_[owner.workerId].state != WorkerState::Accepting)
            return mismatch();
        now = WorkClock::now();
    }
    if (credits_[owner.workerId] >= window_) {
        return common::Status::runtimeError("dynamic channel credit exhausted");
    }
    const auto leaseId = acquireLeaseId();
    if (!leaseId) return common::Status::runtimeError("work lease ID exhausted");
    WorkLease lease;
    static_cast<WorkItem&>(lease) = std::move(item);
    lease.leaseId = leaseId;
    lease.owner = owner;
    lease.deadline = now + timeout;
    if (!active_.emplace(activeKey(lease.file), Active{lease, timeout, false, false}).second)
        return common::Status::runtimeError("duplicate active work item");
    ++credits_[owner.workerId];
    leasesIssued_ = true;
    if (scheduler_) {
        const auto bytes = lease.file.rangeId ? lease.file.rangeLength : lease.file.totalSize;
        auto active = active_.find(activeKey(lease.file));
        if (active == active_.end()) return mismatch();
        auto observed = reserveLinkSetLease(active->second);
        if (observed.isOk()) {
            observed = scheduler_->linkManager().addInflightBytes(
                schedulerLinkId(lease.owner), bytes);
            if (observed.isOk()) active->second.schedulerInflight = true;
        }
        if (observed.isOk()) observed = schedulerEvent(lease, "workitem_dispatch");
        if (observed.isOk()) observed = schedulerFeedback();
        if (!observed.isOk()) {
            status_ = observed;
            changed_.notify_all();
            return observed;
        }
    }
    changed_.notify_all();
    return lease;
}

common::Result<std::optional<DynamicFileLease>> DynamicFileQueue::claim(std::uint32_t channel) {
    auto owner = worker(channel);
    if (!owner.isOk()) return owner.status();
    if (owner.value().epoch.value != 1) return mismatch();
    return claim(owner.value());
}
common::Result<WorkLease> DynamicFileQueue::legacyLease(std::uint32_t channel,
    const PersistentFileIdentity& file) const {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    const auto found = active_.find(activeKey(file));
    if (found == active_.end() || found->second.lease.owner.workerId != channel ||
        found->second.lease.owner.epoch.value != 1 || !samePersistentLeaseIdentity(found->second.lease.file, file)) return mismatch();
    return found->second.lease;
}
common::Status DynamicFileQueue::markInFlight(std::uint32_t channel, const PersistentFileIdentity& file) {
    auto lease = legacyLease(channel, file); return lease.isOk() ? begin(lease.value()) : lease.status();
}
common::Status DynamicFileQueue::markCommitPending(std::uint32_t channel, const PersistentFileIdentity& file) {
    auto lease = legacyLease(channel, file); return lease.isOk() ? awaitResult(lease.value()) : lease.status();
}
common::Status DynamicFileQueue::complete(std::uint32_t channel, const PersistentFileIdentity& file) {
    auto lease = legacyLease(channel, file); return lease.isOk() ? commit(lease.value()) : lease.status();
}

common::Status DynamicFileQueue::begin(const WorkLease& lease, WorkClock::time_point now) {
    std::lock_guard lock(mutex_);
    auto found = find(lease); if (!found.isOk()) return found.status();
    auto& current = found.value()->lease;
    if (current.state != WorkLeaseState::Claimed || now >= current.deadline) return mismatch();
    current.state = WorkLeaseState::InFlight;
    if (!service_.empty()) {
        auto& s = service_[current.owner.workerId];
        s.started = now;
        s.lease = current.leaseId;
    }
    return common::Status::ok();
}
common::Status DynamicFileQueue::startIo(const WorkLease& lease, std::uint64_t bytes,
    WorkClock::time_point now) {
    std::lock_guard lock(mutex_);
    auto found = find(lease); if (!found.isOk()) return found.status();
    auto& current = found.value()->lease;
    if (current.state != WorkLeaseState::InFlight || now >= current.deadline || !bytes ||
        current.inflightBytes > UINT64_MAX - bytes || current.inflightFrames == UINT64_MAX) return mismatch();
    ++current.inflightFrames; current.inflightBytes += bytes;
    return common::Status::ok();
}
common::Status DynamicFileQueue::finishIo(const WorkLease& lease, std::uint64_t bytes,
    WorkClock::time_point now) {
    std::lock_guard lock(mutex_);
    auto found = find(lease); if (!found.isOk()) return found.status();
    auto& current = found.value()->lease;
    if ((current.state != WorkLeaseState::InFlight && current.state != WorkLeaseState::Reclaimable) ||
        !current.inflightFrames || !bytes || bytes > current.inflightBytes ||
        ((current.inflightFrames == 1) != (bytes == current.inflightBytes))) return mismatch();
    // Completing already-issued IO after expiry can drain counters but cannot revive its deadline.
    if (current.state == WorkLeaseState::InFlight && now < current.deadline) {
        if (!deadlineFits(now, found.value()->timeout)) return mismatch();
        current.deadline = now + found.value()->timeout;
    }
    --current.inflightFrames; current.inflightBytes -= bytes;
    return common::Status::ok();
}
common::Status DynamicFileQueue::awaitResult(const WorkLease& lease, WorkClock::time_point now,
    std::optional<WorkClock::time_point> resultDeadline) {
    std::lock_guard lock(mutex_);
    auto found = find(lease); if (!found.isOk()) return found.status();
    auto& current = found.value()->lease;
    if (current.state != WorkLeaseState::InFlight || now >= current.deadline ||
        current.inflightFrames || current.inflightBytes) return mismatch();
    if (resultDeadline && (*resultDeadline <= now || *resultDeadline == WorkClock::time_point::max()))
        return mismatch();
    if (resultDeadline) current.deadline = *resultDeadline;
    current.state = WorkLeaseState::CommitPending;
    return common::Status::ok();
}
common::Status DynamicFileQueue::commit(const WorkLease& lease, WorkClock::time_point now) {
    std::lock_guard lock(mutex_);
    auto found = find(lease); if (!found.isOk()) return found.status();
    auto& current = found.value()->lease;
    if (current.state != WorkLeaseState::CommitPending || now >= current.deadline ||
        current.inflightFrames || current.inflightBytes) return mismatch();
    if (scheduler_ && found.value()->schedulerInflight) {
        const auto bytes = current.file.rangeId ? current.file.rangeLength : current.file.totalSize;
        auto observed = scheduler_->linkManager().releaseInflightBytes(
            schedulerLinkId(current.owner), bytes);
        if (observed.isOk()) found.value()->schedulerInflight = false;
        if (observed.isOk()) observed = releaseLinkSetLease(*found.value());
        if (observed.isOk()) observed = schedulerEvent(current, "executor_complete");
        if (observed.isOk()) observed = schedulerFeedback();
        if (!observed.isOk()) { status_ = observed; changed_.notify_all(); return observed; }
    }
    // Short ranges have disproportionate fixed costs. Only refresh a
    // forecast with a completed long or medium service sample.
    if (!service_.empty() && !current.file.attempt &&
        current.file.rangeId <= (forecast_ ? 2U : 1U) * workers_.size()) {
        auto& s = service_[current.owner.workerId];
        if (s.lease == current.leaseId && now > s.started && current.file.rangeLength)
            s.secondsPerByte = std::chrono::duration<double>(now - s.started).count() /
                               current.file.rangeLength;
    }
    current.state = WorkLeaseState::Completed;
    --credits_[current.owner.workerId]; active_.erase(activeKey(lease.file));
    changed_.notify_all();
    return common::Status::ok();
}
common::Status DynamicFileQueue::reject(const WorkLease& lease) {
    std::lock_guard lock(mutex_);
    auto found = find(lease); if (!found.isOk()) return found.status();
    auto& current = found.value()->lease;
    if (current.state == WorkLeaseState::Reclaimable) return mismatch();
    current.state = WorkLeaseState::Reclaimable;
    auto& state = workers_[current.owner.workerId].state;
    if (state == WorkerState::Accepting) state = WorkerState::Draining;
    if (scheduler_ && found.value()->schedulerInflight) {
        const auto bytes = current.file.rangeId ? current.file.rangeLength : current.file.totalSize;
        auto observed = scheduler_->linkManager().releaseInflightBytes(
            schedulerLinkId(current.owner), bytes);
        if (observed.isOk()) found.value()->schedulerInflight = false;
        if (observed.isOk()) observed = releaseLinkSetLease(*found.value());
        if (observed.isOk()) observed = schedulerEvent(current, "executor_failed");
        if (observed.isOk()) observed = schedulerFeedback();
        if (!observed.isOk()) {
            status_ = observed;
            changed_.notify_all();
            return observed;
        }
    }
    if (scheduler_ && found.value()->linkSetReserved) {
        auto observed = releaseLinkSetLease(*found.value());
        if (!observed.isOk()) {
            status_ = observed;
            changed_.notify_all();
            return observed;
        }
    }
    changed_.notify_all();
    return common::Status::ok();
}
common::Status DynamicFileQueue::failTerminal(
    const WorkLease& lease, const common::Status& reason) {
    if (reason.isOk()) {
        return common::Status::invalidArgument("terminal work failure requires an error");
    }
    std::lock_guard lock(mutex_);
    auto found = find(lease);
    if (!found.isOk()) {
        return common::Status::runtimeError(
            "terminal work lease is unavailable: " + found.status().message());
    }
    auto& active = *found.value();
    auto& current = active.lease;
    if ((current.state != WorkLeaseState::Claimed &&
         current.state != WorkLeaseState::InFlight &&
         current.state != WorkLeaseState::CommitPending) ||
        current.inflightFrames || current.inflightBytes) {
        return common::Status::runtimeError(
            "terminal work lease cannot fail before IO quiesces or after a result transition");
    }

    if (scheduler_ && active.schedulerInflight) {
        const auto bytes = current.file.rangeId ? current.file.rangeLength : current.file.totalSize;
        auto observed = scheduler_->linkManager().releaseInflightBytes(
            schedulerLinkId(current.owner), bytes);
        if (observed.isOk()) active.schedulerInflight = false;
        if (observed.isOk()) observed = releaseLinkSetLease(active);
        if (observed.isOk()) observed = schedulerEvent(current, "executor_failed");
        if (observed.isOk()) observed = schedulerFeedback();
        if (!observed.isOk()) {
            status_ = observed;
            changed_.notify_all();
            return observed;
        }
    }
    if (scheduler_ && active.linkSetReserved) {
        auto observed = releaseLinkSetLease(active);
        if (!observed.isOk()) {
            status_ = observed;
            changed_.notify_all();
            return observed;
        }
    }

    current.state = WorkLeaseState::Failed;
    --credits_[current.owner.workerId];
    active_.erase(activeKey(lease.file));
    changed_.notify_all();
    return common::Status::ok();
}

common::Status DynamicFileQueue::requeue(const WorkLease& lease, WorkClock::time_point now) {
    std::lock_guard lock(mutex_);
    auto found = find(lease); if (!found.isOk()) return found.status();
    const auto& current = found.value()->lease;
    if (current.state != WorkLeaseState::Reclaimable || current.inflightFrames || current.inflightBytes ||
        workers_[current.owner.workerId].state != WorkerState::Disconnected ||
        current.file.attempt == UINT64_MAX) return mismatch();
    auto item = static_cast<const WorkItem&>(current);
    ++item.file.attempt;
    const auto bytes = item.file.rangeId ? item.file.rangeLength : item.file.totalSize;
    if (scheduler_) {
        auto observed = common::Status::ok();
        if (found.value()->schedulerInflight) {
            observed = scheduler_->linkManager().releaseInflightBytes(
                schedulerLinkId(current.owner), bytes);
            if (observed.isOk()) found.value()->schedulerInflight = false;
        }
        if (observed.isOk()) observed = releaseLinkSetLease(*found.value());
        if (observed.isOk()) observed = scheduler_->linkManager().addReadyBytes(
            schedulerLinkId(current.owner), bytes);
        if (!observed.isOk()) {
            status_ = observed;
            changed_.notify_all();
            return observed;
        }
        readyBytes_ += bytes;
        observed = scheduler_->linkManager().addRetryCount(schedulerLinkId(current.owner), 1);
        if (observed.isOk()) observed = schedulerEvent(current, "workitem_retry");
        if (observed.isOk()) observed = schedulerFeedback();
        if (!observed.isOk()) {
            status_ = observed;
            changed_.notify_all();
            return observed;
        }
    }
    workEverRequeued_ = true;
    retry_.push_back({std::move(item), now});
    --credits_[current.owner.workerId]; active_.erase(activeKey(lease.file));
    changed_.notify_all();
    return common::Status::ok();
}
common::Result<WorkLease> DynamicFileQueue::snapshot(const WorkLease& lease) const {
    std::lock_guard lock(mutex_);
    auto found = find(lease); if (!found.isOk()) return found.status();
    return found.value()->lease;
}
std::size_t DynamicFileQueue::expire(WorkClock::time_point now) {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return 0;
    std::size_t expired = 0;
    for (auto& [key, active] : active_) {
        auto& lease = active.lease;
        if (lease.state != WorkLeaseState::Reclaimable && now >= lease.deadline) {
            lease.state = WorkLeaseState::Reclaimable;
            auto& state = workers_[lease.owner.workerId].state;
            if (state == WorkerState::Accepting) state = WorkerState::Draining;
            ++expired;
        }
    }
    return expired;
}
common::Status DynamicFileQueue::requestDrain(const WorkerContext& owner) {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!matchesWorker(owner) || workers_[owner.workerId].state == WorkerState::Disconnected) return mismatch();
    workers_[owner.workerId].state = WorkerState::Draining;
    if (scheduler_) {
        auto observed = scheduler_->linkSet().setDraining(owner.linkId, true);
        if (!observed.isOk()) return observed;
    }
    changed_.notify_all();
    return common::Status::ok();
}
common::Status DynamicFileQueue::disconnect(const WorkerContext& owner) {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!matchesWorker(owner)) return mismatch();
    workers_[owner.workerId].state = WorkerState::Disconnected;
    if (scheduler_) {
        auto observed = scheduler_->linkSet().setHealthy(owner.linkId, false);
        if (observed.isOk()) observed = scheduler_->linkSet().setDraining(owner.linkId, true);
        if (!observed.isOk()) return observed;
    }
    for (auto& [key, active] : active_) {
        if (active.lease.owner != owner) continue;
        active.lease.state = WorkLeaseState::Reclaimable;
        // Only the executor can confirm transport teardown; old completions then become invalid.
        active.lease.inflightFrames = active.lease.inflightBytes = 0;
    }
    changed_.notify_all();
    return common::Status::ok();
}
common::Result<std::vector<WorkLease>> DynamicFileQueue::active(
    const WorkerContext& owner) const {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!matchesWorker(owner)) return mismatch();
    std::vector<WorkLease> leases;
    for (const auto& [key, active] : active_) {
        (void)key;
        if (active.lease.owner == owner) leases.push_back(active.lease);
    }
    std::sort(leases.begin(), leases.end(),
              [](const WorkLease& left, const WorkLease& right) {
                  return left.leaseId < right.leaseId;
              });
    return leases;
}
common::Result<bool> DynamicFileQueue::cutReady(const WorkerContext& owner) const {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!matchesWorker(owner)) return mismatch();
    return workers_[owner.workerId].state != WorkerState::Accepting && credits_[owner.workerId] == 0;
}
common::Result<WorkerContext> DynamicFileQueue::reopen(const WorkerContext& owner) {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!matchesWorker(owner) || workers_[owner.workerId].state == WorkerState::Accepting ||
        credits_[owner.workerId] != 0 || owner.epoch.value == UINT64_MAX) return mismatch();
    auto& worker = workers_[owner.workerId];
    ++worker.context.epoch.value;
    worker.state = WorkerState::Accepting;
    if (scheduler_) {
        auto observed = scheduler_->linkSet().setConnectionEpoch(
            worker.context.linkId, worker.context.epoch.value);
        if (observed.isOk()) observed = scheduler_->linkSet().setHealthy(
            worker.context.linkId, true);
        if (observed.isOk()) observed = scheduler_->linkSet().setDraining(
            worker.context.linkId, false);
        if (!observed.isOk()) return observed;
    }
    changed_.notify_all();
    return worker.context;
}
common::Result<WorkerContext> DynamicFileQueue::recover(
    const WorkerContext& owner, const std::vector<WorkRecoveryDecision>& reconciled,
    std::uint32_t maxRetries, WorkClock::time_point now) {
    std::lock_guard lock(mutex_);
    if (!status_.isOk()) return status_;
    if (!matchesWorker(owner) || workers_[owner.workerId].state != WorkerState::Disconnected ||
        claimsStopped_ || owner.epoch.value == UINT64_MAX) return mismatch();

    // Validate the entire ledger before releasing credits or changing any epoch.
    std::unordered_set<std::uint64_t> seen;
    std::size_t owned = 0;
    for (const auto& [key, active] : active_) {
        if (active.lease.owner == owner) ++owned;
    }
    if (reconciled.size() != owned || owned != credits_[owner.workerId]) {
        return common::Status::invalidArgument("recovery requires a verdict for every active lease");
    }
    std::uint64_t retryBytes = 0;
    for (const auto& decision : reconciled) {
        const auto& lease = decision.lease;
        if (lease.owner != owner || !seen.insert(lease.leaseId).second) return mismatch();
        auto found = find(lease);
        if (!found.isOk()) return found.status();
        const auto& current = found.value()->lease;
        if (current.state != WorkLeaseState::Reclaimable ||
            current.inflightFrames || current.inflightBytes) return mismatch();
        if (decision.disposition != WorkRecoveryDisposition::Missing &&
            decision.disposition != WorkRecoveryDisposition::Committed) return mismatch();
        if (decision.disposition == WorkRecoveryDisposition::Missing) {
            if (current.file.attempt >= maxRetries) {
                return common::Status::runtimeError("work retry limit exceeded");
            }
            const auto bytes = current.file.rangeId ? current.file.rangeLength : current.file.totalSize;
            if (retryBytes > UINT64_MAX - bytes) return mismatch();
            retryBytes += bytes;
        }
    }
    if (readyBytes_ > UINT64_MAX - retryBytes) return mismatch();

    for (const auto& decision : reconciled) {
        auto found = active_.find(activeKey(decision.lease.file));
        auto& active = found->second;
        const bool retry = decision.disposition == WorkRecoveryDisposition::Missing;
        const auto bytes = active.lease.file.rangeId ? active.lease.file.rangeLength :
            active.lease.file.totalSize;
        auto observed = common::Status::ok();
        if (scheduler_ && active.schedulerInflight) {
            observed = scheduler_->linkManager().releaseInflightBytes(
                schedulerLinkId(active.lease.owner), bytes);
            if (observed.isOk()) active.schedulerInflight = false;
        }
        if (observed.isOk()) observed = releaseLinkSetLease(active);
        if (observed.isOk() && scheduler_ && retry) {
            observed = scheduler_->linkManager().addReadyBytes(
                schedulerLinkId(active.lease.owner), bytes);
            if (observed.isOk()) readyBytes_ += bytes;
            if (observed.isOk()) observed = scheduler_->linkManager().addRetryCount(
                schedulerLinkId(active.lease.owner), 1);
        }
        if (observed.isOk()) observed = schedulerEvent(active.lease,
            retry ? "workitem_retry" : "workitem_reconciled");
        // A telemetry IO failure is terminal, as with ordinary claim/commit.
        if (!observed.isOk()) {
            status_ = observed;
            changed_.notify_all();
            return observed;
        }
        if (retry) {
            auto item = static_cast<const WorkItem&>(active.lease);
            ++item.file.attempt;
            workEverRequeued_ = true;
            retry_.push_back({std::move(item), now});
        }
        --credits_[owner.workerId];
        active_.erase(found);
    }

    auto observed = schedulerFeedback();
    if (!observed.isOk()) {
        status_ = observed;
        changed_.notify_all();
        return observed;
    }
    auto& worker = workers_[owner.workerId];
    ++worker.context.epoch.value;
    worker.state = WorkerState::Accepting;
    if (scheduler_) {
        auto linkStatus = scheduler_->linkSet().setConnectionEpoch(
            worker.context.linkId, worker.context.epoch.value);
        if (linkStatus.isOk()) linkStatus = scheduler_->linkSet().setHealthy(
            worker.context.linkId, true);
        if (linkStatus.isOk()) linkStatus = scheduler_->linkSet().setDraining(
            worker.context.linkId, false);
        if (!linkStatus.isOk()) {
            status_ = linkStatus;
            changed_.notify_all();
            return linkStatus;
        }
    }
    changed_.notify_all();
    return worker.context;
}

void DynamicFileQueue::cancel(const common::Status& reason) {
    std::lock_guard lock(mutex_);
    claimsStopped_ = true;
    if (status_.isOk()) status_ = reason.isOk() ? common::Status::runtimeError("dynamic queue cancelled") : reason;
    for (auto& [key, active] : active_) {
        (void)key;
        if (scheduler_ && active.schedulerInflight) {
            const auto bytes = active.lease.file.rangeId
                ? active.lease.file.rangeLength : active.lease.file.totalSize;
            (void)scheduler_->linkManager().releaseInflightBytes(
                schedulerLinkId(active.lease.owner), bytes);
        }
        (void)releaseLinkSetLease(active);
    }
    for (auto& item : ring_) item.reset();
    size_ = 0; retry_.clear(); active_.clear();
    std::fill(credits_.begin(), credits_.end(), 0);
    changed_.notify_all();
}
std::size_t DynamicFileQueue::highWatermark() const { std::lock_guard lock(mutex_); return high_; }
std::size_t DynamicFileQueue::outstanding() const { std::lock_guard lock(mutex_); return active_.size(); }
common::Result<WorkItem> bindScheduledWork(const scheduler::WorkItem& plan,
    const PersistentFileIdentity& identity) {
    const auto offset = identity.rangeId ? identity.rangeOffset : 0;
    const auto length = identity.rangeId ? identity.rangeLength : identity.totalSize;
    if (!validWorkItem(WorkItem{identity, plan.taskId}) || !plan.dispatchable ||
        plan.fileId != identity.transferId || plan.relativePath != identity.relativePath ||
        plan.offset != offset || plan.length != length || plan.checksumAlgorithm != identity.checksumAlgorithm ||
        (plan.resumeGeneration != 0 && plan.resumeGeneration != identity.generation) ||
        plan.retryCount != identity.attempt) return mismatch();
    return WorkItem{identity, plan.taskId};
}
common::Result<std::vector<WorkItem>> bindScheduledPlans(
    const std::vector<scheduler::FilePlan>& plans,
    const std::vector<PersistentFileIdentity>& identities) {
    std::vector<WorkItem> work;
    std::unordered_set<std::string> seen;
    for (const auto& plan : plans) {
        if (plan.taskId.empty() || !seen.insert(plan.fileId).second || plan.workItems.empty()) return mismatch();
        std::uint64_t covered = 0;
        for (const auto& projection : plan.workItems) {
            if (projection.taskId != plan.taskId || projection.fileId != plan.fileId ||
                projection.relativePath != plan.relativePath || projection.offset != covered ||
                projection.length > plan.totalBytes - covered || projection.checksumAlgorithm != plan.checksumAlgorithm)
                return mismatch();
            covered += projection.length;
        }
        if (covered != plan.totalBytes) return mismatch();
        std::uint64_t identityBytes = 0; std::size_t matched = 0;
        for (const auto& identity : identities) {
            if (identity.transferId != plan.fileId) continue;
            if (identity.relativePath != plan.relativePath || identity.totalSize != plan.totalBytes ||
                identity.checksumAlgorithm != plan.checksumAlgorithm) return mismatch();
            const auto offset = identity.rangeId ? identity.rangeOffset : 0;
            const auto length = identity.rangeId ? identity.rangeLength : identity.totalSize;
            auto projection = plan.workItems.front();
            projection.resumeGeneration = identity.generation;
            projection.retryCount = identity.attempt;
            projection.offset = offset; projection.length = length; projection.dispatchable = true;
            auto item = bindScheduledWork(projection, identity);
            if (!item.isOk()) return item.status();
            item.value().compressionCandidate = plan.compression.disposition == scheduler::CompressionDisposition::CompressionCandidate;
            work.push_back(std::move(item.value()));
            identityBytes += length; ++matched;
        }
        if (!matched || identityBytes != plan.totalBytes) return mismatch();
    }
    if (work.size() != identities.size()) return mismatch();
    return work;
}
}  // namespace cpnetflux::core::io

namespace cpnetflux::core::io {
common::Result<std::shared_ptr<TransferStages>> DynamicFileQueue::transferStages(std::uint32_t lanes,std::uint32_t depth,std::uint32_t frameCapacity) {
    std::lock_guard lock(mutex_);
    if (!stages_) { auto created=TransferStages::create(lanes,depth,false,frameCapacity); if (!created.isOk()) return created.status(); stages_=created.value(); }
    if (stages_->networkLanes!=lanes || stages_->depth!=depth || stages_->frameCapacityBytes!=frameCapacity)
        return common::Status::invalidArgument("V3 batch stage configuration changed");
    return stages_;
}
}
