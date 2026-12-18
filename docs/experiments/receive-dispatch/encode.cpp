// Local serializer control. The two paths see exactly the same append sequence.
#include "cpnetflux/checkpoint/download_manifest.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>
using namespace cpnetflux;
using Clock = std::chrono::steady_clock;
int main() {
    std::puts("gib,rep,position,packed,saves,bytes,wall_ms,cpu_ms");
    for (unsigned gib : {8u, 16u}) {
        checkpoint::DownloadManifest m;
        m.transferId = "encoding-bench";
        m.sourcePath = "/source";
        m.targetPath = "/dest";
        m.tempPath = "/dest.part";
        m.totalSize = std::uint64_t(gib) << 30;
        m.chunkSize = 1U << 20;
        m.state = checkpoint::ManifestState::Transferring;
        std::vector<std::string> oracle;
        for (int rep = -1; rep < 8; ++rep) {
            for (int pos = 0; pos < 2; ++pos) {
                const bool packed = (rep >= 0 && rep % 2) != pos;
                checkpoint::DownloadManifestRecordCache cache(packed);
                m.verifiedChunks.clear();
                std::size_t bytes = 0, saves = 0;
                double wall = 0, cpu = 0;
                for (unsigned i = 0; i < gib * 1024u; ++i) {
                    const auto slot = (i % 8) * (gib * 128u) + i / 8;
                    m.verifiedChunks.push_back({i, std::uint64_t(slot) << 20, m.chunkSize,
                        {checksum::ChecksumAlgorithm::Crc32c, i * 19139u}});
                    if ((i+1)%256) continue;
                    std::sort(m.verifiedChunks.begin(),m.verifiedChunks.end(),
                        [](const auto& x, const auto& y) { return x.offset < y.offset; });
                    m.updatedAtUnixNanos = i;
                    const auto begin = Clock::now();
                    const auto c = std::clock();
                    const auto data = checkpoint::serializeDownloadManifest(m, nullptr, &cache);
                    cpu += 1000.0 * (std::clock() - c) / CLOCKS_PER_SEC;
                    wall += std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
                    if (!data.isOk()) std::abort();
                    if (rep < 0 && pos == 0) oracle.push_back(data.value());
                    if (data.value() != oracle.at(saves)) std::abort();
                    bytes += data.value().size();
                    ++saves;
                }
                if (rep >= 0) std::printf("%u,%d,%d,%d,%zu,%zu,%.6f,%.6f\n",
                    gib,rep,pos,int(packed),saves,bytes,wall,cpu);
            }
        }
    }
}
