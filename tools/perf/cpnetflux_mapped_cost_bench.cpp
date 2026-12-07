// Local cold and warm diagnostics of the production writer.
#include "cpnetflux/storage/mapped_file_window.h"
#include "cpnetflux/storage/file_io.h"
#include "mapped_window_collapse.h"
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <exception>
#include <cstdio>
#include <fstream>
#include <sys/stat.h>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
using cpnetflux::storage::MappedFileWindow;
using cpnetflux::storage::MappedWriteProfile;
constexpr std::uint64_t MiB = 1024ULL * 1024, GiB = 1024ULL * MiB;
constexpr std::uint64_t windowBytes = MappedFileWindow::kWindowBytes;
struct File {
    int fd = -1;
    std::string path;
    explicit File(const std::string& directory) {
        auto name = (std::filesystem::path(directory) / "cpnetflux-mapped-cost-XXXXXX").string();
        std::vector<char> buffer(name.begin(), name.end());
        buffer.push_back(0);
        fd = ::mkstemp(buffer.data());
        if (fd < 0) throw std::runtime_error("mkstemp");
        path = buffer.data();
    }
    ~File() { if (fd >= 0) ::close(fd); if (!path.empty()) ::unlink(path.c_str()); }
};
struct Work {
    std::uint64_t calls = 0, bytes = 0, minor = 0, major = 0;
    double wall = 0, cpu = 0;
};
void jsonWork(const Work& w) {
    std::cout << "{\"write_calls\":" << w.calls << ",\"write_bytes\":" << w.bytes
      << ",\"minor_faults\":" << w.minor << ",\"major_faults\":" << w.major
      << ",\"worker_wall_seconds_sum\":" << w.wall << ",\"worker_cpu_seconds_sum\":" << w.cpu << "}";
}
struct MappingObservation {
    std::uint64_t offset, address, pmdBytes;
};
struct Worker {
    MappedWriteProfile cold, warm, total;
    Work coldWork, warmWork;
    std::uint64_t maps = 0, unmaps = 0, peak = 0;
    std::string error;
    std::vector<MappingObservation> mappings;
    std::chrono::system_clock::time_point coldFinished;
};
void addDelta(MappedWriteProfile& out, const MappedWriteProfile& a, const MappedWriteProfile& b) {
#define DELTA(field) out.field += b.field - a.field
    DELTA(copyCalls); DELTA(copyBytes); DELTA(errors);
    DELTA(copyMinorFaults); DELTA(copyMajorFaults);
    DELTA(mapCpuSeconds); DELTA(mapWallSeconds);
    DELTA(unmapCpuSeconds); DELTA(unmapWallSeconds);
    DELTA(copyCpuSeconds); DELTA(copyWallSeconds);
#undef DELTA
}
void require(bool condition, const char* message) { if (!condition) throw std::runtime_error(message); }

MappingObservation observeMapping(MappedFileWindow& writer, std::uint64_t offset, std::uint64_t inode) {
    auto span = writer.writableSpan(offset, windowBytes);
    require(span.isOk() && span.value().size() == windowBytes, "cold mapping observation span");
    const auto address = reinterpret_cast<std::uintptr_t>(span.value().data());
    std::ifstream smaps("/proc/self/smaps");
    require(smaps.good(), "read smaps");
    std::string line;
    bool found = false;
    std::uint64_t outsideBytes = 0;
    while (std::getline(smaps, line)) {
        unsigned long start, end, fileOffset, fileInode;
        if (std::sscanf(line.c_str(), "%lx-%lx %*s %lx %*s %lu", &start, &end, &fileOffset, &fileInode) == 4) {
            if (found) break;
            if (start <= address && address < end) {
                require(fileInode == inode && fileOffset + address - start == offset &&
                        end - address >= windowBytes, "smaps mapping identity");
                outsideBytes = end - start - windowBytes;
                found = true;
            }
        } else if (found && line.starts_with("ShmemPmdMapped:")) {
            const auto mapped = std::stoull(line.substr(std::strlen("ShmemPmdMapped:"))) * 1024;
            // Conservative contribution when two adjacent windows coalesce in smaps.
            return {offset, address, mapped > outsideBytes ? mapped - outsideBytes : 0};
        }
    }
    throw std::runtime_error("smaps ShmemPmdMapped missing");
}
void verify(int fd, std::uint64_t offset, std::uint64_t length,
            const std::vector<std::uint8_t>& expected, std::vector<std::uint8_t>& actual) {
    for (std::uint64_t done = 0; done < length; done += expected.size()) {
        const auto count = std::min<std::uint64_t>(expected.size(), length - done);
        std::size_t got = 0;
        while (got < count) {
            auto n = ::pread(fd, actual.data() + got, count - got, offset + done + got);
            if (n < 0 && errno == EINTR) continue;
            require(n > 0, "pread verification");
            got += n;
        }
        require(std::memcmp(actual.data(), expected.data(), count) == 0, "content mismatch");
    }
}
void jsonProfile(const MappedWriteProfile& p) {
    std::cout << "{\"copy_calls\":" << p.copyCalls << ",\"copy_bytes\":" << p.copyBytes
      << ",\"errors\":" << p.errors << ",\"copy_minor_faults\":" << p.copyMinorFaults
      << ",\"copy_major_faults\":" << p.copyMajorFaults
      << ",\"map_cpu_seconds\":" << p.mapCpuSeconds << ",\"map_wall_seconds\":" << p.mapWallSeconds
      << ",\"unmap_cpu_seconds\":" << p.unmapCpuSeconds << ",\"unmap_wall_seconds\":" << p.unmapWallSeconds
      << ",\"copy_cpu_seconds\":" << p.copyCpuSeconds << ",\"copy_wall_seconds\":" << p.copyWallSeconds << "}";
}
double seconds(const timeval& t) { return t.tv_sec + t.tv_usec * 1e-6; }
}

int main(int argc, char** argv) {
    try {
        std::string directory;
        std::uint64_t bytes = 128 * MiB;
        unsigned workers = 2;
        std::uint64_t frameBytes = 65532;
        bool profile = true;
        bool remap = false, coldOnly = false, inspectPmd = false, alignPmd = false;
        bool positionedWrite = false, externalSha = false;
        std::string lifecycleMode, initialState = "fresh";
        std::uint64_t cancelAfter = 0;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            require(i + 1 < argc, "missing option value");
            const std::string value = argv[++i];
            std::size_t consumed = 0;
            if (arg == "--lifecycle-page-mode") {
                require(value == "ordinary" || value == "collapse", "invalid lifecycle-page-mode");
                lifecycleMode = value;
            } else if (arg == "--initial-state") {
                require(value == "fresh" || value == "pattern", "invalid initial-state"); initialState=value;
            } else if (arg == "--cancel-after-seeds") {
                require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos,
                        "invalid cancel-after-seeds");
                cancelAfter=std::stoull(value,&consumed); require(consumed==value.size() && cancelAfter>0 && cancelAfter<=32,"cancel-after-seeds must be 1..32");
            } else if (arg == "--directory") directory = value;
            else if (arg == "--bytes") {
                bytes = std::stoull(value, &consumed);
                require(consumed == value.size(), "invalid bytes");
            } else if (arg == "--frame-bytes") {
                require(!value.empty() && value.find_first_not_of("0123456789") == std::string::npos,
                        "invalid frame-bytes");
                frameBytes = std::stoull(value, &consumed);
                require(consumed == value.size() &&
                        (frameBytes == 65532 || frameBytes == 256*1024 || frameBytes == MiB),
                        "frame-bytes must be 65532, 262144 or 1048576");
            } else if (arg == "--window-revisit") {
                require(value == "keep" || value == "remap", "window-revisit must be keep or remap");
                remap = value == "remap";
            } else if (arg == "--cold-only" || arg == "--inspect-pmd" || arg == "--align-pmd") {
                require(value == "on" || value == "off", "cold diagnostic flag must be on or off");
                if (arg == "--cold-only") coldOnly = value == "on";
                else if (arg == "--inspect-pmd") inspectPmd = value == "on";
                else alignPmd = value == "on";
            } else if (arg == "--cold-writer") {
                require(value == "mmap" || value == "pwrite", "cold-writer must be mmap or pwrite");
                positionedWrite = value == "pwrite";
            } else if (arg == "--external-sha256") {
                require(value == "on" || value == "off", "external-sha256 must be on or off");
                externalSha = value == "on";
            } else if (arg == "--profile") {
                require(value == "on" || value == "off", "profile must be on or off");
                profile = value == "on";
            } else if (arg == "--workers") {
                const auto count = std::stoull(value, &consumed);
                require(consumed == value.size() && count >= 1 && count <= 4, "workers must be 1..4");
                workers = count;
            } else throw std::runtime_error("unknown option");
        }
        require(!directory.empty() && std::filesystem::is_directory(directory), "directory required");
        require(bytes > 0 && bytes <= 8 * GiB && bytes % (workers * windowBytes) == 0,
                "bytes must be <=8GiB and divisible by workers*64MiB");
        rlimit limit{0, 0};
        require(::setrlimit(RLIMIT_CORE, &limit) == 0, "disable payload core dumps");
        require(coldOnly ? !remap && lifecycleMode.empty() : !inspectPmd && !alignPmd,
                "cold diagnostic modes are incompatible with lifecycle or revisit");
        if (!lifecycleMode.empty()) {
            require(bytes <= GiB && !profile && !remap,
                    "lifecycle requires <=1GiB, --profile off and no window remap");
            require(!cancelAfter || lifecycleMode=="collapse", "cancellation requires collapse");
            return cpnetflux::diagnostic::runMappedLifecycleBench(directory,bytes,workers,frameBytes,
                                                                  lifecycleMode,initialState,cancelAfter);
        }
        require(initialState=="fresh" && !cancelAfter,"lifecycle options require explicit lifecycle-page-mode");
        require(coldOnly || (!externalSha && !positionedWrite), "write comparison requires cold-only");
        require(!positionedWrite || (!profile && !inspectPmd && !alignPmd),
                "pwrite has no mapped-window profiling");
        const auto setupStarted = std::chrono::steady_clock::now();
        File file(directory);
        require(::ftruncate(file.fd, bytes) == 0, "ftruncate");
        struct stat backing{};
        if (coldOnly) require(::fstat(file.fd, &backing) == 0, "inspect file inode");
        auto positionedFile = cpnetflux::storage::PosixFile::openReadWrite(file.path);
        require(positionedFile.isOk(), "open positioned file");
        std::vector<Worker> results(workers);
        std::vector<std::thread> threads;
        rusage before{}, after{};
        require(::getrusage(RUSAGE_SELF, &before) == 0, "getrusage before");
        const auto started = std::chrono::steady_clock::now();
        try {
            for (unsigned id = 0; id < workers; ++id) threads.emplace_back([&, id] {
                auto& row = results[id];
                try {
                    std::vector<std::uint8_t> buffer(MiB), actual(MiB);
                    const auto alignment = alignPmd ? cpnetflux::storage::MappedWindowAlignment::HugePage2MiB
                                                    : cpnetflux::storage::MappedWindowAlignment::Default;
                    MappedFileWindow writer(file.fd, bytes, profile, alignment);
                    const auto first = id * (bytes / workers), end = first + bytes / workers;
                    for (auto offset = first; offset < end; offset += windowBytes) {
                        for (unsigned warm = 0; warm < (coldOnly ? 1U : 2U); ++warm) {
                            // Different patterns reveal failed rewrites; pread checks each phase.
                            const auto value = static_cast<std::uint8_t>(17 + id * 31 +
                                                (offset / windowBytes) % 97 + warm * 101);
                            std::fill(buffer.begin(), buffer.end(), value);
                            const auto prior = writer.stats().profile;
                            const auto priorCalls = writer.stats().writeCalls;
                            const auto priorBytes = writer.stats().writtenBytes;
                            rusage priorUsage{}, afterUsage{};
                            require(::getrusage(RUSAGE_THREAD, &priorUsage) == 0, "phase usage before");
                            const auto phaseStarted = std::chrono::steady_clock::now();
                            for (std::uint64_t chunk = 0; chunk < windowBytes; chunk += MiB) {
                                for (std::size_t done = 0; done < MiB;) {
                                    const auto count = std::min<std::size_t>(frameBytes, MiB - done);
                                    const auto location = offset + chunk + done;
                                    auto status = positionedWrite
                                        ? cpnetflux::storage::writeAtAll(positionedFile.value(), location,
                                              buffer.data() + done, count, nullptr)
                                        : writer.write(location,
                                              std::span<const std::uint8_t>(buffer.data() + done, count));
                                    require(status.isOk(), "cold writer failed");
                                    done += count;
                                }
                            }
                            const auto phaseWall = std::chrono::duration<double>(
                                std::chrono::steady_clock::now() - phaseStarted).count();
                            require(::getrusage(RUSAGE_THREAD, &afterUsage) == 0, "phase usage after");
                            auto& work = warm ? row.warmWork : row.coldWork;
                            work.calls += positionedWrite
                                ? (MiB + frameBytes - 1) / frameBytes * (windowBytes / MiB)
                                : writer.stats().writeCalls - priorCalls;
                            work.bytes += positionedWrite ? windowBytes : writer.stats().writtenBytes - priorBytes;
                            work.wall += phaseWall;
                            work.cpu += seconds(afterUsage.ru_utime) + seconds(afterUsage.ru_stime) -
                                        seconds(priorUsage.ru_utime) - seconds(priorUsage.ru_stime);
                            work.minor += afterUsage.ru_minflt - priorUsage.ru_minflt;
                            work.major += afterUsage.ru_majflt - priorUsage.ru_majflt;
                            addDelta(warm ? row.warm : row.cold, prior, writer.stats().profile);
                            if (coldOnly) {
                                row.coldFinished = std::chrono::system_clock::now();
                                if (inspectPmd) row.mappings.push_back(observeMapping(writer, offset, backing.st_ino));
                            } else {
                                verify(file.fd, offset, windowBytes, buffer, actual);
                            }
                            if (!warm && remap) require(writer.close().isOk(), "close before revisit");
                        }
                        // Final unmap is accounted separately, after both measured writes.
                        require(writer.close().isOk(), "close mapping");
                    }
                    const auto& stats = writer.stats();
                    row.total = stats.profile;
                    row.maps = stats.mapCalls; row.unmaps = stats.unmapCalls; row.peak = stats.peakMappedBytes;
                    require(stats.activeMappedBytes == 0 && stats.mapFailures == 0 && row.total.errors == 0,
                            "mapping/profile lifecycle");
                } catch (const std::exception& error) { row.error = error.what(); }
            });
        } catch (...) { for (auto& thread : threads) thread.join(); throw; }
        for (auto& thread : threads) thread.join();
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        require(::getrusage(RUSAGE_SELF, &after) == 0, "getrusage after");
        MappedWriteProfile cold, warm, total, zero;
        Work coldWork, warmWork;
        std::uint64_t maps = 0, unmaps = 0, peak = 0;
        for (const auto& row : results) {
            if (!row.error.empty()) throw std::runtime_error(row.error);
            addDelta(cold, zero, row.cold); addDelta(warm, zero, row.warm); addDelta(total, zero, row.total);
            auto merge = [](Work& out, const Work& in) {
                out.calls += in.calls; out.bytes += in.bytes; out.minor += in.minor; out.major += in.major;
                out.wall += in.wall; out.cpu += in.cpu;
            };
            merge(coldWork, row.coldWork); merge(warmWork, row.warmWork);
            maps += row.maps; unmaps += row.unmaps; peak += row.peak;
        }
        if (coldOnly) {
            // Re-read independently after the timed write phase and before unlink.
            std::vector<std::uint8_t> expected(MiB), actual(MiB);
            for (unsigned id = 0; id < workers; ++id) {
                const auto first = id * (bytes / workers), end = first + bytes / workers;
                for (auto offset = first; offset < end; offset += windowBytes) {
                    std::fill(expected.begin(), expected.end(),
                              static_cast<std::uint8_t>(17 + id * 31 + (offset / windowBytes) % 97));
                    verify(file.fd, offset, windowBytes, expected, actual);
                }
            }
        }
        // Remove only the mkstemp-owned file before reporting successful cleanup.
        if (externalSha) {
            const pid_t child = ::fork();
            require(child >= 0, "fork checksum");
            if (child == 0) {
                ::execl("/usr/bin/sha256sum", "sha256sum", "--", file.path.c_str(), nullptr);
                ::_exit(127);
            }
            int status = 0;
            pid_t waited;
            do { waited = ::waitpid(child, &status, 0); } while (waited < 0 && errno == EINTR);
            require(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0, "external SHA-256");
        }
        require(::unlink(file.path.c_str()) == 0, "unlink owned payload");
        file.path.clear();
        std::cout.precision(12);
        if (coldOnly) {
            auto completed = std::chrono::system_clock::time_point{};
            for (const auto& row : results) completed = std::max(completed, row.coldFinished);
            std::cout << "{\"result\":\"pass\",\"bytes\":" << bytes
                      << ",\"last_cold_finish_ns\":"
                      << std::chrono::duration_cast<std::chrono::nanoseconds>(completed.time_since_epoch()).count()
                      << ",\"write_process_cpu_seconds\":"
                      << seconds(after.ru_utime) + seconds(after.ru_stime) - seconds(before.ru_utime) - seconds(before.ru_stime)
                      << ",\"worker_phase_wall_seconds\":" << elapsed
                      << ",\"setup_seconds\":" << std::chrono::duration<double>(started - setupStarted).count()
                      << ",\"writer\":\"" << (positionedWrite ? "pwrite" : "mmap") << "\""
                      << ",\"map_calls\":" << maps << ",\"unmap_calls\":" << unmaps
                      << ",\"device\":" << backing.st_dev << ",\"inode\":" << backing.st_ino
                      << ",\"verified_phases\":1,\"payload_removed\":true,\"cold_work\":";
            jsonWork(coldWork);
            std::cout << ",\"lane_work\":[";
            for (unsigned id = 0; id < workers; ++id) {
                if (id) std::cout << ',';
                jsonWork(results[id].coldWork);
            }
            std::cout << "],\"mappings\":[";
            bool first = true;
            for (const auto& row : results) {
                for (const auto& mapping : row.mappings) {
                    if (!first) std::cout << ',';
                    first = false;
                    std::cout << "{\"offset\":" << mapping.offset << ",\"address\":" << mapping.address
                              << ",\"shmem_pmd_bytes_lower_bound\":" << mapping.pmdBytes << "}";
                }
            }
            std::cout << "]}\n";
            return 0;
        }
        std::cout << "{\"result\":\"pass\",\"schema\":\"cpnetflux_mapped_cost_bench_v1\","
          "\"scope\":\"local actual MappedFileWindow; cold sparse write then resident-window overwrite;"
          " pread verifies both phases outside copy brackets; lifecycle unmap separately; profile overhead and verification charged to whole process\","
          "\"cpu_clock\":\"CLOCK_THREAD_CPUTIME_ID\",\"fault_scope\":\"RUSAGE_THREAD_copy_brackets\","
          "\"bytes_per_phase\":" << bytes << ",\"workers\":" << workers << ",\"frame_bytes\":" << frameBytes
          << ",\"profile_enabled\":" << (profile ? "true" : "false")
          << ",\"window_revisit\":\"" << (remap ? "remap" : "keep") << "\""
          << ",\"work_cpu_clock\":\"RUSAGE_THREAD ru_utime+ru_stime\""
          << ",\"work_fault_scope\":\"RUSAGE_THREAD outer window-write brackets\""
          << ",\"work_scope\":\"outer per-window write brackets; summed worker wall intervals overlap; verification excluded; optional per-write profile overhead included\""
          << ",\"map_calls\":" << maps
          << ",\"unmap_calls\":" << unmaps << ",\"sum_worker_peak_mapping_bytes\":" << peak
          << ",\"whole_diagnostic_wall_seconds\":" << elapsed
          << ",\"whole_process_cpu_seconds\":" << seconds(after.ru_utime) + seconds(after.ru_stime) - seconds(before.ru_utime) - seconds(before.ru_stime)
          << ",\"whole_process_minor_faults\":" << after.ru_minflt - before.ru_minflt
          << ",\"whole_process_major_faults\":" << after.ru_majflt - before.ru_majflt
          << ",\"verified_phases\":2,\"payload_removed\":true,\"cold\":";
        jsonProfile(cold); std::cout << ",\"warm\":"; jsonProfile(warm);
        std::cout << ",\"cold_work\":"; jsonWork(coldWork);
        std::cout << ",\"warm_work\":"; jsonWork(warmWork);
        std::cout << ",\"total\":"; jsonProfile(total); std::cout << "}\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
