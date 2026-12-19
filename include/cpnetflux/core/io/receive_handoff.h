#pragma once

#include "cpnetflux/common/status.h"
#include "cpnetflux/core/io/receive_locality.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace cpnetflux::core::io::receive_locality {

enum class HandoffEventKind {
    LocalityStop,
    ReprobeAttempt,
    ReprobeSuccess,
    ReprobeFailure,
    ReprobeDisabled,
};

struct HandoffEvent {
    std::uint64_t offsetBytes = 0;
    std::uint64_t elapsedMicroseconds = 0;
    int node = -1;
    unsigned consecutiveFailures = 0;
    std::uint64_t nextProbeBytes = 0;
    HandoffEventKind kind = HandoffEventKind::LocalityStop;
};

// A single calling lane owns the range, even when its successive pieces
// execute on different threads. Never yield with a frame or IO credit open.
struct HandoffCursor {
    using Clock = std::chrono::steady_clock;
    static constexpr std::uint64_t defaultInterval = 4ULL << 20;
    static constexpr unsigned maxMisses = 3;
    static constexpr unsigned maxConsecutiveReprobeFailures = 3;
    static constexpr std::size_t maxTraceEvents = 512;
    explicit HandoffCursor(std::uint64_t intervalBytes = defaultInterval,
                           std::uint64_t reprobeIntervalBytes = 0)
        : interval(intervalBytes), remaining(intervalBytes),
          reprobeInterval(reprobeIntervalBytes), reprobeRemaining(reprobeIntervalBytes),
          traceStart(reprobeIntervalBytes ? Clock::now() : Clock::time_point{}) {
        if (!intervalBytes) throw std::invalid_argument("zero receive handoff interval");
        if (reprobeIntervalBytes && reprobeIntervalBytes < intervalBytes)
            throw std::invalid_argument("receive handoff re-probe interval is shorter than its sample interval");
    }
    int preferred = -1;
    const std::uint64_t interval;
    std::uint64_t remaining;
    const std::uint64_t reprobeInterval;
    std::uint64_t reprobeRemaining;
    Clock::time_point traceStart{};
    std::uint64_t bytesObserved = 0;
    std::vector<HandoffEvent> events;
    unsigned eventsDropped = 0;
    unsigned misses = 0;
    unsigned localityMissSamples = 0;
    unsigned localityStopEvents = 0;
    unsigned localityReprobeAttempts = 0;
    unsigned localityReprobeSuccesses = 0;
    unsigned localityReprobeFailures = 0;
    unsigned localityReprobeConsecutiveFailures = 0;
    unsigned yields = 0;
    bool yielded = false;
    bool localityStopped = false;
    bool localityCoolingDown = false;
    bool localityReprobeInFlight = false;
    bool localityReprobeDisabled = false;

    // A range may return once to the ordinary-page target. The optional
    // reprobe experiment has its own state machine and never splits.
    int returnNode = -1;
    void startOn(int home, int alternate) noexcept {
        const bool split = !reprobeInterval && alternate >= 0 && home >= 0 && alternate != home;
        preferred = split ? alternate : home;
        returnNode = split ? home : -1;
    }
    bool rejoin() noexcept {
        if (returnNode < 0) return false;
        preferred = returnNode;
        returnNode = -1;
        remaining = interval;
        misses = 0;
        localityStopped = false;
        ++yields;
        yielded = true;
        return true;
    }

    template<class Sample>
    bool afterFrame(std::size_t bytes, Sample sample) noexcept {
        if (preferred < 0 || (localityStopped && (!reprobeInterval || localityReprobeDisabled)))
            return false;
        if (reprobeInterval) {
            const auto observed = static_cast<std::uint64_t>(bytes);
            bytesObserved = observed > std::numeric_limits<std::uint64_t>::max() - bytesObserved
                ? std::numeric_limits<std::uint64_t>::max() : bytesObserved + observed;
        }
        if (localityCoolingDown) {
            if (bytes < reprobeRemaining) {
                reprobeRemaining -= bytes;
                return false;
            }
            reprobeRemaining = reprobeInterval;
            const int here = sample();
            ++localityReprobeAttempts;
            recordEvent(HandoffEventKind::ReprobeAttempt, here, 0);
            if (here < 0) {
                failReprobe(here, true);
                preferred = -1;
                return false;
            }
            if (here == preferred) {
                ++localityReprobeSuccesses;
                localityCoolingDown = false;
                localityStopped = false;
                misses = 0;
                localityReprobeConsecutiveFailures = 0;
                reprobeRemaining = reprobeInterval;
                recordEvent(HandoffEventKind::ReprobeSuccess, here, reprobeInterval);
                return false;
            }
            ++localityMissSamples;
            localityCoolingDown = false;
            localityReprobeInFlight = true;
            misses = 0;
            ++yields;
            yielded = true;
            return true;
        }
        if (bytes < remaining) {
            remaining -= bytes;
            return false;
        }
        remaining = interval;
        const int here = sample();
        if (here < 0) {
            if (localityReprobeInFlight) {
                localityReprobeInFlight = false;
                failReprobe(here, true);
            } else if (reprobeInterval) {
                localityReprobeDisabled = true;
                localityCoolingDown = false;
                recordEvent(HandoffEventKind::ReprobeDisabled, here, 0);
            }
            preferred = -1;
            return false;
        }
        if (localityReprobeInFlight) {
            localityReprobeInFlight = false;
            if (here == preferred) {
                ++localityReprobeSuccesses;
                localityStopped = false;
                misses = 0;
                localityReprobeConsecutiveFailures = 0;
                reprobeRemaining = reprobeInterval;
                recordEvent(HandoffEventKind::ReprobeSuccess, here, reprobeInterval);
                return false;
            }
            ++localityMissSamples;
            failReprobe(here, false);
            return false;
        }
        if (here == preferred) {
            misses = 0;
            return false;
        }
        ++localityMissSamples;
        if (++misses >= maxMisses) {
            localityStopped = true;
            localityCoolingDown = reprobeInterval != 0 && !localityReprobeDisabled;
            ++localityStopEvents;
            reprobeRemaining = reprobeInterval;
            recordEvent(HandoffEventKind::LocalityStop, here, reprobeRemaining);
            return false;
        }
        ++yields;
        yielded = true;
        return true;
    }

 private:
    void recordEvent(HandoffEventKind kind, int node, std::uint64_t nextProbeBytes) noexcept {
        if (!reprobeInterval) return;
        if (events.size() >= maxTraceEvents) {
            ++eventsDropped;
            return;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now() - traceStart).count();
        try {
            events.push_back({bytesObserved, elapsed > 0 ? static_cast<std::uint64_t>(elapsed) : 0,
                              node, localityReprobeConsecutiveFailures, nextProbeBytes, kind});
        } catch (...) {
            ++eventsDropped;
        }
    }

    void failReprobe(int node, bool unknownTopology) noexcept {
        ++localityReprobeFailures;
        ++localityReprobeConsecutiveFailures;
        ++localityStopEvents;
        localityStopped = true;
        misses = 0;
        const bool disable = unknownTopology ||
            localityReprobeConsecutiveFailures >= maxConsecutiveReprobeFailures;
        if (disable) {
            localityReprobeDisabled = true;
            localityCoolingDown = false;
            reprobeRemaining = 0;
        } else {
            const auto shift = localityReprobeConsecutiveFailures > 2
                ? 2U : localityReprobeConsecutiveFailures;
            const auto factor = std::uint64_t{1} << shift;
            reprobeRemaining = reprobeInterval >
                    std::numeric_limits<std::uint64_t>::max() / factor
                ? std::numeric_limits<std::uint64_t>::max() : reprobeInterval * factor;
            localityCoolingDown = true;
        }
        recordEvent(HandoffEventKind::ReprobeFailure, node, reprobeRemaining);
        recordEvent(HandoffEventKind::LocalityStop, node, reprobeRemaining);
        if (disable) recordEvent(HandoffEventKind::ReprobeDisabled, node, 0);
    }
};

// Read-only SO_INCOMING_CPU observation for one socket. A CPU can change
// during a lease. Unknown CPUs and non-paired topologies are never targeted.
class SocketIngress {
    int cpu_ = -1;
    int node_ = -1;
 public:
    int sample(int socket) noexcept;
};

// A soft scheduling hint for an existing worker pool. Never block or change
// CPU affinity. Bound the number of successful yields and failed migrations
// per lease. With no matching idle slot, keep the current reader.
struct IngressGuide {
    static constexpr unsigned maxMoves = 4;
    static constexpr std::uint64_t stride = 16ULL << 20;
    std::uint64_t remaining = HandoffCursor::defaultInterval;
    unsigned aligned = 0, remote = 0, busy = 0, moves = 0, failed = 0, changes = 0;
    int target = -1, original = -1;
    bool active = false, pending = false;

    void start(int node, int home) noexcept {
        original = home;
        target = node;
        active = node >= 0 && home >= 0;
    }

    template<class Incoming, class Execution, class Available>
    bool after(HandoffCursor& cursor, std::uint64_t bytes, bool more,
               Incoming incoming, Execution execution, Available available) {
        if (!active || !more) return false;
        if (bytes < remaining) {
            remaining -= bytes;
            return false;
        }
        remaining = stride;
        const int node = incoming();
        const int here = execution();
        if (node < 0 || here < 0) {
            active = false;
            cursor.startOn(original, -1);
            return false;
        }
        if (target != node) ++changes;
        if (pending && target == node && here != target) ++failed;
        target = node;
        pending = false;
        if (here == node) {
            ++aligned;
            return false;
        }
        ++remote;
        if (moves >= maxMoves || failed >= 2) {
            active = false;
            cursor.startOn(original, -1);
            return false;
        }
        if (!available(node)) {
            ++busy;
            return false;
        }
        ++moves;
        pending = true;
        remaining = HandoffCursor::defaultInterval;
        cursor.startOn(node, -1);
        ++cursor.yields;
        cursor.yielded = true;
        return true;
    }
};

// Ordinary shmem insertion on several sockets can contend on the same
// inode. Only intervene if measured work is high, and never migrate pages.
// Current placement is sampled after a complete, certified DATA frame.
struct OrdinaryGuide {
    static constexpr std::uint64_t window = 8ULL << 20;
    static constexpr double expensive = 1.35; // thread CPU seconds / ordinary GiB
    static constexpr unsigned maxMoves = 2;
    enum class Action { Unchanged, Keep, Move };
    std::uint64_t sampled = 0;
    double cpu = 0, initialCost = 0;
    int target = -1;
    unsigned checks = 0, costly = 0, moves = 0, busy = 0, hits = 0;
    bool stopped = false;

    template<class Current, class Pick, class Available>
    Action after(HandoffCursor& cursor, std::atomic<int>& shared,
                 std::uint64_t prepared, double cumulativeCpu, bool more,
                 Current current, Pick pick, Available available) {
        if (!more || stopped || prepared < sampled || cumulativeCpu < cpu)
            return Action::Unchanged;
        if (prepared - sampled < window)
            return target >= 0 ? Action::Keep : Action::Unchanged;
        ++checks;
        const auto cost = (cumulativeCpu - cpu) * (1ULL << 30) / (prepared - sampled);
        sampled = prepared;
        cpu = cumulativeCpu;
        if (cost < expensive && target < 0) return Action::Unchanged;
        if (cost >= expensive) ++costly;
        const auto here = current();
        if (here < 0) {
            stopped = true;
            return Action::Unchanged;
        }
        if (target < 0) {
            int node = shared.load(std::memory_order_relaxed);
            if (node < 0) {
                const auto choice = pick();
                if (choice < 0) {
                    stopped = true;
                    return Action::Unchanged;
                }
                if (shared.compare_exchange_strong(node, choice, std::memory_order_relaxed))
                    node = choice;
            }
            target = node;
            initialCost = cost;
        } else if (moves && cost >= initialCost && here == target) {
            // No CPU gain in a complete window after the move. Stop trying.
            stopped = true;
            return Action::Unchanged;
        }
        if (here == target) {
            ++hits;
            return Action::Keep;
        }
        if (moves == maxMoves || busy == maxMoves) {
            stopped = true;
            return Action::Unchanged;
        }
        if (!available(target)) {
            ++busy;
            return Action::Keep;
        }
        ++moves;
        cursor.startOn(target, -1);
        ++cursor.yields;
        cursor.yielded = true;
        return Action::Move;
    }
};

// Return the NUMA node of the unique interface owning the local IPv4
// address. This is a device hint, not a measurement of the RX CPU or DMA.
int localDeviceNode(int socket) noexcept;

// Diagnostic only. Locations reflect the last CPU sample by each idle
// worker, not the CPU the scheduler will use when it is woken up.
struct IdleNodes {
    unsigned zero = 0, one = 0, other = 0;
    int chosen = -1;
};

struct WorkerHint {
    int node = -1;
    bool used = false;
    bool exhausted = false;
};

// Never wait for the hinted node. If it has no idle worker on the
// initial dispatch, fall back to the unmodified pool policy.
template<class AvailableNode>
unsigned chooseIdle(unsigned size, unsigned previous, int preferred, WorkerHint* hint,
                    AvailableNode available) noexcept {
    if (hint) hint->used = hint->exhausted = false;
    unsigned first = size, normal = size;
    for (unsigned i = 0; i < size; ++i) {
        if (i == previous) continue;
        const auto node = available(i);
        if (!node) continue;
        if (first == size) first = i;
        if (hint && hint->node >= 0 && *node == hint->node) {
            hint->used = true;
            return i;
        }
        if (normal == size && *node == preferred) {
            if (!hint || hint->node < 0) return i;
            normal = i;
        }
    }
    if (hint && hint->node >= 0) hint->exhausted = true;
    return normal != size ? normal : first;
}

// Each slot is reserved until its operation returns. Prefer the last observed
// execution node, without waiting for a particular CPU or queueing behind
// another socket. The caller waits on the stack-owned job before reuse.
class HandoffPool {
    using Clock = std::chrono::steady_clock;
    struct Job {
        std::function<common::Status()> operation;
        std::optional<Clock::time_point> deadline;
        Clock::time_point queued;
        double wait = 0;
        common::Status result;
        bool done = false;
        std::condition_variable completed;
    };
    struct Slot {
        std::condition_variable wake;
        Job* job = nullptr;
        int node = -1;
    };
    std::mutex mutex_;
    std::condition_variable ready_;
    std::array<Slot, maxCandidates> slots_;
    std::vector<std::thread> workers_;
    unsigned arrived_ = 0;
    int preferred_ = -1;
    int alternate_ = -1;
    bool stopping_ = false;

    void serve(unsigned index) {
        auto& slot = slots_[index];
        std::unique_lock lock(mutex_);
        slot.node = currentNode();
        ++arrived_;
        ready_.notify_one();
        for (;;) {
            slot.wake.wait(lock, [&] { return slot.job || stopping_; });
            if (!slot.job) return;
            auto& job = *slot.job;
            lock.unlock();
            const auto start = Clock::now();
            job.wait = std::chrono::duration<double>(start - job.queued).count();
            try {
                if (job.deadline && start >= *job.deadline)
                    job.result = common::Status::runtimeError("receive handoff deadline exceeded");
                else
                    job.result = job.operation();
            } catch (...) {
                job.result = common::Status::runtimeError("receive handoff job threw an exception");
            }
            const int here = currentNode();
            lock.lock();
            slot.node = here;
            slot.job = nullptr;
            job.done = true;
            job.completed.notify_one();
        }
    }

    void stop() {
        { std::lock_guard lock(mutex_); stopping_ = true; }
        for (auto& slot : slots_) slot.wake.notify_one();
        for (auto& worker : workers_) worker.join();
    }
 public:
    explicit HandoffPool(unsigned lanes) {
        if (!lanes || lanes > maxLanes) throw std::invalid_argument("invalid receive handoff lanes");
        const auto count = lanes * 3;
        workers_.reserve(count);
        try {
            for (unsigned i = 0; i < count; ++i)
                workers_.emplace_back([this,i] { serve(i); });
            std::unique_lock lock(mutex_);
            ready_.wait(lock, [&] { return arrived_ == count; });
            unsigned largest = 0, second = 0;
            for (unsigned i = 0; i < count; ++i) {
                const int node = slots_[i].node;
                if (node < 0) continue;
                unsigned votes = 0;
                for (unsigned j = 0; j < count; ++j) votes += slots_[j].node == node;
                if (node == preferred_ || node == alternate_) continue;
                if (votes > largest) {
                    alternate_ = preferred_;
                    second = largest;
                    preferred_ = node;
                    largest = votes;
                } else if (votes > second) {
                    alternate_ = node;
                    second = votes;
                }
            }
        } catch (...) { stop(); throw; }
    }
    ~HandoffPool() { stop(); }
    unsigned size() const noexcept { return static_cast<unsigned>(workers_.size()); }
    int preferred() const noexcept { return preferred_; }

    int alternate() const noexcept { return alternate_; }

    // Vote once per file from idle workers. Count every observed node,
    // ignoring unknown locations. No topology IDs or affinities are assumed.
    int largestIdleGroup() {
        std::lock_guard lock(mutex_);
        int best = -1;
        unsigned largest = 0;
        for (unsigned i = 0; i < size(); ++i) {
            if (slots_[i].job || slots_[i].node < 0) continue;
            unsigned n = 0;
            for (unsigned j = 0; j < size(); ++j)
                n += !slots_[j].job && slots_[j].node == slots_[i].node;
            if (n > largest) {
                best = slots_[i].node;
                largest = n;
            }
        }
        return best;
    }

    // Advisory check only. A different lane may take that slot before
    // dispatch. chooseIdle then falls back without waiting for the hint.
    bool hasIdleNode(int node) {
        std::lock_guard lock(mutex_);
        for (unsigned i = 0; i < size(); ++i)
            if (!slots_[i].job && slots_[i].node == node) return true;
        return false;
    }

    common::Status run(std::function<common::Status()> op, HandoffCursor& cursor,
                       double& wait, std::optional<Clock::time_point> deadline,
                       bool useAlternate = false, int rangeTarget = -1,
                       WorkerHint* hint = nullptr, IdleNodes* idle = nullptr) {
        Job job;
        job.operation = std::move(op);
        job.deadline = deadline;
        cursor.startOn(preferred_, rangeTarget >= 0 ? rangeTarget : (useAlternate ? alternate_ : -1));
        unsigned previous = size();
        do {
            cursor.yielded = false;
            job.queued = Clock::now();
            std::unique_lock lock(mutex_);
            auto* initial = previous == size() && !useAlternate && rangeTarget < 0 &&
                !cursor.reprobeInterval ? hint : nullptr;
            const unsigned chosen = chooseIdle(size(), previous, cursor.preferred, initial,
                [&](unsigned i) -> std::optional<int> {
                    if (slots_[i].job) return std::nullopt;
                    return slots_[i].node;
                });
            if (initial && initial->used) cursor.startOn(initial->node, -1);
            if (chosen == size() || stopping_)
                return common::Status::runtimeError("receive handoff capacity exhausted");
            if (idle && previous == size()) {
                *idle = {};
                for (unsigned i = 0; i < size(); ++i) {
                    if (slots_[i].job) continue;
                    const auto node = slots_[i].node;
                    ++(node == 0 ? idle->zero : node == 1 ? idle->one : idle->other);
                }
                idle->chosen = slots_[chosen].node;
            }
            previous = chosen;
            job.done = false;
            slots_[chosen].job = &job;
            slots_[chosen].wake.notify_one();
            job.completed.wait(lock, [&] { return job.done; });
            wait += job.wait;
        } while (job.result.isOk() && cursor.yielded);
        return std::move(job.result);
    }
};

// Called under the transfer mutex, before the first socket operation by a
// worker. A failed topology check or pool startup must leave inline IO usable.
struct AutomaticHandoff {
    bool attempted = false;
    std::shared_ptr<HandoffPool> pool;

    template<class Query, class Create>
    bool select(unsigned lanes, std::uint64_t bytes, Query query, Create create,
                bool largeFolioTrial = false) noexcept {
        if (lanes < 2 || lanes > maxLanes || bytes > INT64_MAX ||
            bytes / lanes < (largeFolioTrial ? (64ULL << 20) : (128ULL << 20)))
            return false;
        if (!attempted) {
            attempted = true;
            try {
                if (query() >= 0) {
                    auto candidate = create(lanes);
                    if (candidate && candidate->preferred() >= 0) pool = std::move(candidate);
                }
            } catch (const std::system_error&) {
                return false;
            } catch (const std::bad_alloc&) {
                return false;
            }
        }
        return static_cast<bool>(pool);
    }
};

}  // namespace cpnetflux::core::io::receive_locality
