#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cerrno>
#include <mutex>
#include <type_traits>
#include <sys/timerfd.h>
#include <unistd.h>

#include "cpnetflux/common/status.h"
#include "cpnetflux/core/io/socket_utils.h"

namespace cpnetflux::core::io::detail {

// One sender lane owns this object. Limits application DATA admission, not wire packets.
class SenderPacer {
 public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::uint64_t kRate = 1500000000;
    static constexpr std::uint64_t kEightLaneRate = kRate / 2;
    static constexpr std::size_t kMaximumAdmissionBytes = 262212;
    static constexpr std::uint64_t kTaskRate = 4 * kRate;

    // Owned by the V3 work queue and shared across its lanes and reconnects.
    class TaskBudget {
     private:
        friend class SenderPacer;
        std::mutex mutex_;
        Clock::time_point next_ = Clock::time_point::min();
    };

    explicit SenderPacer(std::uint64_t rate = 0,
                         Clock::duration firstAdmissionDelay = Clock::duration::zero(),
                         TaskBudget* taskBudget = nullptr, bool compensateTimerWake = false)
        : rate_(rate), firstAdmissionDelay_(firstAdmissionDelay), taskBudget_(taskBudget),
          compensateTimerWake_(compensateTimerWake) {}

    static Clock::duration lanePhaseOffset(std::uint32_t laneIndex, std::uint32_t laneCount,
                                          std::uint64_t rate = kRate) {
        if (!rate || laneCount <= 1 || laneIndex >= laneCount) return Clock::duration::zero();
        const auto intervalNanoseconds =
            (kMaximumAdmissionBytes * 1000000000ULL + rate - 1) / rate;
        return std::chrono::nanoseconds(intervalNanoseconds * laneIndex / laneCount);
    }
    std::uint64_t frames = 0, wireBytes = 0, waits = 0, sleepCalls = 0;
    std::uint64_t waitNanoseconds = 0, requiredSpacingNanoseconds = 0, spacingViolations = 0;
    std::uint64_t timerFdCreates = 0, timerArmCalls = 0, timerReadCalls = 0;
    std::uint64_t lateArrivalNanoseconds = 0, lateWakeNanoseconds = 0;
    std::uint64_t lateSocketWriteNanoseconds = 0;
    std::uint64_t appliedCompensationNanoseconds = 0;

    void observeWrite(Clock::time_point began, Clock::time_point ended) {
        writeBegan_ = began;
        writeEnded_ = ended;
    }
    std::int64_t firstAdmissionNanoseconds = 0, lastAdmissionNanoseconds = 0;

    template<class Cancel, class Now, class Sleep>
    common::Status beforeSend(std::size_t bytes, Cancel cancel, Now now, Sleep sleep) {
        if (!rate_) return common::Status::ok();
        if (!bytes || bytes > kMaximumAdmissionBytes || rate_ > kRate)
            return common::Status::invalidArgument("invalid sender pacing admission");
        if (taskBudget_) return beforeSharedSend(bytes, cancel, now, sleep);
        auto status = cancel();
        if (!status.isOk()) return status;
        auto current = now();
        const auto began = current;
        const auto deadline = frames ? next_ : current + firstAdmissionDelay_;
        const bool waiting = current < deadline;
        while (current < deadline) {
            const auto delay = std::min(deadline - current,
                std::chrono::duration_cast<Clock::duration>(std::chrono::milliseconds(1)));
            ++sleepCalls;
            if constexpr (std::is_void_v<std::invoke_result_t<Sleep, Clock::duration>>) {
                sleep(delay);
            } else {
                status = sleep(delay);
                if (!status.isOk()) return status;
            }
            status = cancel();
            if (!status.isOk()) return status;
            current = now();
        }
        if (waiting) {
            ++waits;
            waitNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(current - began).count();
        }
        auto correction = std::chrono::nanoseconds::zero();
        if (frames) {
            requiredSpacingNanoseconds += previousInterval_;
            appliedCompensationNanoseconds += previousCorrection_.count();
            if (current < next_) ++spacingViolations;
            // Classify time beyond the required interval. The first frame has no preceding interval.
            const auto late = std::chrono::duration_cast<std::chrono::nanoseconds>(
                current - deadline).count();
            if (waiting) {
                lateWakeNanoseconds += late;
                if (compensateTimerWake_ && late <= 20000)
                    correction = std::chrono::nanoseconds(late);
            } else {
                lateArrivalNanoseconds += late;
                const auto overlapStart = std::max(deadline, writeBegan_);
                const auto overlapEnd = std::min(current, writeEnded_);
                if (overlapStart < overlapEnd) {
                    lateSocketWriteNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
                        overlapEnd - overlapStart).count();
                }
            }
        }
        const auto at = std::chrono::duration_cast<std::chrono::nanoseconds>(current.time_since_epoch()).count();
        if (!frames) firstAdmissionNanoseconds = at;
        lastAdmissionNanoseconds = at;
        ++frames;
        wireBytes += bytes; // Attempts include a subsequent failed socket write.
        previousInterval_ = (bytes * 1000000000ULL + rate_ - 1) / rate_;
        // Carry only the last short timer overshoot. The previous admission
        // can shorten one interval by at most one eighth of its nominal duration.
        const auto interval = std::chrono::nanoseconds(previousInterval_);
        previousCorrection_ = std::min(correction, interval / 8);
        next_ = current + interval - previousCorrection_;
        return common::Status::ok();
    }
    template<class Cancel>
    common::Status beforeSend(std::size_t bytes, Cancel cancel) {
        return beforeSend(bytes, cancel, [] { return Clock::now(); },
            [&](Clock::duration delay) { return waitTimer(delay, cancel); });
    }

 private:
    template<class Cancel, class Now, class Sleep>
    common::Status beforeSharedSend(std::size_t bytes, Cancel& cancel, Now& now, Sleep& sleep) {
        const auto began = now();
        const auto interval = (bytes * 1000000000ULL + kTaskRate - 1) / kTaskRate;
        bool waited = false;
        while (true) {
            auto status = cancel();
            if (!status.isOk()) return status;
            Clock::duration delay;
            {
                std::lock_guard lock(taskBudget_->mutex_);
                const auto current = now();
                if (current >= taskBudget_->next_) {
                    // A late sender starts from this admission. Idle time cannot accumulate credit.
                    taskBudget_->next_ = current + std::chrono::nanoseconds(interval);
                    if (waited) {
                        ++waits;
                        waitNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
                            current - began).count();
                    }
                    const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        current.time_since_epoch()).count();
                    if (!frames) firstAdmissionNanoseconds = stamp;
                    lastAdmissionNanoseconds = stamp;
                    ++frames;
                    wireBytes += bytes;
                    requiredSpacingNanoseconds += interval;
                    return common::Status::ok();
                }
                delay = taskBudget_->next_ - current;
            }
            waited = true;
            ++sleepCalls;
            if constexpr (std::is_void_v<std::invoke_result_t<Sleep, Clock::duration>>) {
                sleep(delay);
            } else {
                status = sleep(delay);
                if (!status.isOk()) return status;
            }
        }
    }

    template<class Cancel>
    common::Status waitTimer(Clock::duration delay, Cancel cancel) {
        // One lazy, blocking timer per lane. No task/thread timer-slack changes.
        if (!timer_.isValid()) {
            const int fd = ::timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
            if (fd < 0) return common::Status::systemError("sender timerfd_create failed", errno);
            timer_.reset(fd);
            ++timerFdCreates;
        }
        const auto ns = std::max<std::int64_t>(1,
            std::chrono::duration_cast<std::chrono::nanoseconds>(delay).count());
        itimerspec timer{};
        timer.it_value.tv_sec = ns / 1000000000;
        timer.it_value.tv_nsec = ns % 1000000000;
        ++timerArmCalls;
        if (::timerfd_settime(timer_.get(), 0, &timer, nullptr) != 0)
            return common::Status::systemError("sender timerfd_settime failed", errno);
        for (;;) {
            std::uint64_t expirations = 0;
            ++timerReadCalls;
            const auto count = ::read(timer_.get(), &expirations, sizeof(expirations));
            if (count < 0) {
                const int error = errno;
                if (error != EINTR)
                    return common::Status::systemError("sender timerfd read failed", error);
                const auto status = cancel();
                if (!status.isOk()) return status;
                continue; // Still wait for the same armed deadline.
            }
            if (count != sizeof(expirations) || !expirations)
                return common::Status::systemError("sender timerfd short expiration read", EIO);
            return common::Status::ok();
        }
    }
    UniqueFd timer_;
    std::uint64_t rate_, previousInterval_ = 0;
    Clock::duration firstAdmissionDelay_;
    TaskBudget* taskBudget_;
    bool compensateTimerWake_;
    std::chrono::nanoseconds previousCorrection_{};
    Clock::time_point next_{};
    Clock::time_point writeBegan_ = Clock::time_point::min();
    Clock::time_point writeEnded_ = Clock::time_point::min();
};

} // namespace cpnetflux::core::io::detail
