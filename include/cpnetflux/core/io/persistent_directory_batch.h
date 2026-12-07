#pragma once
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "cpnetflux/core/io/dynamic_file_queue.h"

namespace cpnetflux::core::io {
// One authenticated directory batch; channel sockets remain owned by their connection threads.
class PersistentDirectoryBatch {
 public:
    PersistentDirectoryBatch(std::uint32_t total, std::uint32_t channels,
                             bool managedOwnership = false);
    ~PersistentDirectoryBatch();
    [[nodiscard]] common::Status attach(std::uint32_t channel);
    void bind(std::uint32_t channel, int controlFd, int dataFd, bool ready = true,
              std::function<void()> dataShutdown = {});
    void markDataActive(std::uint32_t channel);
    void unbind(std::uint32_t channel, int expectedControlFd = -1);
    // Mark one channel transport-dead while preserving healthy channels and
    // committed ranges. The same channel may attach again to resume missing work.
    [[nodiscard]] common::Status failChannel(std::uint32_t channel, const common::Status& status);
    [[nodiscard]] common::Status waitReady(std::uint32_t channel, std::chrono::milliseconds timeout);
    // Called only after old transport IO is quiescent, before queue redispatch.
    // Removes this exact work identity without detaching a possibly reattaching lane.
    [[nodiscard]] common::Status releaseFailedWork(std::uint32_t channel,
        const PersistentFileIdentity& id);
    [[nodiscard]] common::Status fileEvent(std::uint32_t channel, const PersistentFileIdentity& id,
                                          const common::Status& status, bool complete);
    [[nodiscard]] common::Status finish(std::uint32_t channel, std::chrono::milliseconds timeout);
    void cancel(const common::Status& status);
    [[nodiscard]] common::Status status();
    [[nodiscard]] bool allChannelsDetached();
    [[nodiscard]] bool completeAndDetached();
 private:
    struct Channel {
        bool attached = false, ready = false, done = false, failed = false;
        bool dataDisconnected = false;
        bool dataActive = false;
        int control = -1, data = -1;
        std::function<void()> dataShutdown;
    };
    struct File {
        PersistentFileIdentity id;
        std::uint32_t owner;
        std::uint64_t rangeCount = 0;
        std::unordered_set<std::uint64_t> ranges;
        bool done = false;
        struct Lease { std::uint32_t owner; PersistentFileIdentity id; };
        std::unordered_map<std::uint64_t, Lease> leases;
    };
    common::Status wait(bool finishing, std::chrono::milliseconds timeout, std::uint32_t observingChannel);
    void failLocked(const common::Status& status);
    void failChannelLocked(std::uint32_t channel, const common::Status& status);
    void releaseChannelLeasesLocked(std::uint32_t channel);
    void checkConnectionsLocked();
    std::mutex mutex_;
    std::condition_variable changed_;
    std::thread monitor_;
    bool stopped_ = false, finished_ = false;
    const bool managedOwnership_;
    std::vector<Channel> channels_;
    std::unordered_map<std::uint32_t, File> files_;
    std::unordered_set<std::string> paths_, transfers_;
    std::uint32_t total_, completed_ = 0;
    common::Status status_ = common::Status::ok();
};
}  // namespace cpnetflux::core::io
