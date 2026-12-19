#pragma once

#include <deque>
#include <memory>
#include "cpnetflux/core/io/transfer_stages.h"
#include <condition_variable>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

#include "cpnetflux/core/io/work_execution.h"
#include "cpnetflux/core/io/detail/sender_pacing.h"

namespace cpnetflux::core::scheduler { class GlobalScheduler; }
namespace cpnetflux::core::io {
[[nodiscard]] bool samePersistentIdentity(const PersistentFileIdentity& a, const PersistentFileIdentity& b) noexcept;
[[nodiscard]] bool samePersistentRangeIdentity(const PersistentFileIdentity& a, const PersistentFileIdentity& b) noexcept;
using DynamicFileLease = WorkLease;
using DynamicFileLeaseState = WorkLeaseState;
// One owner of ready work, lease state and per-worker credits. All operations are serialized.
class DynamicFileQueue {
 public:
    DynamicFileQueue(std::vector<PersistentFileIdentity> files, std::uint32_t channels,
                     std::uint32_t window, std::size_t capacity, bool preserveReadyOrder = false,
                     bool staticChannelAffinity = false,
                     std::vector<std::string> workerLinkIds = {},
                     bool rangeAffinity = false);
    DynamicFileQueue(std::vector<WorkItem> work, std::uint32_t channels,
                     std::uint32_t window, std::size_t capacity, bool preserveReadyOrder = false,
                     bool staticChannelAffinity = false,
                     std::vector<std::string> workerLinkIds = {},
                     bool rangeAffinity = false);
    [[nodiscard]] common::Result<std::shared_ptr<TransferStages>> transferStages(std::uint32_t lanes, std::uint32_t depth, std::uint32_t frameCapacity = 65536);
    [[nodiscard]] common::Status attachScheduler(scheduler::GlobalScheduler* scheduler);
    [[nodiscard]] common::Status setConnectionEpoch(ConnectionEpoch epoch);
    // Prevent future claims while existing leases remain valid for teardown/finalization.
    [[nodiscard]] common::Status stopClaims();
    // Only a validated, fresh tapered download can enable this before first claim.
    [[nodiscard]] common::Status enableServiceAwareTail(bool forecast = false, bool delivery = false,
                                                        bool traceDecisions = false);
    // Sender-side, advisory measurement only. A stale report never fails an IO.
    bool observeDelivery(const WorkLease& lease, double bytesPerSecond);
    // Compatibility entry points are restricted to the original epoch. New executors retain handles.
    [[nodiscard]] common::Result<std::optional<DynamicFileLease>> claim(std::uint32_t channel);
    [[nodiscard]] common::Status markInFlight(std::uint32_t channel, const PersistentFileIdentity& file);
    [[nodiscard]] common::Status markCommitPending(std::uint32_t channel, const PersistentFileIdentity& file);
    [[nodiscard]] common::Status complete(std::uint32_t channel, const PersistentFileIdentity& file);
    [[nodiscard]] common::Result<WorkerContext> worker(std::uint32_t channel) const;
    [[nodiscard]] common::Result<std::optional<WorkLease>> claim(const WorkerContext& worker,
        WorkClock::time_point now = WorkClock::now(), std::chrono::milliseconds timeout = std::chrono::seconds(30));
    // Receiver-side dynamic streams learn the full identity from FILE_BEGIN.
    [[nodiscard]] common::Result<WorkLease> claimIncoming(const WorkerContext& worker, WorkItem item,
        WorkClock::time_point now = WorkClock::now(), std::chrono::milliseconds timeout = std::chrono::seconds(30));
    [[nodiscard]] common::Status begin(const WorkLease&, WorkClock::time_point now = WorkClock::now());
    [[nodiscard]] common::Status startIo(const WorkLease&, std::uint64_t bytes, WorkClock::time_point now = WorkClock::now());
    [[nodiscard]] common::Status finishIo(const WorkLease&, std::uint64_t bytes, WorkClock::time_point now = WorkClock::now());
    [[nodiscard]] common::Status awaitResult(const WorkLease&, WorkClock::time_point now = WorkClock::now(),
        std::optional<WorkClock::time_point> resultDeadline = {});
    [[nodiscard]] common::Status commit(const WorkLease&, WorkClock::time_point now = WorkClock::now());
    [[nodiscard]] common::Status reject(const WorkLease&);
    [[nodiscard]] common::Status failTerminal(const WorkLease&, const common::Status& reason);
    // Requeue requires confirmed transport teardown, zero IO, and reconciled missing work.
    [[nodiscard]] common::Status requeue(const WorkLease&, WorkClock::time_point now = WorkClock::now());
    [[nodiscard]] common::Result<WorkLease> snapshot(const WorkLease&) const;
    [[nodiscard]] std::size_t expire(WorkClock::time_point now = WorkClock::now());
    [[nodiscard]] common::Status requestDrain(const WorkerContext&);
    // Caller must have shut down the transport and stopped its IO before disconnect.
    [[nodiscard]] common::Status disconnect(const WorkerContext&);
    // Snapshot the leases owned by one worker after transport teardown. The
    // caller must reconcile these leases before invoking recover().
    [[nodiscard]] common::Result<std::vector<WorkLease>> active(const WorkerContext&) const;
    [[nodiscard]] common::Result<bool> cutReady(const WorkerContext&) const;
    [[nodiscard]] common::Result<WorkerContext> reopen(const WorkerContext&);
    // Caller confirms teardown via disconnect, then supplies an explicit authoritative verdict
    // for every active lease of this worker. Only Missing verdicts are requeued.
    // maxRetries excludes the initial attempt; invalid ledgers/budgets do not mutate the queue.
    // Telemetry IO failure is terminal and does not reopen the worker.
    [[nodiscard]] common::Result<WorkerContext> recover(
        const WorkerContext&, const std::vector<WorkRecoveryDecision>& reconciled,
        std::uint32_t maxRetries = 3, WorkClock::time_point now = WorkClock::now());
    void cancel(const common::Status& reason);
    detail::SenderPacer::TaskBudget& senderBudget() noexcept { return senderBudget_; }
    [[nodiscard]] std::size_t highWatermark() const;
    struct TailStats { bool enabled = false; std::uint64_t changes = 0, bytes = 0; };
    [[nodiscard]] TailStats tailStats() const {
        std::lock_guard lock(mutex_);
        return tailStats_;
    }
    [[nodiscard]] std::size_t outstanding() const;
    // Positive remaining work proves preceding readiness only while monotone.
    struct ReadyObservation { bool monotone = false; std::size_t remaining = 0; };
    [[nodiscard]] ReadyObservation observeReadyIgnoringCredit(const WorkerContext&) const;
 private:
    enum class WorkerState { Accepting, Draining, Disconnected };
    struct Worker { WorkerContext context; WorkerState state = WorkerState::Accepting; };
    struct Ready { WorkItem item; WorkClock::time_point admitted; };
    struct Active { WorkLease lease; std::chrono::milliseconds timeout; bool schedulerInflight = false; bool linkSetReserved = false; };
    [[nodiscard]] bool matchesWorker(const WorkerContext&) const;
    [[nodiscard]] std::string schedulerLinkId(const WorkerContext&) const;
    [[nodiscard]] common::Status reserveLinkSetLease(Active&);
    [[nodiscard]] common::Status releaseLinkSetLease(Active&);
    [[nodiscard]] std::optional<std::size_t> preferredWorker(const WorkItem&) const;
    [[nodiscard]] common::Result<Active*> find(const WorkLease&);
    [[nodiscard]] common::Result<const Active*> find(const WorkLease&) const;
    [[nodiscard]] common::Result<WorkLease> legacyLease(std::uint32_t, const PersistentFileIdentity&) const;
    void fill();
    [[nodiscard]] common::Status schedulerEvent(const WorkLease&, const char* event);
    [[nodiscard]] common::Status schedulerFeedback();
    std::shared_ptr<TransferStages> stages_;
    detail::SenderPacer::TaskBudget senderBudget_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    scheduler::GlobalScheduler* scheduler_ = nullptr;
    std::uint32_t workerLimit_ = 64;
    std::uint64_t readyBytes_ = 0;
    bool leasesIssued_ = false;
    bool claimsStopped_ = false;
    bool workEverRequeued_ = false;
    struct ServiceSample {
        WorkClock::time_point started{};
        std::uint64_t lease = 0;
        double secondsPerByte = 0;
        bool swapped = false;
        double delivery = 0;
    };
    TailStats tailStats_;
    std::vector<ServiceSample> service_;
    bool forecast_ = false, delivery_ = false, traceDecisions_ = false;
    bool slowForTail(std::size_t worker) const;
    std::vector<WorkItem> files_;
    std::vector<std::optional<Ready>> ring_;
    // Reclaimed work is bounded by released active credits and is claimed before fresh ready work.
    std::deque<Ready> retry_;
    std::vector<std::uint32_t> credits_;
    std::vector<Worker> workers_;
    std::vector<std::string> workerLinkIds_;
    bool rangeAffinity_ = false;
    std::unordered_map<std::string, Active> active_;
    std::uint32_t window_;
    bool preserveReadyOrder_ = false;
    bool staticChannelAffinity_ = false;
    std::vector<std::size_t> staticNextIndex_;
    std::size_t next_ = 0, head_ = 0, tail_ = 0, size_ = 0, high_ = 0;
    common::Status status_ = common::Status::ok();
};
}  // namespace cpnetflux::core::io
