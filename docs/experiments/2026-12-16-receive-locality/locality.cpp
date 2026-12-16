// CPNetFlux local tmpfs first-touch probe. No affinity or memory policy changes.
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

using Clock = std::chrono::steady_clock;
constexpr unsigned lanes = 8, mib = 1U<<20, frame = mib/4, window = 64*mib;
constexpr size_t bytes = 2UL<<30, slice = bytes/lanes;
void check(bool ok) { if(!ok){ perror("tmpfs"); std::exit(1); } }
int node() {
    unsigned n=0;
    return ::syscall(SYS_getcpu,nullptr,&n,nullptr) ? -1 : int(n);
}
int main() {
    struct statvfs st{};
    check(statvfs("/dev/shm",&st)==0 && st.f_bavail*st.f_frsize>=3*bytes);
    std::array<std::vector<unsigned char>,lanes> src;
    for(unsigned i=0;i<lanes;++i){
        src[i].resize(frame);
        for(unsigned j=0;j<frame;++j) src[i][j]=(i*53+j*11+17)%251;
    }
    puts("rep,mode,candidates,init0,init1,samples0,samples1,seconds,sys,gbps,verified");
    std::array<int,5> order{0,1,2,3,4};
    for(int rep=0;rep<5;rep++) {
        std::rotate(order.begin(),order.begin()+2,order.end());
        for(int mode:order) {
            auto t=Clock::now();
            rusage a{}, b{};
            getrusage(RUSAGE_SELF,&a);
            int fd=open("/dev/shm",O_TMPFILE|O_RDWR|O_CLOEXEC,0600);
            check(fd>=0 && ftruncate(fd,bytes)==0);
            const int count=mode==0?lanes:24;
            std::barrier ready(count+1), go(count+1);
            std::array<int,24> start{},idx{};
            idx.fill(-1);
            std::array<std::array<unsigned,2>,lanes> freq{};
            std::vector<std::thread> pool;
            for(int j=0;j<count;j++) pool.emplace_back([&,j]{
                start[j]=node();
                ready.arrive_and_wait();
                go.arrive_and_wait();
                int i=idx[j];
                if(i<0)return;
                for(size_t w=0;w<slice;w+=window){
                    auto* dest=(unsigned char*)mmap(nullptr,window,PROT_READ|PROT_WRITE,MAP_SHARED,fd,i*slice+w);
                    check(dest!=MAP_FAILED);
                    for(unsigned f=0;f<window;f+=frame){
                        int n=node();
                        if(n==0||n==1)freq[i][n]++;
                        if(mode==4 && f%(4*mib)==0)
                            check(madvise(dest+f,4*mib,MADV_POPULATE_WRITE)==0);
                        memcpy(dest+f,src[i].data(),frame);
                    }
                    check(!munmap(dest,window));
                }
            });
            ready.arrive_and_wait();
            int n0=std::count(start.begin(),start.begin()+count,0);
            int prefer=(n0>=count-n0?0:1),chosen=0;
            std::array<int,2> initial{};
            auto pick=[&](int j){
                idx[j]=chosen++;
                if(start[j]>=0 && start[j]<2)initial[start[j]]++;
            };
            if(mode==2||mode==4){
                for(int j=0;j<count&&chosen<8;j++)if(start[j]==prefer)pick(j);
            }else if(mode==3){
                for(int j=0;j<count&&chosen<8;j++)
                    if(start[j]>=0 && start[j]<2 && initial[start[j]]<4)pick(j);
            }
            for(int j=0;j<count&&chosen<8;j++)if(idx[j]<0)pick(j);
            go.arrive_and_wait();
            for(auto& th:pool)th.join();
            getrusage(RUSAGE_SELF,&b);
            auto sec=std::chrono::duration<double>(Clock::now()-t).count();
            std::array<unsigned,2> sum{};
            std::vector<unsigned char> verify(frame);
            for(unsigned i=0;i<lanes;i++){
                for(unsigned n=0;n<2;n++)sum[n]+=freq[i][n];
                for(size_t f=0;f<slice;f+=frame)
                    check(pread(fd,verify.data(),frame,i*slice+f)==frame && verify==src[i]);
            }
            check(close(fd)==0);
            double sys=(b.ru_stime.tv_sec-a.ru_stime.tv_sec)+(b.ru_stime.tv_usec-a.ru_stime.tv_usec)*1e-6;
            printf("%d,%d,%d,%d,%d,%u,%u,%.6f,%.6f,%.3f,1\n",rep,mode,count,initial[0],initial[1],sum[0],sum[1],sec,sys,bytes*8e-9/sec);
            fflush(stdout);
        }
    }
}
