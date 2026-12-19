// Local CPNetFlux diagnostic. One complete tmpfs image is required in every arm.
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/vfs.h>
#include <linux/magic.h>
#include <fcntl.h>
#include <unistd.h>
#include <sched.h>
#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <thread>
#include <tuple>
#include <vector>

namespace {
constexpr size_t lanes = 8, frame = 256 << 10, stripe = 2 << 20;
constexpr const char* names[] = {"block", "interleave", "local", "merge"};
using Clock = std::chrono::steady_clock;

void require(bool good, const char* why) {
    if (!good) { std::fprintf(stderr, "CPNetFlux layout: %s\n", why); std::exit(1); }
}

struct Image {
    int fd = -1;
    unsigned char* p = nullptr;
    size_t bytes = 0;
    void create(size_t size) {
        fd = open("/dev/shm", O_TMPFILE | O_RDWR | O_CLOEXEC, 0600);
        require(fd >= 0 && ftruncate(fd, size) == 0, "open");
        bytes = size;
        p = static_cast<unsigned char*>(mmap(nullptr, bytes, PROT_READ|PROT_WRITE, MAP_SHARED, fd, 0));
        require(p != MAP_FAILED, "map");
    }
    void release() {
        require(munmap(p, bytes) == 0 && close(fd) == 0, "release");
    }
};

struct Usage {
    rusage u{};
    void sample() { require(getrusage(RUSAGE_THREAD, &u) == 0, "usage"); }
    double cpu() const {
        return u.ru_utime.tv_sec + u.ru_stime.tv_sec + 1e-6*(u.ru_utime.tv_usec+u.ru_stime.tv_usec);
    }
};

void trial(int round, int position, int layout, bool sync, size_t length) {
    const size_t size = lanes * length;
    struct statfs fs{};
    require(statfs("/dev/shm",&fs)==0 && fs.f_type==TMPFS_MAGIC &&
            fs.f_bavail*fs.f_bsize > 3*size, "tmpfs");
    Image final;
    std::array<Image,lanes> files;
    std::array<size_t,lanes> rank{};
    std::array<unsigned,lanes> cpu{}, node{};
    std::array<Usage,lanes> a{}, b{}, c{};
    std::array<std::thread,lanes> workers;
    std::array<Clock::time_point,3> t{};
    unsigned phase = 0;
    std::barrier gate(lanes,[&]() noexcept {
        if (!phase) {
            std::array<size_t,lanes> ids{};
            std::iota(ids.begin(),ids.end(),0);
            if (layout==2) {
                std::sort(ids.begin(),ids.end(),[&](size_t x,size_t y) {
                    return std::tie(node[x],cpu[x],x)<std::tie(node[y],cpu[y],y);
                });
            }
            for (size_t k=0;k<lanes;++k) rank[ids[k]]=k;
        }
        t[phase++]=Clock::now();
    });
    auto start=Clock::now();
    final.create(size);
    if (layout==3) for (auto& f:files) f.create(size);
    for (size_t i=0;i<lanes;++i) {
        workers[i]=std::thread([&,i] {
            std::vector<unsigned char> block(frame,0x5a);
            require(getcpu(&cpu[i],&node[i])==0,"getcpu");
            gate.arrive_and_wait();
            a[i].sample();
            auto* p=layout==3 ? files[i].p : final.p;
            for (size_t j=0;j<length;j+=stripe) {
                const size_t base=layout==1 ? j*lanes+i*stripe : rank[i]*length+j;
                for (size_t off=base;off<base+stripe;off+=frame) {
                    if (sync) require(madvise(p+off,frame,MADV_POPULATE_WRITE)==0,"populate");
                    std::memcpy(block.data(),&off,sizeof(off));
                    std::memcpy(p+off,block.data(),frame);
                }
            }
            b[i].sample();
            gate.arrive_and_wait();
            if (layout==3) {
                const size_t off=i*length;
                std::memcpy(final.p+off,p+off,length);
            }
            c[i].sample();
            gate.arrive_and_wait();
        });
    }
    for (auto& w:workers) w.join();
    if (layout==3) for (auto& f:files) f.release();
    require(fsync(final.fd)==0,"sync");
    const auto done=Clock::now();
    std::vector<unsigned char> expected(frame,0x5a);
    for (size_t j=0;j<size;j+=frame) {
        std::memcpy(expected.data(),&j,sizeof(j));
        require(std::memcmp(final.p+j,expected.data(),frame)==0,"verify");
    }
    const auto verified=Clock::now();
    final.release();
    auto seconds=[](auto x,auto y) { return std::chrono::duration<double>(y-x).count(); };
    for (size_t i=0;i<lanes;++i) {
        std::printf("%d,%d,%s,%s,%zu,%zu,%zu,%u,%u,%.9f,%.9f,%.9f,%.9f,%.6f,%.6f,%ld,%ld,%ld\n",
            round,position,names[layout],sync?"sync":"direct",size,i,rank[i],cpu[i],node[i],
            seconds(t[0],t[1]),layout==3?seconds(t[1],t[2]):0.,seconds(start,done),seconds(done,verified),
            b[i].cpu()-a[i].cpu(),c[i].cpu()-b[i].cpu(),b[i].u.ru_minflt-a[i].u.ru_minflt,
            c[i].u.ru_minflt-b[i].u.ru_minflt,c[i].u.ru_majflt-a[i].u.ru_majflt);
    }
    std::fflush(stdout);
}
}

int main(int argc,char** argv) {
    const bool smoke=argc==2 && std::strcmp(argv[1],"--smoke")==0;
    require((argc==1 || smoke || argc==3) && sysconf(_SC_PAGESIZE)==4096,"arguments");
    constexpr int order[4][4]={{0,1,3,2},{1,2,0,3},{2,3,1,0},{3,0,2,1}};
    std::puts("round,pos,layout,mode,bytes,thread,rank,cpu,node,write_s,merge_s,total_s,verify_s,write_cpu,merge_cpu,minor,merge_minor,major");
    for (int r=0;r<(argc==1?4:1);++r) {
        for (int m=0;m<2;++m) {
            for (int p=0;p<4;++p) {
                const int layout=order[r][p];
                const bool sync=(r+m)%2;
                if (argc==3 && (std::strcmp(argv[1],names[layout]) || std::strcmp(argv[2],sync?"sync":"direct"))) continue;
                trial(r,p,layout,sync,smoke ? 4<<20 : 256<<20);
            }
        }
    }
}
