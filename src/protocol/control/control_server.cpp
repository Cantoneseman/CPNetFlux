#include "cpnetflux/protocol/control/control_server.h"
#include "cpnetflux/core/protocol/compressed_data.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/random.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <optional>
#include <filesystem>
#include <iostream>
#include <iomanip>
#include <limits>
#include <memory>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#include <unordered_map>
#include <syncstream>

#include "cpnetflux/checkpoint/transfer_manifest.h"
#include "cpnetflux/config/file_transfer_options.h"
#include "cpnetflux/core/io/file_download_sender.h"
#include "cpnetflux/core/io/file_transfer_server.h"
#include "cpnetflux/core/io/persistent_tree_transfer.h"
#include "cpnetflux/core/io/tcp_download_plan.h"
#ifdef __linux__
#include <sys/vfs.h>
#endif
#include "cpnetflux/core/io/persistent_directory.h"
#include "cpnetflux/core/tree/tree_scan.h"
#include "cpnetflux/core/io/detail/diagnostic_output.h"
#include "cpnetflux/core/io/persistent_directory_batch.h"
#include "cpnetflux/core/io/transfer_stages.h"
#include "cpnetflux/core/tree/tree_scan.h"
#include "cpnetflux/core/session/transfer_session_config.h"
#include "cpnetflux/core/metrics/event_log.h"
#include "cpnetflux/core/tree/tree_scan.h"
#include "cpnetflux/core/io/socket_utils.h"
#include "cpnetflux/core/io/tls_socket.h"
#include "cpnetflux/core/scheduler/link_set.h"
#include "cpnetflux/protocol/control/control_command.h"
#include "cpnetflux/protocol/control/site_policy.h"
#include "cpnetflux/storage/posix_file.h"

namespace cpnetflux::protocol::control {
namespace {

constexpr std::uint16_t kPassiveScanLimit =
    static_cast<std::uint16_t>(kPassiveDataPortWindowSize);

using EventLoggerPtr = std::shared_ptr<core::metrics::EventLogger>;

struct PassiveListener {
    core::io::UniqueFd fd;
    core::io::RdmaListener rdma;
    core::io::DataTransport transport = core::io::DataTransport::Tcp;
    std::uint16_t port = 0;
    core::io::FramedDataSocket siteData;
    std::chrono::steady_clock::time_point siteExpiry;

    [[nodiscard]] bool hasSiteData() const noexcept {
        return siteData.valid() && std::chrono::steady_clock::now() < siteExpiry;
    }

    [[nodiscard]] bool valid() const noexcept {
        return transport == core::io::DataTransport::Rdma ? rdma.valid() : fd.isValid();
    }

    void reset() noexcept {
        siteData.close();
        fd.reset();
        rdma.close();
        port = 0;
        transport = core::io::DataTransport::Tcp;
    }
};

common::Status systemStatus(const char* operation, int errorNumber) {
    return common::Status::systemError(std::string(operation) + ": " + std::strerror(errorNumber),
                                       errorNumber);
}

common::Status sendAllRaw(int fd, const std::string& text) {
    std::size_t completed = 0;
    while (completed < text.size()) {
        const ssize_t sent =
            ::send(fd, text.data() + completed, text.size() - completed, MSG_NOSIGNAL);
        if (sent > 0) {
            completed += static_cast<std::size_t>(sent);
            continue;
        }
        if (sent < 0 && errno == EINTR) {
            continue;
        }
        if (sent < 0) {
            return systemStatus("send control", errno);
        }
        return common::Status::runtimeError("control send returned zero bytes");
    }
    return common::Status::ok();
}

common::Status sendAll(core::io::TlsConnection* connection, const std::string& text) {
    return connection->writeAll(text.data(), text.size());
}

common::Status sendLine(core::io::TlsConnection* connection, const std::string& line) {
    return sendAll(connection, line + "\r\n");
}

common::Status sendResponse(core::io::TlsConnection* connection, const ControlResponse& response) {
    for (const std::string& line : response.lines) {
        const common::Status status = sendLine(connection, line);
        if (!status.isOk()) {
            return status;
        }
    }
    return common::Status::ok();
}

bool isProtectedCommand(ControlCommandType type) noexcept {
    switch (type) {
        case ControlCommandType::Type:
        case ControlCommandType::Epsv:
        case ControlCommandType::Pasv:
        case ControlCommandType::Opts:
        case ControlCommandType::Rest:
        case ControlCommandType::Stor:
        case ControlCommandType::Retr:
        case ControlCommandType::Size:
        case ControlCommandType::Mdtm:
        case ControlCommandType::Cwd:
        case ControlCommandType::Cdup:
        case ControlCommandType::List:
        case ControlCommandType::Nlst:
            return true;
        default:
            return false;
    }
}

double elapsedSeconds(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

void emitControlEvent(const EventLoggerPtr& logger, std::string event, std::string direction,
                      std::string path, std::string transferId, const common::Status& status,
                      std::uint64_t bytes = 0,
                      std::chrono::steady_clock::time_point startedAt =
                          std::chrono::steady_clock::now()) {
    if (!logger || !logger->enabled()) {
        return;
    }
    (void)logger->write(core::metrics::EventRecord{
        "cpnetflux-gridftp-server",
        std::move(event),
        std::move(transferId),
        std::move(direction),
        std::move(path),
        status.isOk() ? "pass" : "fail",
        core::metrics::classifyStatus(status),
        status.isOk() ? "" : status.message(),
        elapsedSeconds(startedAt),
        bytes,
    });
}

struct AsyncTransferCompletion {
    std::string transferId;
    std::string direction;
    std::string path;
    std::uint64_t bytes = 0;
    std::chrono::steady_clock::time_point startedAt;
    common::Status status;
};

class AsyncTransferRegistry {
   public:
    AsyncTransferRegistry(EventLoggerPtr logger, int controlFd)
        : logger_(std::move(logger)), controlFd_(controlFd),
          completionFd_(::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {
        jobs_.reserve(2);
    }

    ~AsyncTransferRegistry() {
        if (!jobs_.empty() && controlFd_ >= 0) {
            (void)::shutdown(controlFd_, SHUT_RDWR);
        }
        joinAll();
    }

    [[nodiscard]] std::size_t activeCount() const noexcept { return jobs_.size(); }
    [[nodiscard]] bool valid() const noexcept { return completionFd_.isValid(); }

    template <typename Operation>
    common::Status start(core::io::TlsConnection* control, PassiveListener* passive,
                         std::string transferId, std::string direction, std::string path,
                         std::uint64_t bytes, std::chrono::steady_clock::time_point startedAt,
                         std::uint32_t connections, Operation operation) {
        if (!valid()) {
            return systemStatus("create async transfer eventfd", errno);
        }
        if (activeCount() >= 2) {
            if (passive != nullptr) {
                passive->reset();
            }
            return sendLine(control, formatReply(450, "Async transfer window is full"));
        }
        if (passive == nullptr || !passive->valid() ||
            passive->transport != core::io::DataTransport::Tcp) {
            if (passive != nullptr) passive->reset();
            return sendLine(control, formatReply(550, "Passive data listener is not ready"));
        }

        const auto sharedListener =
            std::make_shared<core::io::UniqueFd>(std::move(passive->fd));
        passive->port = 0;
        const std::string prelude =
            "Opening CPNetFlux data connection transfer_id=GFID:" + transferId +
            " connections=" + std::to_string(connections);
        try {
            const std::string jobId = transferId;
            const int completionFd = completionFd_.get();
            std::thread worker([this, completionFd, jobId, direction, path, bytes, startedAt,
                                sharedListener, operation = std::move(operation)]() mutable {
                common::Status status;
                try {
                    status = operation(std::move(*sharedListener), controlFd_);
                } catch (const std::exception& error) {
                    status = common::Status::runtimeError(
                        std::string("async transfer exception: ") + error.what());
                } catch (...) {
                    status = common::Status::runtimeError("async transfer unknown exception");
                }
                {
                    std::lock_guard<std::mutex> lock(completionMutex_);
                    completions_.push_back(AsyncTransferCompletion{
                        jobId, direction, path, bytes, startedAt, std::move(status)});
                }
                const std::uint64_t one = 1;
                ssize_t notified = -1;
                do {
                    notified = ::write(completionFd, &one, sizeof(one));
                } while (notified < 0 && errno == EINTR);
            });
            jobs_.push_back(Job{transferId, std::move(worker)});
        } catch (const std::exception& error) {
            return sendLine(control, formatReply(
                450, std::string("Unable to start async transfer: ") + error.what()));
        } catch (...) {
            return sendLine(control, formatReply(450, "Unable to start async transfer"));
        }

        const common::Status sent = sendLine(control, formatReply(150, prelude));
        if (!sent.isOk()) {
            return sent;
        }
        emitControlEvent(logger_,
                         direction == "upload" ? "stor_start" : "retr_start",
                         direction, path, transferId, common::Status::ok(), bytes, startedAt);
        return common::Status::ok();
    }

    common::Result<std::string> readCommandLine(core::io::TlsConnection* control,
                                                std::string* buffer) {
        while (true) {
            const std::size_t newline = buffer->find('\n');
            if (newline != std::string::npos) {
                std::string line = buffer->substr(0, newline + 1);
                buffer->erase(0, newline + 1);
                while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
                    line.pop_back();
                }
                return line;
            }

            pollfd descriptors[2]{};
            descriptors[0].fd = control->fd();
            descriptors[0].events = POLLIN | POLLRDHUP | POLLERR | POLLHUP;
            descriptors[1].fd = completionFd_.get();
            descriptors[1].events = POLLIN;
            const int ready = ::poll(descriptors, 2, -1);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return systemStatus("poll async control", errno);
            }
            if ((descriptors[1].revents & POLLIN) != 0) {
                const common::Status completed = sendReadyCompletions(control);
                if (!completed.isOk()) {
                    return completed;
                }
            }
            if ((descriptors[0].revents & POLLNVAL) != 0) {
                return common::Status::runtimeError("async control fd is invalid");
            }
            if ((descriptors[0].revents & POLLIN) != 0) {
                char chunk[512];
                auto received = control->readSomeNonBlocking(chunk, sizeof(chunk));
                if (!received.isOk()) {
                    return received.status();
                }
                if (received.value() > 0) {
                    buffer->append(chunk, received.value());
                    if (buffer->size() > 8192) {
                        return common::Status::invalidArgument("control line exceeds 8192 bytes");
                    }
                    continue;
                }
            }
            if ((descriptors[0].revents & (POLLHUP | POLLRDHUP | POLLERR)) != 0) {
                return common::Status::runtimeError("control connection closed");
            }
        }
    }

    void joinAll() noexcept {
        for (auto& job : jobs_) {
            if (job.worker.joinable()) {
                job.worker.join();
            }
        }
        jobs_.clear();
    }

   private:
    struct Job {
        std::string transferId;
        std::thread worker;
    };

    common::Status sendReadyCompletions(core::io::TlsConnection* control) {
        std::uint64_t count = 0;
        while (::read(completionFd_.get(), &count, sizeof(count)) > 0) {
        }
        std::deque<AsyncTransferCompletion> ready;
        {
            std::lock_guard<std::mutex> lock(completionMutex_);
            ready.swap(completions_);
        }
        for (auto& completion : ready) {
            const std::string terminal =
                completion.status.isOk()
                    ? "Transfer complete transfer_id=GFID:" + completion.transferId
                    : "Transfer failed transfer_id=GFID:" + completion.transferId + ": " +
                          completion.status.message();
            const common::Status sent =
                sendLine(control, formatReply(completion.status.isOk() ? 226 : 550, terminal));
            emitControlEvent(logger_,
                             completion.status.isOk()
                                 ? (completion.direction == "upload" ? "stor_complete"
                                                                       : "retr_complete")
                                 : (completion.direction == "upload" ? "stor_failed"
                                                                       : "retr_failed"),
                             completion.direction, completion.path, completion.transferId,
                             completion.status, completion.bytes, completion.startedAt);
            auto job = std::find_if(jobs_.begin(), jobs_.end(), [&](const Job& candidate) {
                return candidate.transferId == completion.transferId;
            });
            if (job != jobs_.end()) {
                if (job->worker.joinable()) {
                    job->worker.join();
                }
                jobs_.erase(job);
            }
            if (!sent.isOk()) {
                return sent;
            }
        }
        return common::Status::ok();
    }

    EventLoggerPtr logger_;
    int controlFd_ = -1;
    core::io::UniqueFd completionFd_;
    std::mutex completionMutex_;
    std::deque<AsyncTransferCompletion> completions_;
    std::vector<Job> jobs_;
};

common::Result<std::string> readLine(core::io::TlsConnection* connection, std::string* buffer) {
    while (true) {
        const std::size_t newline = buffer->find('\n');
        if (newline != std::string::npos) {
            std::string line = buffer->substr(0, newline + 1);
            buffer->erase(0, newline + 1);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) {
                line.pop_back();
            }
            return line;
        }

        char chunk[512];
        auto received = connection->readSome(chunk, sizeof(chunk));
        if (!received.isOk()) {
            return received.status();
        }
        if (received.value() > 0) {
            buffer->append(chunk, received.value());
            if (buffer->size() > 8192) {
                return common::Status::invalidArgument("control line exceeds 8192 bytes");
            }
            continue;
        }
    }
}

std::string generateTransferId() {
    constexpr char kDigits[] = "0123456789abcdef";
    std::random_device random;
    std::string id(32, '0');
    for (char& value : id) {
        value = kDigits[random() & 0x0F];
    }
    return id;
}

common::Result<PassiveListener> openPassiveListener(const ControlServerOptions& options,
                                                    std::uint32_t connections,
                                                    core::io::DataTransport transport) {
    const std::uint32_t maxPort = std::numeric_limits<std::uint16_t>::max();
    for (std::uint32_t offset = 0; offset < kPassiveScanLimit; ++offset) {
        const std::uint32_t port = static_cast<std::uint32_t>(options.dataPortBase) + offset;
        if (port == 0 || port > maxPort) {
            break;
        }
        PassiveListener passive;
        passive.transport = transport;
        if (transport == core::io::DataTransport::Rdma) {
            if (!core::io::rdmaTransportAvailable()) {
                return common::Status::runtimeError(
                    "RDMA data transport unavailable: this build has no rdma-core support");
            }
            auto listener = core::io::RdmaListener::listen(
                options.host.c_str(), static_cast<std::uint16_t>(port), static_cast<int>(connections));
            if (!listener.isOk()) continue;
            passive.rdma = std::move(listener.value());
        } else {
            auto listener = core::io::createListener(
                options.host.c_str(), static_cast<std::uint16_t>(port), static_cast<int>(connections));
            if (!listener.isOk()) continue;
            passive.fd = std::move(listener.value());
        }
        passive.port = static_cast<std::uint16_t>(port);
        return passive;
    }
    return common::Status::runtimeError("no passive data port available");
}

std::string epsvReply(std::uint16_t port, const std::string& proof = {}) {
    return formatReply(229, "Entering Extended Passive Mode (|||" + std::to_string(port) + "|)" +
                            (proof.empty() ? "" : " site_bind=" + proof));
}

common::Status acceptSiteData(core::io::TlsConnection* control, PassiveListener* passive,
                             const ControlServerOptions& options, const std::string& peerPin) {
    std::array<std::uint8_t, 32> entropy{};
    ssize_t count;
    do {
        count = ::getrandom(entropy.data(), entropy.size(), 0);
    } while (count < 0 && errno == EINTR);
    if (count != static_cast<ssize_t>(entropy.size()))
        return common::Status::runtimeError("cannot generate V3 site data proof");
    constexpr std::string_view hex = "0123456789abcdef";
    std::string proof;
    proof.reserve(entropy.size() * 2);
    for (const auto byte : entropy) {
        proof += hex[byte >> 4];
        proof += hex[byte & 0x0f];
    }
    auto status = sendLine(control, epsvReply(passive->port, proof));
    if (!status.isOk()) return status;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    pollfd descriptors[]{{passive->fd.get(), POLLIN, 0}, {control->fd(), 0, 0}};
    int ready;
    do {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) return common::Status::runtimeError("V3 site data accept timed out");
        ready = ::poll(descriptors, 2, static_cast<int>(left));
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0 || descriptors[1].revents || !(descriptors[0].revents & POLLIN))
        return common::Status::runtimeError("V3 site data accept interrupted");

    core::io::UniqueFd fd(::accept4(passive->fd.get(), nullptr, nullptr, SOCK_CLOEXEC));
    passive->fd.reset();
    if (!fd.isValid()) return common::Status::runtimeError("cannot accept V3 site data socket");
    const timeval timeout{5, 0};
    if (::setsockopt(fd.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        ::setsockopt(fd.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0)
        return common::Status::runtimeError("cannot set V3 site data admission timeout");
    auto data = core::io::acceptFramedDataSocket(std::move(fd), options.dataTlsMode, options.tls);
    if (!data.isOk()) return data.status();
    auto dataPin = data.value().peerSpkiSha256();
    if (!dataPin.isOk() || dataPin.value() != peerPin)
        return common::Status::runtimeError("V3 site data identity mismatch");
    std::array<std::uint8_t, 64> provided{};
    status = data.value().readAll(provided.data(), provided.size());
    if (!status.isOk() || std::chrono::steady_clock::now() >= deadline ||
        !std::equal(provided.begin(), provided.end(), proof.begin()))
        return common::Status::runtimeError("V3 site data proof rejected");
    const timeval noTimeout{};
    if (::setsockopt(data.value().fd(), SOL_SOCKET, SO_RCVTIMEO, &noTimeout, sizeof(noTimeout)) != 0 ||
        ::setsockopt(data.value().fd(), SOL_SOCKET, SO_SNDTIMEO, &noTimeout, sizeof(noTimeout)) != 0)
        return common::Status::runtimeError("cannot restore V3 site data socket");
    passive->siteExpiry = deadline;
    passive->siteData = std::move(data.value());
    return common::Status::ok();
}

std::string pasvHostForReply(int controlFd, const std::string& configuredHost) {
    if (configuredHost != "0.0.0.0" && configuredHost != "::") {
        return configuredHost;
    }

    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    if (::getsockname(controlFd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        return "127.0.0.1";
    }
    if (address.ss_family == AF_INET) {
        char text[INET_ADDRSTRLEN];
        const auto* ipv4 = reinterpret_cast<const sockaddr_in*>(&address);
        if (::inet_ntop(AF_INET, &ipv4->sin_addr, text, sizeof(text)) != nullptr) {
            return text;
        }
    }
    return "127.0.0.1";
}

common::Result<std::string> pasvReply(int controlFd, const std::string& configuredHost,
                                      std::uint16_t port) {
    const std::string host = pasvHostForReply(controlFd, configuredHost);
    in_addr address{};
    if (::inet_pton(AF_INET, host.c_str(), &address) != 1) {
        return common::Status::invalidArgument("PASV requires an IPv4 bind address");
    }

    const auto* octets = reinterpret_cast<const unsigned char*>(&address.s_addr);
    std::ostringstream payload;
    payload << "Entering Passive Mode (" << static_cast<int>(octets[0]) << ","
            << static_cast<int>(octets[1]) << "," << static_cast<int>(octets[2]) << ","
            << static_cast<int>(octets[3]) << "," << (port / 256) << "," << (port % 256) << ")";
    return formatReply(227, payload.str());
}

common::Result<core::io::UniqueFd> acceptDataConnection(int listenerFd) {
    while (true) {
        const int acceptedFd = ::accept4(listenerFd, nullptr, nullptr, SOCK_CLOEXEC);
        if (acceptedFd >= 0) {
            return core::io::UniqueFd(acceptedFd);
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            pollfd pollFd{};
            pollFd.fd = listenerFd;
            pollFd.events = POLLIN;
            const int ready = ::poll(&pollFd, 1, 30000);
            if (ready > 0) {
                continue;
            }
            if (ready == 0) {
                return common::Status::runtimeError("timed out waiting for data connection");
            }
            if (errno == EINTR) {
                continue;
            }
            return systemStatus("poll data listener", errno);
        }
        return systemStatus("accept data", errno);
    }
}

common::Status sendAsciiData(PassiveListener* passive, const std::string& payload) {
    if (passive == nullptr || !passive->valid() ||
        passive->transport != core::io::DataTransport::Tcp) {
        return common::Status::runtimeError("passive data listener is not ready");
    }
    auto dataFd = acceptDataConnection(passive->fd.get());
    if (!dataFd.isOk()) {
        return dataFd.status();
    }
    passive->reset();
    return sendAllRaw(dataFd.value().get(), payload);
}

common::Result<std::uint64_t> fileSizeOfPath(const std::string& path) {
    struct stat statBuffer {};
    if (::stat(path.c_str(), &statBuffer) != 0) {
        return systemStatus("stat file", errno);
    }
    if (statBuffer.st_size < 0) {
        return common::Status::runtimeError("file size is negative");
    }
    return static_cast<std::uint64_t>(statBuffer.st_size);
}

common::Result<std::int64_t> mtimeOfPath(const std::string& path) {
    struct stat statBuffer {};
    if (::stat(path.c_str(), &statBuffer) != 0) {
        return systemStatus("stat file", errno);
    }
    return static_cast<std::int64_t>(statBuffer.st_mtime);
}

common::Result<std::vector<ControlListEntry>> readDirectoryEntries(const std::string& directory) {
    std::vector<ControlListEntry> entries;
    std::error_code error;
    for (const std::filesystem::directory_entry& entry :
         std::filesystem::directory_iterator(directory, error)) {
        if (error) {
            return common::Status::systemError("directory iteration failed: " + error.message(),
                                               error.value());
        }
        const std::string name = entry.path().filename().string();
        if (name.empty() || name == "." || name == "..") {
            continue;
        }
        ControlListEntry item;
        item.name = name;
        item.isDirectory = entry.is_directory(error);
        if (error) {
            return common::Status::systemError("directory entry type failed: " + error.message(),
                                               error.value());
        }
        const bool isRegularFile = !item.isDirectory && entry.is_regular_file(error);
        if (error) {
            return common::Status::systemError("directory entry type failed: " + error.message(),
                                               error.value());
        }
        if (isRegularFile && core::tree::isInternalTransferSidecar(entry.path().string())) {
            continue;
        }
        if (isRegularFile) {
            item.size = entry.file_size(error);
            if (error) {
                return common::Status::systemError(
                    "directory entry size failed: " + error.message(), error.value());
            }
        }
        auto mtime = mtimeOfPath(entry.path().string());
        if (!mtime.isOk()) {
            return mtime.status();
        }
        item.mtimeUnixSeconds = mtime.value();
        entries.push_back(std::move(item));
    }
    if (error) {
        return common::Status::systemError("directory iteration failed: " + error.message(),
                                           error.value());
    }
    std::sort(entries.begin(), entries.end(),
              [](const ControlListEntry& left, const ControlListEntry& right) {
                  return left.name < right.name;
              });
    return entries;
}

common::Status validateOutputBeforeStor(const std::string& outputPath, bool resume) {
    auto outputExists = storage::PosixFile::pathExists(outputPath);
    if (!outputExists.isOk()) {
        return outputExists.status();
    }
    if (outputExists.value()) {
        return common::Status::invalidArgument("output file already exists");
    }

    const std::string manifestPath = checkpoint::manifestPathForOutput(outputPath);
    auto manifestExists = storage::PosixFile::pathExists(manifestPath);
    if (!manifestExists.isOk()) {
        return manifestExists.status();
    }
    if (resume && !manifestExists.value()) {
        return common::Status::invalidArgument("manifest is required for REST resume");
    }
    if (!resume && manifestExists.value()) {
        return common::Status::invalidArgument("manifest already exists; use REST GFID token");
    }
    return common::Status::ok();
}

common::Status runSize(core::io::TlsConnection* control, const ControlServerOptions& controlOptions,
                       const ControlSession& session, const ControlResponse& response,
                       const EventLoggerPtr& logger) {
    auto path = resolveControlPath(controlOptions.root, session.workingDirectory(), response.path,
                                   ControlPathKind::ExistingFile, "SIZE");
    if (!path.isOk()) {
        emitControlEvent(logger, "metadata_failed", "", response.path, "", path.status());
        return sendLine(control, formatReply(550, path.status().message()));
    }
    auto size = fileSizeOfPath(path.value().fullPath);
    if (!size.isOk()) {
        emitControlEvent(logger, "metadata_failed", "", response.path, "", size.status());
        return sendLine(control, formatReply(550, size.status().message()));
    }
    return sendLine(control, formatReply(213, std::to_string(size.value())));
}

common::Status runMdtm(core::io::TlsConnection* control, const ControlServerOptions& controlOptions,
                       const ControlSession& session, const ControlResponse& response,
                       const EventLoggerPtr& logger) {
    auto path = resolveControlPath(controlOptions.root, session.workingDirectory(), response.path,
                                   ControlPathKind::ExistingFile, "MDTM");
    if (!path.isOk()) {
        emitControlEvent(logger, "metadata_failed", "", response.path, "", path.status());
        return sendLine(control, formatReply(550, path.status().message()));
    }
    auto mtime = mtimeOfPath(path.value().fullPath);
    if (!mtime.isOk()) {
        emitControlEvent(logger, "metadata_failed", "", response.path, "", mtime.status());
        return sendLine(control, formatReply(550, mtime.status().message()));
    }
    return sendLine(control, formatReply(213, formatMdtmTime(mtime.value())));
}

common::Status runCwd(core::io::TlsConnection* control, const ControlServerOptions& controlOptions,
                      ControlSession* session, const ControlResponse& response,
                      const EventLoggerPtr& logger) {
    if (response.path == ".." && session->workingDirectory() == "/") {
        session->setWorkingDirectory("/");
        return sendLine(control, formatReply(250, "Directory changed to /"));
    }
    auto path = resolveControlPath(controlOptions.root, session->workingDirectory(), response.path,
                                   ControlPathKind::ExistingDirectory, "CWD");
    if (!path.isOk()) {
        emitControlEvent(logger, "metadata_failed", "", response.path, "", path.status());
        return sendLine(control, formatReply(550, path.status().message()));
    }
    session->setWorkingDirectory(path.value().virtualPath);
    return sendLine(control,
                    formatReply(250, "Directory changed to " + path.value().virtualPath));
}

common::Status runListLike(core::io::TlsConnection* control, ControlSession& session, PassiveListener* passive,
                           const ControlServerOptions& controlOptions,
                           const ControlResponse& response, bool namesOnly,
                           const EventLoggerPtr& logger) {
    if (passive == nullptr || !passive->valid() ||
        passive->transport != core::io::DataTransport::Tcp) {
        emitControlEvent(logger, namesOnly ? "nlst_failed" : "list_failed", "", response.path, "",
                         common::Status::runtimeError("Passive data listener is not ready"));
        if (passive != nullptr) passive->reset();
        return sendLine(control, formatReply(550, "Passive data listener is not ready"));
    }
    auto path = resolveControlPath(controlOptions.root, session.workingDirectory(), response.path,
                                   ControlPathKind::ExistingDirectory, namesOnly ? "NLST" : "LIST");
    if (!path.isOk()) {
        passive->fd.reset();
        session.clearPassiveReady();
        emitControlEvent(logger, namesOnly ? "nlst_failed" : "list_failed", "", response.path, "",
                         path.status());
        return sendLine(control, formatReply(550, path.status().message()));
    }
    auto entries = readDirectoryEntries(path.value().fullPath);
    if (!entries.isOk()) {
        passive->fd.reset();
        session.clearPassiveReady();
        emitControlEvent(logger, namesOnly ? "nlst_failed" : "list_failed", "", response.path, "",
                         entries.status());
        return sendLine(control, formatReply(550, entries.status().message()));
    }

    const std::string payload =
        namesOnly ? formatNlst(entries.value()) : formatList(entries.value());
    common::Status status = sendLine(
        control, formatReply(150, namesOnly ? "Opening NLST data" : "Opening LIST data"));
    if (!status.isOk()) {
        return status;
    }
    status = sendAsciiData(passive, payload);
    session.clearPassiveReady();
    if (!status.isOk()) {
        (void)sendLine(control, formatReply(425, status.message()));
        emitControlEvent(logger, namesOnly ? "nlst_failed" : "list_failed", "", response.path, "",
                         status);
        return status;
    }
    return sendLine(control, formatReply(226, namesOnly ? "NLST complete" : "LIST complete"));
}

common::Status runStor(core::io::TlsConnection* control, ControlSession& session, PassiveListener* passive,
                       const ControlServerOptions& controlOptions,
                       const ControlResponse& response, const EventLoggerPtr& logger,
                       AsyncTransferRegistry* asyncTransfers) {
    if (passive == nullptr || !passive->valid() ||
        passive->transport != core::io::DataTransport::Tcp) {
        emitControlEvent(logger, "stor_failed", "upload", response.path, "",
                         common::Status::runtimeError("Passive data listener is not ready"));
        if (passive != nullptr) passive->reset();
        return sendLine(control, formatReply(550, "Passive data listener is not ready"));
    }

    auto outputPath =
        resolveStorPath(controlOptions.root, session.workingDirectory(), response.path);
    if (!outputPath.isOk()) {
        emitControlEvent(logger, "stor_failed", "upload", response.path, "",
                         outputPath.status());
        return sendLine(control, formatReply(550, outputPath.status().message()));
    }

    const std::string transferId = response.resume ? response.transferId : generateTransferId();
    const common::Status outputStatus =
        validateOutputBeforeStor(outputPath.value(), response.resume);
    if (!outputStatus.isOk()) {
        emitControlEvent(logger, "stor_failed", "upload", response.path, transferId, outputStatus);
        return sendLine(control, formatReply(550, outputStatus.message()));
    }

    config::FileTransferOptions fileOptions;
    fileOptions.host = controlOptions.host;
    fileOptions.port = passive->port;
    fileOptions.connections = response.connections;
    fileOptions.bufferSize = controlOptions.bufferSize;
    fileOptions.chunkSize = controlOptions.chunkSize;
    fileOptions.path = outputPath.value();
    fileOptions.transferId = transferId;
    fileOptions.checksumAlgorithm = controlOptions.checksumAlgorithm;
    fileOptions.checksumBackend = controlOptions.checksumBackend;
    fileOptions.manifestFlushPolicy = controlOptions.manifestFlushPolicy;
    fileOptions.manifestFlushIntervalChunks = controlOptions.manifestFlushIntervalChunks;
    fileOptions.finalVerifyPolicy = controlOptions.finalVerifyPolicy;
    fileOptions.commitSyncPolicy = controlOptions.commitSyncPolicy;
    fileOptions.preallocateMode = controlOptions.preallocateMode;
    fileOptions.fileIo = controlOptions.fileIo;
    fileOptions.dataTls = controlOptions.tls;
    fileOptions.dataTls.mode = controlOptions.dataTlsMode == core::io::DataTlsMode::Required
                                   ? core::io::TlsMode::Required
                                   : core::io::TlsMode::Off;
    fileOptions.dataTlsMode = controlOptions.dataTlsMode;
    fileOptions.resume = response.resume;

    const std::string prelude = "Opening CPNetFlux data connection transfer_id=GFID:" + transferId +
                                " connections=" + std::to_string(response.connections);
    const auto startedAt = std::chrono::steady_clock::now();
    if (asyncTransfers != nullptr) {
        return asyncTransfers->start(
            control, passive, transferId, "upload", response.path, 0, startedAt, response.connections,
            [fileOptions = std::move(fileOptions)](core::io::UniqueFd listener,
                                                   int controlFd) mutable {
                return core::io::runFileTransferServerOnListener(
                    fileOptions, std::move(listener), controlFd);
            });
    }
    common::Status status = sendLine(control, formatReply(150, prelude));
    if (!status.isOk()) {
        emitControlEvent(logger, "stor_failed", "upload", response.path, transferId, status);
        return status;
    }

    emitControlEvent(logger, "stor_start", "upload", response.path, transferId,
                     common::Status::ok(), 0, startedAt);
    core::io::UniqueFd listener = std::move(passive->fd);
    passive->port = 0;
    status = core::io::runFileTransferServerOnListener(fileOptions, std::move(listener), session.pipelineOptIn() ? control->fd() : -1);
    if (!status.isOk()) {
        (void)sendLine(control, formatReply(550, "Transfer failed transfer_id=GFID:" + transferId + ": " + status.message()));
        emitControlEvent(logger, "stor_failed", "upload", response.path, transferId, status, 0,
                         startedAt);
        return status;
    }

    session.clearPassiveReady();
    auto bytes = fileSizeOfPath(outputPath.value());
    emitControlEvent(logger, "stor_complete", "upload", response.path, transferId,
                     common::Status::ok(), bytes.isOk() ? bytes.value() : 0, startedAt);
    return sendLine(control,
                    formatReply(226, "Transfer complete transfer_id=GFID:" + transferId));
}

common::Status runRetr(core::io::TlsConnection* control, ControlSession& session, PassiveListener* passive,
                       const ControlServerOptions& controlOptions,
                       const ControlResponse& response, const EventLoggerPtr& logger,
                       AsyncTransferRegistry* asyncTransfers) {
    if (passive == nullptr || !passive->valid() ||
        passive->transport != core::io::DataTransport::Tcp) {
        emitControlEvent(logger, "retr_failed", "download", response.path, "",
                         common::Status::runtimeError("Passive data listener is not ready"));
        if (passive != nullptr) passive->reset();
        return sendLine(control, formatReply(550, "Passive data listener is not ready"));
    }

    auto inputPath =
        resolveRetrPath(controlOptions.root, session.workingDirectory(), response.path);
    if (!inputPath.isOk()) {
        emitControlEvent(logger, "retr_failed", "download", response.path, "",
                         inputPath.status());
        return sendLine(control, formatReply(550, inputPath.status().message()));
    }

    const std::string transferId = response.resume ? response.transferId : generateTransferId();
    auto sourceVirtualPath = resolveVirtualPath(session.workingDirectory(), response.path, false);
    if (!sourceVirtualPath.isOk()) {
        emitControlEvent(logger, "retr_failed", "download", response.path, transferId,
                         sourceVirtualPath.status());
        return sendLine(control, formatReply(550, sourceVirtualPath.status().message()));
    }
    std::string sourcePath = sourceVirtualPath.value();
    if (!sourcePath.empty() && sourcePath.front() == '/') {
        sourcePath.erase(sourcePath.begin());
    }
    core::io::FileDownloadSenderOptions senderOptions;
    senderOptions.path = inputPath.value();
    senderOptions.transferId = transferId;
    senderOptions.connections = response.connections;
    senderOptions.chunkSize = controlOptions.chunkSize;
    senderOptions.bufferSize = controlOptions.bufferSize;
    senderOptions.checksumAlgorithm = controlOptions.checksumAlgorithm;
    senderOptions.checksumBackend = controlOptions.checksumBackend;
    senderOptions.fileIo = controlOptions.fileIo;
    senderOptions.dataTls = controlOptions.tls;
    senderOptions.dataTls.mode = controlOptions.dataTlsMode == core::io::DataTlsMode::Required
                                     ? core::io::TlsMode::Required
                                     : core::io::TlsMode::Off;
    senderOptions.dataTlsMode = controlOptions.dataTlsMode;
    senderOptions.resume = response.resume;
    senderOptions.sourcePath = sourcePath;

    const std::string prelude =
        "Opening CPNetFlux download data connection transfer_id=GFID:" + transferId +
        " connections=" + std::to_string(response.connections);
    const auto startedAt = std::chrono::steady_clock::now();
    auto bytes = fileSizeOfPath(inputPath.value());
    if (asyncTransfers != nullptr) {
        return asyncTransfers->start(
            control, passive, transferId, "download", response.path,
            bytes.isOk() ? bytes.value() : 0, startedAt, response.connections,
            [senderOptions = std::move(senderOptions)](core::io::UniqueFd listener,
                                                       int controlFd) mutable {
                return core::io::runFramedFileSenderOnListener(
                    senderOptions, std::move(listener), controlFd);
            });
    }
    common::Status status = sendLine(control, formatReply(150, prelude));
    if (!status.isOk()) {
        emitControlEvent(logger, "retr_failed", "download", response.path, transferId, status);
        return status;
    }

    emitControlEvent(logger, "retr_start", "download", response.path, transferId,
                     common::Status::ok(), bytes.isOk() ? bytes.value() : 0, startedAt);
    core::io::UniqueFd listener = std::move(passive->fd);
    passive->port = 0;
    status = core::io::runFramedFileSenderOnListener(senderOptions, std::move(listener), session.pipelineOptIn() ? control->fd() : -1);
    if (!status.isOk()) {
        (void)sendLine(control, formatReply(550, "Transfer failed transfer_id=GFID:" + transferId + ": " + status.message()));
        emitControlEvent(logger, "retr_failed", "download", response.path, transferId, status,
                         bytes.isOk() ? bytes.value() : 0, startedAt);
        return status;
    }

    session.clearPassiveReady();
    emitControlEvent(logger, "retr_complete", "download", response.path, transferId,
                     common::Status::ok(), bytes.isOk() ? bytes.value() : 0, startedAt);
    return sendLine(control,
                    formatReply(226, "Transfer complete transfer_id=GFID:" + transferId));
}


core::io::PersistentTransferPolicy persistentPolicy(const ControlServerOptions& options,
    bool resume=false, std::uint32_t compressionCodecs=0) {
    core::io::PersistentTransferPolicy p;
    p.options.chunkSize=options.chunkSize;p.options.bufferSize=options.bufferSize;
    p.options.checksumAlgorithm=options.checksumAlgorithm;p.options.checksumBackend=options.checksumBackend;
    p.options.fileIo=options.fileIo;p.options.manifestFlushPolicy=options.manifestFlushPolicy;
    p.options.manifestFlushIntervalChunks=options.manifestFlushIntervalChunks;
    p.options.finalVerifyPolicy=options.finalVerifyPolicy;p.options.commitSyncPolicy=options.commitSyncPolicy;
    p.options.preallocateMode=options.preallocateMode;p.options.resume=resume;
    p.options.hotPathCompression.codecMask=compressionCodecs;
    p.options.overwrite = options.siteOverwrite;
    p.authorizePublication = options.siteAuthorizePublication;
    return p;
}
struct DirectoryLifetime {
    std::atomic<bool> released{false};
    void recordTerminal(const common::Status& status) {
        if (status.isOk() || status.code() == common::StatusCode::TransportError) return;
        std::lock_guard lock(terminalMutex);
        if (terminalStatus.isOk()) {
            terminalStatus = status;
            core::io::detail::emitDiagnosticRecord(stderr,"CPNETFLUX_V3_BATCH_TERMINAL code=" +
                std::to_string(static_cast<int>(status.code())) + " message=" + status.message() + "\n");
        }
    }
    common::Status terminal() {
        std::lock_guard lock(terminalMutex);
        return terminalStatus;
    }
 private:
    std::mutex terminalMutex;
    common::Status terminalStatus;
};
struct ManagedGrantIdentity {
    std::string revision;
    std::string root;
    dev_t device;
    ino_t inode;
    bool overwrite;
    bool operator==(const ManagedGrantIdentity&) const = default;
};

common::Result<ManagedGrantIdentity> managedGrantIdentity(
    const std::string& path, const std::string& boundary, const std::string& pin,
    bool upload, const std::string& alias) {
    auto grant = findSiteGrant(path, pin, upload, alias, boundary);
    if (!grant.isOk()) return grant.status();
    struct stat info {};
    if (::lstat(grant.value().root.c_str(), &info) != 0 || !S_ISDIR(info.st_mode))
        return common::Status::invalidArgument("V3 site directory is unavailable");
    return ManagedGrantIdentity{grant.value().revision, grant.value().root,
                                info.st_dev, info.st_ino, grant.value().overwrite};
}

using core::io::TcpDownloadPlan;

bool allowDownloadPlan() {
    return !std::getenv("CPNETFLUX_EXPERIMENTAL_TCP_TAIL") &&
           !std::getenv("CPNETFLUX_TCP_RANGES_PER_CHANNEL") &&
           !std::getenv("CPNETFLUX_SENDER_PACING_BYTES_PER_SECOND") &&
           !std::getenv("CPNETFLUX_TCP_KERNEL_PACING_BYTES_PER_SECOND") &&
           !std::getenv("CPNETFLUX_SENDER_PAYLOAD_EXECUTION");
}

struct DynamicDirectory {
    TcpDownloadPlan request = TcpDownloadPlan::Compatible;
    TcpDownloadPlan selected = TcpDownloadPlan::Compatible;
    std::shared_ptr<DirectoryLifetime> lifetime = std::make_shared<DirectoryLifetime>();
    ~DynamicDirectory() {
        transactions.reset();
        queue.reset();
        lifetime->released.store(true, std::memory_order_release);
    }
    std::string destination;
    std::uint32_t dataBytes = 0;
    bool directoryMetadata = false;
    bool upload;
    std::uint32_t compressionCodecs = 0;
    std::uint32_t channels, window, total;
    double scanSeconds = 0;
    std::shared_ptr<core::io::PersistentDirectoryBatch> batch;
    std::unique_ptr<core::io::DynamicFileQueue> queue;
    std::shared_ptr<core::io::PersistentTransferContext> transactions = core::io::makePersistentTransferContext();
    std::mutex senderProfileMutex;
    std::vector<core::io::SenderWorkProfile> senderProfiles;
    std::vector<bool> senderProfileSeen;
    std::uint32_t senderProfileArrivals = 0, senderProfileSeenCount = 0;
    void publishSenderProfile(std::uint32_t channel, core::io::SenderWorkProfile profile,
                              const std::string& batchId, bool enabled) {
        std::lock_guard lock(senderProfileMutex);
        if (senderProfiles.empty()) { senderProfiles.resize(channels); senderProfileSeen.resize(channels); }
        ++senderProfileArrivals;
        if (!senderProfileSeen[channel]) { senderProfileSeen[channel] = true; ++senderProfileSeenCount; }
        senderProfiles[channel] = std::move(profile);
        if (senderProfileSeenCount != channels) return;
        std::ostringstream out;
        out << std::setprecision(17) << "CPNETFLUX_SENDER_WORK {\"batch_id\":\"" << batchId
            << "\",\"channels\":" << channels << ",\"attempt_records\":" << senderProfileArrivals << ",\"profile\":";
        core::io::appendSenderWorkProfile(out, enabled, true, senderProfiles);
        out << "}\n";
        core::io::detail::emitDiagnosticRecord(stdout, out.str());
    }
};
struct DirectoryRegistration {
    std::shared_ptr<DynamicDirectory> directory;
    std::shared_ptr<DirectoryLifetime> lifetime;
    std::optional<ManagedGrantIdentity> managedGrant;
};
std::mutex directoryRegistryMutex;
std::unordered_map<std::string, DirectoryRegistration> directoryRegistry;
struct DirectoryDrainResult { bool drained = true; common::Status terminalStatus; };
DirectoryDrainResult drainDynamicDirectory(const std::string& key,
                                          const std::optional<ManagedGrantIdentity>& grant) {
    std::lock_guard lock(directoryRegistryMutex);
    const auto found = directoryRegistry.find(key);
    if (found == directoryRegistry.end()) return {};
    auto& registration = found->second;
    if (registration.managedGrant != grant)
        return {true, common::Status::invalidArgument("V3 site batch authorization changed")};
    if (registration.lifetime->released.load(std::memory_order_acquire))
        return {true, registration.lifetime->terminal()};
    if (!registration.directory) {
        registration.lifetime->released.store(true, std::memory_order_release);
        return {true, registration.lifetime->terminal()};
    }
    if (!registration.directory->batch->allChannelsDetached()) return {false, {}};
    // Read after detachment: every channel records its terminal error before unbinding.
    const auto terminal = registration.lifetime->terminal();
    registration.lifetime->released.store(true, std::memory_order_release);
    registration.directory.reset();
    return {true, terminal};
}
void releaseCompletedDynamicDirectory(
    const std::string& key, const std::shared_ptr<DynamicDirectory>& directory) {
    if (key.empty() || !directory) return;
    std::lock_guard lock(directoryRegistryMutex);
    const auto found = directoryRegistry.find(key);
    if (found == directoryRegistry.end() || found->second.directory != directory) return;
    const bool complete = directory->batch->completeAndDetached();
    const bool terminalAndDetached =
        !found->second.lifetime->terminal().isOk() &&
        directory->batch->allChannelsDetached();
    if (!complete && !terminalAndDetached) return;
    found->second.lifetime->released.store(true, std::memory_order_release);
    found->second.directory.reset();
}
common::Result<std::shared_ptr<DynamicDirectory>> acquireDynamicDirectory(
    const std::string& key, const std::string& destination, bool upload,
    std::uint32_t channels, std::uint32_t window, std::uint32_t requestedTotal,
    std::uint32_t channelIndex, std::uint64_t chunkSize,
    checksum::ChecksumAlgorithm checksumAlgorithm,
    const ControlServerOptions& policyOptions, std::uint32_t compressionCodecs,
    const std::optional<ManagedGrantIdentity>& managedGrant, std::uint32_t dataBytes,
    bool directoryMetadata, bool resume, TcpDownloadPlan plan) {
    std::lock_guard lock(directoryRegistryMutex);
    for (auto i = directoryRegistry.begin(); i != directoryRegistry.end();)
        if (i->second.lifetime->released.load(std::memory_order_acquire))
            i = directoryRegistry.erase(i);
        else ++i;
    const auto found = directoryRegistry.find(key);
    if (found != directoryRegistry.end() && found->second.directory) {
        auto existing = found->second.directory;
        if (found->second.managedGrant != managedGrant)
            return common::Status::invalidArgument("V3 site authorization changed");
        if (existing->request != plan || existing->destination != destination || existing->upload != upload ||
            existing->compressionCodecs != compressionCodecs ||
            existing->channels != channels || existing->window != window ||
            (managedGrant && (existing->dataBytes != dataBytes || existing->directoryMetadata != directoryMetadata)) ||
            (upload && existing->total != requestedTotal)) {
            auto error = common::Status::invalidArgument("dynamic batch parameters changed");
            if (!managedGrant) existing->batch->cancel(error);
            return error;
        }
        auto attached = existing->batch->attach(channelIndex);
        if (!attached.isOk()) return attached;
        return existing;
    }
    if (found != directoryRegistry.end()) directoryRegistry.erase(found);
    if (directoryRegistry.size() >= 64) return common::Status::runtimeError("dynamic batch capacity exhausted");
    auto created = std::make_shared<DynamicDirectory>();
    created->transactions=core::io::makePersistentTransferContext(
        persistentPolicy(policyOptions,false,compressionCodecs));
    created->request = plan;
    created->destination = destination; created->upload = upload;
    created->dataBytes = dataBytes;
    created->directoryMetadata = directoryMetadata;
    created->compressionCodecs = compressionCodecs;
    created->channels = channels; created->window = window; created->total = requestedTotal;
    if (!upload) {
        const auto scanStarted = std::chrono::steady_clock::now();
        auto scanned = core::io::scanPersistentTree(destination, !policyOptions.sitePolicyPath.empty());
        created->scanSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now()-scanStarted).count();
        if (!scanned.isOk()) return scanned.status();
        if (scanned.value().size() >= UINT32_MAX)
            return common::Status::invalidArgument("too many dynamic directory files");
        created->total = static_cast<std::uint32_t>(scanned.value().size());
        std::vector<core::io::PersistentFileIdentity> files;
        for (const auto& file : scanned.value()) {
            const auto id = static_cast<std::uint32_t>(files.size()+1);
            files.push_back({id,id,file.size,file.relativePath,generateTransferId(),chunkSize,file.mtimeUnixSeconds,
                             checksumAlgorithm, {}});
        }
        // Only the download sender partitions the file. V3 carries explicit offsets
        // and range counts, so the receiver needs no matching planner configuration.
        std::uint32_t rangesPerChannel = 2;
        if (const char* value = std::getenv("CPNETFLUX_TCP_RANGES_PER_CHANNEL");
            value && policyOptions.dataTransport == core::io::DataTransport::Tcp && !managedGrant) {
            const std::string_view text(value);
            const auto result = std::from_chars(text.data(), text.data() + text.size(), rangesPerChannel);
            if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
                rangesPerChannel < 2 || rangesPerChannel > 16)
                return common::Status::invalidArgument("CPNETFLUX_TCP_RANGES_PER_CHANNEL must be 2..16");
        }
        const char* tail = std::getenv("CPNETFLUX_EXPERIMENTAL_TCP_TAIL");
#ifdef __linux__
        if (plan != TcpDownloadPlan::Compatible && allowDownloadPlan() && !managedGrant &&
            files.size() == 1 && window == 2 && !resume && !compressionCodecs &&
            policyOptions.tls.mode == core::io::TlsMode::Off &&
            policyOptions.dataTransport == core::io::DataTransport::Tcp &&
            policyOptions.dataTlsMode == core::io::DataTlsMode::Off &&
            checksumAlgorithm == checksum::ChecksumAlgorithm::Crc32c &&
            dataBytes == 262144 && chunkSize == (1U << 20) &&
            core::io::supportedDownloadSize(files.front().totalSize, channels)) {
            created->selected = plan;
            tail = plan == TcpDownloadPlan::Inline ? "service" : "taper";
        }
#endif
        const bool forecast = tail && std::string_view(tail) == "forecast";
        const bool delivery = tail && std::string_view(tail) == "delivery";
        const bool serviceAware = delivery || forecast || (tail && std::string_view(tail) == "service");
        const bool tapered = tail && (std::string_view(tail) == "taper" || serviceAware) && !managedGrant &&
            !resume && !compressionCodecs && dataBytes == 262144 &&
            policyOptions.dataTransport == core::io::DataTransport::Tcp &&
            policyOptions.dataTlsMode == core::io::DataTlsMode::Off &&
            checksumAlgorithm == checksum::ChecksumAlgorithm::Crc32c &&
            !std::getenv("CPNETFLUX_TCP_RANGES_PER_CHANNEL");
        auto expanded = core::io::expandPersistentFileRanges(files, channels, rangesPerChannel, tapered);
        if (!expanded.isOk()) return expanded.status();
        const bool interleave = !managedGrant && dataBytes == 262144 && channels > 1 &&
            policyOptions.dataTransport == core::io::DataTransport::Tcp &&
            policyOptions.dataTlsMode == core::io::DataTlsMode::Off && !compressionCodecs &&
            files.size() > 1;
        if (interleave) core::io::interleaveDownloadRanges(expanded.value(), channels);
        created->queue = std::make_unique<core::io::DynamicFileQueue>(
            std::move(expanded.value()), channels, window, channels*window*2, interleave);
        if (tapered && serviceAware && files.size() == 1 && channels >= 4 && window == 2 &&
            files.front().chunkSize == (1U << 20) && core::io::taperedRangeCount(files.front().totalSize, channels) == 4 * channels) {
            const char* trace = std::getenv("CPNETFLUX_EXPERIMENTAL_SERVICE_TRACE");
            auto enabled = created->queue->enableServiceAwareTail(forecast, delivery,
                trace && std::string_view(trace) == "snapshot");
            if (!enabled.isOk()) return enabled;
        }
    }
    created->batch = std::make_shared<core::io::PersistentDirectoryBatch>(
        created->total, channels, managedGrant.has_value());
    auto attached = created->batch->attach(channelIndex);
    if (!attached.isOk()) return attached;
    directoryRegistry[key] = {created, created->lifetime, managedGrant};
    return created;
}
struct DynamicDirectoryGuard {
    std::shared_ptr<DynamicDirectory> directory;
    std::string key;
    std::uint32_t channel = 0;
    bool attached = false, success = false, handled = false;
    int controlFd = -1;
    void detach() {
        if (!directory || !attached) return;
        directory->batch->unbind(channel, controlFd);
        attached = false;
        releaseCompletedDynamicDirectory(key, directory);
    }
    ~DynamicDirectoryGuard() {
        if (!directory || !attached) return;
        if (!success && !handled) {
            const auto batchStatus = directory->batch->status();
            if (batchStatus.code() != common::StatusCode::Ok &&
                batchStatus.code() != common::StatusCode::TransportError)
                directory->lifetime->recordTerminal(batchStatus);
            auto error = common::Status::runtimeError("dynamic directory channel failed/cancelled");
            (void)directory->batch->failChannel(channel, error);
        }
        detach();
    }
};

common::Status runPersistentDirectory(core::io::TlsConnection* control, ControlSession* session,
    PassiveListener* passive, const ControlServerOptions& options, bool upload,
    const std::string& requested, std::uint32_t pendingWindow, std::uint32_t channelIndex,
    std::uint32_t channelCount, std::uint32_t requestedTotalFiles, const std::string& batchId = {},
    bool resume = false, std::uint32_t dataBytes = 65532, bool directoryMetadata = false,
    std::uint32_t compressionCodecs = 0, const std::string& managedBatchPrefix = {},
    const std::optional<ManagedGrantIdentity>& managedGrant = std::nullopt,
    TcpDownloadPlan plan = TcpDownloadPlan::Compatible) {
    namespace fs = std::filesystem;
    if (channelCount == 0 || channelCount > core::io::kPersistentTreeMaxChannels ||
        channelIndex >= channelCount)
        return sendLine(control, formatReply(504, "Invalid persistent channel assignment"));
    auto root = resolveControlPath(options.root, "/", "", ControlPathKind::ExistingDirectory, "XDIR");
    auto logical = resolveVirtualPath(session->workingDirectory(), requested, false);
    if (!root.isOk() || !logical.isOk() || requested.find(char(0)) != std::string::npos) {
        return sendLine(control, formatReply(550, "Invalid XDIR path"));
    }
    const bool siteManaged = !options.sitePolicyPath.empty();
    if (siteManaged && (!passive->hasSiteData() || !session->passiveReady())) {
        passive->reset();
        session->clearPassiveReady();
        return sendLine(control, formatReply(425, "Use bound EPSV before XDIR"));
    }
    fs::path destination(root.value().fullPath);
    std::error_code error;
    if (logical.value() != "/") {
        if (upload) {
            auto prepared = core::tree::ensureTreeDirectory(root.value().fullPath,logical.value().substr(1));
            if (!prepared.isOk()) return sendLine(control,formatReply(550,prepared.message()));
        }
        for (const auto& part : fs::path(logical.value().substr(1))) {
            destination /= part;
            auto info = fs::symlink_status(destination, error);
            if (!fs::is_directory(info) || fs::is_symlink(info)) {
                return sendLine(control, formatReply(550, "XDIR path is not a safe directory"));
            }
            if (error) return sendLine(control, formatReply(550, "Cannot prepare XDIR directory"));
        }
    }
    if (!siteManaged && (!passive->valid() || !session->passiveReady()))
        return sendLine(control, formatReply(425, "Use EPSV before XDIR"));
    core::io::FramedDataSocket data;
    DynamicDirectoryGuard guard;
    guard.channel = channelIndex;
    if (!batchId.empty()) {
        guard.key = managedBatchPrefix.empty()
            ? options.host + ":" + std::to_string(options.port) + ":" + root.value().fullPath + "/" + batchId
            : managedBatchPrefix + batchId;
        auto group = acquireDynamicDirectory(guard.key, destination.string(),
            upload, channelCount, pendingWindow, requestedTotalFiles, channelIndex, options.chunkSize,
            options.checksumAlgorithm, options, compressionCodecs, managedGrant, dataBytes, directoryMetadata, resume, plan);
        if (!group.isOk()) return sendLine(control, formatReply(550, group.status().message()));
        guard.directory = group.value();
        guard.attached = true;
        if (!siteManaged) {
            guard.directory->batch->bind(channelIndex, control->fd(), -1, false,
                [&data] { data.shutdown(); });
            guard.controlFd = control->fd();
        }
    }
    std::vector<core::io::PersistentFileIdentity> files;
    std::uint32_t totalFiles = guard.directory ? guard.directory->total : requestedTotalFiles;
    if (!upload && !guard.directory) {
        auto scanned = core::io::scanPersistentTree(destination.string(), siteManaged);
        if (!scanned.isOk()) return sendLine(control, formatReply(550, scanned.status().message()));
        if (scanned.value().size() > UINT32_MAX)
            return sendLine(control, formatReply(550, "Too many files for XDIR"));
        totalFiles = static_cast<std::uint32_t>(scanned.value().size());
        for (const auto& file : scanned.value()) {
            const auto id = static_cast<std::uint32_t>(files.size() + 1);
            files.push_back({id, id, file.size, file.relativePath, generateTransferId(),
                             options.chunkSize, file.mtimeUnixSeconds, options.checksumAlgorithm, {}});
        }
        files.erase(std::remove_if(files.begin(), files.end(), [&](const auto& file) {
            return !core::io::persistentFileAssignedToChannel(file.fileId, channelIndex, channelCount);
        }), files.end());
    }
    std::uint32_t expectedChannelFiles = core::io::kUnknownPersistentFileCount;
    if (!guard.directory && totalFiles != core::io::kUnknownPersistentFileCount) {
        expectedChannelFiles = channelIndex >= totalFiles ? 0U :
            1U + (totalFiles - 1U - channelIndex) / channelCount;
    }
    std::string readyMessage = "CPNetFlux persistent directory ready";
    if (guard.directory || expectedChannelFiles != core::io::kUnknownPersistentFileCount) {
        readyMessage += " total_files=" + std::to_string(totalFiles) +
            " channel_files=" + std::to_string(expectedChannelFiles);
    }
    if (guard.directory && plan != TcpDownloadPlan::Compatible)
        readyMessage += " tcp_plan=" + std::string(core::io::planName(guard.directory->selected));
    auto status = sendLine(control, formatReply(150, readyMessage));
    if (!status.isOk()) return status;
    common::Result<core::io::FramedDataSocket> acceptedData =
        common::Status::runtimeError("persistent data accept was not attempted");
    if (siteManaged) {
        acceptedData = std::move(passive->siteData);
    } else if (passive->transport == core::io::DataTransport::Rdma) {
        acceptedData = [&]() -> common::Result<core::io::FramedDataSocket> {
            auto accepted = passive->rdma.accept(std::chrono::steady_clock::now() +
                                                 std::chrono::seconds(30));
            if (!accepted.isOk()) return accepted.status();
            return core::io::FramedDataSocket(std::move(accepted.value()));
        }();
    } else {
        pollfd descriptors[2]{{passive->fd.get(), POLLIN, 0}, {control->fd(), POLLIN, 0}};
        int ready;
        do { ready = ::poll(descriptors, 2, 30000); } while (ready < 0 && errno == EINTR);
        if (ready > 0 && descriptors[1].revents != 0) {
            passive->reset();
            session->clearPassiveReady();
            return common::Status::runtimeError("persistent channel cancelled before data accept");
        }
        if (ready <= 0 || !(descriptors[0].revents & POLLIN)) {
            passive->reset();
            session->clearPassiveReady();
            return sendLine(control, formatReply(425, "Persistent data accept timed out"));
        }
        acceptedData = core::io::acceptFramedDataSocket(
            core::io::UniqueFd(::accept4(passive->fd.get(), nullptr, nullptr, SOCK_CLOEXEC)),
            options.dataTlsMode, options.tls);
    }
    passive->reset();
    session->clearPassiveReady();
    if (!acceptedData.isOk()) return acceptedData.status();
    data = std::move(acceptedData.value());
    std::jthread siteMonitor;
    if (options.siteAuthorizePublication) {
        siteMonitor = std::jthread([&](std::stop_token stop) {
            std::mutex mutex;
            std::unique_lock lock(mutex);
            std::condition_variable_any pause;
            while (!stop.stop_requested()) {
                if (!options.siteAuthorizePublication().isOk()) {
                    data.shutdown();
                    if (guard.directory)
                        guard.directory->batch->cancel(common::Status::invalidArgument("V3 site grant ended"));
                    break;
                }
                pause.wait_for(lock, stop, std::chrono::seconds(1), [] { return false; });
            }
        });
    }
    status = data.configureDataFrameBytes(dataBytes);
    if (!status.isOk()) return status;
    if (guard.directory) {
        if (siteManaged) guard.controlFd = control->fd();
        guard.directory->batch->bind(channelIndex, control->fd(), data.fd(), true,
            [&data] { data.shutdown(); });
        status = guard.directory->batch->waitReady(channelIndex,std::chrono::seconds(30));
        if (!status.isOk()) {
            std::osyncstream(std::cerr) << "CPNETFLUX_DYNAMIC_BATCH_WAIT_READY_FAILED batch="
                << batchId << " channel=" << channelIndex << " status=" << status.message() << "\n";
            const auto integrity = core::io::verifyCommittedPersistentOutputs(guard.directory->transactions);
            if (!integrity.isOk()) {
                guard.directory->lifetime->recordTerminal(integrity);
                guard.handled = true;
                const auto reply = sendLine(control,formatReply(550,integrity.message()));
                guard.directory->batch->cancel(integrity);
                guard.detach();
                return reply;
            }
            (void)guard.directory->batch->failChannel(channelIndex,status);
            guard.handled = true;
            guard.detach();
            const auto reply = sendLine(control,formatReply(550,status.message()));
            return reply.isOk() ? common::Status::ok() : reply;
        }
        guard.directory->batch->markDataActive(channelIndex);
    }
    const auto writeThreshold = !upload && guard.directory &&
        guard.directory->selected != TcpDownloadPlan::Compatible ?
        data.useFrameWriteBackpressure() : 0U;
    const auto sendBudget = writeThreshold && guard.directory->selected != TcpDownloadPlan::Scheduled
        ? data.useShortPathSendBudget(guard.directory->selected == TcpDownloadPlan::Striped) : 0U;
    core::io::PersistentDirectoryTransfer directoryTransfer;
    if (directoryMetadata && upload && options.siteAuthorizePublication) {
        directoryTransfer.callback = [&](const auto&, bool complete) {
            return complete ? common::Status::ok() : options.siteAuthorizePublication();
        };
    }
    if (directoryMetadata && !upload) {
        auto directories = core::tree::scanLocalDirectories(destination.string());
        if (!directories.isOk()) return sendLine(control,formatReply(550,directories.status().message()));
        for (const auto& path : directories.value())
            directoryTransfer.entries.push_back({path,generateTransferId()});
    }
    core::io::PersistentTreeStats stats;
    stats.phaseTiming = guard.directory != nullptr;
    stats.senderWorkProfile.enabled = options.senderWorkProfile && !upload;
    core::io::PersistentFileCallback callback;
    if (guard.directory) callback = [&](const auto& id, const auto& fileStatus, bool complete) {
        if (!upload && complete && fileStatus.code() == common::StatusCode::TransportError)
            return guard.directory->batch->releaseFailedWork(channelIndex,id);
        return guard.directory->batch->fileEvent(channelIndex,id,fileStatus,complete);
    };
    auto policy=persistentPolicy(options,resume,compressionCodecs);
    auto transactions=guard.directory ? guard.directory->transactions :
        core::io::makePersistentTransferContext(policy);
    status = upload ? core::io::receivePersistentTree(&data, destination.string(), false, "", &stats, callback,
                     pendingWindow, channelIndex, channelCount, expectedChannelFiles, guard.directory != nullptr, resume, transactions, nullptr, 3, directoryMetadata ? &directoryTransfer : nullptr)
                    : core::io::sendPersistentTree(&data, destination.string(), files, &stats, callback,
                     pendingWindow, channelIndex, channelCount, guard.directory ? guard.directory->queue.get() : nullptr, &policy.options, false, 3, {}, directoryMetadata ? &directoryTransfer : nullptr);
    if (siteMonitor.joinable()) {
        siteMonitor.request_stop();
        siteMonitor.join();
    }
    std::string details;
    if (guard.directory) {
        if (!upload) guard.directory->publishSenderProfile(channelIndex, std::move(stats.senderWorkProfile), batchId,
                                                           options.senderWorkProfile);
        auto original = guard.directory->batch->status();
        if (original.isOk()) original = status;
        if (!original.isOk() &&
            original.message().find("output already exists") != std::string::npos)
            status = original;
        if (!original.isOk() && original.code() != common::StatusCode::TransportError)
            guard.directory->lifetime->recordTerminal(original);
        if (!status.isOk()) {
            if (status.code() == common::StatusCode::TransportError) {
                (void)guard.directory->batch->failChannel(channelIndex, status);
            } else {
                guard.directory->batch->cancel(status);
            }
            guard.handled = true;
        } else {
            status = guard.directory->batch->finish(channelIndex,std::chrono::seconds(30));
            if (!status.isOk()) {
                if (status.code() == common::StatusCode::TransportError)
                    (void)guard.directory->batch->failChannel(channelIndex, status);
                else
                    guard.directory->batch->cancel(status);
                guard.handled = true;
            }
        }
        double queueWait = 0;
        for (const auto& timing : stats.fileTimings) queueWait += timing.queueWaitSeconds.value_or(0);
        std::ostringstream extra;
        extra << std::setprecision(17) << " queue_wait_seconds=" << queueWait
              << " queue_high_watermark=" << (guard.directory->queue ? guard.directory->queue->highWatermark() : 0)
              << " scan_seconds=" << guard.directory->scanSeconds;
        if (guard.directory->queue && guard.directory->selected == TcpDownloadPlan::Inline) {
            const auto tail = guard.directory->queue->tailStats();
            if (tail.enabled) extra << " tail_enabled=1 tail_changes=" << tail.changes
                                    << " tail_bytes=" << tail.bytes;
        }
        if (sendBudget) extra << " send_budget=" << sendBudget;
        if (writeThreshold) extra << " notsent_lowat=" << writeThreshold
                                  << " split_data_frames=" << data.splitDataFrames()
                                  << " split_data_bytes=" << data.splitDataBytes();
        details = extra.str();
        std::ostringstream observation;
        observation << "CPNETFLUX_PERSISTENT_TIMING {\"batch_id\":\"" << batchId
                    << "\",\"channel_index\":" << channelIndex << ",\"range_observation_contract\":";
        core::io::appendRangeObservationContract(observation);
        observation << ",\"files\":";
        core::io::appendPersistentFileTimings(observation,stats.fileTimings);
        observation << "}\n";
        core::io::detail::emitDiagnosticRecord(stdout, observation.str());
        guard.success = status.isOk();
        guard.detach();
    }
    // Static transactions persist their final checkpoint state during cleanup.
    // Complete it before clients can act on the terminal control reply.
    if (!guard.directory) transactions.reset();
    return sendLine(control, formatReply(status.isOk() ? 226 : 550,
        status.isOk() ? "Persistent directory complete" + details : status.message()));
}

std::string siteBatchPrefix(const ControlServerOptions& options, const std::string& pin,
                            bool upload, const std::string& alias) {
    return options.host + ":" + std::to_string(options.port) + ":site:" + pin +
        (upload ? ":put:" : ":get:") + alias + ":";
}

void handleControlConnection(core::io::UniqueFd controlFd, ControlServerOptions options,
                             EventLoggerPtr logger,
                             std::shared_ptr<core::io::TlsServerContext> tlsContext) {
    const bool siteManaged = !options.sitePolicyPath.empty();
    if (siteManaged) {
        const timeval timeout{30, 0};
        if (::setsockopt(controlFd.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
            ::setsockopt(controlFd.get(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0)
            return;
    }
    core::io::TlsConnection control;
    if (options.tls.mode == core::io::TlsMode::Required) {
        if (!tlsContext) {
            emitControlEvent(logger, "tls_handshake_failed", "", "", "",
                             common::Status::runtimeError("TLS required but unavailable"));
            return;
        }
        auto tlsConnection = tlsContext->accept(std::move(controlFd));
        if (!tlsConnection.isOk()) {
            emitControlEvent(logger, "tls_handshake_failed", "", "", "", tlsConnection.status());
            return;
        }
        control = std::move(tlsConnection.value());
        emitControlEvent(logger, "tls_handshake_success", "", "", "", common::Status::ok());
    } else {
        control = core::io::TlsConnection::plain(std::move(controlFd));
    }

    std::string peerPin;
    if (siteManaged) {
        auto pin = control.peerSpkiSha256();
        if (!pin.isOk() || !checkSitePeer(options.sitePolicyPath, pin.value()).isOk()) {
            (void)sendLine(&control, formatReply(530, "V3 site identity is not approved"));
            return;
        }
        peerPin = std::move(pin.value());
    }
    ControlSession session(options.auth, options.connections, options.accessPolicy);
    PassiveListener passive;
    std::string inputBuffer;
    bool persistentNegotiated = false;
    std::uint32_t persistentWindow = 1;
    std::uint32_t persistentChannels = 1;
    bool persistentDynamic = false;
    bool planOffered = false;
    bool persistentResume = false;
    std::uint32_t persistentCodecs = 0;
    bool persistentDirectories = false;
    std::uint32_t persistentDataBytes = 65532;
    core::io::DataTransport sessionDataTransport = core::io::DataTransport::Tcp;
    AsyncTransferRegistry asyncTransfers(logger, control.fd());

    if (!sendLine(&control, formatReply(220, "CPNetFlux GridFTP control ready")).isOk()) {
        return;
    }

    while (control.valid()) {
        auto line = session.pipelineOptIn()
                        ? asyncTransfers.readCommandLine(&control, &inputBuffer)
                        : readLine(&control, &inputBuffer);
        if (!line.isOk()) {
            return;
        }

        if (siteManaged && !checkSitePeer(options.sitePolicyPath, peerPin).isOk()) {
            (void)sendLine(&control, formatReply(530, "V3 site authorization ended"));
            return;
        }

        if (line.value().starts_with("XCPNETFLUX DRAIN ")) {
            if (!session.authenticated()) {
                (void)sendLine(&control, formatReply(530, "Authenticate before batch status"));
                continue;
            }
            std::string id = line.value().substr(17);
            std::string managedPrefix;
            std::optional<ManagedGrantIdentity> managedGrant;
            if (siteManaged) {
                std::istringstream fields(id);
                std::string operation, alias, extra;
                if (!(fields >> id >> operation >> alias) || (fields >> extra) ||
                    (operation != "PUT" && operation != "GET")) {
                    (void)sendLine(&control, formatReply(550, "V3 site batch authorization denied"));
                    continue;
                }
                auto grant = managedGrantIdentity(options.sitePolicyPath, options.root, peerPin, operation == "PUT", alias);
                if (!grant.isOk()) {
                    (void)sendLine(&control, formatReply(550, "V3 site batch authorization denied"));
                    continue;
                }
                managedGrant = std::move(grant.value());
                managedPrefix = siteBatchPrefix(options, peerPin, operation == "PUT", alias);
            }
            if (id.size() != 32 || id.find_first_not_of("0123456789abcdef") != std::string::npos) {
                (void)sendLine(&control, formatReply(504, "Invalid batch identity"));
                continue;
            }
            auto root = resolveControlPath(options.root, "/", "", ControlPathKind::ExistingDirectory, "XDIR");
            if (!root.isOk()) { (void)sendLine(&control, formatReply(550, "Invalid batch root")); continue; }
            const auto key = managedPrefix.empty()
                ? options.host + ":" + std::to_string(options.port) + ":" + root.value().fullPath + "/" + id
                : managedPrefix + id;
            const auto drain = drainDynamicDirectory(key, managedGrant);
            const bool drained = drain.drained;
            const bool terminal = drained && !drain.terminalStatus.isOk();
            (void)sendLine(&control, formatReply(terminal ? 550 : (drained ? 200 : 450),
                terminal ? drain.terminalStatus.message() :
                (drained ? "CPNetFlux batch drained" : "CPNetFlux batch still active")));
            continue;
        }

        const bool persistentNegotiation = line.value() == "XCPNETFLUX V3" ||
            line.value().starts_with("XCPNETFLUX V3 ");
        const bool persistentTreeCommand = line.value().starts_with("XDIR ") ||
            line.value().starts_with("XDIRP ") || line.value().starts_with("XDIRD ");
        if (persistentNegotiation || persistentTreeCommand) {
            if (session.pipelineOptIn() || asyncTransfers.activeCount() > 0) {
                (void)sendLine(&control, formatReply(503, "V3 cannot share an async control session"));
                continue;
            }
            if (!session.authenticated()) {
                (void)sendLine(&control, formatReply(530, "Authenticate before persistent directory commands"));
                continue;
            }
            if (persistentTreeCommand) {
                const bool persistentUpload = line.value().starts_with("XDIR PUT ") ||
                    line.value().starts_with("XDIRP PUT ") || line.value().starts_with("XDIRD PUT ");
                const bool persistentDownload = line.value().starts_with("XDIR GET ") ||
                    line.value().starts_with("XDIRP GET ") || line.value().starts_with("XDIRD GET ");
                if (persistentUpload && !accessPolicyAllowsWrite(options.accessPolicy)) {
                    (void)sendLine(&control, formatReply(550, "write access denied"));
                    continue;
                }
                if (persistentDownload && !accessPolicyAllowsRead(options.accessPolicy)) {
                    (void)sendLine(&control, formatReply(550, "read access denied"));
                    continue;
                }
            }
            if (persistentNegotiation) {
                persistentNegotiated = false;
                sessionDataTransport = core::io::DataTransport::Tcp;
                std::uint32_t requestedWindow = 1;
                std::uint32_t requestedChannels = 1;
                bool requestedDynamic = false;
                std::uint32_t requestedLinks = 1;
                std::uint64_t requestedLinkCaps = 0;
                bool linkSetRequested = false;
                bool hasRequestedLinks = false;
                bool hasRequestedLinkCaps = false;
                auto checksumAlgorithm = checksum::ChecksumAlgorithm::None;
                bool requestedResume = false;
                std::uint32_t requestedCodecs = 0;
                auto requestedDataTls = core::io::DataTlsMode::Off;
                auto requestedDataTransport = core::io::DataTransport::Tcp;
                std::uint32_t requestedDataBytes = 65532;
                bool hasDataBytes = false;
                bool requestedDirectories = false;
                bool requestedSiteBinding = false;
                if (siteManaged) {
                    passive.reset();
                    session.clearPassiveReady();
                }
                std::istringstream request(line.value().substr(std::string("XCPNETFLUX V3").size()));
                std::string token;
                bool valid = true;
                while (request >> token) {
                    const auto separator = token.find('=');
                    if (separator == std::string::npos) { valid = false; break; }
                    const auto key = token.substr(0, separator);
                    const auto value = token.substr(separator + 1);
                    if (key == "WINDOW") {
                        unsigned long parsed = 0;
                        const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
                        valid = result.ec == std::errc() && result.ptr == value.data() + value.size() && parsed > 0 && parsed <= 16;
                        requestedWindow = static_cast<std::uint32_t>(parsed);
                    } else if (key == "CHANNELS") {
                        unsigned long parsed = 0;
                        const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
                        valid = result.ec == std::errc() && result.ptr == value.data() + value.size() && parsed > 0 && parsed <= core::io::kPersistentTreeMaxChannels;
                        requestedChannels = static_cast<std::uint32_t>(parsed);
                    } else if (key == "SCHED") {
                        valid = value == "dynamic";
                        requestedDynamic = valid;
                    } else if (key == "LINKS") {
                        unsigned long parsed = 0;
                        const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
                        valid = !hasRequestedLinks && result.ec == std::errc() &&
                            result.ptr == value.data() + value.size() && parsed > 0 &&
                            parsed <= core::scheduler::LinkSet::kMaxLinks;
                        if (valid) {
                            requestedLinks = static_cast<std::uint32_t>(parsed);
                            hasRequestedLinks = true;
                            linkSetRequested = true;
                        }
                    } else if (key == "LINK_CAPS") {
                        unsigned long long parsed = 0;
                        const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
                        valid = !hasRequestedLinkCaps && result.ec == std::errc() &&
                            result.ptr == value.data() + value.size();
                        if (valid) {
                            requestedLinkCaps = static_cast<std::uint64_t>(parsed);
                            hasRequestedLinkCaps = true;
                            linkSetRequested = true;
                        }
                    } else if (key == "CHECKSUM") {
                        auto parsed = checksum::parseChecksumAlgorithm(value);
                        valid = parsed.isOk();
                        if (valid) checksumAlgorithm = parsed.value();
                    } else if (key == "RESUME") {
                        valid = value == "0" || value == "1";
                        requestedResume = value == "1";
                    } else if (key == "DATA_TLS") {
                        auto parsed = core::io::parseDataTlsMode(value);
                        valid = parsed.isOk();
                        if (valid) requestedDataTls = parsed.value();
                    } else if (key == "SITE_BIND") {
                        valid = !requestedSiteBinding && value == "1";
                        requestedSiteBinding = valid;
                    } else if (key == "DIRECTORIES") {
                        valid = !requestedDirectories && value == "1";
                        requestedDirectories = valid;
                    } else if (key == "DATA_BYTES") {
                        valid = !hasDataBytes && value == "262144";
                        hasDataBytes = true;
                        if (valid) requestedDataBytes = 262144;
                    } else if (key == "DATA_TRANSPORT") {
                        auto parsed = core::io::parseDataTransport(value);
                        valid = parsed.isOk();
                        if (valid) requestedDataTransport = parsed.value();
                    } else if (key == "COMPRESSION") {
                        const auto codecs = core::protocol::parseCompressionCodecList(value) &
                            core::protocol::supportedCompressionCodecMask();
                        valid = requestedCodecs == 0 && codecs != 0;
                        if (valid) requestedCodecs = codecs;
                    } else {
                        valid = false;
                    }
                    if (!valid) break;
                }
                persistentNegotiated = valid && requestedSiteBinding == siteManaged &&
                    (!siteManaged || requestedChannels == 1 ||
                     (requestedChannels == 4 && options.siteMaxLanes == 4 && requestedDynamic &&
                      checksumAlgorithm == checksum::ChecksumAlgorithm::Crc32c)) &&
                    checksumAlgorithm == options.checksumAlgorithm &&
                    (!hasDataBytes || (requestedDataTransport == core::io::DataTransport::Tcp &&
                        checksumAlgorithm == checksum::ChecksumAlgorithm::Crc32c &&
                        options.chunkSize == 1048576 &&
                        core::io::TransferStages::preflight(requestedChannels,262148).isOk())) &&
                    requestedDataTls == options.dataTlsMode &&
                    requestedDataTransport == options.dataTransport &&
                    (requestedDataTransport != core::io::DataTransport::Rdma ||
                     core::io::rdmaTransportAvailable()) &&
                    (!linkSetRequested || (hasRequestedLinks && hasRequestedLinkCaps &&
                        requestedLinks <= core::io::kPersistentTreeMaxChannels &&
                        requestedLinks <= requestedChannels &&
                        requestedLinks <= options.linkSetMaxLinks &&
                        (requestedLinkCaps & ~options.linkSetCapabilityBits) == 0));
                if (persistentNegotiated) {
                    persistentWindow = requestedWindow;
                    persistentChannels = requestedChannels;
                    persistentDynamic = requestedDynamic;
                    persistentResume = requestedResume;
                    persistentCodecs = requestedCodecs;
                    persistentDirectories = requestedDirectories;
                    persistentDataBytes = requestedDataBytes;
                    sessionDataTransport = requestedDataTransport;
                }
                planOffered = persistentNegotiated && !siteManaged && requestedDynamic &&
                    requestedChannels >= 2 && requestedChannels <= 8 && requestedWindow == 2 && requestedDataBytes == 262144 &&
                    requestedDataTls == core::io::DataTlsMode::Off && options.tls.mode == core::io::TlsMode::Off &&
                    !requestedCodecs && !requestedResume && !linkSetRequested && allowDownloadPlan();
                const std::string accepted = "CPNetFlux V3 file-transactions/1 window=" +
                    std::to_string(requestedWindow) + " channels=" + std::to_string(requestedChannels) +
                    " checksum=" + checksum::checksumAlgorithmName(checksumAlgorithm) +
                    " resume=" + std::string(requestedResume ? "1" : "0") +
                    " data_tls=" + core::io::dataTlsModeName(requestedDataTls) +
                    " data_transport=" + core::io::dataTransportName(requestedDataTransport) +
                    (planOffered ? " tcp_plan=2" : "") +
                    (requestedDirectories ? " directories=1" : "") +
                    (requestedSiteBinding ? " site_bind=1" : "") +
                    (hasDataBytes ? " data_bytes=262144 max_data_bytes=262144" : "") +
                    (linkSetRequested ? " links=" + std::to_string(requestedLinks) +
                        " link_caps=" + std::to_string(requestedLinkCaps) : "") +
                    (requestedDynamic ? " scheduling=dynamic" : "") +
                    (requestedCodecs ? " compression=" +
                        core::protocol::describeCompressionCodecMask(requestedCodecs) : "");
                (void)sendLine(&control, formatReply(persistentNegotiated ? 200 : 504,
                    persistentNegotiated ? accepted : "Unsupported V3 configuration"));
                continue;
            }

            const bool dynamic = line.value().starts_with("XDIRD PUT ") || line.value().starts_with("XDIRD GET ");
            const bool multi = line.value().starts_with("XDIRP PUT ") ||
                line.value().starts_with("XDIRP GET ");
            const bool upload = line.value().starts_with("XDIR PUT ") ||
                line.value().starts_with("XDIRP PUT ") || line.value().starts_with("XDIRD PUT ");
            std::string requested, batchId;
            auto plan = TcpDownloadPlan::Compatible;
            std::uint32_t channelIndex = 0, channelCount = 1;
            std::uint32_t totalFiles = core::io::kUnknownPersistentFileCount;
            if (multi || dynamic) {
                std::istringstream request(line.value().substr(10));
                // Extend only the GET batch token. Keep all path and authorization
                // parsing unchanged, and retain the original 32-digit registry key.
                if (dynamic) request >> batchId;
                if (dynamic && !upload && planOffered && batchId.size() == 35) {
                    for (auto hint : {TcpDownloadPlan::Inline, TcpDownloadPlan::Striped, TcpDownloadPlan::Scheduled}) {
                        if (batchId.ends_with(core::io::batchSuffix(hint))) {
                            batchId.resize(32);
                            plan = hint;
                            break;
                        }
                    }
                }
                if (dynamic && (batchId.size() != 32 ||
                    batchId.find_first_not_of("0123456789abcdef") != std::string::npos)) {
                    (void)sendLine(&control, formatReply(504, "Malformed dynamic batch identity"));
                    continue;
                }
                if (!(request >> channelIndex >> channelCount >> totalFiles)) {
                    (void)sendLine(&control, formatReply(504, "Malformed persistent shard request"));
                    continue;
                }
                request >> std::ws;
                std::getline(request, requested);
                if (!upload && totalFiles != 0) {
                    (void)sendLine(&control, formatReply(504, "Download shard request must use total_files=0"));
                    continue;
                }
            } else if (line.value().starts_with("XDIR PUT ") || line.value().starts_with("XDIR GET ")) {
                requested = line.value().substr(9);
            } else {
                (void)sendLine(&control, formatReply(504, "Unknown persistent directory command"));
                continue;
            }
            if (!persistentNegotiated || dynamic != persistentDynamic || session.connections() != 1 ||
                (dynamic ? channelCount != persistentChannels :
                    (multi ? (persistentChannels <= 1 || channelCount != persistentChannels) : persistentChannels != 1)) ||
                channelCount == 0 || channelCount > core::io::kPersistentTreeMaxChannels ||
                channelIndex >= channelCount ||
                (upload && (multi || dynamic) && totalFiles == core::io::kUnknownPersistentFileCount)) {
                (void)sendLine(&control, formatReply(504, "Persistent channel request does not match negotiation"));
                continue;
            }
            auto transferOptions = options;
            std::string managedPrefix;
            std::optional<ManagedGrantIdentity> managedGrant;
            if (siteManaged) {
                auto grant = managedGrantIdentity(options.sitePolicyPath, options.root, peerPin, upload, requested);
                if (!grant.isOk()) {
                    passive.reset();
                    session.clearPassiveReady();
                    (void)sendLine(&control, formatReply(550, "V3 site directory authorization denied"));
                    continue;
                }
                managedGrant = std::move(grant.value());
                managedPrefix = siteBatchPrefix(options, peerPin, upload, requested);
                transferOptions.root = managedGrant->root;
                transferOptions.siteOverwrite = managedGrant->overwrite;
                transferOptions.siteAuthorizePublication = [path = options.sitePolicyPath, peerPin,
                    upload, alias = requested, boundary = options.root, expected = *managedGrant] {
                    auto current = managedGrantIdentity(path, boundary, peerPin, upload, alias);
                    if (!current.isOk() || current.value() != expected)
                        return common::Status::invalidArgument("V3 site grant ended");
                    return common::Status::ok();
                };
                requested = ".";
            }
            auto status = runPersistentDirectory(&control, &session, &passive, transferOptions,
                upload, requested, persistentWindow, channelIndex, channelCount, totalFiles, batchId,
                persistentResume, persistentDataBytes, persistentDirectories, persistentCodecs,
                managedPrefix, managedGrant, plan);
            if (!status.isOk()) return;
            continue;
        }
        auto command = parseControlCommand(line.value());
        if (!command.isOk()) {
            emitControlEvent(logger, "command_failed", "", "", "", command.status());
            (void)sendLine(&control, formatReply(550, command.status().message()));
            continue;
        }

        if (siteManaged && (command.value().type == ControlCommandType::Size ||
                            command.value().type == ControlCommandType::Mdtm)) {
            const auto& path = command.value().argument;
            const auto slash = path.find('/');
            if (!session.authenticated() || !accessPolicyAllowsRead(options.accessPolicy) ||
                slash == std::string::npos || slash + 1 == path.size()) {
                (void)sendLine(&control, formatReply(550, "V3 site metadata authorization denied"));
                continue;
            }
            auto grant = findSiteGrant(options.sitePolicyPath, peerPin, false, path.substr(0, slash), options.root);
            const std::filesystem::path relative(path.substr(slash + 1));
            if (!grant.isOk() || relative.is_absolute() ||
                std::find(relative.begin(), relative.end(), "..") != relative.end() ||
                !core::tree::validateTreeRelativePath(relative.string()).isOk() ||
                relative.filename().string().ends_with(".manifest") ||
                relative.filename().string().find(".part.") != std::string::npos) {
                (void)sendLine(&control, formatReply(550, "V3 site metadata authorization denied"));
                continue;
            }
            auto metadataOptions = options;
            metadataOptions.root = grant.value().root;
            ControlResponse response;
            response.path = relative.string();
            if (command.value().type == ControlCommandType::Size)
                (void)runSize(&control, metadataOptions, session, response, logger);
            else
                (void)runMdtm(&control, metadataOptions, session, response, logger);
            continue;
        }
        if (siteManaged) {
            switch (command.value().type) {
                case ControlCommandType::User:
                case ControlCommandType::Pass:
                case ControlCommandType::Type:
                case ControlCommandType::Pwd:
                case ControlCommandType::Noop:
                case ControlCommandType::Quit:
                    break;
                case ControlCommandType::Opts:
                    if (!command.value().hasPipelineOption) break;
                    (void)sendLine(&control, formatReply(502, "Only V3 is available on a site listener"));
                    continue;
                case ControlCommandType::Epsv:
                    if (persistentNegotiated) break;
                    (void)sendLine(&control, formatReply(503, "Negotiate V3 before EPSV"));
                    continue;
                default:
                    (void)sendLine(&control, formatReply(502, "Only V3 is available on a site listener"));
                    continue;
            }
        }
        if (asyncTransfers.activeCount() > 0) {
            const auto type = command.value().type;
            const bool allowed = type == ControlCommandType::Epsv ||
                                 type == ControlCommandType::Pasv ||
                                 type == ControlCommandType::Stor ||
                                 type == ControlCommandType::Retr ||
                                 type == ControlCommandType::Size ||
                                 type == ControlCommandType::Mdtm ||
                                 type == ControlCommandType::Noop;
            if (!allowed) {
                passive.reset();
                session.clearPassiveReady();
                (void)sendLine(&control,
                               formatReply(503, "Command unavailable while async transfer is active"));
                continue;
            }
        }

        const bool wasAuthenticated = session.authenticated();
        ControlResponse response = session.handleCommand(command.value());
        const int responseCode = replyCode(response);
        if (command.value().type == ControlCommandType::Pass) {
            if (responseCode == 230) {
                emitControlEvent(logger, "auth_success", "", "", "", common::Status::ok());
            } else if (responseCode == 530) {
                emitControlEvent(logger, "auth_failed", "", "", "",
                                 common::Status::invalidArgument("Login incorrect"));
            }
        } else if (!wasAuthenticated && isProtectedCommand(command.value().type) &&
                   responseCode == 530) {
            emitControlEvent(logger, "protected_command_rejected", "", command.value().argument, "",
                             common::Status::invalidArgument("auth required"));
        }
        if (response.action == ControlAction::OpenPassiveEpsv ||
            response.action == ControlAction::OpenPassivePasv) {
            passive.reset();
            if (response.action == ControlAction::OpenPassivePasv &&
                sessionDataTransport == core::io::DataTransport::Rdma) {
                (void)sendLine(&control, formatReply(522, "RDMA data transport requires EPSV"));
                session.clearPassiveReady();
                continue;
            }
            auto passiveResult = openPassiveListener(options, session.connections(),
                                                    sessionDataTransport);
            if (!passiveResult.isOk()) {
                (void)sendLine(&control, formatReply(421, "Cannot open passive data listener"));
                return;
            }
            passive = std::move(passiveResult.value());
            session.markPassiveReady();
            if (response.action == ControlAction::OpenPassiveEpsv) {
                if (siteManaged) {
                    auto bound = acceptSiteData(&control, &passive, options, peerPin);
                    if (!bound.isOk()) {
                        passive.reset();
                        (void)sendLine(&control, formatReply(425, "V3 site data admission failed"));
                        return;
                    }
                } else {
                    (void)sendLine(&control, epsvReply(passive.port));
                }
            } else {
                auto reply = pasvReply(control.fd(), options.host, passive.port);
                if (!reply.isOk()) {
                    (void)sendLine(&control, formatReply(550, reply.status().message()));
                    passive.reset();
                    session.clearPassiveReady();
                } else {
                    (void)sendLine(&control, reply.value());
                }
            }
            continue;
        }

        if (response.action == ControlAction::StartStor) {
            (void)runStor(&control, session, &passive, options, response, logger,
                          session.pipelineOptIn() ? &asyncTransfers : nullptr);
            continue;
        }

        if (response.action == ControlAction::StartRetr) {
            (void)runRetr(&control, session, &passive, options, response, logger,
                          session.pipelineOptIn() ? &asyncTransfers : nullptr);
            continue;
        }

        if (response.action == ControlAction::QuerySize) {
            (void)runSize(&control, options, session, response, logger);
            continue;
        }

        if (response.action == ControlAction::QueryMdtm) {
            (void)runMdtm(&control, options, session, response, logger);
            continue;
        }

        if (response.action == ControlAction::ChangeDirectory) {
            (void)runCwd(&control, options, &session, response, logger);
            continue;
        }

        if (response.action == ControlAction::StartList) {
            (void)runListLike(&control, session, &passive, options, response, false, logger);
            continue;
        }

        if (response.action == ControlAction::StartNlst) {
            (void)runListLike(&control, session, &passive, options, response, true, logger);
            continue;
        }

        const common::Status sendStatus = sendResponse(&control, response);
        if (!sendStatus.isOk() || response.action == ControlAction::Quit) {
            return;
        }
    }
}

}  // namespace

common::Status runControlServer(const ControlServerOptions& inputOptions) {
    const auto senderProfile = core::io::senderWorkProfileFromEnvironment();
    if (!senderProfile.isOk()) return senderProfile.status();
    auto options = inputOptions;
    options.senderWorkProfile = senderProfile.value();
    EventLoggerPtr eventLogger;
    if (!options.eventLogPath.empty()) {
        auto logger = core::metrics::EventLogger::open(options.eventLogPath);
        if (!logger.isOk()) {
            return logger.status();
        }
        eventLogger = std::make_shared<core::metrics::EventLogger>(std::move(logger.value()));
    }
    std::shared_ptr<core::io::TlsServerContext> tlsContext;
    if (options.tls.mode == core::io::TlsMode::Explicit) {
        return common::Status::invalidArgument(
            "TLS explicit mode is reserved for a later phase");
    }
    if (options.tls.mode == core::io::TlsMode::Required) {
        auto context = core::io::TlsServerContext::create(options.tls);
        if (!context.isOk()) {
            emitControlEvent(eventLogger, "tls_config_failed", "", "", "", context.status());
            return context.status();
        }
        tlsContext = std::make_shared<core::io::TlsServerContext>(std::move(context.value()));
    }
    const common::Status dataTlsStatus =
        core::io::validateDataTlsServerConfig(options.tls.mode, options.dataTlsMode, options.tls);
    if (!dataTlsStatus.isOk()) {
        emitControlEvent(eventLogger, "data_tls_config_failed", "", "", "", dataTlsStatus);
        return dataTlsStatus;
    }

    auto listenerResult = core::io::createListener(options.host.c_str(), options.port, 32);
    if (!listenerResult.isOk()) {
        return listenerResult.status();
    }
    core::io::UniqueFd listener = std::move(listenerResult.value());

    std::cout << "gridftp_control_server listening host=" << options.host
              << " port=" << options.port << " root=" << options.root
              << " data_port_base=" << options.dataPortBase
              << " passive_window=[" << options.dataPortBase << ","
              << (static_cast<std::uint32_t>(options.dataPortBase) + kPassiveScanLimit - 1)
              << "]"
              << " connections=" << options.connections
              << " auth_mode=" << authModeName(options.auth.mode)
              << " access_policy=" << accessPolicyName(options.accessPolicy)
              << " tls_mode=" << core::io::tlsModeName(options.tls.mode)
              << " data_tls_mode=" << core::io::dataTlsModeName(options.dataTlsMode) << '\n'
              << std::flush;
    emitControlEvent(eventLogger, "server_start", "", options.root, "", common::Status::ok());

    const auto siteConnections = std::make_shared<std::atomic<unsigned>>(0);
    while (true) {
        pollfd pollFd{};
        pollFd.fd = listener.get();
        pollFd.events = POLLIN;
        const int ready = ::poll(&pollFd, 1, -1);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return systemStatus("poll control listener", errno);
        }

        while (true) {
            const int acceptedFd = ::accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC);
            if (acceptedFd < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                }
                if (errno == EINTR) {
                    continue;
                }
                return systemStatus("accept control", errno);
            }

            core::io::UniqueFd accepted(acceptedFd);
            if (options.sitePolicyPath.empty()) {
                std::thread(handleControlConnection, std::move(accepted), options, eventLogger, tlsContext).detach();
                continue;
            }
            constexpr unsigned kMaxSiteConnections = 64;
            if (siteConnections->fetch_add(1) >= kMaxSiteConnections) {
                siteConnections->fetch_sub(1);
                continue;
            }
            std::thread([options, eventLogger, tlsContext, siteConnections, socket = std::move(accepted)]() mutable {
                handleControlConnection(std::move(socket), options, eventLogger, tlsContext);
                siteConnections->fetch_sub(1);
            }).detach();
        }
    }
}

}  // namespace cpnetflux::protocol::control
