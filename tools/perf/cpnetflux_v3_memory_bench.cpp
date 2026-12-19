// Isolate V3 data-plane costs. No service credentials, control server or network tuning.
// Both sides require a fresh, isolated work directory on the trusted test network.
#include "cpnetflux/core/io/persistent_tree_transfer.h"
#include "cpnetflux/core/io/work_executor.h"
#include "cpnetflux/core/io/detail/receive_placement.h"
#include "cpnetflux/storage/mapped_file_window.h"
#include "cpnetflux/storage/posix_file.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/tcp.h>
#include <openssl/evp.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace {
namespace io = cpnetflux::core::io;
namespace proto = cpnetflux::core::protocol;
namespace fs = std::filesystem;
using Session = io::PersistentDataSession;
using File = cpnetflux::storage::PosixFile;
using Clock = std::chrono::steady_clock;
using Id = io::PersistentFileIdentity;
using Bytes = std::span<std::uint8_t>;
constexpr std::size_t MiB = 1U << 20, frame = MiB / 4;
constexpr auto crc = cpnetflux::checksum::ChecksumAlgorithm::Crc32c;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void require(const cpnetflux::common::Status& s) {
    if (!s.isOk()) throw std::runtime_error(s.message());
}
template<class T>
T take(cpnetflux::common::Result<T> r) {
    require(r.status());
    check(r.isOk(), "missing result");
    return std::move(r.value());
}
double elapsed(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}
std::uint32_t number(std::string_view in, unsigned limit) {
    unsigned n = 0;
    auto [p, err] = std::from_chars(in.data(), in.data() + in.size(), n);
    check(err == std::errc{} && p == in.data() + in.size() && n && n <= limit, "argument out of range");
    return n;
}
struct Arena {
    Bytes bytes;
    explicit Arena(std::size_t n, bool mapped=false, bool aligned=false) {
        if (!n) return;
        io::UniqueFd fd;
        if (mapped) {
            fd.reset(::open("/dev/shm", O_TMPFILE|O_RDWR|O_CLOEXEC,0600));
            check(fd.isValid() && ::ftruncate(fd.get(),n)==0,"tmpfs mapping");
        }
        void* p = aligned ? cpnetflux::storage::detail::mapFolioWindow(fd.get(), 0, n)
                          : ::mmap(nullptr, n, PROT_READ | PROT_WRITE,
                         mapped ? MAP_SHARED : MAP_PRIVATE | MAP_ANONYMOUS, fd.get(), 0);
        check(p != MAP_FAILED, "anonymous mmap");
        bytes = Bytes(static_cast<std::uint8_t*>(p), n);
    }
    ~Arena() { if (!bytes.empty()) ::munmap(bytes.data(), bytes.size()); }
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
};

// Counter-dependent deterministic data. A swapped chunk changes the SHA.
void generate(Bytes block, std::uint64_t offset) {
    std::uint64_t x = offset / 8;
    for (std::size_t i = 0; i < block.size(); i += 8) {
        auto z = (++x) * 0x9e3779b97f4a7c15ULL;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        z ^= z >> 31;
        std::memcpy(block.data() + i, &z, std::min<std::size_t>(8, block.size() - i));
    }
}

std::string digest(Bytes bytes, const std::string& path, std::size_t n) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    check(ctx && EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) == 1, "SHA init");
    if (bytes.empty()) {
        auto f = take(File::openReadOnly(path));
        check(take(f.fileSize()) == n, "published file size");
        std::vector<std::uint8_t> buf(MiB);
        for (std::size_t pos = 0; pos < n; pos += MiB) {
            auto len = std::min(n - pos, MiB);
            require(f.readAtAll(pos, buf.data(), len));
            check(EVP_DigestUpdate(ctx.get(), buf.data(), len) == 1, "SHA file update");
        }
    } else {
        check(bytes.size() == n && EVP_DigestUpdate(ctx.get(), bytes.data(), n) == 1, "SHA memory update");
    }
    std::array<unsigned char, 32> hash{};
    unsigned size = 0;
    check(EVP_DigestFinal_ex(ctx.get(), hash.data(), &size) == 1 && size == 32, "SHA final");
    std::ostringstream out;
    for (auto b : hash) out << std::hex << std::setfill('0') << std::setw(2) << unsigned(b);
    return out.str();
}

// The receiver derives the partition locally and admits each range once across
// all lanes. No untrusted offset is used to select a destination before admission.
struct Plan {
    std::vector<Id> ranges;
    std::mutex lock;
    std::vector<bool> seen;
    explicit Plan(std::vector<Id> ids) : ranges(std::move(ids)), seen(ranges.size()) {}
    void admit(const Id& id) {
        std::lock_guard guard(lock);
        check(id.rangeId && id.rangeId <= ranges.size() && !seen[id.rangeId - 1] &&
              io::samePersistentRangeIdentity(ranges[id.rangeId - 1], id), "unexpected range");
        seen[id.rangeId - 1] = true;
    }
};

double threadCpu() {
    timespec ts{};
    check(!clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts),"thread cpu");
    return ts.tv_sec + ts.tv_nsec*1e-9;
}
struct Costs {
    double header=0, payload=0, crcTime=0, state=0;
    io::receive_locality::ReadPlacement placement;
    bool trace = false;
};

void receiveMemory(io::FramedDataSocket& socket, Bytes target, Plan& plan,
                   io::DynamicFileQueue& queue, unsigned lane, io::PersistentTreeStats& stats, Costs* costs) {
    io::WorkExecutor executor(queue, take(queue.worker(lane)));
    Session session(true, socket.dataPayloadLimit());
    io::PersistentFrame message;
    for (;;) {
        require(Session::readNext(&socket, socket.dataPayloadLimit(), &message));
        if (message.header.type == proto::FrameType::DirectoryEnd) {
            check(message.header.totalSize == stats.files, "wrong directory count");
            return;
        }
        auto id = take(Session::decodeBegin(message));
        plan.admit(id);
        require(session.begin(message.header, id));
        auto lease = take(executor.claimIncoming(io::WorkItem{id, id.transferId}));
        require(executor.begin(lease));
        const auto end = id.rangeOffset + id.rangeLength;
        const std::vector<cpnetflux::core::chunk::CompletedRange> missing{{id.rangeOffset, end}};
        require(Session::writeResumeResponse(&socket, id, missing));
        require(session.setMissingRanges(missing));
        for (auto offset = id.rangeOffset; offset < end;) {
            const double start=costs ? threadCpu() : 0;
            proto::FrameHeader h{};
            require(Session::readNextHeader(&socket, socket.dataPayloadLimit(), &h));
            const auto size = std::min<std::uint64_t>(frame, end - offset);
            check(h.type == proto::FrameType::Data && h.flags == proto::kDataChecksum &&
                  h.offset == offset && h.payloadSize == size + 4 && h.streamId == id.fileId &&
                  h.chunkId == id.generation && h.totalSize == target.size() &&
                  h.rangeId == id.rangeId && h.attempt == id.attempt, "unexpected DATA");
            const double headerEnd=costs ? threadCpu() : 0;
            require(executor.startIo(lease, size));
            auto dest = target.subspan(offset, size);
            std::uint32_t expected = 0;
            const bool trace = costs && costs->trace;
            const int first = trace ? io::receive_locality::currentNode() : -1;
            const double reading=costs ? threadCpu() : 0;
            auto read = Session::readDataPayloadInto(&socket, h, dest.data(), size, &expected);
            const double crcStart=costs ? threadCpu() : 0;
            const int last = trace ? io::receive_locality::currentNode() : -1;
            const double verifyStart = trace ? threadCpu() : crcStart;
            auto verified = read.isOk()
                ? Session::verifyDataPayloadChecksum(dest.data(), size, expected)
                : cpnetflux::common::Result<cpnetflux::checksum::ChecksumValue>(read);
            const double crcEnd=costs ? threadCpu() : 0;
            h.flags = 0;
            h.payloadSize = size;
            auto accepted = verified.isOk() ? session.dataWithChecksum(h, size, verified.value()) : verified.status();
            require(executor.finishIo(lease, size));
            require(accepted);
            stats.payloadBytes += size;
            offset += size;
            if (costs) {
                costs->header+=headerEnd-start;
                costs->payload+=crcStart-reading;
                costs->crcTime+=crcEnd-verifyStart;
                costs->state+=reading-headerEnd+threadCpu()-crcEnd;
                if (trace) costs->placement.record(first, last,
                    io::receive_locality::writtenPageNode(dest.data()), size, crcStart-reading);
            }
        }
        require(Session::readNext(&socket, socket.dataPayloadLimit(), &message));
        take(session.end(message.header, message.payload.data(), message.payload.size()));
        require(executor.awaitResult(lease));
        require(Session::writeResult(&socket, id, proto::FrameStatusCode::Ok));
        require(executor.finalize(lease, cpnetflux::common::Status::ok()));
        ++stats.rangeCompletions;
        if (id.rangeId == id.rangeCount) ++stats.files;
    }
}

struct Usage {
    rusage value{};
    Usage() { check(!::getrusage(RUSAGE_SELF, &value), "getrusage"); }
    double cpu() const {
        return value.ru_utime.tv_sec + value.ru_stime.tv_sec +
            (value.ru_utime.tv_usec + value.ru_stime.tv_usec) * 1e-6;
    }
};

unsigned portOf(int fd, bool local, std::string_view expected) {
    sockaddr_in a{};
    socklen_t n = sizeof(a);
    auto p = reinterpret_cast<sockaddr*>(&a);
    check((local ? ::getsockname(fd, p, &n) : ::getpeername(fd, p, &n)) == 0, "TCP endpoint");
    char text[INET_ADDRSTRLEN]{};
    check(a.sin_family == AF_INET && ::inet_ntop(AF_INET, &a.sin_addr, text, sizeof(text)) &&
          expected == text, "unexpected IPv4 endpoint");
    return ntohs(a.sin_port);
}

struct Connections {
    std::vector<io::FramedDataSocket> sockets;
    std::vector<io::UniqueFd> cancellation;
    std::vector<unsigned> ports;
    void open(bool sender, const char* local, const char* peer, unsigned port, unsigned lanes) {
        io::UniqueFd listener;
        if (sender) {
            listener = take(io::createListener(local, port, lanes));
            std::cout << "READY\n" << std::flush;
        }
        const auto deadline = Clock::now() + std::chrono::seconds(45);
        for (unsigned i = 0; i < lanes; ++i) {
            io::UniqueFd fd;
            if (sender) {
                pollfd p{listener.get(), POLLIN, 0};
                auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
                check(left.count() > 0 && ::poll(&p, 1, left.count()) == 1, "accept timeout");
                fd.reset(::accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC));
                check(fd.isValid(), "accept");
            } else {
                fd = take(io::connectBlockingSocket(peer, port, deadline, local));
            }
            const auto lp = portOf(fd.get(), true, local);
            const auto rp = portOf(fd.get(), false, peer);
            ports.push_back(sender ? rp : lp);
            // Hold a duplicate only for cross-lane shutdown, never race socket.close().
            cancellation.emplace_back(::dup(fd.get()));
            check(cancellation.back().isValid(), "duplicate socket");
            sockets.emplace_back(std::move(fd));
            require(sockets.back().configureDataFrameBytes(frame));
            require(Session::setTimeout(&sockets.back(), 30));
        }
    }
};

int run(int argc, char** argv) {
    check(argc == 9, "send|receive local-ip peer-ip port lanes bytes mm|cold|map|fresh|stripemap|stripefolio|mf|ff empty-dir");
    const bool sender = std::string_view(argv[1]) == "send";
    check(sender || std::string_view(argv[1]) == "receive", "invalid role");
    const auto port = number(argv[4], 65535);
    const auto lanes = number(argv[5], io::kPersistentTreeMaxChannels);
    std::uint64_t n = 0;
    std::string_view text(argv[6]);
    auto [ptr, ec] = std::from_chars(text.begin(), text.end(), n);
    check(ec == std::errc{} && ptr == text.end() && n && n <= 25'000'000'000ULL, "invalid object size");
    const std::string mode(argv[7]);
    const bool stripe = mode=="stripemap" || mode=="stripefolio";
    const bool mapped = mode=="map" || mode=="fresh" || stripe;
    const bool memoryTarget = mode == "mm" || mode == "cold" || mapped;
    const bool measure = std::getenv("CPNETFLUX_BENCH_INTERVALS") != nullptr;
    std::vector<Costs> costs(lanes);
    check(memoryTarget || mode == "mf" || mode == "ff", "invalid mode");
    const std::string root(argv[8]);
    check(fs::is_directory(root) && fs::is_empty(root), "fresh empty directory required");
    Id id{1, 1, n, "sample", "12b3e4c5111f4df983bd01967a351dc2", MiB, 1700000000, crc, {}};
    auto expanded = take(io::expandPersistentFileRanges({id}, std::max(lanes, 2U)));
    Plan plan(std::move(expanded));
    const bool memory = sender ? mode != "ff" : memoryTarget;
    const auto path = (fs::path(root) / id.relativePath).string();
    auto prep = Clock::now();
    const auto vm = [&] {
        std::array<std::uint64_t,4> result{};
        if (!sender && measure) {
            std::ifstream stream("/proc/vmstat");
            std::string key;
            std::uint64_t value=0;
            while (stream>>key>>value) {
                if (key=="numa_hint_faults") result[0]=value;
                if (key=="numa_hint_faults_local") result[1]=value;
                if (key=="numa_pages_migrated") result[2]=value;
                if (key=="pgmigrate_success") result[3]=value;
            }
        }
        return result;
    };
    Usage prepUsage;
    Arena arena(memory ? n : 0, mapped && !sender, stripe && !sender);
    if (measure && !sender && std::getenv("CPNETFLUX_RECEIVER_PLACEMENT_PROFILE"))
        for (auto& entry : costs) entry.trace = true;
    if (sender) {
        File source;
        if (!memory) source = take(File::openReadWriteExclusive(path));
        std::vector<std::uint8_t> scratch(memory ? 0 : MiB);
        for (std::size_t pos = 0; pos < n; pos += MiB) {
            auto len = std::min<std::size_t>(n - pos, MiB);
            auto block = memory ? arena.bytes.subspan(pos, len) : Bytes(scratch.data(), len);
            generate(block, pos);
            if (!memory) require(source.writeAtAll(pos, block.data(), len));
        }
        if (!memory) {
            timespec stamp[2]{{0, UTIME_OMIT}, {id.mtimeUnixSeconds, 0}};
            check(!::futimens(source.fd(), stamp), "source timestamp");
        }
    } else if (stripe) {
        // Diagnostic warm target only. Include all preparation in prepare_s.
        // Same address alignment and alternating preference for both treatments.
        using namespace cpnetflux::storage;
        const auto mask = PagePreference::allowedNodes();
        std::size_t collapsed = 0, preferences = 0;
        for (std::size_t pos = 0; pos < n; pos += kFolioBytes) {
            const auto length = std::min<std::size_t>(kFolioBytes, n - pos);
            auto* addr = arena.bytes.data() + pos;
            PagePreference preference(PagePreference::stripeNode(mask, pos));
            preferences += preference.active();
            if (mode == "stripefolio" && length == kFolioBytes &&
                !collapseTmpfsPage(addr, length)) collapsed += length;
            else std::memset(addr, 0, length);
        }
        std::cerr << "CPNETFLUX_WARM " << preferences << " " << collapsed << "\n";
    } else if (mode == "mm" || mode == "map") {
        std::memset(arena.bytes.data(), 0, n);
    }
    Usage prepared;
    const double preparation = elapsed(prep);
    io::PersistentMemorySource source{id, arena.bytes};
    io::DynamicFileQueue queue(sender ? plan.ranges : std::vector<Id>{}, lanes, 2, lanes * 4);
    io::PersistentTransferPolicy policy;
    policy.automaticTcpDownload = true;
    policy.options.fileIo.posixWriteStrategy = cpnetflux::storage::PosixWriteStrategy::Direct;
    policy.options.finalVerifyPolicy = cpnetflux::core::session::FinalVerifyPolicy::VerifiedChunks;
    policy.rangeCheckpointBatchChunks = 256;
    auto context = io::makePersistentTransferContext(policy);
    std::vector<io::PersistentTreeStats> stats(lanes);
    std::vector<std::string> errors(lanes);
    Connections conn;
    conn.open(sender, argv[2], argv[3], port, lanes);
    // Identical fixed-size preamble. All connections and local setup precede
    // the receiver's measured V3 interval. No wall-clock sync is assumed.
    std::array<std::uint8_t, 64> hello{}, echo{};
    const auto key = mode + "/" + std::to_string(n) + "/" + std::to_string(lanes);
    std::copy(key.begin(), key.end(), hello.begin());
    auto& first = conn.sockets.front();
    if (sender) require(first.writeAll(hello.data(), hello.size()));
    else require(first.readAll(echo.data(), echo.size()));
    if (!sender) check(echo == hello, "peer configuration mismatch");
    if (!sender) require(first.writeAll(hello.data(), hello.size()));
    else require(first.readAll(echo.data(), echo.size()));
    check(hello == echo, "peer acknowledgement mismatch");
    Usage before;
    const auto initialVm=vm();
    auto start = Clock::now();
    std::vector<std::jthread> threads;
    for (unsigned i = 0; i < lanes; ++i) threads.emplace_back([&, i] {
        try {
            auto& socket = conn.sockets[i];
            if (sender) {
                require(io::sendPersistentTree(&socket, root, {}, &stats[i], {}, 2, i, lanes,
                    &queue, nullptr, false, 0, {}, nullptr, {}, memory ? &source : nullptr));
            } else if (memoryTarget) {
                receiveMemory(socket, arena.bytes, plan, queue, i, stats[i],measure ? &costs[i] : nullptr);
            } else {
                require(io::receivePersistentTree(&socket, root, true, "source", &stats[i], {}, 2,
                    i, lanes, io::kUnknownPersistentFileCount, true, false, context, &queue, 0));
            }
        } catch (const std::exception& e) {
            errors[i] = e.what();
            queue.cancel(cpnetflux::common::Status::runtimeError(errors[i]));
            for (auto& fd : conn.cancellation) ::shutdown(fd.get(), SHUT_RDWR);
        }
    });
    threads.clear();
    auto seconds = elapsed(start);
    Usage after;
    if (!sender && measure) {
        const auto finalVm=vm();
        std::cerr << "CPNETFLUX_NUMA";
        for (std::size_t i=0;i<finalVm.size();++i) std::cerr << " " << finalVm[i]-initialVm[i];
        std::cerr << "\n";
    }
    if (!sender && std::getenv("CPNETFLUX_BENCH_INTERVALS"))
        std::cerr << "CPNETFLUX_PHASE " << preparation << " "
                  << std::chrono::duration<double>(start-prep).count() << " " << seconds << "\n";
    std::uint64_t bytes = 0, ranges = 0, files = 0, retrans = 0, busy = 0, limited = 0;
    std::ostringstream endpoints;
    Costs sum;
    std::uint64_t retransBytes=0;
    for (unsigned i = 0; i < lanes; ++i) {
        if (!errors[i].empty()) throw std::runtime_error(errors[i]);
        bytes += stats[i].payloadBytes;
        ranges += stats[i].rangeCompletions;
        files += stats[i].files;
        tcp_info info{};
        socklen_t size = sizeof(info);
        check(!::getsockopt(conn.cancellation[i].get(), IPPROTO_TCP, TCP_INFO, &info, &size) &&
              size >= offsetof(tcp_info, tcpi_sndbuf_limited), "missing TCP_INFO");
        busy += info.tcpi_busy_time;
        limited += info.tcpi_rwnd_limited;
        retrans += info.tcpi_total_retrans;
        if (size>=offsetof(tcp_info,tcpi_bytes_retrans)+sizeof(info.tcpi_bytes_retrans))
            retransBytes+=info.tcpi_bytes_retrans;
        if (costs[i].trace) costs[i].placement.report(0, i);
        sum.header+=costs[i].header;
        sum.payload+=costs[i].payload;
        sum.crcTime+=costs[i].crcTime;
        sum.state+=costs[i].state;
        if (i) endpoints << ',';
        endpoints << "{\"client_port\":" << conn.ports[i] << ",\"bytes\":" << stats[i].payloadBytes
                  << ",\"retrans\":" << info.tcpi_total_retrans
                  << ",\"snd_cwnd\":" << info.tcpi_snd_cwnd
                  << ",\"snd_mss\":" << info.tcpi_snd_mss
                  << ",\"rtt_us\":" << info.tcpi_rtt
                  << ",\"delivery_rate_bps\":" << info.tcpi_delivery_rate
                  << ",\"sndbuf_limited_us\":" << info.tcpi_sndbuf_limited
                  << ",\"snd_wnd\":" << info.tcpi_snd_wnd << '}';
    }
    check(bytes == n && files == 1 && ranges == plan.ranges.size() && !queue.outstanding(),
          "incomplete V3 transfer");
    if (memoryTarget && !sender)
        check(std::all_of(plan.seen.begin(), plan.seen.end(), [](bool v) { return v; }), "range gap");
    for (auto& socket : conn.sockets) socket.close();
    conn.cancellation.clear();
    auto verify = Clock::now();
    auto sha = digest(arena.bytes, path, n);
    std::cout << std::setprecision(12) << "{\"role\":\"" << argv[1] << "\",\"mode\":\"" << mode
              << "\",\"transport\":\"v3_tcp\",\"checksum\":\"crc32c\",\"bytes\":" << n
              << ",\"local\":\"" << argv[2] << "\",\"peer\":\"" << argv[3] << "\",\"lanes\":" << lanes
              << ",\"ranges\":" << ranges << ",\"prepare_s\":" << preparation
              << ",\"transfer_s\":" << seconds << ",\"gbps\":" << n * 8e-9 / seconds
              << ",\"cpu_s\":" << after.cpu() - before.cpu()
              << ",\"prepare_cpu\":" << prepared.cpu()-prepUsage.cpu()
              << ",\"prepare_minor\":" << prepared.value.ru_minflt-prepUsage.value.ru_minflt
              << ",\"until_data_s\":" << std::chrono::duration<double>(start-prep).count()
              << ",\"rebytes\":" << retransBytes << ",\"header_cpu\":" << sum.header
              << ",\"read_cpu\":" << sum.payload << ",\"crc_cpu\":" << sum.crcTime
              << ",\"state_cpu\":" << sum.state
              << ",\"minor_faults\":" << after.value.ru_minflt - before.value.ru_minflt
              << ",\"major_faults\":" << after.value.ru_majflt - before.value.ru_majflt
              << ",\"retrans\":" << retrans << ",\"busy_us\":" << busy
              << ",\"rwnd_limited_us\":" << limited << ",\"sha256\":\"" << sha
              << "\",\"sha_s\":" << elapsed(verify) << ",\"connections\":[" << endpoints.str() << "]}\n";
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    try { return run(argc, argv); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
