// Eight unpinned threads. The active arrays exceed LLC capacity by design.
#include <algorithm>
#include <barrier>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>
using Clock = std::chrono::steady_clock;
int main() {
    const auto origin = Clock::now();
    auto now = [&] { return std::chrono::duration<double>(Clock::now()-origin).count(); };
    constexpr unsigned lanes=8;
    constexpr size_t bytes=512ull<<20;
    constexpr size_t count=bytes/sizeof(std::uint64_t);
    std::barrier barrier(lanes+1);
    unsigned nodes[lanes]{};
    std::uint64_t checks[lanes]{};
    std::vector<std::jthread> jobs;
    for (unsigned l=0;l<lanes;++l) jobs.emplace_back([&,l] {
        auto *p=static_cast<std::uint64_t*>(mmap(nullptr,bytes*2,PROT_READ|PROT_WRITE,
                                      MAP_PRIVATE|MAP_ANONYMOUS,-1,0));
        if (p==MAP_FAILED) std::abort();
        auto *q=p+count;
        for (size_t i=0;i<count;++i) p[i]=i+l;
        std::memset(q,1,bytes);
        barrier.arrive_and_wait();
        for (int k=0;k<9;++k) {
            barrier.arrive_and_wait();
            auto start=Clock::now();
            size_t n=0;
            std::uint64_t sum=0;
            do {
                if (k%3==0) {
                    for (size_t i=0;i<count;++i) sum+=p[i];
                } else if (k%3==1) {
                    std::memset(q,static_cast<int>(n+1),bytes);
                } else std::memcpy(q,p,bytes);
                asm volatile("" : : "r"(p),"r"(q) : "memory");
                ++n;
            } while(Clock::now()-start<std::chrono::milliseconds(1350));
            if (k%3==0 && sum!=n*(count*(count-1)/2+count*l)) std::abort();
            if (k%3==1 && (q[0]&255)!=(n&255)) std::abort();
            if (k%3==2 && q[count-1]!=p[count-1]) std::abort();
            checks[l]=n;
            syscall(SYS_getcpu,nullptr,&nodes[l],nullptr);
            barrier.arrive_and_wait();
        }
        munmap(p,bytes*2);
    });
    barrier.arrive_and_wait();
    for (int k=0;k<9;++k) {
        std::this_thread::sleep_for(std::chrono::milliseconds(180));
        auto start=now();
        barrier.arrive_and_wait();
        barrier.arrive_and_wait();
        auto end=now();
        std::uint64_t n=0;
        for (auto x:checks) n+=x;
        std::printf("%s,%d,%.9f,%.9f,%.6f,%ld\n",k%3==0?"read":k%3==1?"write":"copy",
                    k/3,start,end,n*0.5/(end-start),std::count(nodes,nodes+lanes,0u));
    }
}
