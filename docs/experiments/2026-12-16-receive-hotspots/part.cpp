// CPNetFlux ordinary tmpfs single-file partition cost. Linux, C++20.
#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <semaphore>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/resource.h>
#include <thread>
#include <unistd.h>
#include <linux/fs.h>
#include <vector>
using Clock = std::chrono::steady_clock;
constexpr size_t lanes=8, window=64ul<<20, frame=256ul<<10;
constexpr size_t bytes=2ul<<30, part=bytes/lanes;
void check(bool ok){if(!ok){perror("tmpfs probe");exit(2);}}
int temp(size_t count) {
    int fd=open("/dev/shm",O_TMPFILE|O_RDWR|O_CLOEXEC,0600);
    check(fd>=0 && ftruncate(fd,count)==0);
    return fd;
}
template<class Fn> void parallel(int count,Fn fn){
    std::barrier ready(count);
    std::vector<std::thread> workers;
    for(int i=0;i<count;i++)workers.emplace_back([&,i]{ready.arrive_and_wait();fn(i);});
    for(auto& t:workers)t.join();
}
double seconds(Clock::time_point a,Clock::time_point b){return std::chrono::duration<double>(b-a).count();}
int main(){
    struct statvfs st{};
    check(statvfs("/dev/shm",&st)==0 && st.f_bavail*st.f_frsize >= 3*bytes);
    std::array<std::vector<unsigned char>,lanes> blocks;
    for(size_t i=0;i<lanes;i++) {
        blocks[i].resize(frame);
        for(size_t j=0;j<frame;j++)blocks[i][j]=(i*37+j*13+1)%251;
    }
    {
        int a=temp(part),b=temp(bytes);
        check(pwrite(a,blocks[0].data(),frame,0)==frame);
        file_clone_range arg{a,0,frame,0};
        int rc=ioctl(b,FICLONERANGE,&arg);
        printf("FICLONERANGE rc=%d errno=%d\n",rc,rc?errno:0);
        close(a);close(b);
    }
    std::array<int,8> cases{8,-1,4,6,-4,2,3,5};
    for(int rep=0;rep<3;rep++){
        std::rotate(cases.begin(),cases.begin()+3,cases.end());
        for(int cap:cases) {
            bool shard=cap<0;
            std::counting_semaphore<8> permits(shard?8:cap);
            std::array<int,lanes> tmp{};
            const auto start=Clock::now();
            int final=temp(bytes);
            if(shard)for(auto& fd:tmp)fd=temp(part);
            parallel(lanes,[&](int i){
                for(size_t pos=0;pos<part;pos+=window){
                    void *ptr=mmap(nullptr,window,PROT_READ|PROT_WRITE,MAP_SHARED,shard?tmp[i]:final,shard?pos:i*part+pos);
                    check(ptr!=MAP_FAILED);
                    for(size_t off=0;off<window;off+=frame){
                        if(!shard && cap<8)permits.acquire();
                        memcpy(static_cast<char*>(ptr)+off,blocks[i].data(),frame);
                        if(!shard && cap<8)permits.release();
                    }
                    check(!munmap(ptr,window));
                }
            });
            const auto filled=Clock::now();
            if(shard)parallel(-cap,[&](int j){
                for(int i=j;i<int(lanes);i+=-cap){
                    off_t src=0,dst=i*part;
                    while(src<off_t(part))check(copy_file_range(tmp[i],&src,final,&dst,part-src,0)>0);
                    check(!close(tmp[i]));
                }
            });
            const auto end=Clock::now();
            parallel(lanes,[&](int i){
                std::vector<unsigned char> buf(frame);
                for(size_t p=0;p<part;p+=frame){
                    check(pread(final,buf.data(),frame,i*part+p)==frame && buf==blocks[i]);
                }
            });
            check(!close(final));
            printf("rep=%d mode=%d fill_s=%.6f merge_s=%.6f total_gbps=%.3f verified=1\n",
                rep,cap,seconds(start,filled),seconds(filled,end),bytes*8e-9/seconds(start,end));
            fflush(stdout);
        }
    }
}
