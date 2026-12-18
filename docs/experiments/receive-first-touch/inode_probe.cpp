// CPNetFlux diagnostic only. No network or changes to any system setting.
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <fcntl.h>
#include <unistd.h>
#include <array>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {
constexpr size_t lanes = 8, frame = 256 << 10;
using Clock = std::chrono::steady_clock;

void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "CPNetFlux probe failed: %s\n", message);
        std::exit(EXIT_FAILURE);
    }
}

struct Snapshot {
    rusage usage{};
    Clock::time_point time;
    void sample() noexcept {
        check(getrusage(RUSAGE_SELF, &usage) == 0, "getrusage");
        time = Clock::now();
    }
    double cpu() const {
        return usage.ru_utime.tv_sec + usage.ru_stime.tv_sec +
               1e-6 * (usage.ru_utime.tv_usec + usage.ru_stime.tv_usec);
    }
};

void trial(int round, int position, unsigned arm, size_t length) {
    const bool split = arm & 1, prepare = arm & 2;
    struct statfs fs{};
    check(statfs("/dev/shm", &fs) == 0 && fs.f_type == TMPFS_MAGIC &&
          fs.f_bavail * fs.f_bsize > 3 * lanes * length, "tmpfs capacity");
    std::array<unsigned char*, lanes> dst{};
    std::array<int, lanes> files{};
    for (size_t i = 0; i < lanes; ++i) {
        if (split || !i) {
            files[i] = open("/dev/shm", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
            check(files[i] >= 0 && ftruncate(files[i], lanes * length) == 0, "temporary file");
        }
        // Separate VMAs in both cases, same offsets even with sparse private files.
        void* p = mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_SHARED,
                       files[split ? i : 0], i * length);
        check(p != MAP_FAILED, "mmap");
        dst[i] = static_cast<unsigned char*>(p);
    }
    std::array<Snapshot, 4> stamps{};
    unsigned index = 0;
    std::barrier gate(lanes, [&]() noexcept { stamps[index++].sample(); });
    std::array<std::thread, lanes> team;
    for (size_t i = 0; i < lanes; ++i) {
        team[i] = std::thread([&,i] {
            std::vector<unsigned char> block(frame);
            for (unsigned pass = 0; pass < 2; ++pass) {
                for (size_t j = 0; j < frame; ++j)
                    block[j] = static_cast<unsigned char>(j * 31 + i * 17 + pass * 97);
                gate.arrive_and_wait();
                for (size_t j = 0; j < length; j += frame) {
                    if (prepare && !pass)
                        check(madvise(dst[i]+j, frame, MADV_POPULATE_WRITE) == 0, "populate");
                    std::memcpy(block.data(), &j, sizeof(j));
                    std::memcpy(dst[i]+j, block.data(), frame);
                }
                gate.arrive_and_wait();
                // Verify every byte after both passes, outside the timed intervals.
                for (size_t j = 0; j < length; j += frame) {
                    std::memcpy(block.data(), &j, sizeof(j));
                    check(std::memcmp(dst[i]+j, block.data(), frame) == 0, "data mismatch");
                }
            }
        });
    }
    for (auto& t : team) t.join();
    for (size_t i = 0; i < lanes; ++i) {
        check(munmap(dst[i], length) == 0, "munmap");
        if (split || !i) check(close(files[i]) == 0, "close");
    }
    for (unsigned pass = 0; pass < 2; ++pass) {
        const auto& a = stamps[pass*2];
        const auto& b = stamps[pass*2+1];
        std::printf("%d,%d,%s,%u,%u,%zu,%.9f,%.6f,%ld,%ld\n", round, position,
                    prepare ? "sync" : "direct", split ? 8u : 1u, pass, length * lanes,
                    std::chrono::duration<double>(b.time - a.time).count(), b.cpu() - a.cpu(),
                    b.usage.ru_minflt - a.usage.ru_minflt, b.usage.ru_majflt - a.usage.ru_majflt);
    }
    std::fflush(stdout);
}
} // namespace

int main(int argc, char** argv) {
    const bool smoke = argc == 2 && std::strcmp(argv[1], "--smoke") == 0;
    check((argc == 1 || smoke) && sysconf(_SC_PAGESIZE) == 4096, "arguments or page size");
    constexpr unsigned order[4][4] = {{0,1,3,2}, {1,2,0,3}, {2,3,1,0}, {3,0,2,1}};
    std::puts("round,position,mode,files,pass,bytes,seconds,cpu,minor,major");
    for (int r = 0; r < (smoke ? 1 : 4); ++r)
        for (int p = 0; p < 4; ++p)
            trial(r, p, order[r][p], smoke ? 4 << 20 : 256 << 20);
}
