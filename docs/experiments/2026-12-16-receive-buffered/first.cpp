// CPNetFlux local tmpfs controls for first allocation, page-table faults and overwrite.
// Build on R770-1 with g++ -std=c++20 -O3 -pthread first.cpp -o "$D/first"
#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <thread>
#include <unistd.h>
#include <vector>

using Clock = std::chrono::steady_clock;
constexpr size_t lanes = 8, frame = 256ul << 10, part = 128ul << 20, bytes = part * lanes;
void check(bool value) {
    if (!value) { std::perror("CPNetFlux first write"); std::exit(2); }
}
int main() {
    struct statvfs st{};
    check(!statvfs("/dev/shm", &st) && st.f_bavail * st.f_frsize >= bytes * 4);
    std::array<std::vector<unsigned char>, lanes> blocks;
    for (size_t i=0; i<lanes; ++i) {
        blocks[i].resize(frame);
        for (size_t j=0; j<frame; ++j) blocks[i][j] = (i*37+j*13+1)%251;
    }
    std::puts("round,files,pass,seconds,gbps,minor_faults,user_s,sys_s,verified");
    for (int rep=0; rep<5; ++rep) for (int order=0; order<2; ++order) {
        const bool multi = (order+rep)%2;
        const size_t files = multi ? lanes : 1;
        std::array<int, lanes> fd{};
        for (size_t i=0; i<files; ++i) {
            fd[i]=open("/dev/shm",O_TMPFILE|O_RDWR|O_CLOEXEC,0600);
            check(fd[i]>=0 && !ftruncate(fd[i], multi ? part : bytes));
        }
        std::array<unsigned char*, lanes> ptr{};
        for (const char* pass : {"first","resident","remap"}) {
            if (std::strcmp(pass, "resident")) {
                for (size_t i=0; i<lanes; ++i) {
                    if (ptr[i]) check(!munmap(ptr[i],part));
                    ptr[i] = static_cast<unsigned char*>(mmap(nullptr, part, PROT_READ|PROT_WRITE, MAP_SHARED,
                                                            fd[multi?i:0], multi ? 0 : part*i));
                    check(ptr[i]!=MAP_FAILED);
                }
            }
            // Change every byte between passes to detect stale content.
            for (auto& b:blocks) for (auto& c:b) c+=11;
            std::barrier start(lanes+1);
            std::vector<std::thread> workers;
            for (size_t i=0; i<lanes; ++i) workers.emplace_back([&,i] {
                start.arrive_and_wait();
                for (size_t j=0; j<part; j+=frame) memcpy(ptr[i]+j,blocks[i].data(),frame);
            });
            rusage a{}, b{};
            check(!getrusage(RUSAGE_SELF, &a));
            const auto begin=Clock::now();
            start.arrive_and_wait();
            for (auto& w:workers) w.join();
            double elapsed=std::chrono::duration<double>(Clock::now()-begin).count();
            check(!getrusage(RUSAGE_SELF, &b));
            auto time=[](timeval v){ return v.tv_sec+v.tv_usec*1e-6; };
            std::vector<unsigned char> buf(frame);
            for (size_t i=0; i<lanes; ++i) for (size_t j=0; j<part; j+=frame) {
                check(pread(fd[multi?i:0],buf.data(),frame,(multi?0:i*part)+j)==ssize_t(frame));
                check(buf==blocks[i]);
            }
            std::printf("%d,%zu,%s,%.8f,%.3f,%ld,%.6f,%.6f,1\n",rep,files,pass,elapsed,
                        bytes*8e-9/elapsed,b.ru_minflt-a.ru_minflt,
                        time(b.ru_utime)-time(a.ru_utime),time(b.ru_stime)-time(a.ru_stime));
            std::fflush(stdout);
        }
        for (auto p:ptr) check(!munmap(p,part));
        for (size_t i=0; i<files; ++i) check(!close(fd[i]));
    }
}
