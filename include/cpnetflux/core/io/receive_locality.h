#pragma once

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cerrno>
#include <cstdint>
#include <mutex>
#include <new>
#include <span>
#include <system_error>
#include <thread>
#include <vector>
#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace cpnetflux::core::io::receive_locality {

// A hint about where the caller is executing. Never change its affinity or
// memory policy. Linux may move this thread immediately after sampling.
inline int currentNode() noexcept {
#if defined(__linux__) && defined(SYS_getcpu)
    unsigned node = 0;
    if (::syscall(SYS_getcpu, nullptr, &node, nullptr) == 0)
        return static_cast<int>(node);
#endif
    return -1;
}

constexpr unsigned maxLanes = 8;
constexpr unsigned maxCandidates = 3 * maxLanes;
using Assignment = std::array<int, maxCandidates>;

// Stable lane numbering even when the preferred group is too small. Unknown
// locations are eligible to fill remaining lanes but never win a vote.
inline Assignment assign(std::span<const int> nodes, unsigned lanes, bool group) noexcept {
    Assignment result;
    result.fill(-1);
    if (nodes.size() > maxCandidates || lanes > nodes.size() || lanes > maxLanes) return result;
    int best = -1;
    std::size_t largest = 0;
    if (group) {
        for (auto n : nodes) {
            if (n < 0) continue;
            const auto count = static_cast<std::size_t>(std::count(nodes.begin(), nodes.end(), n));
            if (count > largest) { best = n; largest = count; }
        }
    }
    unsigned next = 0;
    if (best >= 0)
        for (std::size_t i = 0; i < nodes.size() && next < lanes; ++i)
            if (nodes[i] == best) result[i] = static_cast<int>(next++);
    for (std::size_t i = 0; i < nodes.size() && next < lanes; ++i)
        if (result[i] < 0) result[i] = static_cast<int>(next++);
    return result;
}

// All candidates wait until the controller has chosen the owners of the live
// sockets. Never run a partial set of lanes. Startup failure releases every
// waiter, including threads that have not reached the gate yet.
template<class Work>
int run(unsigned lanes, bool group, Work&& work) {
    if (!lanes || lanes > maxLanes) return EINVAL;
    std::array<int,maxCandidates> nodes{};
    Assignment choices;
    choices.fill(-1);
    std::mutex mutex;
    std::condition_variable ready, start;
    unsigned arrived = 0;
    bool released = false;
    std::vector<std::jthread> candidates;
    const auto count = lanes * 3;

    int error = 0;
    try {
        candidates.reserve(count);
        for (unsigned j = 0; j < count; ++j) {
            candidates.emplace_back([&, j] {
                const int node = currentNode();
                std::unique_lock lock(mutex);
                nodes[j] = node;
                ++arrived;
                ready.notify_one();
                start.wait(lock, [&] { return released; });
                const int lane = choices[j];
                const auto started = arrived;
                lock.unlock();
                if (lane >= 0) work(static_cast<unsigned>(lane), node, started);
            });
        }
    } catch (const std::system_error& e) {
        error = e.code().value() ? e.code().value() : EAGAIN;
    } catch (const std::bad_alloc&) {
        error = ENOMEM;
    }
    {
        std::unique_lock lock(mutex);
        if (candidates.size() >= lanes) {
            ready.wait(lock, [&] { return arrived == candidates.size(); });
            choices = assign(std::span(nodes).first(arrived), lanes, group);
            error = 0;
        }
        released = true;
    }
    start.notify_all();
    for (auto& thread : candidates) thread.join();
    return error;
}

}  // namespace cpnetflux::core::io::receive_locality
