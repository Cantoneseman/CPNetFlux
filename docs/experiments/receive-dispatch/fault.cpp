// Linux-only isolated serializer control. Start each sample in a fresh process.
#include "cpnetflux/checkpoint/download_manifest.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <semaphore>
#include <string>
#include <thread>
#include <vector>
#include <sys/resource.h>

using namespace cpnetflux;
using Clock = std::chrono::steady_clock;

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const int writers = std::atoi(argv[1]);
    const bool packed = std::atoi(argv[2]) == 1;
    if (writers != 1 && writers != 8) return 2;
    checkpoint::DownloadManifest m;
    m.transferId = "fault-bench";
    m.sourcePath = "/source";
    m.targetPath = "/dest";
    m.tempPath = "/dest.part";
    m.totalSize = 16ULL << 30;
    m.chunkSize = 1U << 20;
    m.state = checkpoint::ManifestState::Transferring;
    m.verifiedChunks.reserve(16384);
    checkpoint::DownloadManifestRecordCache cache(packed);
    constexpr unsigned steps = 96;
    std::array<std::binary_semaphore,8> go{std::binary_semaphore(0), std::binary_semaphore(0),
        std::binary_semaphore(0), std::binary_semaphore(0), std::binary_semaphore(0),
        std::binary_semaphore(0), std::binary_semaphore(0), std::binary_semaphore(0)};
    std::vector<std::thread> pool;
    for (int lane = 0; lane < writers; ++lane) {
        pool.emplace_back([&, lane] {
            for (unsigned step = lane; step < steps; step += writers) {
                go[lane].acquire();
                const unsigned limit = (step+1)*16384/steps;
                for (unsigned i = m.verifiedChunks.size(); i < limit; ++i) {
                    const auto slot = (i % 8)*2048 + i/8;
                    m.verifiedChunks.push_back({i, std::uint64_t(slot) << 20, m.chunkSize,
                        {checksum::ChecksumAlgorithm::Crc32c, i*19139u}});
                }
                std::sort(m.verifiedChunks.begin(),m.verifiedChunks.end(),
                    [](const auto& a, const auto& b) { return a.offset < b.offset; });
                m.updatedAtUnixNanos = limit;
                rusage before{}, after{};
                if (getrusage(RUSAGE_THREAD, &before)) std::abort();
                const auto begin = Clock::now();
                {
                    const auto data = checkpoint::serializeDownloadManifest(m, nullptr, &cache);
                    const double ms = std::chrono::duration<double, std::milli>(Clock::now()-begin).count();
                    if (!data.isOk() || getrusage(RUSAGE_THREAD, &after)) std::abort();
                    const auto& bytes = data.value();
                    std::fprintf(stderr, "%u,%zu,%ld,%ld,%.6f\n", step,bytes.size(),
                        after.ru_minflt-before.ru_minflt,after.ru_majflt-before.ru_majflt,ms);
                    if (std::fwrite(bytes.data(),1,bytes.size(),stdout) != bytes.size()) std::abort();
                }
                if (step+1 < steps) go[(step+1)%writers].release();
            }
        });
    }
    go[0].release();
    for (auto& thread : pool) thread.join();
    return std::fflush(stdout) ? 1 : 0;
}
