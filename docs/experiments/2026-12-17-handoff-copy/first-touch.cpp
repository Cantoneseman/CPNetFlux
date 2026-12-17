// CPNetFlux local tmpfs mechanism control. This is not a network benchmark.
// Build from the repository root with the command recorded in README.md.
#include "cpnetflux/core/io/receive_handoff.h"
#include <barrier>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
namespace locality = cpnetflux::core::io::receive_locality;
constexpr std::size_t lanes = 8, frame = 256ULL << 10;
constexpr long tmpfsMagic = 0x01021994;
void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "CPNetFlux first-touch control failed %s errno=%d\n", message, errno);
        std::exit(2);  // All payloads are anonymous O_TMPFILEs, also on failure.
    }
}
std::uint64_t number(const char* text) {
    std::uint64_t value = 0;
    const char* end = text + std::strlen(text);
    const auto result = std::from_chars(text, end, value);
    check(result.ec == std::errc{} && result.ptr == end, "invalid numeric argument");
    return value;
}
double seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}
double cpu(timeval t) { return static_cast<double>(t.tv_sec) + t.tv_usec * 1e-6; }
struct Lane {
    std::vector<unsigned char> block = std::vector<unsigned char>(frame);
    unsigned char* mapping = nullptr;
    std::uint64_t cursor = 0;
    unsigned yields = 0;
    int beginNode = -1, endNode = -1;
};
void unmap(std::array<Lane, lanes>& state, std::size_t part) {
    for (auto& lane : state) {
        check(!munmap(lane.mapping, part), "munmap");
        lane.mapping = nullptr;
    }
}
void map(int fd, std::array<Lane, lanes>& state, std::size_t part) {
    for (std::size_t i = 0; i < lanes; ++i) {
        auto p = mmap(nullptr, part, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                      static_cast<off_t>(i * part));
        check(p != MAP_FAILED, "mmap");
        state[i].mapping = static_cast<unsigned char*>(p);
    }
}
}  // namespace

int main(int argc, char** argv) {
    check(argc == 3, "usage cpnetflux-first-touch-control bytes rounds");
    const auto bytes = number(argv[1]), rounds = number(argv[2]);
    check(bytes >= lanes * frame && bytes <= (16ULL << 30) &&
          bytes % (lanes * frame) == 0 && rounds > 0 && rounds <= 10, "bounds");
    struct statfs fs {};
    struct statvfs space {};
    check(!statfs("/dev/shm", &fs) && fs.f_type == tmpfsMagic, "ordinary tmpfs required");
    check(!statvfs("/dev/shm", &space) &&
          space.f_bavail * space.f_frsize >= bytes + (256ULL << 20), "tmpfs capacity");
    std::ifstream memory("/proc/meminfo");
    std::string key, rest;
    std::uint64_t available = 0;
    while (memory >> key) {
        if (key == "MemAvailable:") { memory >> available; break; }
        std::getline(memory, rest);
    }
    check(available * 1024 >= 2 * bytes, "available-memory safety margin");
    const auto part = static_cast<std::size_t>(bytes / lanes);
    for (std::uint64_t round = 0; round < rounds; ++round) {
        const auto roundStart = Clock::now();
        const auto setupStart = Clock::now();
        const int fd = open("/dev/shm", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
        check(fd >= 0 && !ftruncate(fd, static_cast<off_t>(bytes)), "create sparse tmpfs file");
        std::array<Lane, lanes> state;
        locality::HandoffPool pool(lanes);
        map(fd, state, part);
        const double setup = seconds(setupStart);
        unsigned passIndex = 0;
        for (const char* pass : {"first", "resident", "remap"}) {
            double remap = 0;
            if (passIndex == 2) {
                const auto start = Clock::now();
                unmap(state, part);
                map(fd, state, part);
                remap = seconds(start);
            }
            for (std::size_t i = 0; i < lanes; ++i) {
                auto& lane = state[i];
                lane.cursor = 0;
                lane.yields = 0;
                lane.beginNode = lane.endNode = -1;
                for (std::size_t j = 0; j < frame; ++j)
                    lane.block[j] = static_cast<unsigned char>((i*37 + j*13 + round*17 + passIndex*29) % 251);
            }
            std::barrier start(lanes + 1);
            std::vector<std::thread> controllers;
            std::array<bool, lanes> ok {};
            controllers.reserve(lanes);
            for (std::size_t i = 0; i < lanes; ++i) controllers.emplace_back([&, i] {
                start.arrive_and_wait();
                locality::HandoffCursor cursor;
                double wait = 0;
                auto& lane = state[i];
                auto result = pool.run([&] {
                    if (!lane.cursor) lane.beginNode = locality::currentNode();
                    while (lane.cursor < part) {
                        std::memcpy(lane.mapping + lane.cursor, lane.block.data(), frame);
                        lane.cursor += frame;
                        if (cursor.afterFrame(frame, locality::currentNode)) {
                            lane.endNode = locality::currentNode();
                            return cpnetflux::common::Status::ok();
                        }
                    }
                    lane.endNode = locality::currentNode();
                    return cpnetflux::common::Status::ok();
                }, cursor, wait, std::nullopt);
                lane.yields = cursor.yields;
                ok[i] = result.isOk() && lane.cursor == part;
            });
            rusage before {}, after {};
            check(!getrusage(RUSAGE_SELF, &before), "getrusage before");
            const auto writeStart = Clock::now();
            start.arrive_and_wait();
            for (auto& thread : controllers) thread.join();
            const double write = seconds(writeStart);
            check(!getrusage(RUSAGE_SELF, &after), "getrusage after");
            check(std::all_of(ok.begin(), ok.end(), [](bool value) { return value; }), "write completion");
            // Verification uses pread, so it does not pre-install destination PTEs.
            const auto verifyStart = Clock::now();
            std::vector<unsigned char> buffer(frame);
            for (std::size_t i = 0; i < lanes; ++i)
                for (std::size_t j = 0; j < part; j += frame) {
                    std::size_t done = 0;
                    while (done < frame) {
                        const auto got = pread(fd, buffer.data() + done, frame - done,
                                               static_cast<off_t>(i*part + j + done));
                        if (got < 0 && errno == EINTR) continue;
                        check(got > 0, "verification pread");
                        done += static_cast<std::size_t>(got);
                    }
                    check(buffer == state[i].block, "full-content mismatch");
                }
            const double verify = seconds(verifyStart);
            unsigned yields = 0;
            for (const auto& lane : state) yields += lane.yields;
            std::printf("{\"round\":%llu,\"pass\":\"%s\",\"bytes\":%llu,\"lanes\":8,"
                        "\"frame_bytes\":262144,\"pool_candidates\":%u,\"preferred_node\":%d,"
                        "\"setup_seconds\":%.9f,\"remap_seconds\":%.9f,\"write_seconds\":%.9f,"
                        "\"write_gbps\":%.6f,\"minor_faults\":%ld,\"major_faults\":%ld,"
                        "\"user_seconds\":%.6f,\"system_seconds\":%.6f,"
                        "\"verify_seconds\":%.9f,\"verified_bytes\":%llu,\"handoffs\":%u,\"nodes\":[",
                        static_cast<unsigned long long>(round), pass,
                        static_cast<unsigned long long>(bytes), pool.size(), pool.preferred(),
                        setup, remap, write, bytes*8e-9/write,
                        after.ru_minflt-before.ru_minflt, after.ru_majflt-before.ru_majflt,
                        cpu(after.ru_utime)-cpu(before.ru_utime), cpu(after.ru_stime)-cpu(before.ru_stime),
                        verify, static_cast<unsigned long long>(bytes), yields);
            for (std::size_t i = 0; i < lanes; ++i)
                std::printf("%s[%d,%d]", i ? "," : "", state[i].beginNode, state[i].endNode);
            std::puts("],\"verified\":true}");
            std::fflush(stdout);
            ++passIndex;
        }
        unmap(state, part);
        check(!close(fd), "close anonymous file");
        std::printf("{\"round\":%llu,\"round_seconds_with_verification\":%.9f,\"cleanup\":true}\n",
                    static_cast<unsigned long long>(round), seconds(roundStart));
        std::fflush(stdout);
    }
}
