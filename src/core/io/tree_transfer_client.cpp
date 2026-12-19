#include "cpnetflux/core/io/tree_transfer_client.h"
#include "cpnetflux/core/io/receive_locality.h"
#include "cpnetflux/core/io/tcp_source_port_plan.h"
#include "cpnetflux/core/io/tree_pipeline_identity.h"
#include "cpnetflux/core/io/transfer_stages.h"

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#ifdef __linux__
#include <sched.h>
#include <sys/vfs.h>
#endif
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <climits>
#include <atomic>
#include <array>
#include <deque>
#include <charconv>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <memory>
#include <functional>
#include <random>
#include <regex>
#include <sstream>
#include <string>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>
#include <optional>
#include <unordered_set>

#include "cpnetflux/checksum/checksum.h"
#include "cpnetflux/checkpoint/transfer_manifest.h"
#include "cpnetflux/checkpoint/manifest_save_stats.h"
#include "cpnetflux/config/file_download_options.h"
#include "cpnetflux/config/file_transfer_options.h"
#include "cpnetflux/core/io/file_download_client.h"
#include "cpnetflux/core/io/file_transfer_client.h"
#include "cpnetflux/core/io/persistent_tree_transfer.h"
#include "cpnetflux/core/io/compression_controller.h"
#include "cpnetflux/core/protocol/compressed_data.h"
#include "cpnetflux/core/io/persistent_directory.h"
#include "cpnetflux/core/io/work_executor.h"
#include "cpnetflux/core/metrics/error_code.h"
#include "cpnetflux/core/metrics/event_log.h"
#include "cpnetflux/core/io/socket_utils.h"
#include "cpnetflux/core/io/rdma_data_socket.h"
#include "cpnetflux/core/io/tls_socket.h"
#include "cpnetflux/core/io/tree_pipeline_control_io.h"
#include "cpnetflux/core/scheduler/scheduler.h"
#include "cpnetflux/core/tree/tree_manifest.h"
#include "cpnetflux/core/tree/tree_hash.h"
#include "cpnetflux/core/tree/tree_manifest_writer.h"
#include "cpnetflux/core/tree/tree_scan.h"
#include "cpnetflux/protocol/control/control_auth.h"

namespace cpnetflux::core::io {
namespace {

struct ControlReply {
    int code = 0;
    std::vector<std::string> lines;
};

const std::string& localBindAddressFor(const config::TreeTransferOptions& options,
                                       std::size_t lane) {
    static const std::string empty;
    if (options.localBindAddresses.empty()) return empty;
    if (options.localBindAddresses.size() == 1) return options.localBindAddresses.front();
    return options.localBindAddresses.at(lane % options.localBindAddresses.size());
}

const std::string& peerAddressFor(const config::TreeTransferOptions& options, std::uint32_t lane) {
    return options.peerAddresses.empty() ? options.host
        : options.peerAddresses.at(lane % options.peerAddresses.size());
}

const std::string& tlsIdentityFor(const config::TreeTransferOptions& options) {
    return options.tlsServerName.empty() ? options.host : options.tlsServerName;
}

std::string socketAddress(int fd, bool peer) {
    if (fd < 0) return {};
    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    const int status = peer ? ::getpeername(fd, reinterpret_cast<sockaddr*>(&address), &length)
                            : ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length);
    char host[NI_MAXHOST]{};
    if (status != 0 || ::getnameinfo(reinterpret_cast<sockaddr*>(&address), length,
            host, sizeof(host), nullptr, 0, NI_NUMERICHOST) != 0) return {};
    return host;
}

std::uint16_t socketPort(int fd, bool peer) {
    if (fd < 0) return 0;
    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    const int status = peer ? ::getpeername(fd, reinterpret_cast<sockaddr*>(&address), &length)
                            : ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length);
    if (status != 0) return 0;
    if (address.ss_family == AF_INET && length >= sizeof(sockaddr_in))
        return ntohs(reinterpret_cast<const sockaddr_in*>(&address)->sin_port);
    if (address.ss_family == AF_INET6 && length >= sizeof(sockaddr_in6))
        return ntohs(reinterpret_cast<const sockaddr_in6*>(&address)->sin6_port);
    return 0;
}

constexpr auto kPipelineControlResponseTimeout = std::chrono::seconds(30);

// Probe once after destination creation. The server independently checks
// its source. No change to the transfer profile or the caller's environment.
DownloadChoice localDownloadChoice(const config::TreeTransferOptions& options) {
    if (options.tcpDownloadPolicy == config::TcpDownloadPolicy::Compatible) return {TcpDownloadPlan::Compatible, "user-compatible"};
    if (options.resume || options.reconnectAttempt) return {TcpDownloadPlan::Compatible, "resume"};
    if (!options.automaticTcpDownload) return {TcpDownloadPlan::Compatible, "manual-profile"};
    if (options.tls.mode != TlsMode::Off || options.dataTlsMode != DataTlsMode::Off)
        return {TcpDownloadPlan::Compatible, "tls"};
    if (options.linkSetLinks != 1) return {TcpDownloadPlan::Compatible, "link-set"};
    if (options.siteManaged || options.dataTransport != DataTransport::Tcp ||
        options.compressionMode != config::CompressionMode::Off || options.hotPathCompression.enabled ||
        options.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c ||
        options.dataFrameBytes != 262144)
        return {TcpDownloadPlan::Compatible, "transport-or-frame"};
    if (options.tmpfsMode != config::TmpfsReceiveMode::Off)
        return {TcpDownloadPlan::Compatible, "explicit-override"};
    if (storage::effectivePosixWriteStrategy(options.fileIo) != storage::PosixWriteStrategy::Direct ||
        options.preallocateMode != storage::PreallocateMode::Off)
        return {TcpDownloadPlan::Scheduled, "target-io"};
#ifdef __linux__
    for (const auto* name : {"CPNETFLUX_RANGE_DIRECT_WRITE", "CPNETFLUX_RANGE_WRITE_BATCH_BYTES",
             "CPNETFLUX_TMPFS_PREPARE", "CPNETFLUX_RECEIVE_LOCALITY", "CPNETFLUX_MAPPED_RECEIVE_CPUS",
             "CPNETFLUX_RECEIVER_WRITE_BATCH", "CPNETFLUX_RECEIVER_PAYLOAD_EXECUTION",
             "CPNETFLUX_STAGE_WRITE_CONCURRENCY", "CPNETFLUX_STAGE_WRITE_EXECUTOR",
             "CPNETFLUX_TCP_EXACT_READ", "CPNETFLUX_TCP_RECEIVE_BUFFER_BYTES",
             "CPNETFLUX_EXPERIMENTAL_HANDOFF_INTERVAL_MIB", "CPNETFLUX_EXPERIMENTAL_HANDOFF_REPROBE_MIB",
             "CPNETFLUX_EXPERIMENTAL_DIRECT_MMAP_RECEIVE", "CPNETFLUX_EXPERIMENTAL_DOWNLOAD_WRITE",
             "CPNETFLUX_EXPERIMENTAL_TMPFS_GUARD_SCOPE", "CPNETFLUX_EXPERIMENTAL_TMPFS_FRAME",
             "CPNETFLUX_EXPERIMENTAL_TMPFS_LARGE_FOLIO", "CPNETFLUX_EXPERIMENTAL_PACKED_CHECKPOINT",
             "CPNETFLUX_EXPERIMENTAL_RANGE_CHECKPOINT_ENCODING_CACHE",
             "CPNETFLUX_EXPERIMENTAL_RX_TRIAL", "CPNETFLUX_EXPERIMENTAL_RX_LOOKAHEAD",
             "CPNETFLUX_EXPERIMENTAL_RX_TAIL", "CPNETFLUX_EXPERIMENTAL_RX_DEVICE",
             "CPNETFLUX_EXPERIMENTAL_RX_INGRESS", "CPNETFLUX_EXPERIMENTAL_RX_ORDINARY_GROUP",
             "CPNETFLUX_EXPERIMENTAL_RX_BLEND", "CPNETFLUX_EXPERIMENTAL_RX_BUDGET",
             "CPNETFLUX_EXPERIMENTAL_RX_DRAIN", "CPNETFLUX_EXPERIMENTAL_RX_CONSUMER"})
        if (const auto* value = std::getenv(name)) {
            const std::string_view key(name);
            if (std::string_view(value) == "off" &&
                (key == "CPNETFLUX_TMPFS_PREPARE" || key == "CPNETFLUX_RECEIVE_LOCALITY" ||
                 key == "CPNETFLUX_TCP_EXACT_READ" || key == "CPNETFLUX_TCP_RECEIVE_BUFFER_BYTES"))
                continue;
            return {TcpDownloadPlan::Compatible, name};
        }
    struct statfs fs{};
    if (::statfs(options.destDir.c_str(), &fs) || fs.f_type != 0x01021994)
        return {TcpDownloadPlan::Scheduled, "target-filesystem"};
    const auto mask = storage::PagePreference::allowedNodes();
    const unsigned nodes = std::popcount(mask);
    if (::sysconf(_SC_PAGESIZE) != 4096 || !nodes || nodes > 2 ||
        (nodes == 2 && storage::PagePreference::chooseNode() < 0))
        return {TcpDownloadPlan::Scheduled, "topology"};
    // Only a topology hint. Check supply on the opened target once FILE_BEGIN
    // provides the actual object length, before the first range can write.
    return nodes == 1 ? DownloadChoice{TcpDownloadPlan::Inline, "single-node"}
                      : DownloadChoice{TcpDownloadPlan::Striped, "dual-node"};
#else
    return {};
#endif
}

class ControlClient {
   public:
    bool offersPlan() const { return offersPlan_; }
    bool acceptedPlan() const { return acceptedPlan_; }
    void requireSiteBinding() noexcept { siteManaged_ = true; }
    [[nodiscard]] int socketFd() const noexcept { return control_.fd(); }
    [[nodiscard]] common::Status connectTo(const std::string& host, std::uint16_t port,
                                           const TlsConfig& tls,
                                           const std::string& tlsServerName = {}, SocketDeadline deadline = {},
                                           const std::string& localBindAddress = {}) {
        if (cancelled_.load(std::memory_order_acquire)) {
            return common::Status::runtimeError("tree pipeline candidate cancelled");
        }
        host_ = host;
        deadline_ = deadline;
        auto connection = connectBlockingSocket(host.c_str(), port, deadline, localBindAddress);
        if (!connection.isOk()) return connection.status();
        fd_ = std::move(connection.value());
        if (tls.mode == TlsMode::Required) {
            auto context = TlsClientContext::create(tls);
            if (!context.isOk()) {
                return context.status();
            }
            const std::string& identityName = tlsServerName.empty() ? host_ : tlsServerName;
            auto connection = context.value().connect(std::move(fd_), identityName, deadline);
            if (!connection.isOk()) {
                return connection.status();
            }
            std::lock_guard<std::mutex> lock(cancelMutex_);
            control_ = std::move(connection.value());
        } else {
            std::lock_guard<std::mutex> lock(cancelMutex_);
            control_ = TlsConnection::plain(std::move(fd_));
        }
        if (cancelled_.load(std::memory_order_acquire)) {
            cancel();
            return common::Status::runtimeError("tree pipeline candidate cancelled");
        }
        auto greeting = readReply();
        if (!greeting.isOk()) {
            return greeting.status();
        }
        if (greeting.value().code != 220) {
            return common::Status::runtimeError("unexpected control greeting");
        }
        return common::Status::ok();
    }

    [[nodiscard]] common::Result<bool> batchDrained(const std::string& id, bool upload,
                                                   const std::string& alias) {
        auto reply = command("XCPNETFLUX DRAIN " + id +
            (siteManaged_ ? std::string(upload ? " PUT " : " GET ") + alias : ""));
        if (!reply.isOk()) return reply.status();
        if (reply.value().code == 200) return true;
        if (reply.value().code == 450) return false;
        if (reply.value().code == 550)
            return common::Status::invalidArgument(reply.value().lines.empty()
                ? "CPNetFlux prior batch failed" : reply.value().lines.back());
        return common::Status::invalidArgument("server does not support safe batch drain");
    }

    void cancel() noexcept {
        cancelled_.store(true, std::memory_order_release);
        // Serialize publication with shutdown; never close a fd from this thread.
        // The owner destroys the connection only after preparation has joined.
        std::lock_guard<std::mutex> lock(cancelMutex_);
        if (control_.valid()) {
            (void)::shutdown(control_.fd(), SHUT_RDWR);
        }
    }

    void reset() noexcept {
        std::lock_guard<std::mutex> lock(cancelMutex_);
        control_ = TlsConnection{};
        fd_.reset();
        buffer_.clear();
        parallelism_ = 0;
        responseTimeout_.reset();
        terminalReplies_.clear();
        cancelled_.store(false, std::memory_order_release);
    }

    [[nodiscard]] common::Status login(const std::string& user, const std::string& password,
                                       std::uint32_t connections) {
        auto userReply = command("USER " + user);
        if (!userReply.isOk() || userReply.value().code != 331) {
            return userReply.isOk() ? common::Status::runtimeError("USER rejected")
                                    : userReply.status();
        }
        auto passReply = command("PASS " + password);
        if (!passReply.isOk() || passReply.value().code != 230) {
            return passReply.isOk() ? common::Status::runtimeError("PASS rejected")
                                    : passReply.status();
        }
        auto typeReply = command("TYPE I");
        if (!typeReply.isOk() || typeReply.value().code != 200) {
            return typeReply.isOk() ? common::Status::runtimeError("TYPE I rejected")
                                    : typeReply.status();
        }
        return setParallelism(connections);
    }

    [[nodiscard]] common::Status enablePipeline() {
        auto reply = command("OPTS PIPELINE=1");
        if (!reply.isOk()) {
            return reply.status();
        }
        return detail::validatePipelineEnableReply(reply.value().code);
    }

    [[nodiscard]] common::Status setParallelism(std::uint32_t connections) {
        if (parallelism_ == connections) {
            return common::Status::ok();
        }
        auto optsReply = command("OPTS PARALLELISM=" + std::to_string(connections));
        if (!optsReply.isOk() || optsReply.value().code != 200) {
            return optsReply.isOk() ? common::Status::runtimeError("OPTS PARALLELISM rejected")
                                    : optsReply.status();
        }
        parallelism_ = connections;
        return common::Status::ok();
    }

    [[nodiscard]] std::uint32_t parallelism() const noexcept { return parallelism_; }

    void setResponseTimeout(std::chrono::milliseconds timeout) noexcept {
        responseTimeout_ = timeout;
    }

    struct PassiveTransferStart {
        std::uint16_t dataPort = 0;
        std::string transferId;
    };

    [[nodiscard]] common::Result<std::uint16_t> epsv() {
        auto reply = command("EPSV");
        if (!reply.isOk()) return reply.status();
        auto port = parsePassivePort(reply.value());
        if (!port.isOk() || !siteManaged_) return port;
        const std::string text = joined(reply.value());
        constexpr std::string_view tag = " site_bind=";
        const auto start = text.find(tag);
        if (start == std::string::npos || text.size() - start != tag.size() + 65 ||
            text.back() != '\n')
            return common::Status::runtimeError("missing V3 site data proof");
        const auto proof = std::string_view(text).substr(start + tag.size(), 64);
        if (proof.find_first_not_of("0123456789abcdef") != std::string_view::npos)
            return common::Status::runtimeError("invalid V3 site data proof");
        siteProof_.assign(proof);
        return port;
    }

    [[nodiscard]] common::Status bindSiteData(FramedDataSocket& data) {
        const auto proof = std::exchange(siteProof_, {});
        if (!data.tlsEnabled() || proof.size() != 64)
            return common::Status::runtimeError("V3 site data proof unavailable");
        return data.writeAll(reinterpret_cast<const std::uint8_t*>(proof.data()), proof.size());
    }

    // Send EPSV and the transfer command in one control write window. The
    // server processes them in order, so this removes one WAN RTT without
    // changing the reply order or transfer semantics.
    [[nodiscard]] common::Result<PassiveTransferStart> startTransferWithPassive(
        const std::string& verb, const std::string& path) {
        if (cancelled_.load(std::memory_order_acquire)) {
            return common::Status::runtimeError("tree pipeline candidate cancelled");
        }
        const std::string commands = "EPSV\r\n" + verb + " " + path + "\r\n";
        const common::Status sent = control_.writeAll(commands.data(), commands.size());
        if (!sent.isOk()) {
            return sent;
        }
        auto epsvReply = readCommandReply();
        if (!epsvReply.isOk()) {
            return epsvReply.status();
        }
        auto dataPort = parsePassivePort(epsvReply.value());
        if (!dataPort.isOk()) {
            return dataPort.status();
        }
        auto transferReply = readCommandReply();
        if (!transferReply.isOk()) {
            return transferReply.status();
        }
        if (transferReply.value().code != 150) {
            return common::Status::runtimeError(verb + " rejected: " + joined(transferReply.value()));
        }
        static const std::regex pattern(R"(transfer_id=GFID:([A-Za-z0-9._-]+))");
        std::smatch match;
        const std::string text = joined(transferReply.value());
        if (!std::regex_search(text, match, pattern)) {
            return common::Status::runtimeError("failed to parse transfer_id");
        }
        return PassiveTransferStart{dataPort.value(), match[1].str()};
    }

    [[nodiscard]] common::Status rest(const std::string& transferId) {
        auto reply = command("REST GFID:" + transferId);
        if (!reply.isOk()) {
            return reply.status();
        }
        if (reply.value().code != 350) {
            return common::Status::runtimeError("REST GFID rejected");
        }
        return common::Status::ok();
    }

    [[nodiscard]] common::Result<std::string> startTransfer(const std::string& verb,
                                                            const std::string& path) {
        auto reply = command(verb + " " + path);
        if (!reply.isOk()) {
            return reply.status();
        }
        if (reply.value().code != 150) {
            return common::Status::runtimeError(verb + " rejected: " + joined(reply.value()));
        }
        static const std::regex pattern(R"(transfer_id=GFID:([A-Za-z0-9._-]+))");
        std::smatch match;
        const std::string text = joined(reply.value());
        if (!std::regex_search(text, match, pattern)) {
            return common::Status::runtimeError("failed to parse transfer_id");
        }
        return match[1].str();
    }

    [[nodiscard]] common::Result<bool> negotiatePersistent(std::uint32_t requestedWindow,
        std::uint32_t requestedChannels, checksum::ChecksumAlgorithm checksumAlgorithm,
        bool resume, DataTlsMode dataTlsMode, std::uint32_t* actualWindow,
        std::uint32_t* actualChannels, bool dynamic = false,
        std::uint32_t requestedLinks = 1, std::uint64_t requestedLinkCapabilities = 0,
        DataTransport dataTransport = DataTransport::Tcp, std::uint32_t dataBytes = 65532,
        std::uint32_t requestCodecs = 0, std::uint32_t* acceptedCodecs = nullptr) {
        offersPlan_ = acceptedPlan_ = false;
        if (acceptedCodecs != nullptr) *acceptedCodecs = 0;
        if (requestedWindow == 0 || requestedWindow > 16 ||
            requestedChannels == 0 || requestedChannels > kPersistentTreeMaxChannels ||
            requestedLinks == 0 || requestedLinks > core::scheduler::LinkSet::kMaxLinks ||
            actualWindow == nullptr || actualChannels == nullptr)
            return common::Status::invalidArgument("invalid persistent channel/window request");
        *actualWindow = 1;
        *actualChannels = 1;
        timeval timeout{30, 0};
        if (::setsockopt(control_.fd(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
            ::setsockopt(control_.fd(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0)
            return common::Status::runtimeError("persistent control timeout configuration failed");
        std::string request = "XCPNETFLUX V3 DIRECTORIES=1";
        if (siteManaged_) request += " SITE_BIND=1";
        if (requestedWindow != 1 || requestedChannels != 1 || dynamic || resume ||
            checksumAlgorithm != checksum::ChecksumAlgorithm::None || dataTlsMode != DataTlsMode::Off ||
            dataTransport != DataTransport::Tcp) {
            request += " WINDOW=" + std::to_string(requestedWindow);
            if (requestedChannels != 1)
                request += " CHANNELS=" + std::to_string(requestedChannels);
        }
        request += " CHECKSUM=" + std::string(checksum::checksumAlgorithmName(checksumAlgorithm));
        request += " RESUME=" + std::string(resume ? "1" : "0");
        request += " DATA_TLS=" + std::string(dataTlsModeName(dataTlsMode));
        request += " DATA_TRANSPORT=" + std::string(dataTransportName(dataTransport));
        if (dataBytes != 65532) request += " DATA_BYTES=" + std::to_string(dataBytes);
        if (requestCodecs != 0)
            request += " COMPRESSION=" + core::protocol::describeCompressionCodecMask(requestCodecs);
        const bool linkSetRequested = requestedLinks != 1 || requestedLinkCapabilities != 0;
        if (linkSetRequested) {
            request += " " + core::scheduler::encodeLinkSetControlFields(
                core::scheduler::LinkSetCapability{requestedLinks, 1, requestedLinkCapabilities});
        }
        if (dynamic) request += " SCHED=dynamic";
        auto reply = command(request);
        if (!reply.isOk()) return reply.status();
        if (reply.value().code == 200) {
            const std::string replyText = joined(reply.value());
            std::istringstream features(replyText);
            std::string feature;
            bool directories = false;
            bool siteBinding = false;
            while (features >> feature) {
                offersPlan_ |= feature == "tcp_plan=2";
                directories |= feature == "directories=1";
                siteBinding |= feature == "site_bind=1";
            }
            if (!directories || siteBinding != siteManaged_) return false;
            std::uint32_t peerCodecs = 0;
            { std::istringstream fields(replyText); std::string field;
              while (fields >> field)
                  if (field.starts_with("compression="))
                      peerCodecs = core::protocol::parseCompressionCodecList(
                          std::string_view(field).substr(std::string_view("compression=").size())); }
            if (requestCodecs != 0 && (peerCodecs & requestCodecs) == 0) return false;
            if (dataBytes != 65532) {
                std::istringstream fields(replyText);
                std::string field;
                bool selected = false, maximum = false;
                while (fields >> field) {
                    if (field == "data_bytes=" + std::to_string(dataBytes)) selected = true;
                    if (field == "max_data_bytes=262144") maximum = true;
                }
                if (!selected || !maximum) return false;
            }
            const std::string checksumToken = "checksum=" +
                std::string(checksum::checksumAlgorithmName(checksumAlgorithm));
            const std::string resumeToken = "resume=" + std::string(resume ? "1" : "0");
            const std::string tlsToken = "data_tls=" + std::string(dataTlsModeName(dataTlsMode));
            const std::string transportToken = "data_transport=" +
                std::string(dataTransportName(dataTransport));
            const std::string linksToken = "links=" + std::to_string(requestedLinks);
            const std::string linkCapsToken = "link_caps=" + std::to_string(requestedLinkCapabilities);
            if (!replyText.starts_with("200 CPNetFlux V3 file-transactions/1 ") ||
                (dynamic && replyText.find(" scheduling=dynamic") == std::string::npos) ||
                (linkSetRequested && (replyText.find(linksToken) == std::string::npos ||
                                      replyText.find(linkCapsToken) == std::string::npos)) ||
                (requestedChannels > 1 &&
                 replyText.find("channels=" + std::to_string(requestedChannels)) == std::string::npos) ||
                replyText.find(checksumToken) == std::string::npos ||
                replyText.find(resumeToken) == std::string::npos ||
                replyText.find(tlsToken) == std::string::npos ||
                replyText.find(transportToken) == std::string::npos) {
                timeout = {0, 0};
                (void)::setsockopt(control_.fd(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                (void)::setsockopt(control_.fd(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
                return false;
            }
            if (acceptedCodecs != nullptr) *acceptedCodecs = peerCodecs & requestCodecs;
            *actualWindow = requestedWindow;
            *actualChannels = requestedChannels;
            return true;
        }
        if (reply.value().code == 500 || reply.value().code == 502 ||
            reply.value().code == 504 || reply.value().code == 550) {
            timeout = {0, 0};
            (void)::setsockopt(control_.fd(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
            (void)::setsockopt(control_.fd(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
            return false;
        }
        return common::Status::runtimeError("unexpected persistent negotiation reply");
    }
    [[nodiscard]] common::Status startDirectory(bool upload, const std::string& path,
        std::uint32_t channelIndex, std::uint32_t channelCount, std::uint32_t totalFiles,
        std::uint32_t* remoteTotalFiles, std::uint32_t* expectedChannelFiles, const std::string& batchId = {},
        TcpDownloadPlan plan = TcpDownloadPlan::Compatible) {
        if (path.find_first_of("\r\n") != std::string::npos || path.find(char(0)) != std::string::npos)
            return common::Status::invalidArgument("invalid persistent directory argument");
        if (channelCount == 0 || channelIndex >= channelCount ||
            remoteTotalFiles == nullptr || expectedChannelFiles == nullptr)
            return common::Status::invalidArgument("invalid persistent directory channel");
        std::string request;
        if (!batchId.empty()) {
            request = std::string(upload ? "XDIRD PUT " : "XDIRD GET ") + batchId +
                std::string(batchSuffix(plan)) + " " +
                std::to_string(channelIndex) + " " + std::to_string(channelCount) + " " +
                std::to_string(totalFiles) + " " + path;
        } else if (channelCount > 1) {
            request = std::string(upload ? "XDIRP PUT " : "XDIRP GET ") +
                std::to_string(channelIndex) + " " + std::to_string(channelCount) + " " +
                std::to_string(totalFiles) + " " + path;
        } else {
            request = std::string(upload ? "XDIR PUT " : "XDIR GET ") + path;
        }
        auto reply = command(request);
        if (!reply.isOk()) return reply.status();
        if (reply.value().code != 150)
            return common::Status::runtimeError("persistent directory request rejected");
        *remoteTotalFiles = kUnknownPersistentFileCount;
        *expectedChannelFiles = kUnknownPersistentFileCount;
        static const std::regex counts(R"(total_files=([0-9]+) channel_files=([0-9]+))");
        std::smatch match;
        const std::string text = joined(reply.value());
        acceptedPlan_ = plan != TcpDownloadPlan::Compatible &&
            text.ends_with(" tcp_plan=" + std::string(planName(plan)) + "\n");
        if (std::regex_search(text, match, counts)) {
            const auto totalText = match[1].str();
            const auto channelText = match[2].str();
            unsigned long total = 0, channel = 0;
            auto parsedTotal = std::from_chars(totalText.data(), totalText.data() + totalText.size(), total);
            auto parsedChannel = std::from_chars(channelText.data(), channelText.data() + channelText.size(), channel);
            if (parsedTotal.ec != std::errc() || parsedTotal.ptr != totalText.data() + totalText.size() ||
                parsedChannel.ec != std::errc() || parsedChannel.ptr != channelText.data() + channelText.size() ||
                total > UINT32_MAX || channel > UINT32_MAX)
                return common::Status::runtimeError("invalid persistent directory file counts");
            *remoteTotalFiles = static_cast<std::uint32_t>(total);
            *expectedChannelFiles = static_cast<std::uint32_t>(channel);
        } else if (channelCount > 1 || !batchId.empty()) {
            return common::Status::runtimeError("persistent server omitted channel file counts");
        }
        return common::Status::ok();
    }
    [[nodiscard]] common::Status waitTransferComplete(
        const std::string& expectedTransferId = {}, std::string* directoryReply = nullptr) {
        // Persistent directory completion uses a single untagged control terminal reply.
        // Per-file V3/pipeline completion retains transfer_id matching below.
        if (expectedTransferId.empty()) {
            auto reply = readReply();
            if (!reply.isOk()) return reply.status();
            if (directoryReply) *directoryReply = joined(reply.value());
            return reply.value().code == 226 ? common::Status::ok() :
                common::Status::runtimeError("directory transfer did not complete: " + joined(reply.value()));
        }
        auto cached = terminalReplies_.find(expectedTransferId);
        if (!expectedTransferId.empty() && cached != terminalReplies_.end()) {
            const ControlReply reply = std::move(cached->second);
            terminalReplies_.erase(cached);
            return validateTransferTerminal(reply, expectedTransferId);
        }
        while (true) {
            auto reply = readReply();
            if (!reply.isOk()) {
                return reply.status();
            }
            const auto terminal = parseTerminal(reply.value());
            if (!terminal.has_value()) {
                return common::Status::runtimeError(
                    "unexpected control reply while waiting for transfer completion: " +
                    joined(reply.value()));
            }
            if (expectedTransferId.empty() || terminal->transferId == expectedTransferId) {
                return validateTransferTerminal(reply.value(), expectedTransferId);
            }
            terminalReplies_.insert_or_assign(terminal->transferId, std::move(reply.value()));
        }
    }

    [[nodiscard]] common::Result<std::vector<std::string>> nlst(const std::string& path) {
        auto port = epsv();
        if (!port.isOk()) {
            return port.status();
        }
        auto openReply = sendOnly("NLST " + path);
        if (!openReply.isOk()) {
            return openReply;
        }
        auto opening = readReply();
        if (!opening.isOk()) {
            return opening.status();
        }
        if (opening.value().code != 150) {
            return common::Status::runtimeError("NLST rejected");
        }
        auto payload = readAsciiData(port.value());
        if (!payload.isOk()) {
            return payload.status();
        }
        auto complete = readReply();
        if (!complete.isOk()) {
            return complete.status();
        }
        if (complete.value().code != 226) {
            return common::Status::runtimeError("NLST did not complete");
        }
        std::vector<std::string> names;
        std::istringstream input(payload.value());
        std::string line;
        while (std::getline(input, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (!line.empty()) {
                names.push_back(line);
            }
        }
        return names;
    }

    [[nodiscard]] common::Result<std::uint64_t> size(const std::string& path) {
        auto reply = command("SIZE " + path);
        if (!reply.isOk()) {
            return reply.status();
        }
        if (reply.value().code != 213 || reply.value().lines.empty()) {
            return common::Status::runtimeError("SIZE rejected");
        }
        const std::string line = reply.value().lines.front();
        const std::size_t space = line.find(' ');
        if (space == std::string::npos) {
            return common::Status::runtimeError("SIZE response missing value");
        }
        return static_cast<std::uint64_t>(std::stoull(line.substr(space + 1)));
    }

    [[nodiscard]] common::Result<std::int64_t> mdtm(const std::string& path) {
        auto reply = command("MDTM " + path);
        if (!reply.isOk()) {
            return reply.status();
        }
        if (reply.value().code != 213 || reply.value().lines.empty()) {
            return common::Status::runtimeError("MDTM rejected");
        }
        const std::string line = reply.value().lines.front();
        const std::size_t space = line.find(' ');
        if (space == std::string::npos || line.size() < space + 1 + 14) {
            return common::Status::runtimeError("MDTM response missing timestamp");
        }
        const std::string text = line.substr(space + 1, 14);
        if (!std::all_of(text.begin(), text.end(), [](unsigned char ch) {
                return std::isdigit(ch) != 0;
            })) {
            return common::Status::runtimeError("MDTM response has invalid timestamp");
        }
        std::tm tm{};
        tm.tm_year = std::stoi(text.substr(0, 4)) - 1900;
        tm.tm_mon = std::stoi(text.substr(4, 2)) - 1;
        tm.tm_mday = std::stoi(text.substr(6, 2));
        tm.tm_hour = std::stoi(text.substr(8, 2));
        tm.tm_min = std::stoi(text.substr(10, 2));
        tm.tm_sec = std::stoi(text.substr(12, 2));
        tm.tm_isdst = 0;
        const std::time_t value = ::timegm(&tm);
        if (value < 0) {
            return common::Status::runtimeError("MDTM timestamp is out of range");
        }
        return static_cast<std::int64_t>(value);
    }

   private:
    static common::Result<std::uint16_t> parsePassivePort(const ControlReply& reply) {
        if (reply.code != 229) {
            return common::Status::runtimeError("EPSV rejected");
        }
        static const std::regex pattern(R"(\(\|\|\|([0-9]+)\|\))");
        std::smatch match;
        const std::string text = joined(reply);
        if (!std::regex_search(text, match, pattern)) {
            return common::Status::runtimeError("failed to parse EPSV port");
        }
        const auto port = static_cast<unsigned long>(std::stoul(match[1].str()));
        if (port == 0 || port > 65535) {
            return common::Status::runtimeError("EPSV port out of range");
        }
        return static_cast<std::uint16_t>(port);
    }

    [[nodiscard]] common::Status sendOnly(const std::string& commandText) {
        if (cancelled_.load(std::memory_order_acquire)) {
            return common::Status::runtimeError("tree pipeline candidate cancelled");
        }
        const std::string text = commandText + "\r\n";
        auto status = control_.writeAll(text.data(), text.size());
        if (!status.isOk()) return status;
        return status;
    }

    [[nodiscard]] common::Result<ControlReply> command(const std::string& commandText) {
        const common::Status sendStatus = sendOnly(commandText);
        if (!sendStatus.isOk()) {
            return sendStatus;
        }
        return readCommandReply();
    }

    static std::optional<detail::TreePipelineTerminalReply> parseTerminal(
        const ControlReply& reply) {
        return detail::parseTreePipelineTerminalReply(reply.code, joined(reply));
    }

    static common::Status validateTransferTerminal(const ControlReply& reply,
                                                   const std::string& expectedTransferId) {
        const auto terminal = parseTerminal(reply);
        if (!terminal.has_value()) {
            return common::Status::runtimeError("transfer terminal reply has no transfer_id");
        }
        if (!expectedTransferId.empty() && terminal->transferId != expectedTransferId) {
            return common::Status::runtimeError("transfer terminal reply has mismatched transfer_id");
        }
        if (terminal->code != 226) {
            return common::Status::runtimeError("transfer failed: " + joined(reply));
        }
        return common::Status::ok();
    }

    [[nodiscard]] common::Result<ControlReply> readCommandReply() {
        while (true) {
            auto reply = readReply();
            if (!reply.isOk()) {
                return reply.status();
            }
            const auto terminal = parseTerminal(reply.value());
            if (!terminal.has_value()) {
                return reply;
            }
            terminalReplies_.insert_or_assign(terminal->transferId, std::move(reply.value()));
        }
    }

    [[nodiscard]] common::Result<ControlReply> readReply() {
        detail::ControlReadDeadline deadline;
        if (responseTimeout_.has_value()) {
            deadline = std::chrono::steady_clock::now() + *responseTimeout_;
        }
        if (deadline_ && (!deadline || *deadline_ < *deadline)) deadline = deadline_;
        auto first = readLine(deadline);
        if (!first.isOk()) {
            return first.status();
        }
        ControlReply reply;
        reply.lines.push_back(first.value());
        if (const auto code = detail::parseControlReplyCode(first.value()); code.has_value()) {
            reply.code = *code;
        }
        if (first.value().size() >= 4 && first.value()[3] == '-') {
            const std::string expected = first.value().substr(0, 3) + " ";
            while (true) {
                auto line = readLine(deadline);
                if (!line.isOk()) {
                    return line.status();
                }
                reply.lines.push_back(line.value());
                if (line.value().starts_with(expected)) {
                    break;
                }
            }
        }
        return reply;
    }

    [[nodiscard]] common::Result<std::string> readLine(
        detail::ControlReadDeadline deadline = std::nullopt) {
        return detail::readTreePipelineControlLine(&control_, &buffer_, &cancelled_, deadline);
    }

    [[nodiscard]] common::Result<std::string> readAsciiData(std::uint16_t port) const {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* results = nullptr;
        const std::string portText = std::to_string(port);
        const int gaiStatus = ::getaddrinfo(host_.c_str(), portText.c_str(), &hints, &results);
        if (gaiStatus != 0) {
            return common::Status::runtimeError(std::string("getaddrinfo data: ") +
                                                gai_strerror(gaiStatus));
        }
        UniqueFd dataFd;
        int lastError = 0;
        for (addrinfo* item = results; item != nullptr; item = item->ai_next) {
            UniqueFd candidate(
                ::socket(item->ai_family, item->ai_socktype | SOCK_CLOEXEC, item->ai_protocol));
            if (!candidate.isValid()) {
                lastError = errno;
                continue;
            }
            if (::connect(candidate.get(), item->ai_addr, item->ai_addrlen) == 0) {
                dataFd = std::move(candidate);
                break;
            }
            lastError = errno;
        }
        ::freeaddrinfo(results);
        if (!dataFd.isValid()) {
            return common::Status::systemError("connect data: " + std::string(std::strerror(lastError)),
                                               lastError);
        }
        std::string payload;
        char chunk[4096];
        while (true) {
            const ssize_t received = ::recv(dataFd.get(), chunk, sizeof(chunk), 0);
            if (received > 0) {
                payload.append(chunk, static_cast<std::size_t>(received));
                continue;
            }
            if (received == 0) {
                return payload;
            }
            if (errno == EINTR) {
                continue;
            }
            return common::Status::systemError("recv data: " + std::string(std::strerror(errno)),
                                               errno);
        }
    }

    static std::string joined(const ControlReply& reply) {
        std::ostringstream output;
        for (const std::string& line : reply.lines) {
            output << line << '\n';
        }
        return output.str();
    }

    UniqueFd fd_;
    TlsConnection control_;
    bool offersPlan_ = false, acceptedPlan_ = false;
    bool siteManaged_ = false;
    std::string siteProof_;
    SocketDeadline deadline_;
    std::string host_;
    std::string buffer_;
    std::uint32_t parallelism_ = 0;
    std::mutex cancelMutex_;
    std::optional<std::chrono::milliseconds> responseTimeout_;
    std::unordered_map<std::string, ControlReply> terminalReplies_;
    std::atomic<bool> cancelled_{false};
};

std::string generateTransferId() {
    constexpr char kDigits[] = "0123456789abcdef";
    std::random_device random;
    std::string id(32, '0');
    for (char& value : id) {
        value = kDigits[random() & 0x0F];
    }
    return id;
}

std::string joinRemotePath(const std::string& root, const std::string& relative) {
    if (root == "/") {
        return relative;
    }
    if (root.empty()) {
        return relative;
    }
    return root + "/" + relative;
}


common::Status saveManifest(core::tree::TreeManifest* manifest, const std::string& path,
                            core::tree::TreeManifestSerializer serializer) {
    manifest->updatedAtUnixNanos = checkpoint::nowUnixNanos();
    return core::tree::saveTreeManifestAtomic(path, *manifest, nullptr, serializer);
}

common::Status ensureControlReady(ControlClient* client,
                                    const config::TreeTransferOptions& options,
                                    std::uint32_t lane = 0) {
    if (options.siteManaged) client->requireSiteBinding();
    const common::Status connectStatus =
        client->connectTo(peerAddressFor(options, lane), options.port, options.tls, tlsIdentityFor(options),
                          options.transferDeadline, localBindAddressFor(options, lane));
    if (!connectStatus.isOk()) {
        return connectStatus;
    }
    if (options.authMode == "token") {
        auto token = cpnetflux::protocol::control::loadTokenFile(options.authTokenFile);
        if (!token.isOk()) {
            return token.status();
        }
        return client->login("token", token.value(), options.connections);
    }
    return client->login(options.user, options.password, options.connections);
}

TreeAuthProbeResult runTreeAuthProbeInternal(const config::TreeTransferOptions& options) {
    TreeAuthProbeResult result;
    ControlClient control;
    if (options.siteManaged) control.requireSiteBinding();
    const common::Status connectStatus =
        control.connectTo(peerAddressFor(options, 0), options.port, options.tls, tlsIdentityFor(options),
                          options.transferDeadline, localBindAddressFor(options, 0));
    if (!connectStatus.isOk()) {
        const std::string message = connectStatus.message();
        result.error = message;
        if (message.find("getaddrinfo") != std::string::npos ||
            message.find("connect") != std::string::npos) {
            result.dnsControlPort = "failed";
        } else {
            result.dnsControlPort = "passed";
            result.tlsIdentity = "failed";
        }
        result.authentication = "failed";
        return result;
    }
    result.dnsControlPort = "passed";
    result.tlsIdentity = "passed";

    common::Status loginStatus = common::Status::ok();
    if (options.authMode == "token") {
        auto token = cpnetflux::protocol::control::loadTokenFile(options.authTokenFile);
        if (!token.isOk()) {
            loginStatus = token.status();
        } else {
            loginStatus = control.login("token", token.value(), options.connections);
        }
    } else {
        loginStatus = control.login(options.user, options.password, options.connections);
    }
    if (!loginStatus.isOk()) {
        result.login = "failed";
        result.authentication = "failed";
        result.error = loginStatus.message();
        return result;
    }
    result.login = "passed";
    result.authentication = "authenticated";

    std::uint32_t actualWindow = 0;
    std::uint32_t actualChannels = 0;
    auto negotiated = control.negotiatePersistent(
        1, 1, options.checksumAlgorithm, false, options.dataTlsMode,
        &actualWindow, &actualChannels, false, options.linkSetLinks,
        options.linkSetCapabilityBits, options.dataTransport, options.dataFrameBytes);
    if (!negotiated.isOk()) {
        result.capabilities = "failed";
        result.error = negotiated.status().message();
    } else if (negotiated.value()) {
        result.capabilities = "passed";
    } else {
        result.capabilities = "unsupported";
    }
    return result;
}




struct FileMetadata {
    std::uint64_t size = 0;
    std::int64_t mtimeUnixSeconds = 0;
};

common::Result<FileMetadata> statRegularFile(const std::filesystem::path& path) {
    struct stat statBuffer {};
    if (::stat(path.c_str(), &statBuffer) != 0) {
        return common::Status::systemError("stat: " + std::string(std::strerror(errno)), errno);
    }
    if (!S_ISREG(statBuffer.st_mode)) {
        return common::Status::invalidArgument("tree path is not a regular file: " + path.string());
    }
    return FileMetadata{static_cast<std::uint64_t>(statBuffer.st_size),
                        static_cast<std::int64_t>(statBuffer.st_mtime)};
}

std::string changedMessage(const char* prefix, const core::tree::TreeFileRecord& record,
                           const FileMetadata& current) {
    std::ostringstream output;
    output << prefix << ": " << record.relativePath << " manifest_size=" << record.size
           << " manifest_mtime=" << record.mtimeUnixSeconds << " current_size=" << current.size
           << " current_mtime=" << current.mtimeUnixSeconds;
    return output.str();
}

std::string changedMissingMessage(const char* prefix, const core::tree::TreeFileRecord& record,
                                  const std::string& detail) {
    std::ostringstream output;
    output << prefix << ": " << record.relativePath << " manifest_size=" << record.size
           << " manifest_mtime=" << record.mtimeUnixSeconds
           << " current_size=missing current_mtime=missing detail=" << detail;
    return output.str();
}

bool metadataMatches(const core::tree::TreeFileRecord& record, const FileMetadata& current) {
    return record.size == current.size && record.mtimeUnixSeconds == current.mtimeUnixSeconds;
}


std::uint64_t totalBytes(const core::tree::TreeManifest& manifest) {
    std::uint64_t total = 0;
    for (const auto& file : manifest.files) {
        total += file.size;
    }
    return total;
}

std::filesystem::path absoluteLexicalPath(const std::filesystem::path& path) {
    std::error_code error;
    std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error) {
        absolute = path;
    }
    return absolute.lexically_normal();
}

bool pathInsideOrEqualPath(const std::filesystem::path& candidate,
                           const std::filesystem::path& root) {
    const std::filesystem::path normalizedCandidate = absoluteLexicalPath(candidate);
    const std::filesystem::path normalizedRoot = absoluteLexicalPath(root);
    auto candIt = normalizedCandidate.begin();
    auto rootIt = normalizedRoot.begin();
    for (; rootIt != normalizedRoot.end(); ++rootIt, ++candIt) {
        if (candIt == normalizedCandidate.end() || *candIt != *rootIt) {
            return false;
        }
    }
    return true;
}

common::Result<core::scheduler::SchedulerMetricsPaths> schedulerMetricsPaths(
    const config::TreeTransferOptions& options, const std::string& manifestPath,
    const char* direction) {
    const std::string localRoot =
        std::string(direction) == "upload" ? options.sourceDir : options.destDir;
    std::filesystem::path metricsDir;
    if (options.schedulerMetricsDir.empty()) {
        metricsDir = std::filesystem::path(manifestPath);
        metricsDir.replace_filename(metricsDir.filename().string() + ".scheduler");
    } else {
        metricsDir = std::filesystem::path(options.schedulerMetricsDir);
    }
    if (pathInsideOrEqualPath(metricsDir, localRoot)) {
        return common::Status::invalidArgument(
            "scheduler metrics directory must be outside the local transfer root");
    }
    core::scheduler::SchedulerMetricsPaths paths;
    paths.summaryCsv = (metricsDir / "scheduler_summary.csv").string();
    paths.eventsJsonl = (metricsDir / "scheduler_events.jsonl").string();
    paths.samplesCsv = (metricsDir / "scheduler_samples.csv").string();
    return paths;
}

struct LaneEndpoint {
    std::uint32_t channelIndex = 0, laneIndex = 0, dataConnections = 0;
    std::string controlPeer, dataPeer, controlLocal, dataLocal;
    std::uint32_t tcpReceiveBufferBytes = 0;
    TcpExactReadStats tcpExactRead;
    unsigned receiveCandidates = 0;
    int receiveStartNode = -1;
    std::uint16_t controlPeerPort = 0, controlLocalPort = 0, dataPeerPort = 0, dataLocalPort = 0;
    std::optional<std::uint32_t> plannedRxQueue;
    std::uint32_t sourcePortBindAttempts=0;
    std::optional<int> tcpLastIncomingCpu;
    std::optional<std::uint32_t> tcpLastIncomingNapiId;
};

void observeLaneConnection(LaneEndpoint& endpoint, int controlFd,
                           const FramedDataSocket& data) {
    endpoint.controlPeer = socketAddress(controlFd, true);
    endpoint.controlLocal = socketAddress(controlFd, false);
    endpoint.controlPeerPort = socketPort(controlFd, true);
    endpoint.controlLocalPort = socketPort(controlFd, false);
    endpoint.dataPeer = socketAddress(data.fd(), true);
    endpoint.dataLocal = socketAddress(data.fd(), false);
    // RDMA's fd is bootstrap/control plumbing, not a TCP payload connection.
    endpoint.dataPeerPort = data.transport() == DataTransport::Tcp ? socketPort(data.fd(), true) : 0;
    endpoint.dataLocalPort = data.transport() == DataTransport::Tcp ? socketPort(data.fd(), false) : 0;
    endpoint.tcpLastIncomingCpu.reset();
    endpoint.tcpLastIncomingNapiId.reset();
}

void observeLastIncoming(LaneEndpoint& endpoint, const FramedDataSocket& data) {
    endpoint.tcpLastIncomingCpu.reset();
    endpoint.tcpLastIncomingNapiId.reset();
    if (data.transport() != DataTransport::Tcp || !data.valid()) return;
#if defined(SO_INCOMING_CPU)
    int cpu = -1;
    socklen_t cpuLength = sizeof(cpu);
    if (::getsockopt(data.fd(), SOL_SOCKET, SO_INCOMING_CPU, &cpu, &cpuLength) == 0 &&
        cpuLength == sizeof(cpu) && cpu >= 0)
        endpoint.tcpLastIncomingCpu = cpu;
#endif
#if defined(SO_INCOMING_NAPI_ID)
    std::uint32_t napiId = 0;
    socklen_t napiLength = sizeof(napiId);
    if (::getsockopt(data.fd(), SOL_SOCKET, SO_INCOMING_NAPI_ID, &napiId, &napiLength) == 0 &&
        napiLength == sizeof(napiId) && napiId != 0)
        endpoint.tcpLastIncomingNapiId = napiId;
#endif
}

void addRdmaTransportStats(RdmaTransportStats* target,
                           const RdmaTransportStats& source) {
    if (target == nullptr) return;
    target->negotiatedSendQueueDepth = target->negotiatedSendQueueDepth == 0
        ? source.negotiatedSendQueueDepth
        : std::min(target->negotiatedSendQueueDepth, source.negotiatedSendQueueDepth);
    target->negotiatedReceiveQueueDepth = target->negotiatedReceiveQueueDepth == 0
        ? source.negotiatedReceiveQueueDepth
        : std::min(target->negotiatedReceiveQueueDepth, source.negotiatedReceiveQueueDepth);
    target->negotiatedPathMtuBytes = target->negotiatedPathMtuBytes == 0
        ? source.negotiatedPathMtuBytes
        : std::min(target->negotiatedPathMtuBytes, source.negotiatedPathMtuBytes);
    target->negotiatedMinRnrTimer = target->negotiatedMinRnrTimer == 0
        ? source.negotiatedMinRnrTimer
        : std::min(target->negotiatedMinRnrTimer, source.negotiatedMinRnrTimer);
    target->negotiatedRnrRetry = target->negotiatedRnrRetry == 0
        ? source.negotiatedRnrRetry
        : std::min(target->negotiatedRnrRetry, source.negotiatedRnrRetry);
    target->sendBytes += source.sendBytes;
    target->sendWorkRequests += source.sendWorkRequests;
    target->sendCompletions += source.sendCompletions;
    target->sendCompletionPollCalls += source.sendCompletionPollCalls;
    target->sendCompletionEmptyPollCalls += source.sendCompletionEmptyPollCalls;
    target->sendCompletionEventWaits += source.sendCompletionEventWaits;
    target->sendCompletionBatches += source.sendCompletionBatches;
    target->sendCompletionWaitCount += source.sendCompletionWaitCount;
    target->sendCompletionWaitNanoseconds += source.sendCompletionWaitNanoseconds;
    target->maxSendInFlight = std::max(target->maxSendInFlight, source.maxSendInFlight);
    target->receiveBytes += source.receiveBytes;
    target->receiveCompletions += source.receiveCompletions;
    target->receivePostCalls += source.receivePostCalls;
    target->receiveReposts += source.receiveReposts;
    target->receiveReadyQueueHighWatermark = std::max(
        target->receiveReadyQueueHighWatermark, source.receiveReadyQueueHighWatermark);
    target->receiveCompletionPollCalls += source.receiveCompletionPollCalls;
    target->receiveCompletionEmptyPollCalls += source.receiveCompletionEmptyPollCalls;
    target->receiveCompletionEventWaits += source.receiveCompletionEventWaits;
    target->receiveCompletionWaitCount += source.receiveCompletionWaitCount;
    target->receiveCompletionWaitNanoseconds += source.receiveCompletionWaitNanoseconds;
}

struct TreeRunStats {
    DownloadChoice choice;
    DownloadPlanStats planStats;
    unsigned frameBackpressureLanes = 0, boundedSendLanes = 0;
    std::uint32_t maxNotSentLowat = 0, maxSendBudget = 0;
    std::uint64_t splitDataFrames = 0, splitDataBytes = 0, tailEnabled = 0, tailChanges = 0, tailBytes = 0;
    bool memberWorkProfileEnabled = false;
    std::vector<MemberWorkProfile> memberWorkProfiles;
    bool senderWorkProfileEnabled = false;
    std::vector<SenderWorkProfile> senderWorkProfiles;
    core::tree::TreeHashPathMode summaryPathMode = core::tree::TreeHashPathMode::Original;
    core::tree::TreeManifestSerializer treeManifestSerializer = core::tree::TreeManifestSerializer::Original;
    bool treeManifestProfileEnabled = false, treeManifestProfileTruncated = false;
    checkpoint::ManifestSaveStats treeManifestSaveProfile;
    std::uint64_t treeManifestSnapshotCopyRecords = 0, treeManifestCallbackWaitIntervals = 0;
    double treeManifestSnapshotCopySeconds = 0, treeManifestSnapshotDestroySeconds = 0;
    double treeManifestCallbackWaitUnionSeconds = 0, treeManifestSnapshotHoldUnionSeconds = 0;
    double treeManifestCallbackWaitOnSnapshotUnionSeconds = 0;
    double treeManifestFinalReconcileSeconds = 0, treeManifestFinishBarrierSeconds = 0;
    std::atomic<std::uint64_t> completedThisRun{0};
    std::atomic<std::uint64_t> skippedFiles{0};
    std::atomic<std::uint64_t> transferredBytes{0};
    std::atomic<std::uint64_t> bufferedTmpfsBytes{0};
    std::atomic<std::uint64_t> workerReadvBytes{0};
    std::atomic<std::uint64_t> handoffReadvBytes{0}, handoffCopyBytes{0};
    std::atomic<std::uint64_t> poolReadvBytes{0};
    std::atomic<std::uint64_t> wireBytes{0};
    std::atomic<std::uint64_t> compressionAttempts{0};
    std::atomic<std::uint64_t> compressedFrames{0};
    std::atomic<std::uint64_t> rawFallbackFrames{0};
    std::atomic<std::uint64_t> compressionFailures{0};
    std::array<std::atomic<std::uint64_t>, core::protocol::kCompressionCodecCount> codecFrames{};
    std::array<std::atomic<std::uint64_t>, core::io::kCompressionReasonCount> adaptiveFileReasons{};
    std::atomic<std::uint64_t> compressionSwitches{0};
    bool compressionNegotiated = false;
    std::atomic<std::uint64_t> compressionWorkersObserved{0};
    std::atomic<std::uint64_t> compressionMaxInFlightJobsObserved{0};
    std::atomic<std::uint64_t> compressionMaxInFlightBytesObserved{0};
    std::atomic<std::uint64_t> decompressionFailures{0};
    std::atomic<std::uint64_t> compressedLogicalBytes{0};
    std::atomic<std::uint64_t> compressedWireBytes{0};
    std::atomic<std::uint64_t> controlConnectCount{0};
    std::atomic<std::uint64_t> controlReconnectCount{0};
    std::atomic<std::uint64_t> laneControlReconnectCount{0};
    std::atomic<std::uint64_t> recoveryBudgetUsed{0};
    std::atomic<std::uint64_t> dataTransferCount{0};
    std::atomic<std::uint64_t> laneLocalRecoveryCount{0};
    core::tree::TreeManifestWriteStats treeManifestWrites;
    double treeManifestCallbackLockWaitSeconds = 0;
    bool persistentData = false;
    bool perFileStarted = false;
    std::uint64_t persistentDataConnectCount = 0;
    std::vector<std::string> persistentLaneIds;
    std::vector<LaneEndpoint> laneEndpoints;
    std::string tcpSourcePlanSnapshotSha;
    std::vector<std::uint64_t> persistentLaneRangeCompletions;
    std::uint64_t resumeSkippedBytes = 0, recoveryPayloadBytes = 0;
    std::uint32_t reconnectAttempts = 0, connectionEpoch = 1;
    std::uint32_t pendingWindow = 1;
    std::uint32_t pendingHighWatermark = 0;
    std::uint32_t receiverRangeCheckpointBatchChunks = 0;
    std::uint64_t payloadPipelineBudgetBytes = 0;
    std::uint64_t payloadPipelineHighWatermarkBytes = 0;
    std::uint64_t payloadPipelineProducerWaits = 0;
    std::uint64_t payloadPipelineConsumerWaits = 0;
    double controlPrepareSeconds = 0;
    double completeWaitSeconds = 0;
    bool dynamicScheduling = false;
    double dataConnectSeconds = 0, queueWaitSeconds = 0;
    RdmaTransportStats rdmaTransport;
    std::optional<double> scanSeconds;
    std::size_t queueHighWatermark = 0;
    std::vector<PersistentFileTiming> fileTimings;
    std::vector<PersistentTreeChunkCrc> verifiedChunkCrcs;
    std::vector<PersistentTreeFileMetadata> verifiedFileMetadata;
    std::atomic<std::uint64_t> phaseASecondsNs{0};
    std::atomic<std::uint64_t> phaseBSecondsNs{0};
    std::atomic<std::uint64_t> phaseCSecondsNs{0};
    std::atomic<std::uint64_t> phaseCWaitSecondsNs{0};
    std::atomic<std::uint64_t> phaseACount{0};
    std::atomic<std::uint64_t> phaseBCount{0};
    std::atomic<std::uint64_t> phaseCCount{0};
    std::atomic<std::uint64_t> phaseCWaitCount{0};
    std::atomic<std::uint64_t> controlPrepareSecondsNs{0};
    std::atomic<std::uint64_t> controlPrepareCount{0};
    std::atomic<std::uint64_t> pipelineSlotCount{0};
    std::atomic<std::uint64_t> pipelinePendingHighWatermark{0};
};

class RecoveryBudget {
   public:
    RecoveryBudget(std::uint32_t limit, std::atomic<std::uint64_t>* observed)
        : remaining_(limit), observed_(observed) {}

    bool tryConsume() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (remaining_ == 0) return false;
        --remaining_;
        ++used_;
        if (observed_) observed_->fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    bool exhausted() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return remaining_ == 0;
    }

    std::uint32_t used() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return used_;
    }

   private:
    mutable std::mutex mutex_;
    std::uint32_t remaining_;
    std::uint32_t used_ = 0;
    std::atomic<std::uint64_t>* observed_;
};

common::Status reconnectBudgetExhausted(const common::Status& cause) {
    std::string message = "reconnect attempt budget exhausted";
    if (!cause.message().empty()) message += ": " + cause.message();
    return common::Status::runtimeError(message);
}

std::uint64_t phaseNanos(std::chrono::steady_clock::duration duration) {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count());
}


struct TreeSummary {
    std::uint64_t completedFiles = 0;
    std::uint64_t failedFiles = 0;
    std::uint64_t changedFiles = 0;
};

std::string jsonEscape(const std::string& value) {
    std::ostringstream output;
    for (const unsigned char ch : value) {
        switch (ch) {
            case '"':
                output << "\\\"";
                break;
            case '\\':
                output << "\\\\";
                break;
            case '\b':
                output << "\\b";
                break;
            case '\f':
                output << "\\f";
                break;
            case '\n':
                output << "\\n";
                break;
            case '\r':
                output << "\\r";
                break;
            case '\t':
                output << "\\t";
                break;
            default:
                if (ch < 0x20) {
                    output << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                           << static_cast<int>(ch) << std::dec;
                } else {
                    output << static_cast<char>(ch);
                }
                break;
        }
    }
    return output.str();
}

struct ChangedErrorDetails {
    std::string changedPath;
    std::string manifestSize;
    std::string manifestMtime;
    std::string currentSize;
    std::string currentMtime;
};

ChangedErrorDetails parseChangedError(const std::string& message) {
    ChangedErrorDetails details;
    const std::string marker = " manifest_size=";
    const std::size_t markerPos = message.find(marker);
    if (markerPos != std::string::npos) {
        const std::size_t colon = message.rfind(": ", markerPos);
        details.changedPath =
            message.substr(colon == std::string::npos ? 0 : colon + 2,
                           markerPos - (colon == std::string::npos ? 0 : colon + 2));
    }
    std::istringstream input(message);
    std::string token;
    while (input >> token) {
        const std::size_t equals = token.find('=');
        if (equals == std::string::npos) {
            continue;
        }
        const std::string key = token.substr(0, equals);
        const std::string value = token.substr(equals + 1);
        if (key == "manifest_size") {
            details.manifestSize = value;
        } else if (key == "manifest_mtime") {
            details.manifestMtime = value;
        } else if (key == "current_size") {
            details.currentSize = value;
        } else if (key == "current_mtime") {
            details.currentMtime = value;
        }
    }
    return details;
}

common::Result<core::tree::TreeHashPathMode> summaryPathModeFromEnvironment(bool automaticDownload = false) {
    const auto* setting = std::getenv("CPNETFLUX_SUMMARY_PATH");
    // Reuse the already validated relative names while sorting. File reads and CRCs stay unchanged.
    if (!setting && automaticDownload) return core::tree::TreeHashPathMode::Cached;
    return core::tree::parseTreeHashPathMode(setting ? setting : "original");
}

common::Result<core::tree::TreeManifestSerializer> treeManifestSerializerFromEnvironment() {
    const auto* setting = std::getenv("CPNETFLUX_TREE_MANIFEST_SERIALIZER");
    return core::tree::parseTreeManifestSerializer(setting ? setting : "original");
}

common::Result<bool> treeManifestProfileFromEnvironment() {
    const auto* setting = std::getenv("CPNETFLUX_TREE_MANIFEST_PROFILE");
    if (!setting || std::string_view(setting) == "0") return false;
    if (std::string_view(setting) == "1") return true;
    return common::Status::invalidArgument("CPNETFLUX_TREE_MANIFEST_PROFILE must be 0 or 1");
}

common::Result<bool> memberWorkProfileFromEnvironment() {
    const auto* setting = std::getenv("CPNETFLUX_MEMBER_WORK_PROFILE");
    if (!setting || std::string_view(setting) == "0") return false;
    if (std::string_view(setting) == "1") return true;
    return common::Status::invalidArgument("CPNETFLUX_MEMBER_WORK_PROFILE must be 0 or 1");
}

common::Result<std::string> computeTreeVerificationHashFromChunks(
    const std::string& root, const std::vector<PersistentTreeChunkCrc>& chunks,
    const std::vector<PersistentTreeFileMetadata>& metadata, std::uint64_t skippedFiles,
    checksum::ChecksumBackend requestedBackend, checksum::ChecksumBackend* actualBackend) {
    if (skippedFiles) return common::Status::invalidArgument("tree hash reuse has skipped files");
    std::unordered_map<std::string, PersistentTreeFileMetadata> snapshots;
    for (const auto& m : metadata) {
        auto [it, inserted] = snapshots.emplace(m.relativePath, m);
        if (!inserted && (it->second.size != m.size || it->second.device != m.device ||
            it->second.inode != m.inode || it->second.mtimeNanoseconds != m.mtimeNanoseconds ||
            it->second.ctimeNanoseconds != m.ctimeNanoseconds))
            return common::Status::invalidArgument("tree hash reuse has conflicting snapshots");
    }
    std::unordered_map<std::string, std::vector<core::tree::TreeHashChunkCrc>> byPath;
    std::unordered_map<std::string, std::uint64_t> sizes;
    for (const auto& c : chunks) {
        auto [it, inserted] = sizes.emplace(c.relativePath, c.totalSize);
        if (!inserted && it->second != c.totalSize)
            return common::Status::invalidArgument("tree hash reuse has conflicting sizes");
        byPath[c.relativePath].push_back({c.offset,c.length,c.crc32c});
    }
    std::error_code ec;
    const std::filesystem::path rootPath(root);
    if (!std::filesystem::exists(rootPath, ec) || ec ||
        !std::filesystem::is_directory(rootPath, ec) || ec)
        return common::Status::invalidArgument("tree hash root is not a directory");
    const auto ns = [](std::int64_t s, long n) { return s * 1'000'000'000LL + n; };
    std::vector<core::tree::TreeHashFileCrc> files;
    std::unordered_set<std::string> seen;
    for (std::filesystem::recursive_directory_iterator it(rootPath,
             std::filesystem::directory_options::none, ec);
         it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) return common::Status::systemError("tree hash reuse scan failed: "+ec.message(),ec.value());
        const auto& entry=*it;
        if (entry.is_symlink(ec)) return common::Status::invalidArgument("tree hash reuse rejects symlink");
        if (ec) return common::Status::systemError("tree hash reuse entry failed: "+ec.message(),ec.value());
        if (!entry.is_regular_file(ec)) {
            if (ec) return common::Status::systemError("tree hash reuse entry failed: "+ec.message(),ec.value());
            if (!entry.is_directory(ec)) return common::Status::invalidArgument("tree hash reuse rejects non-regular file");
            continue;
        }
        auto relative=std::filesystem::relative(entry.path(),rootPath,ec);
        if (ec) return common::Status::systemError("tree hash relative path failed: "+ec.message(),ec.value());
        const auto name=relative.generic_string();
        if (name.find(".cpnetflux.")!=std::string::npos || name.find(".part.")!=std::string::npos) continue;
        auto found=snapshots.find(name);
        if (found==snapshots.end()) return common::Status::invalidArgument("tree hash reuse has no file snapshot");
        struct stat st{};
        if (::lstat(entry.path().c_str(),&st)!=0 || !S_ISREG(st.st_mode) || st.st_size<0)
            return common::Status::invalidArgument("tree hash reuse file type changed");
        const auto& m=found->second;
        if (static_cast<std::uint64_t>(st.st_size)!=m.size ||
            static_cast<std::uint64_t>(st.st_dev)!=m.device || static_cast<std::uint64_t>(st.st_ino)!=m.inode ||
            ns(st.st_mtim.tv_sec,st.st_mtim.tv_nsec)!=m.mtimeNanoseconds ||
            ns(st.st_ctim.tv_sec,st.st_ctim.tv_nsec)!=m.ctimeNanoseconds)
            return common::Status::invalidArgument("tree hash reuse file changed after transfer");
        core::tree::TreeHashFileCrc file{name,m.size,{}};
        auto part=byPath.find(name);
        if (part!=byPath.end()) {
            auto size=sizes.find(name);
            if (size==sizes.end() || size->second!=m.size)
                return common::Status::invalidArgument("tree hash reuse chunk size mismatch");
            file.chunks=std::move(part->second); byPath.erase(part); sizes.erase(size);
        }
        files.push_back(std::move(file)); seen.insert(name);
    }
    if (ec) return common::Status::systemError("tree hash reuse scan failed: "+ec.message(),ec.value());
    if (seen.size()!=snapshots.size() || !byPath.empty() || !sizes.empty())
        return common::Status::invalidArgument("tree hash reuse file set is incomplete");
    return core::tree::treeHashFromVerifiedChunks(std::move(files),requestedBackend,actualBackend);
}

// Codecs to offer in the V3 request. Zlib alone is sent without negotiation, as before.
std::uint32_t compressionRequestMask(const config::TreeTransferOptions& options, bool upload) {
    const auto& compression = options.hotPathCompression;
    if (!upload || options.compressionMode != config::CompressionMode::Auto || compression.forceRaw)
        return 0;
    const auto zlib = core::protocol::compressionCodecBit(core::protocol::CompressionCodec::Zlib);
    const auto wanted = (compression.codecMask ? compression.codecMask
                                               : core::protocol::compressionCodecBit(compression.codec)) &
        core::protocol::supportedCompressionCodecMask();
    return wanted == zlib ? 0 : wanted;
}

core::protocol::CompressionCodec preferredCompressionCodec(std::uint32_t mask) {
    using core::protocol::CompressionCodec;
    for (const auto codec : {CompressionCodec::Zstd, CompressionCodec::Lz4, CompressionCodec::Zlib})
        if (mask & core::protocol::compressionCodecBit(codec)) return codec;
    return CompressionCodec::Zlib;
}

TreeSummary summarizeManifest(const core::tree::TreeManifest& manifest) {
    TreeSummary summary;
    for (const auto& file : manifest.files) {
        switch (file.status) {
            case core::tree::TreeFileStatus::Completed:
                ++summary.completedFiles;
                break;
            case core::tree::TreeFileStatus::Failed:
                ++summary.failedFiles;
                break;
            case core::tree::TreeFileStatus::Changed:
                ++summary.changedFiles;
                break;
            case core::tree::TreeFileStatus::Pending:
            case core::tree::TreeFileStatus::Transferring:
                break;
        }
    }
    return summary;
}

void printTreeSummary(const char* label, const char* result,
                      const core::tree::TreeManifest& manifest, const TreeRunStats& stats,
                      const config::TreeTransferOptions& options,
                      std::chrono::steady_clock::time_point startedAt) {
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt)
                             .count();
    const std::uint64_t logicalBytes = totalBytes(manifest);
    const double throughputGbps =
        elapsed > 0.0 ? static_cast<double>(logicalBytes) * 8.0 / elapsed / 1'000'000'000.0 : 0.0;
    const TreeSummary summary = summarizeManifest(manifest);
    std::cout << label << " result=" << result << " file_count=" << manifest.files.size()
              << " directory_count=" << manifest.directories.size()
              << " completed_directories=" << std::count_if(manifest.directories.begin(),manifest.directories.end(),[](const auto& d) { return d.status == core::tree::TreeFileStatus::Completed; })
              << " completed_files=" << summary.completedFiles
              << " skipped_files=" << stats.skippedFiles.load()
              << " failed_files=" << summary.failedFiles
              << " changed_files=" << summary.changedFiles
              << " active_file_parallelism=" << options.fileParallelism
              << " control_reuse_mode=" << config::controlReuseModeName(options.controlReuseMode)
              << " control_connect_count=" << stats.controlConnectCount.load()
              << " control_reconnect_count=" << stats.controlReconnectCount.load()
              << " data_transfer_count=" << stats.dataTransferCount.load()
              << " total_bytes=" << logicalBytes
              << " transferred_bytes=" << stats.transferredBytes.load()
              << " elapsed_seconds=" << elapsed << " throughput_gbps=" << throughputGbps
              << '\n';
}

void emitTreeEvent(const config::TreeTransferOptions& options, const char* event,
                   const char* direction, const std::string& path,
                   const common::Status& status, std::uint64_t bytes = 0) {
    (void)core::metrics::writeEventLog(
        options.eventLogPath,
        core::metrics::EventRecord{std::string("cpnetflux-tree-") + direction + "-client",
                                   event,
                                   "",
                                   direction,
                                   path,
                                   status.isOk() ? "pass" : "fail",
                                   core::metrics::classifyStatus(status),
                                   status.isOk() ? "" : status.message(),
                                   0.0,
                                   bytes});
}

common::Status writeTreeJsonSummary(const char* direction, const char* result,
                                    const config::TreeTransferOptions& options,
                                    const core::tree::TreeManifest& manifest,
                                    const TreeRunStats& stats,
                                    std::chrono::steady_clock::time_point startedAt,
                                    const common::Status& status) {
    if (options.jsonSummaryPath.empty()) {
        return common::Status::ok();
    }
    const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt)
                             .count();
    const std::uint64_t logicalBytes = totalBytes(manifest);
    // Effective throughput is valid only after the complete control transaction succeeds.
    const double throughputGbps =
        status.isOk() && elapsed > 0.0
            ? static_cast<double>(stats.transferredBytes.load()) * 8.0 / elapsed / 1'000'000'000.0
            : 0.0;
    const TreeSummary summary = summarizeManifest(manifest);
    const auto compressionAttempts = stats.compressionAttempts.load();
    const auto compressedFrames = stats.compressedFrames.load();
    const auto rawFallbackFrames = stats.rawFallbackFrames.load();
    std::string compressionDecision = "disabled";
    if (options.compressionMode == config::CompressionMode::Auto) {
        if (compressionAttempts == 0) compressionDecision = "not_observed";
        else if (compressedFrames != 0 && rawFallbackFrames != 0) compressionDecision = "mixed";
        else if (compressedFrames != 0) compressionDecision = "compressed";
        else compressionDecision = "raw_fallback";
    }
    std::string treeHash;
    std::string summaryTreeHashSource = "filesystem_read";
    checksum::ChecksumBackend summaryTreeHashBackend = checksum::ChecksumBackend::Auto;
    const std::string hashRoot = std::string(direction) == "upload" ? options.sourceDir : options.destDir;
    const auto summaryTreeHashStartedAt = std::chrono::steady_clock::now();
    common::Result<std::string> hash = common::Status::runtimeError("tree hash not computed");
    // Metadata/indexing overhead is not worthwhile for small trees. The paired
    // matrix showed the raw read path wins below 128 MiB, while 128 MiB dense
    // and 4 GiB trees benefit from reusing transfer CRCs.
    constexpr std::uint64_t kMinimumSummaryCrcReuseBytes = 128ULL * 1024ULL * 1024ULL;
    if (status.isOk() && totalBytes(manifest) >= kMinimumSummaryCrcReuseBytes) {
        hash = computeTreeVerificationHashFromChunks(hashRoot, stats.verifiedChunkCrcs,
            stats.verifiedFileMetadata, stats.skippedFiles.load(), options.checksumBackend,
            &summaryTreeHashBackend);
        if (hash.isOk()) summaryTreeHashSource = "verified_chunks";
    }
    if (!hash.isOk()) {
        hash = core::tree::treeHashFromFiles(hashRoot, stats.summaryPathMode,
                                           options.checksumBackend, &summaryTreeHashBackend);
        summaryTreeHashSource = "filesystem_read";
    }
    const double summaryTreeHashSeconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - summaryTreeHashStartedAt)
            .count();
    if (hash.isOk()) {
        treeHash = hash.value();
    }

    const std::filesystem::path outputPath(options.jsonSummaryPath);
    std::error_code error;
    if (!outputPath.parent_path().empty()) {
        std::filesystem::create_directories(outputPath.parent_path(), error);
        if (error) {
            return common::Status::systemError("create JSON summary directory failed: " +
                                                   error.message(),
                                               error.value());
        }
    }
    std::ofstream output(outputPath, std::ios::trunc);
    if (!output) {
        return common::Status::runtimeError("failed to open JSON summary: " + outputPath.string());
    }
    output << "{\n";
    output << "  \"direction\": \"" << jsonEscape(direction) << "\",\n";
    output << "  \"source\": \"" << jsonEscape(options.sourceDir) << "\",\n";
    output << "  \"dest\": \"" << jsonEscape(options.destDir) << "\",\n";
    output << "  \"file_count\": " << manifest.files.size() << ",\n";
    output << "  \"directory_count\": " << manifest.directories.size() << ",\n";
    output << "  \"completed_directories\": " << std::count_if(manifest.directories.begin(),manifest.directories.end(),[](const auto& d) { return d.status == core::tree::TreeFileStatus::Completed; }) << ",\n";
    output << "  \"failed_directories\": " << std::count_if(manifest.directories.begin(),manifest.directories.end(),[](const auto& d) { return d.status == core::tree::TreeFileStatus::Failed; }) << ",\n";
    output << "  \"tree_manifest_state_events\": " << stats.treeManifestWrites.generation << ",\n";
    output << "  \"tree_manifest_event_threshold\": " << options.treeManifestEventThreshold << ",\n";
    output << "  \"tree_manifest_max_delay_ms\": " << options.treeManifestMaxDelayMs << ",\n";
    output << "  \"tree_manifest_generation\": " << stats.treeManifestWrites.generation << ",\n";
    output << "  \"tree_manifest_persisted_generation\": " << stats.treeManifestWrites.persistedGeneration << ",\n";
    output << "  \"tree_manifest_snapshots\": " << stats.treeManifestWrites.snapshots << ",\n";
    output << "  \"tree_manifest_serialized_bytes\": " << stats.treeManifestWrites.serializedBytes << ",\n";
    output << "  \"tree_manifest_write_seconds\": " << stats.treeManifestWrites.writeSeconds << ",\n";
    output << "  \"tree_manifest_state_lock_wait_seconds\": "
           << stats.treeManifestCallbackLockWaitSeconds + stats.treeManifestWrites.stateLockWaitSeconds << ",\n";
    output << "  \"tree_manifest_metrics_scope\": \"persistent_callbacks_and_final_sum_attempts_excludes_preflight\",\n";
    output << "  \"tree_manifest_serializer_requested\": \""
           << core::tree::treeManifestSerializerName(stats.treeManifestSerializer) << "\",\n";
    output << "  \"tree_manifest_serializer_effective\": \""
           << core::tree::treeManifestSerializerName(stats.treeManifestSerializer) << "\",\n";
    output << "  \"tree_manifest_serializer_scope\": \"all_client_tree_manifest_save_attempts\",\n";
    output << "  \"tree_manifest_profile\": {\"enabled\": "
           << (stats.treeManifestProfileEnabled ? "true" : "false");
    if (stats.treeManifestProfileEnabled) {
        const auto& p = stats.treeManifestSaveProfile;
        output << ", \"scope\": \"persistent_writer_attempts_excludes_initial_and_preflight\""
               << ", \"truncated\": " << (stats.treeManifestProfileTruncated ? "true" : "false")
               << ", \"snapshot_copy_records\": " << stats.treeManifestSnapshotCopyRecords
               << ", \"snapshot_copy_seconds\": " << stats.treeManifestSnapshotCopySeconds
               << ", \"snapshot_destroy_seconds\": " << stats.treeManifestSnapshotDestroySeconds
               << ", \"callback_wait_intervals\": " << stats.treeManifestCallbackWaitIntervals
               << ", \"callback_wait_union_seconds\": " << stats.treeManifestCallbackWaitUnionSeconds
               << ", \"snapshot_hold_union_seconds\": " << stats.treeManifestSnapshotHoldUnionSeconds
               << ", \"callback_wait_on_snapshot_union_seconds\": " << stats.treeManifestCallbackWaitOnSnapshotUnionSeconds
               << ", \"final_reconcile_seconds\": " << stats.treeManifestFinalReconcileSeconds
               << ", \"finish_barrier_seconds\": " << stats.treeManifestFinishBarrierSeconds
               << ", \"save\": {\"attempts\": " << p.attempts
               << ", \"failures\": " << p.failures
               << ", \"publish_successes\": " << p.publishSuccesses
               << ", \"serialized_bytes\": " << p.serializedBytes
               << ", \"record_copy_items\": " << p.recordCopyItems
               << ", \"record_sort_calls\": " << p.recordSortCalls
               << ", \"save_seconds\": " << p.saveSeconds
               << ", \"serialize_seconds\": " << p.serializeSeconds
               << ", \"record_copy_sort_seconds\": " << p.recordPreparationSeconds
               << ", \"record_format_seconds\": " << p.recordFormatSeconds
               << ", \"body_crc_seconds\": " << p.bodyCrcSeconds
               << ", \"temp_write_seconds\": " << p.tempWriteSeconds
               << ", \"rename_seconds\": " << p.renameSeconds << "}";
    }
    output << "},\n";

    output << "  \"member_work_profile\": ";
    appendMemberWorkProfile(output, stats.memberWorkProfileEnabled, std::string_view(direction) == "download",
                            stats.memberWorkProfiles);
    output << ",\n";
    output << "  \"completed_files\": " << summary.completedFiles << ",\n";
    output << "  \"sender_work_profile\": ";
    appendSenderWorkProfile(output, stats.senderWorkProfileEnabled, std::string_view(direction) == "upload",
                            stats.senderWorkProfiles);
    output << ",\n";
    output << "  \"skipped_files\": " << stats.skippedFiles.load() << ",\n";
    output << "  \"failed_files\": " << summary.failedFiles << ",\n";
    output << "  \"changed_files\": " << summary.changedFiles << ",\n";
    output << "  \"bytes_total\": " << logicalBytes << ",\n";
    output << "  \"bytes_transferred\": " << stats.transferredBytes.load() << ",\n";
    output << "  \"resume_skipped_bytes\": " << stats.resumeSkippedBytes << ",\n";
    output << "  \"recovery_payload_bytes\": " << stats.recoveryPayloadBytes << ",\n";
    output << "  \"reconnect_attempts\": " << stats.reconnectAttempts << ",\n";
    output << "  \"reconnect_attempt_budget\": " << options.reconnectAttempts << ",\n";
    output << "  \"recovery_attempts_used\": " << stats.recoveryBudgetUsed.load() << ",\n";
    output << "  \"connection_epoch\": " << stats.connectionEpoch << ",\n";
    output << "  \"compression_policy\": \""
           << (options.compressionMode == config::CompressionMode::Auto ? "auto" : "off") << "\",\n";
    output << "  \"compression_decision\": \"" << compressionDecision << "\",\n";
    output << "  \"compression_attempts\": " << compressionAttempts << ",\n";
    output << "  \"compressed_frames\": " << compressedFrames << ",\n";
    output << "  \"raw_fallback_frames\": " << rawFallbackFrames << ",\n";
    output << "  \"compression_failures\": " << stats.compressionFailures.load() << ",\n";
    output << "  \"compressed_logical_bytes\": " << stats.compressedLogicalBytes.load() << ",\n";
    output << "  \"compressed_wire_bytes\": " << stats.compressedWireBytes.load() << ",\n";
    output << "  \"compression_negotiated\": " << (stats.compressionNegotiated ? "true" : "false") << ",\n";
    output << "  \"compression_codec_frames\": {";
    for (std::size_t codec = 0; codec < core::protocol::kCompressionCodecCount; ++codec) {
        output << (codec ? ", " : "") << "\""
               << core::protocol::compressionCodecName(static_cast<core::protocol::CompressionCodec>(codec))
               << "\": " << stats.codecFrames[codec].load();
    }
    output << "},\n";
    output << "  \"compression_adaptive_file_reasons\": {";
    for (std::size_t reason = 0; reason < core::io::kCompressionReasonCount; ++reason) {
        output << (reason ? ", " : "") << "\""
               << core::io::compressionReasonName(static_cast<core::io::CompressionReason>(reason))
               << "\": " << stats.adaptiveFileReasons[reason].load();
    }
    output << "},\n";
    output << "  \"compression_switches\": " << stats.compressionSwitches.load() << ",\n";
    output << "  \"compression_workers_observed\": " << stats.compressionWorkersObserved.load() << ",\n";
    output << "  \"compression_max_in_flight_jobs_observed\": "
           << stats.compressionMaxInFlightJobsObserved.load() << ",\n";
    output << "  \"compression_max_in_flight_bytes_observed\": "
           << stats.compressionMaxInFlightBytesObserved.load() << ",\n";
    output << "  \"wire_bytes\": " << stats.wireBytes.load() << ",\n";
    output << "  \"file_parallelism\": " << options.fileParallelism << ",\n";
    output << "  \"connections\": " << options.connections << ",\n";
    output << "  \"scheduler_mode\": \"" << config::treeSchedulerModeName(options.schedulerMode)
           << "\",\n";
    output << "  \"scheduler_policy\": \""
           << core::scheduler::schedulerPolicyName(options.schedulerPolicy) << "\",\n";
    if (options.schedulerMode == config::TreeSchedulerMode::Global) {
        auto metricsPaths = schedulerMetricsPaths(options, std::string(direction) == "upload"
                                                              ? core::tree::treeManifestPathForUpload(options.sourceDir)
                                                              : core::tree::treeManifestPathForDownload(options.destDir),
                                                  direction);
        if (metricsPaths.isOk()) {
            output << "  \"scheduler_metrics_dir\": \""
                   << jsonEscape(std::filesystem::path(metricsPaths.value().summaryCsv)
                                     .parent_path()
                                     .string())
                   << "\",\n";
            output << "  \"scheduler_summary_csv\": \""
                   << jsonEscape(metricsPaths.value().summaryCsv) << "\",\n";
            output << "  \"scheduler_events_jsonl\": \""
                   << jsonEscape(metricsPaths.value().eventsJsonl) << "\",\n";
            output << "  \"scheduler_samples_csv\": \""
                   << jsonEscape(metricsPaths.value().samplesCsv) << "\",\n";
        }
    }
    output << "  \"control_reuse_mode\": \""
           << config::controlReuseModeName(options.controlReuseMode) << "\",\n";
    output << "  \"control_connect_count\": " << stats.controlConnectCount.load() << ",\n";
    output << "  \"control_reconnect_count\": " << stats.controlReconnectCount.load() << ",\n";
    output << "  \"lane_control_reconnect_count\": " << stats.laneControlReconnectCount.load() << ",\n";
    output << "  \"lane_local_recovery_scope\": \"per_lane_data_and_control_session\",\n";
    output << "  \"lane_local_recovery_count\": " << stats.laneLocalRecoveryCount.load() << ",\n";
    output << "  \"data_transfer_count\": " << stats.dataTransferCount.load() << ",\n";
    output << "  \"actual_transport\": \"v3\",\n";
    output << "  \"automatic_tcp_download\": " << (options.automaticTcpDownload ? "true" : "false") << ",\n";
    if (std::string_view(direction) == "download") {
        const auto& plan = stats.planStats;
        const auto& fb = plan.feedback;
        const bool fast = stats.choice.plan != TcpDownloadPlan::Compatible;
        const bool trial = plan.packed || plan.attempts || plan.frames || plan.frameFailures ||
                           options.tmpfsMode != config::TmpfsReceiveMode::Off || options.experimentalMappedDownload;
        const std::string_view selected = fast ? planName(stats.choice.plan) : trial ? "explicit" : "compatible";
        const auto* reason = fast ? stats.choice.reason : options.resume ? "resume" : trial ? "explicit-override" :
            options.tcpDownloadPolicy == config::TcpDownloadPolicy::Compatible ? "user-compatible" : !options.automaticTcpDownload ? "manual-profile" :
            stats.handoffReadvBytes.load() ? "automatic-handoff" :
            plan.direct ? "automatic-direct" : "standard-v3";
        const auto* policy = options.tcpDownloadPolicy == config::TcpDownloadPolicy::Performance ? "performance" :
            options.tcpDownloadPolicy == config::TcpDownloadPolicy::Compatible ? "compatible" : "auto";
        const auto actual = stats.transferredBytes.load();
        const auto lanes = std::max(options.fileParallelism, options.linkSetLinks);
        const char* directReason = plan.direct ? "" : !plan.leases ? "no-range-lease" :
            options.dataTlsMode != DataTlsMode::Off ? "data-tls" :
            "target-io-or-space";
        const char* handoffReason = stats.handoffReadvBytes.load() ? "" : !plan.direct ? directReason :
            !options.autoTmpfsHandoff ? "disabled-or-resume" : stats.choice.plan == TcpDownloadPlan::Inline ?
            "single-node" : "file-count-work-or-topology";
        const char* pageReason = plan.fallback ? plan.fallback : plan.attempts ? "" :
            !plan.direct ? directReason : stats.choice.reason;
        const char* sendReason = !fast ? stats.choice.reason : !stats.frameBackpressureLanes ?
            "socket-policy" : stats.choice.plan == TcpDownloadPlan::Scheduled ? "schedule-only" :
            stats.boundedSendLanes != lanes ? "rtt-or-socket-budget" : "";
        output << "  \"tcp_download_plan\": {\"selected\":\"" << selected
               << "\",\"policy\":\"" << policy
               << "\",\"negotiated\":\"" << planName(stats.choice.plan)
               << "\",\"direct_skip\":\"" << directReason << "\",\"page_skip\":\"" << pageReason
               << "\",\"handoff_skip\":\"" << handoffReason
               << "\",\"cache_skip\":\"" << (plan.cached ? "" : !plan.leases ? "no-range-lease" :
                   !options.automaticTcpDownload ? "manual-profile" : "chunk-count-or-checksum")
               << "\",\"budget_skip\":\"" << sendReason
               << "\",\"eligibility\":\"" << stats.choice.reason
               << "\",\"reason\":\"" << reason
               << "\",\"fallback\":\"" << (plan.fallback ? plan.fallback : "")
               << "\",\"ranges\":" << plan.leases << ",\"packed_ranges\":" << plan.packed
               << ",\"attempts\":" << plan.attempts << ",\"collapsed_bytes\":" << plan.collapsed
               << ",\"failures\":" << plan.failures << ",\"collapse_errno\":" << plan.error
               << ",\"frame_bytes\":" << plan.frames << ",\"frame_failures\":" << plan.frameFailures
               << ",\"direct_bytes\":" << plan.direct
               << ",\"handoff_bytes\":" << stats.handoffReadvBytes.load()
               << ",\"cached_ranges\":" << plan.cached
               << ",\"split_data_bytes\":" << stats.splitDataBytes
               << ",\"tail_enabled\":" << (stats.tailEnabled ? "true" : "false")
               << ",\"tail_reassignments\":" << stats.tailChanges
               << ",\"tail_bytes\":" << stats.tailBytes
               << ",\"scheduled_bytes\":" << plan.scheduled
               << ",\"ordinary_direct_bytes\":" << (plan.direct - std::min(plan.direct, plan.collapsed))
               << ",\"noncollapsed_bytes\":" << actual - std::min(actual, plan.collapsed)
               << ",\"pressure_samples\":" << fb.samples << ",\"observed_oob\":" << fb.oob
               << ",\"observed_phy\":" << fb.physical << ",\"decreases\":" << fb.down
               << ",\"recoveries\":" << fb.up << ",\"min_permits\":" << fb.minimum
               << ",\"last_permits\":" << fb.limit << ",\"ahead_suppressed\":" << fb.suppressed
               << ",\"frame_backpressure_lanes\":" << stats.frameBackpressureLanes
               << ",\"bounded_send_lanes\":" << stats.boundedSendLanes
               << ",\"max_send_budget\":" << stats.maxSendBudget
               << ",\"max_notsent_lowat\":" << stats.maxNotSentLowat
               << ",\"split_data_frames\":" << stats.splitDataFrames
               << ",\"ahead_deferred\":" << fb.late
               << ",\"ahead_batches\":" << plan.ahead;
        if (options.phaseTiming && fb.recorded) {
            output << ",\"preparation_windows\":[";
            for (unsigned i = 0; i < fb.recorded; ++i) {
                const auto& w = fb.windows[i];
                if (i) output << ',';
                output << "{\"ms\":" << w.elapsedMs << ",\"permits\":" << w.permits
                       << ",\"frames\":" << w.frames << ",\"jobs\":" << w.jobs
                       << ",\"mean_us\":" << w.meanUs << ",\"lane_queued\":" << w.queued
                       << ",\"oob\":" << w.oob << ",\"phy\":" << w.physical << '}';
            }
            output << ']';
        }
        output << "},\n";
    }
    output << "  \"tmpfs_write_requested\": \"" << config::tmpfsReceiveName(options.tmpfsMode) << "\",\n";
    output << "  \"automatic_tmpfs_handoff_enabled\": " << (options.autoTmpfsHandoff ? "true" : "false") << ",\n";
    output << "  \"receive_handoff_interval_bytes\": "
           << ((stats.handoffReadvBytes.load() || stats.handoffCopyBytes.load()) ? options.receiveHandoffIntervalBytes : 0) << ",\n";
    output << "  \"receive_handoff_reprobe_interval_bytes\": "
           << ((stats.handoffReadvBytes.load() || stats.handoffCopyBytes.load()) ? options.receiveHandoffReprobeIntervalBytes : 0) << ",\n";
    output << "  \"buffered_tmpfs_bytes\": " << stats.bufferedTmpfsBytes.load() << ",\n";
    output << "  \"worker_readv_bytes\": " << stats.workerReadvBytes.load() << ",\n";
    output << "  \"handoff_readv_bytes\": " << stats.handoffReadvBytes.load() << ",\n";
    output << "  \"handoff_copy_bytes\": " << stats.handoffCopyBytes.load() << ",\n";
    output << "  \"pool_readv_bytes\": " << stats.poolReadvBytes.load() << ",\n";
    output << "  \"data_frame_logical_bytes\": " << options.dataFrameBytes << ",\n";
    output << "  \"control_tls_verified\": "
           << ((status.isOk() && options.tls.mode == TlsMode::Required) ? "true" : "false") << ",\n";
    output << "  \"data_tls_verified\": "
           << ((status.isOk() && options.dataTlsMode == DataTlsMode::Required) ? "true" : "false") << ",\n";
    output << "  \"data_transport\": \""
           << dataTransportName(options.dataTransport) << "\",\n";
    if (options.dataTransport == DataTransport::Rdma) {
        output << "  \"rdma_transport_stats\": {\"schema\":\"cpnetflux_rdma_transport_stats_v2\","
               << "\"scope\":\"client-side RDMA sockets for this run; includes V3 headers and metadata; wait timers overlap transfer wall time\","
               << "\"configured_send_queue_depth\":" << kRdmaDataQueueDepth << ","
               << "\"configured_receive_queue_depth\":" << kRdmaDataReceiveQueueDepth << ","
               << "\"negotiated_send_queue_depth\":" << stats.rdmaTransport.negotiatedSendQueueDepth << ","
               << "\"negotiated_receive_queue_depth\":" << stats.rdmaTransport.negotiatedReceiveQueueDepth << ","
               << "\"negotiated_path_mtu_bytes\":" << stats.rdmaTransport.negotiatedPathMtuBytes << ","
               << "\"negotiated_min_rnr_timer\":" << stats.rdmaTransport.negotiatedMinRnrTimer << ","
               << "\"negotiated_rnr_retry\":" << stats.rdmaTransport.negotiatedRnrRetry << ","
               << "\"send_slot_bytes\":" << kRdmaDataMessageBufferBytes << ","
               << "\"send_buffer_pool_bytes\":"
               << static_cast<std::uint64_t>(kRdmaDataQueueDepth) * kRdmaDataMessageBufferBytes << ","
               << "\"receive_buffer_pool_bytes\":"
               << static_cast<std::uint64_t>(kRdmaDataReceiveQueueDepth) * kRdmaDataMessageBufferBytes << ","
               << "\"send_bytes\":" << stats.rdmaTransport.sendBytes << ","
               << "\"send_work_requests\":" << stats.rdmaTransport.sendWorkRequests << ","
               << "\"send_completions\":" << stats.rdmaTransport.sendCompletions << ","
               << "\"send_completion_poll_calls\":" << stats.rdmaTransport.sendCompletionPollCalls << ","
               << "\"send_completion_empty_poll_calls\":" << stats.rdmaTransport.sendCompletionEmptyPollCalls << ","
               << "\"send_completion_event_waits\":" << stats.rdmaTransport.sendCompletionEventWaits << ","
               << "\"send_completion_batches\":" << stats.rdmaTransport.sendCompletionBatches << ","
               << "\"send_completion_wait_count\":" << stats.rdmaTransport.sendCompletionWaitCount << ","
               << "\"send_completion_wait_seconds\":"
               << static_cast<double>(stats.rdmaTransport.sendCompletionWaitNanoseconds) / 1e9 << ","
               << "\"max_send_inflight\":" << stats.rdmaTransport.maxSendInFlight << ","
               << "\"receive_bytes\":" << stats.rdmaTransport.receiveBytes << ","
               << "\"receive_completions\":" << stats.rdmaTransport.receiveCompletions << ","
               << "\"receive_post_calls\":" << stats.rdmaTransport.receivePostCalls << ","
               << "\"receive_reposts\":" << stats.rdmaTransport.receiveReposts << ","
               << "\"receive_ready_queue_high_watermark\":" << stats.rdmaTransport.receiveReadyQueueHighWatermark << ","
               << "\"receive_completion_poll_calls\":" << stats.rdmaTransport.receiveCompletionPollCalls << ","
               << "\"receive_completion_empty_poll_calls\":" << stats.rdmaTransport.receiveCompletionEmptyPollCalls << ","
               << "\"receive_completion_event_waits\":" << stats.rdmaTransport.receiveCompletionEventWaits << ","
               << "\"receive_completion_wait_count\":" << stats.rdmaTransport.receiveCompletionWaitCount << ","
               << "\"receive_completion_wait_seconds\":"
               << static_cast<double>(stats.rdmaTransport.receiveCompletionWaitNanoseconds) / 1e9 << "},\n";
    } else {
        output << "  \"rdma_transport_stats\": null,\n";
    }
    output << "  \"requested_mode\": \"persistent_tree\",\n";
    output << "  \"actual_mode\": \"" << (stats.persistentData ? "persistent_tree" : "unknown") << "\",\n";
    output << "  \"requested_file_scheduling\": \"" << (options.dynamicFileScheduling ? "dynamic" : "static") << "\",\n";
    output << "  \"actual_file_scheduling\": \"" << (stats.persistentData ? (stats.dynamicScheduling ? "dynamic" : "static") : "unknown") << "\",\n";
    output << "  \"fallback_reason\": \"" << jsonEscape(options.modeFallbackReason) << "\",\n";
    output << "  \"data_session_reuse_mode\": \"tree\",\n";
    output << "  \"data_connect_count\": " << stats.persistentDataConnectCount << ",\n";
    output << "  \"data_connect_count_source\": \"observed\",\n";
    output << "  \"link_set_requested_links\": " << options.linkSetLinks << ",\n";
    output << "  \"local_bind_addresses\": [";
    for (std::size_t index = 0; index < options.localBindAddresses.size(); ++index) {
        if (index != 0) output << ", ";
        output << "\"" << jsonEscape(options.localBindAddresses[index]) << "\"";
    }
    output << "],\n";
    output << "  \"peer_addresses\": [";
    for (std::size_t index = 0; index < options.peerAddresses.size(); ++index) {
        if (index) output << ", ";
        output << "\"" << jsonEscape(options.peerAddresses[index]) << "\"";
    }
    output << "],\n";
    output << "  \"tcp_source_plan_snapshot_sha256\": \"" << jsonEscape(stats.tcpSourcePlanSnapshotSha) << "\",\n";
    output << "  \"lane_endpoints\": [";
    for (std::size_t index = 0; index < stats.laneEndpoints.size(); ++index) {
        const auto& endpoint = stats.laneEndpoints[index];
        if (index) output << ", ";
        output << "{\"channel_index\":" << endpoint.channelIndex
               << ",\"lane_index\":" << endpoint.laneIndex
               << ",\"control_peer_address\":\"" << jsonEscape(endpoint.controlPeer)
               << "\",\"data_peer_address\":\"" << jsonEscape(endpoint.dataPeer)
               << "\",\"control_local_address\":\"" << jsonEscape(endpoint.controlLocal)
               << "\",\"data_local_address\":\"" << jsonEscape(endpoint.dataLocal)
               << "\",\"data_connections\":" << endpoint.dataConnections
               << ",\"control_local_port\":" << (endpoint.controlLocalPort ? std::to_string(endpoint.controlLocalPort) : "null")
               << ",\"control_peer_port\":" << (endpoint.controlPeerPort ? std::to_string(endpoint.controlPeerPort) : "null")
               << ",\"data_local_port\":" << (endpoint.dataLocalPort ? std::to_string(endpoint.dataLocalPort) : "null")
               << ",\"data_peer_port\":" << (endpoint.dataPeerPort ? std::to_string(endpoint.dataPeerPort) : "null")
               << ",\"data_endpoint_scope\":\"last_connected_socket\""
               << ",\"receive_candidates\":" << endpoint.receiveCandidates
               << ",\"receive_start_node\":" << endpoint.receiveStartNode
               << ",\"planned_rx_queue\":" << (endpoint.plannedRxQueue ? std::to_string(*endpoint.plannedRxQueue) : "null")
               << ",\"source_port_bind_attempts\":" << endpoint.sourcePortBindAttempts
               << ",\"tcp_last_incoming_cpu\":" << (endpoint.tcpLastIncomingCpu ? std::to_string(*endpoint.tcpLastIncomingCpu) : "null")
               << ",\"tcp_last_incoming_napi_id\":" << (endpoint.tcpLastIncomingNapiId ? std::to_string(*endpoint.tcpLastIncomingNapiId) : "null")
               << ",\"tcp_receive_buffer_bytes\":" << endpoint.tcpReceiveBufferBytes
               << ",\"tcp_exact_read\":{\"enabled\":" << (endpoint.tcpExactRead.enabled ? "true" : "false")
               << ",\"large_read_calls\":" << endpoint.tcpExactRead.largeReadCalls
               << ",\"recv_calls\":" << endpoint.tcpExactRead.recvCalls
               << ",\"short_returns\":" << endpoint.tcpExactRead.shortReturns
               << ",\"bytes\":" << endpoint.tcpExactRead.bytes
               << ",\"interruptions\":" << endpoint.tcpExactRead.interruptions << "}}";
    }
    output << "],\n";
    if (stats.persistentData) {
        output << "  \"link_set_accepted_links\": " << stats.persistentLaneIds.size() << ",\n";
        output << "  \"persistent_lane_ids\": [";
        for (std::size_t index = 0; index < stats.persistentLaneIds.size(); ++index) {
            if (index != 0) output << ", ";
            output << "\"" << jsonEscape(stats.persistentLaneIds[index]) << "\"";
        }
        output << "],\n";
        output << "  \"persistent_lane_range_completed\": [";
        for (std::size_t index = 0; index < stats.persistentLaneRangeCompletions.size(); ++index) {
            if (index != 0) output << ", ";
            output << stats.persistentLaneRangeCompletions[index];
        }
        output << "],\n";

        output << "  \"control_prepare_seconds\": " << stats.controlPrepareSeconds << ",\n";
        output << "  \"control_prepare_scope\": \"sum_channel_v2_prepare_excludes_preexisting_download_login_and_data_connect\",\n";
        output << "  \"data_connect_seconds\": " << stats.dataConnectSeconds << ",\n";
        output << "  \"queue_wait_seconds\": " << stats.queueWaitSeconds << ",\n";
        output << "  \"queue_wait_scope\": \"" << (std::string(direction) == "upload" ? "sum_local_sender_ring_admission_to_claim" : "sum_remote_sender_ring_admission_to_claim") << "\",\n";
        output << "  \"queue_high_watermark\": " << stats.queueHighWatermark << ",\n";
        const auto dispatchWindow = stats.pendingWindow != 0
            ? stats.pendingWindow
            : (options.controlPipelineDepth != 0
                ? options.controlPipelineDepth : options.dataPendingWindow);
        output << "  \"queue_capacity\": " << (stats.dynamicScheduling ? options.fileParallelism*dispatchWindow*2 : 0) << ",\n";
        output << "  \"dispatch_window\": " << (stats.persistentData ? stats.pendingWindow : 0) << ",\n";
        output << "  \"data_pending_window_policy\": \""
               << (options.dataPendingWindow == 0 ? "auto" : "fixed") << "\",\n";
        output << "  \"scan_seconds\": ";
        if (stats.scanSeconds) output << *stats.scanSeconds; else output << "null";
        output << ",\n";
        if (options.phaseTiming) {
            output << "  \"phase_timing_schema\": \"persistent_file_timing_v1\",\n";
            output << "  \"phase_timing_units\": \"seconds\",\n";
            output << "  \"phase_timing_scope\": \"local_monotonic_file_intervals_sums_overlap_not_directory_wall\",\n";
            output << "  \"range_observation_contract\": ";
            appendRangeObservationContract(output);
            output << ",\n";
            output << "  \"file_timings\": ";
            appendPersistentFileTimings(output,stats.fileTimings);
            output << ",\n";
        }
        output << "  \"transfer_complete_wait_seconds\": " << stats.completeWaitSeconds << ",\n";
        output << "  \"transfer_complete_wait_scope\": \"" << (std::string(direction) == "upload" ? "file_result_plus_control_final" : "control_final_only") << "\",\n";
        output << "  \"data_pending_window\": " << stats.pendingWindow << ",\n";
        output << "  \"data_pending_high_watermark\": " << stats.pendingHighWatermark << ",\n";
        output << "  \"payload_pipeline_budget_bytes\": " << stats.payloadPipelineBudgetBytes << ",\n";
        output << "  \"payload_pipeline_high_watermark_bytes\": " << stats.payloadPipelineHighWatermarkBytes << ",\n";
        output << "  \"payload_pipeline_producer_waits\": " << stats.payloadPipelineProducerWaits << ",\n";
        output << "  \"payload_pipeline_consumer_waits\": " << stats.payloadPipelineConsumerWaits << ",\n";
    }
    output << "  \"wire_bytes_scope\": \"" << (stats.persistentData ? "application_frames_both_directions" : "v3_application_frames") << "\",\n";
    output << "  \"planner_preset\": \"" << jsonEscape(options.plannerPreset) << "\",\n";
    output << "  \"checksum_algorithm\": \""
           << checksum::checksumAlgorithmName(options.checksumAlgorithm) << "\",\n";
    output << "  \"checksum_backend\": \"" << checksum::checksumBackendName(options.checksumBackend)
           << "\",\n";
    const bool localReceiver = std::string_view(direction) == "download";
    output << "  \"receiver_policy\": {\n"
           << "    \"location\": \"" << (localReceiver ? "local_client" : "remote_server") << "\",\n"
           << "    \"source\": \"" << (localReceiver ? "local_configuration" : "unobserved") << "\",\n";
    if (localReceiver) {
        const bool hasChecksum = options.checksumAlgorithm != checksum::ChecksumAlgorithm::None;
        const bool readback = hasChecksum && options.finalVerifyPolicy == core::session::FinalVerifyPolicy::Full;
        output << "    \"final_verify_policy_requested\": \""
               << core::session::finalVerifyPolicyName(options.finalVerifyPolicy) << "\",\n"
               << "    \"final_verify_policy_effective\": \""
               << (hasChecksum ? core::session::finalVerifyPolicyName(options.finalVerifyPolicy) : "coverage_only") << "\",\n"
               << "    \"post_write_readback\": " << (readback ? "true" : "false") << ",\n"
               << "    \"manifest_flush_policy\": \""
               << core::session::manifestFlushPolicyName(options.manifestFlushPolicy) << "\",\n"
               << "    \"manifest_flush_interval_chunks\": " << options.manifestFlushIntervalChunks << ",\n"
               << "    \"commit_sync_policy\": \""
               << core::session::commitSyncPolicyName(options.commitSyncPolicy) << "\",\n"
               << "    \"preallocate_mode\": \""
               << storage::preallocateModeName(options.preallocateMode) << "\",\n"
               << "    \"range_checkpoint_batch_chunks_override\": ";
        if (options.rangeCheckpointBatchChunks) output << options.rangeCheckpointBatchChunks;
        else output << "null";
        output << ",\n    \"range_checkpoint_batch_chunks_effective\": ";
        if (stats.receiverRangeCheckpointBatchChunks) output << stats.receiverRangeCheckpointBatchChunks;
        else output << "null";
        output << '\n';
    } else {
        output << "    \"final_verify_policy_requested\": null,\n"
               << "    \"final_verify_policy_effective\": null,\n"
               << "    \"post_write_readback\": null,\n"
               << "    \"manifest_flush_policy\": null,\n"
               << "    \"manifest_flush_interval_chunks\": null,\n"
               << "    \"commit_sync_policy\": null,\n"
               << "    \"preallocate_mode\": null,\n"
               << "    \"range_checkpoint_batch_chunks_override\": null,\n"
               << "    \"range_checkpoint_batch_chunks_effective\": null\n";
    }
    output << "  },\n";
    output << "  \"resume\": " << (options.resume ? "true" : "false") << ",\n";
    output << "  \"elapsed_seconds\": " << elapsed << ",\n";
    output << "  \"throughput_gbps\": " << throughputGbps << ",\n";
    if (stats.persistentData || options.controlPipelineDepth != 0) {
        output << "  \"control_pipeline_depth\": " << options.controlPipelineDepth << ",\n";
        output << "  \"control_pipeline_actual_mode\": \""
               << (stats.persistentData ? "shared_persistent_dispatch" : "unselected")
               << "\",\n";
        output << "  \"control_pipeline_slot_count\": " << stats.pipelineSlotCount.load() << ",\n";
        output << "  \"control_pipeline_pending_high_watermark\": "
               << stats.pipelinePendingHighWatermark.load() << ",\n";
    }
    if (options.phaseTiming && !stats.persistentData) {
        output << "  \"phase_timing_schema\": \"persistent_file_timing_v1\",\n";
        output << "  \"phase_timing_units\": \"seconds\",\n";
        output << "  \"file_timings\": [],\n";
        output << "  \"control_prepare_count\": " << stats.controlPrepareCount.load() << ",\n";
        output << "  \"control_prepare_seconds\": ";
        if (stats.controlPrepareCount.load() == 0) {
            output << "null";
        } else {
            output << static_cast<double>(stats.controlPrepareSecondsNs.load()) / 1e9;
        }
        output << ",\n";
        output << "  \"transfer_complete_wait_count\": " << stats.phaseCWaitCount.load() << ",\n";
        output << "  \"transfer_complete_wait_seconds\": ";
        if (stats.phaseCWaitCount.load() == 0) {
            output << "null";
        } else {
            output << static_cast<double>(stats.phaseCWaitSecondsNs.load()) / 1e9;
        }
        output << ",\n";
    }
    output << "  \"result\": \"" << jsonEscape(result) << "\",\n";
    output << "  \"error_code\": \""
           << core::metrics::errorCodeName(core::metrics::classifyStatus(status)) << "\",\n";
    output << "  \"tree_hash\": \"" << jsonEscape(treeHash) << "\",\n";
    output << "  \"summary_tree_hash_seconds\": " << summaryTreeHashSeconds << ",\n";
    output << "  \"summary_path_requested\": \""
           << core::tree::treeHashPathModeName(stats.summaryPathMode) << "\",\n";
    output << "  \"summary_path_effective\": \""
           << (summaryTreeHashSource == "filesystem_read"
                   ? core::tree::treeHashPathModeName(stats.summaryPathMode) : "not_used") << "\",\n";
    output << "  \"summary_tree_hash_backend\": \""
           << (hash.isOk() ? checksum::checksumBackendName(summaryTreeHashBackend) : "unavailable")
           << "\",\n";
    output << "  \"summary_tree_hash_source\": \"" << summaryTreeHashSource << "\",\n";
    if (status.isOk()) {
        output << "  \"error\": null\n";
    } else {
        const ChangedErrorDetails details = parseChangedError(status.message());
        output << "  \"error\": {\n";
        output << "    \"error_code\": \""
               << core::metrics::errorCodeName(core::metrics::classifyStatus(status))
               << "\",\n";
        output << "    \"message\": \"" << jsonEscape(status.message()) << "\"";
        if (!details.changedPath.empty()) {
            output << ",\n    \"changed_path\": \"" << jsonEscape(details.changedPath) << "\"";
        }
        if (!details.manifestSize.empty()) {
            output << ",\n    \"manifest_size\": \"" << jsonEscape(details.manifestSize) << "\"";
        }
        if (!details.manifestMtime.empty()) {
            output << ",\n    \"manifest_mtime\": \"" << jsonEscape(details.manifestMtime) << "\"";
        }
        if (!details.currentSize.empty()) {
            output << ",\n    \"current_size\": \"" << jsonEscape(details.currentSize) << "\"";
        }
        if (!details.currentMtime.empty()) {
            output << ",\n    \"current_mtime\": \"" << jsonEscape(details.currentMtime) << "\"";
        }
        output << "\n  }\n";
    }
    output << "}\n";
    if (!output) {
        return common::Status::runtimeError("failed to write JSON summary: " + outputPath.string());
    }
    return common::Status::ok();
}

common::Status emitTreeSummary(const char* label, const char* direction,
                               const common::Status& status,
                               const config::TreeTransferOptions& options,
                               const core::tree::TreeManifest& manifest,
                               const TreeRunStats& stats,
                               std::chrono::steady_clock::time_point startedAt) {
    const auto effective = status.isOk() && !core::tree::isTreeTransferComplete(manifest)
        ? common::Status::invalidArgument("V3 whole-tree completion is incomplete") : status;
    const char* result = effective.isOk() ? "pass" : "fail";
    printTreeSummary(label, result, manifest, stats, options, startedAt);
    const common::Status jsonStatus =
        writeTreeJsonSummary(direction, result, options, manifest, stats, startedAt, effective);
    if (!jsonStatus.isOk()) {
        return jsonStatus;
    }
    return effective;
}

















common::Status ensureControlReadyWithStats(ControlClient* client,
                                           const config::TreeTransferOptions& options,
                                           TreeRunStats* stats,
                                           std::uint32_t lane = 0) {
    const auto started = std::chrono::steady_clock::now();
    const common::Status status = ensureControlReady(client, options, lane);
    if (stats != nullptr) {
        stats->phaseACount.fetch_add(1, std::memory_order_relaxed);
        stats->phaseASecondsNs.fetch_add(phaseNanos(std::chrono::steady_clock::now() - started), std::memory_order_relaxed);
        if (status.isOk()) {
            stats->controlConnectCount.fetch_add(1);
        }
    }
    return status;
}




common::Status markManifestChanged(core::tree::TreeManifest* manifest,
                                   const std::string& manifestPath, std::size_t index,
                                   const std::string& message,
                                   core::tree::TreeManifestSerializer serializer) {
    manifest->files[index].status = core::tree::TreeFileStatus::Changed;
    manifest->files[index].error = message;
    const common::Status saveStatus = saveManifest(manifest, manifestPath, serializer);
    if (!saveStatus.isOk()) {
        return saveStatus;
    }
    return common::Status::invalidArgument(message);
}

common::Status preflightUploadResume(const config::TreeTransferOptions& options,
                                     core::tree::TreeManifest* manifest,
                                     const std::string& manifestPath,
                                     core::tree::TreeManifestSerializer serializer) {
    if (!options.resume) {
        return common::Status::ok();
    }
    auto scanned = core::tree::scanLocalTree(options.sourceDir);
    if (!scanned.isOk()) {
        return scanned.status();
    }
    std::unordered_map<std::string, FileMetadata> current;
    current.reserve(scanned.value().size());
    for (const auto& file : scanned.value()) {
        current.emplace(file.relativePath, FileMetadata{file.size, file.mtimeUnixSeconds});
    }
    for (std::size_t index = 0; index < manifest->files.size(); ++index) {
        const auto& record = manifest->files[index];
        auto found = current.find(record.relativePath);
        if (found == current.end()) {
            const std::string message =
                changedMissingMessage("source file changed", record, "missing from source tree");
            return markManifestChanged(manifest, manifestPath, index, message, serializer);
        }
        if (!metadataMatches(record, found->second)) {
            const std::string message = changedMessage("source file changed", record, found->second);
            return markManifestChanged(manifest, manifestPath, index, message, serializer);
        }
    }
    for (const auto& [relativePath, metadata] : current) {
        const auto found = std::find_if(
            manifest->files.begin(), manifest->files.end(), [&](const core::tree::TreeFileRecord& record) {
                return record.relativePath == relativePath;
            });
        if (found == manifest->files.end()) {
            std::ostringstream message;
            message << "source tree changed: " << relativePath
                    << " manifest_size=missing manifest_mtime=missing current_size="
                    << metadata.size << " current_mtime=" << metadata.mtimeUnixSeconds;
            return common::Status::invalidArgument(message.str());
        }
    }
    return common::Status::ok();
}

common::Status preflightDownloadResume(const config::TreeTransferOptions& options,
                                       core::tree::TreeManifest* manifest,
                                       const std::string& manifestPath,
                                       TreeRunStats* stats,
                                       ControlClient* connected = nullptr) {
    if (!options.resume) {
        return common::Status::ok();
    }
    ControlClient ownedControl;
    ControlClient* control = connected != nullptr ? connected : &ownedControl;
    if (connected == nullptr) {
        const common::Status readyStatus = ensureControlReadyWithStats(control, options, stats);
        if (!readyStatus.isOk()) return readyStatus;
    }
    for (std::size_t index = 0; index < manifest->files.size(); ++index) {
        const auto& record = manifest->files[index];
        const std::string remotePath = joinRemotePath(options.sourceDir, record.relativePath);
        auto remoteSize = control->size(remotePath);
        if (!remoteSize.isOk()) {
            if (remoteSize.status().code() == common::StatusCode::TransportError) return remoteSize.status();
            const std::string message =
                changedMissingMessage("remote file changed", record, remoteSize.status().message());
            return markManifestChanged(manifest, manifestPath, index, message, stats->treeManifestSerializer);
        }
        auto remoteMtime = control->mdtm(remotePath);
        if (!remoteMtime.isOk()) {
            if (remoteMtime.status().code() == common::StatusCode::TransportError) return remoteMtime.status();
            const std::string message =
                changedMissingMessage("remote file changed", record, remoteMtime.status().message());
            return markManifestChanged(manifest, manifestPath, index, message, stats->treeManifestSerializer);
        }
        const FileMetadata remoteMetadata{remoteSize.value(), remoteMtime.value()};
        if (!metadataMatches(record, remoteMetadata)) {
            const std::string message = changedMessage("remote file changed", record, remoteMetadata);
            return markManifestChanged(manifest, manifestPath, index, message, stats->treeManifestSerializer);
        }
        if (record.status == core::tree::TreeFileStatus::Completed) {
            const std::filesystem::path localPath =
                std::filesystem::path(options.destDir) / record.relativePath;
            auto localMetadata = statRegularFile(localPath);
            if (!localMetadata.isOk()) {
                const std::string message = changedMissingMessage(
                    "completed download file changed", record, localMetadata.status().message());
                return markManifestChanged(manifest, manifestPath, index, message, stats->treeManifestSerializer);
            }
            if (!metadataMatches(record, localMetadata.value())) {
                const std::string message =
                    changedMessage("completed download file changed", record, localMetadata.value());
                return markManifestChanged(manifest, manifestPath, index, message, stats->treeManifestSerializer);
            }
        }
    }
    return common::Status::ok();
}

















struct TreeSchedulerSummaryCounts {
    std::uint64_t rawWorkItems = 0;
    std::uint64_t retriedWorkItems = 0;
};

common::Status writeGlobalSchedulerSummary(core::scheduler::GlobalScheduler* scheduler,
                                           const core::tree::TreeManifest& manifest,
                                           const TreeRunStats& stats,
                                           const TreeSchedulerSummaryCounts& runtime,
                                           const common::Status& runStatus,
                                           std::chrono::steady_clock::time_point startedAt) {
    const std::uint64_t logicalBytes = totalBytes(manifest);
    const auto elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count();
    core::scheduler::SchedulerSummaryRecord summary;
    summary.taskId = scheduler->taskId();
    summary.totalBytes = logicalBytes;
    summary.logicalBytes = logicalBytes;
    summary.wireBytes = stats.wireBytes.load();
    summary.elapsedSeconds = elapsed;
    summary.goodputGbps =
        elapsed > 0.0 ? static_cast<double>(logicalBytes) * 8.0 / elapsed / 1'000'000'000.0 : 0.0;
    summary.wireGbps = elapsed > 0.0
                           ? static_cast<double>(summary.wireBytes) * 8.0 / elapsed /
                                 1'000'000'000.0
                           : 0.0;
    summary.compressionAttempts = stats.compressionAttempts.load();
    summary.compressedWorkItems = stats.compressedFrames.load();
    summary.rawFallbackWorkItems = stats.rawFallbackFrames.load();
    summary.compressionFailures = stats.compressionFailures.load();
    summary.decompressionFailures = stats.decompressionFailures.load();
    summary.rawWorkItems = runtime.rawWorkItems;
    summary.retriedWorkItems = runtime.retriedWorkItems;
    summary.compressionRatioEffective =
        stats.compressedLogicalBytes.load() == 0
            ? 1.0
            : static_cast<double>(stats.compressedWireBytes.load()) /
                  static_cast<double>(stats.compressedLogicalBytes.load());
    summary.result = runStatus.isOk() ? "pass" : "fail";

    const auto* link = scheduler->linkManager().link(scheduler->config().linkId);
    if (link != nullptr) {
        summary.policy = core::scheduler::schedulerPolicyName(scheduler->config().policy);
        summary.initialConnections = scheduler->config().initialConnections;
        summary.currentConnections = link->currentConnections;
        summary.targetConnections = link->targetConnections;
        summary.maxConnections = scheduler->config().maxConnections;
        summary.rampUpCount = link->rampUpCount;
        summary.rampDownCount = link->rampDownCount;
        summary.queueLowCount = link->lowWatermarkHits;
        summary.queueHighCount = link->highWatermarkHits;
        summary.sendPressureCount = link->sendPressureHighCount;
        summary.writePressureCount = link->writePressureHighCount;
        summary.cpuPressureCount = link->cpuPressureHighCount;
        summary.retryCount = link->retryCount;
        summary.maxSendPressure = link->maxSendPressure;
        summary.maxWritePressure = link->maxWritePressure;
        summary.maxCpuPressure = link->maxCpuPressure;
        summary.dominantBottleneck = scheduler->dominantBottleneck(summary, *link);
    }
    return scheduler->writeSummary(summary);
}





bool persistentEligible(const config::TreeTransferOptions& options) {
    return options.reuseDataSession &&
        options.fileParallelism >= 1 && options.fileParallelism <= kPersistentTreeMaxChannels &&
        (options.schedulerMode == config::TreeSchedulerMode::Off || options.schedulerMode == config::TreeSchedulerMode::Global) &&
        (options.controlPipelineDepth == 0 || options.controlPipelineDepth == 1 ||
         options.controlPipelineDepth == 2 || options.controlPipelineDepth == 4);
}

std::uint32_t selectPersistentDispatchWindow(
    const config::TreeTransferOptions& options, const core::tree::TreeManifest& manifest) {
    if (options.dataPendingWindow != 0) return options.dataPendingWindow;
    constexpr std::uint64_t kSmallFileBytes = 64ULL * 1024ULL;
    constexpr std::size_t kSmallFileCount = 10'000;
    if (manifest.files.size() >= kSmallFileCount &&
        totalBytes(manifest) <= static_cast<std::uint64_t>(manifest.files.size()) * kSmallFileBytes) {
        return 8;
    }
    return 2;
}

common::Status tryPersistentDirectory(const config::TreeTransferOptions& options,
    core::tree::TreeManifest* manifest, const std::string& manifestPath, TreeRunStats* stats,
    bool upload, bool* used, ControlClient* connected = nullptr, std::string* attemptedBatch = nullptr,
    RecoveryBudget* recoveryBudget = nullptr, const TcpSourcePortPlan* sourcePlan = nullptr) {
    *used = false;
    const auto persistentStarted = std::chrono::steady_clock::now();
    if (!persistentEligible(options)) {
        return common::Status::invalidArgument(
            "V3 persistent tree configuration is unsupported");
    }
    if (options.resume && !options.dynamicFileScheduling) {
        return common::Status::invalidArgument(
            "V3 resume requires dynamic file scheduling");
    }

    std::unordered_map<std::string, std::size_t> priorDownloadRecords;
    if (!upload && options.resume) {
        for (std::size_t index = 0; index < manifest->files.size(); ++index) {
            if (!priorDownloadRecords.emplace(manifest->files[index].relativePath, index).second) {
                return common::Status::invalidArgument(
                    "tree download manifest contains duplicate paths");
            }
        }
    }
    if (options.linkSetLinks > kPersistentTreeMaxChannels) {
        return common::Status::invalidArgument(
            "persistent multi-link requests exceed the safe " +
            std::to_string(kPersistentTreeMaxChannels) + "-channel limit");
    }
    const std::uint32_t channelCount = std::max(options.fileParallelism, options.linkSetLinks);
    auto connectData=[&](std::uint32_t index,std::uint16_t port,LaneEndpoint& endpoint) -> common::Result<FramedDataSocket> {
        const TcpSourcePortEntry* entry=nullptr;
        if (sourcePlan) {
            entry=sourcePlan->find(index,port);
            if (!entry) return common::Status::invalidArgument("TCP source port plan has no channel/peer-port row");
            endpoint.plannedRxQueue=entry->targetQueue;
        }
        std::uint32_t attempts=0;
        auto result=connectFramedDataSocket(peerAddressFor(options,index).c_str(),port,
            options.dataTlsMode,options.tls,tlsIdentityFor(options).c_str(),options.transferDeadline,
            localBindAddressFor(options,index),options.dataTransport,
            entry?std::span<const std::uint16_t>(entry->candidates):std::span<const std::uint16_t>{},&attempts);
        endpoint.sourcePortBindAttempts+=attempts;
        return result;
    };

    if (options.dataFrameBytes != 65532 &&
        (options.dataFrameBytes != 262144 || options.dataTransport != DataTransport::Tcp ||
         options.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c ||
         options.chunkSize != 1048576 || options.compressionMode != config::CompressionMode::Off ||
         options.hotPathCompression.enabled))
        return common::Status::invalidArgument("unsupported large DATA configuration");
    // One CPU per DATA worker, in source-port plan order. Never widen a
    // taskset/cgroup mask. The worker exits with the batch, including retries.
    std::vector<unsigned> receiveCpus;
#ifdef __linux__
    if (!upload && options.experimentalMappedDownload) {
        if (const auto* value = std::getenv("CPNETFLUX_MAPPED_RECEIVE_CPUS")) {
            cpu_set_t available;
            if (::sched_getaffinity(0, sizeof(available), &available) != 0)
                return common::Status::systemError("read receiver CPU affinity", errno);
            std::string_view remaining(value);
            for (;;) {
                const auto comma = remaining.find(',');
                const auto field = remaining.substr(0, comma);
                unsigned cpu = 0;
                const auto end = field.data() + field.size();
                const auto parsed = std::from_chars(field.data(), end, cpu);
                if (parsed.ec != std::errc{} || parsed.ptr != end || cpu >= CPU_SETSIZE ||
                    !CPU_ISSET(cpu, &available))
                    return common::Status::invalidArgument("invalid, repeated or unavailable mapped receive CPU");
                CPU_CLR(cpu, &available);
                receiveCpus.push_back(cpu);
                if (comma == std::string_view::npos) break;
                remaining.remove_prefix(comma + 1);
            }
            if (receiveCpus.size() != channelCount)
                return common::Status::invalidArgument("specify one CPU per mapped receive lane");
        }
    }
#endif
    auto payloadBudget = TransferStages::preflight(channelCount, options.dataFrameBytes + 4);
    if (!payloadBudget.isOk()) return payloadBudget;
    std::vector<std::string> laneLinkIds;
    laneLinkIds.reserve(channelCount);
    for (std::uint32_t index = 0; index < channelCount; ++index) {
        laneLinkIds.push_back("link" + std::to_string(index % options.linkSetLinks));
    }
    config::TreeTransferOptions persistentOptions = options;
    // A persistent directory channel carries one file stream at a time. The
    // user-facing connection count remains a per-file control setting; V3 uses
    // fileParallelism for its bounded data channels. When the caller asks for
    // control pipeline depth, it is the shared persistent dispatch window:
    // no second pipeline state machine is allowed to prepare work independently.
    persistentOptions.connections = 1;
    const std::uint32_t dispatchWindow = options.controlPipelineDepth != 0
        ? options.controlPipelineDepth : selectPersistentDispatchWindow(options, *manifest);
    persistentOptions.dataPendingWindow = dispatchWindow;
    const std::string batchId = options.dynamicFileScheduling ? generateTransferId() : "";
    if (attemptedBatch) *attemptedBatch = batchId;
    std::unique_ptr<DynamicFileQueue> ready;
    std::unique_ptr<core::scheduler::GlobalScheduler> globalScheduler;
    std::vector<PersistentFileIdentity> files;
    if (upload) {
        if (manifest->files.size() > UINT32_MAX)
            return common::Status::invalidArgument("too many files for persistent directory");
        files.reserve(manifest->files.size());
        for (std::size_t index = 0; index < manifest->files.size(); ++index) {
            const auto& file = manifest->files[index];
            // Replaying the identity lets V3 verify committed output/checkpoint.
            // The tree snapshot is an index, not proof that remote bytes are intact.
            const auto id = static_cast<std::uint32_t>(index + 1);
            files.push_back({id, id, file.size, file.relativePath, file.transferId,
                             options.chunkSize, file.mtimeUnixSeconds, options.checksumAlgorithm, {}});
        }
    }

    for (auto& file : files) file.attempt = options.reconnectAttempt;
    const std::uint32_t logicalFileCount = static_cast<std::uint32_t>(files.size());
    auto expandedFiles = upload && options.dynamicFileScheduling ? expandPersistentFileRanges(files, channelCount)
                                : common::Result<std::vector<PersistentFileIdentity>>(files);
    if (!expandedFiles.isOk()) return expandedFiles.status();
    if (upload) files = std::move(expandedFiles.value());
    if (upload && !options.dynamicFileScheduling &&
        std::any_of(files.begin(), files.end(), [](const auto& file) { return file.rangeId != 0; }))
        return common::Status::invalidArgument("persistent large-file ranges require dynamic scheduling");
    if (options.dynamicFileScheduling && options.schedulerMode == config::TreeSchedulerMode::Global) {
        auto paths = schedulerMetricsPaths(options, manifestPath, upload ? "upload" : "download");
        if (!paths.isOk()) return paths.status();
        core::scheduler::SchedulerConfig schedulerConfig;
        schedulerConfig.taskId = std::string("persistent-") + (upload ? "upload-" : "download-") +
            std::to_string(manifest->updatedAtUnixNanos) + "-" + generateTransferId();
        schedulerConfig.linkId = options.linkSetLinks > 1 ? "link0" : options.schedulerLinkId;
        schedulerConfig.linkSetLinks = options.linkSetLinks;
        schedulerConfig.remoteHost = options.host;
        schedulerConfig.capacityGbps = options.schedulerCapacityGbps;
        schedulerConfig.policy = options.schedulerPolicy;
        schedulerConfig.initialConnections = options.schedulerPolicy == core::scheduler::SchedulerPolicy::Adaptive ? 1 : channelCount;
        schedulerConfig.maxConnections = channelCount;
        schedulerConfig.workItemMinBytes = options.schedulerWorkItemMinBytes;
        schedulerConfig.workItemMaxBytes = options.schedulerWorkItemMaxBytes;
        schedulerConfig.defaultRttMs = options.schedulerDefaultRttMs;
        schedulerConfig.minCompressGbps = options.schedulerMinCompressGbps;
        schedulerConfig.enableCompression = options.compressionMode == config::CompressionMode::Auto;
        schedulerConfig.metricsPaths = paths.value();
        auto created = core::scheduler::GlobalScheduler::create(std::move(schedulerConfig));
        if (!created.isOk()) return created.status();
        globalScheduler = std::make_unique<core::scheduler::GlobalScheduler>(std::move(created.value()));
    }
    if (upload && options.dynamicFileScheduling) {
        std::vector<WorkItem> boundWork;
        if (globalScheduler) {
            // Completed tree records must also obtain a V3 work lease for
            // committed-output revalidation on process restart.
            auto schedulingManifest = *manifest;
            if (options.resume) {
                for (auto& file : schedulingManifest.files) {
                    if (file.status == core::tree::TreeFileStatus::Completed)
                        file.status = core::tree::TreeFileStatus::Pending;
                }
            }
            // The adaptive sender calibrates each file itself; sampling every file here first
            // is serial and stalls the start of a many-file batch.
            auto plans = globalScheduler->planManifest(schedulingManifest, options.sourceDir,
                core::scheduler::SchedulerDirection::Upload, !options.hotPathCompression.adaptive);
            if (!plans.isOk()) return plans.status();
            auto bound = bindScheduledPlans(plans.value(), files);
            if (!bound.isOk()) return bound.status();
            boundWork = std::move(bound.value());
        } else {
            boundWork.reserve(files.size());
            for (const auto& file : files) boundWork.push_back(WorkItem{file, file.transferId});
        }
        ready = std::make_unique<DynamicFileQueue>(std::move(boundWork), channelCount, dispatchWindow,
            channelCount * dispatchWindow * 2, options.schedulerMode == config::TreeSchedulerMode::Global,
            false, laneLinkIds, options.linkSetLinks > 1);
        if (globalScheduler) {
            auto attached = ready->attachScheduler(globalScheduler.get());
            if (!attached.isOk()) return attached;
        }
    }
    if (!upload && options.dynamicFileScheduling) {
        // Incoming V3 work still requires local leases when global scheduling
        // policy is disabled, just as it does for statically scheduled downloads.
        ready = std::make_unique<DynamicFileQueue>(
            std::vector<WorkItem>{}, channelCount, dispatchWindow,
            channelCount * dispatchWindow * 2, true, false, laneLinkIds, options.linkSetLinks > 1);
        if (globalScheduler) {
            auto attached = ready->attachScheduler(globalScheduler.get());
            if (!attached.isOk()) return attached;
        }
    }
    if (upload && !options.dynamicFileScheduling) {
        std::vector<WorkItem> staticWork;
        staticWork.reserve(files.size());
        for (const auto& file : files) {
            staticWork.push_back(WorkItem{file, file.transferId});
        }
        const auto capacity = std::min<std::size_t>(
            256, std::max<std::size_t>(1, channelCount * dispatchWindow * 2));
        ready = std::make_unique<DynamicFileQueue>(
            std::move(staticWork), channelCount, dispatchWindow, capacity, true, true,
            laneLinkIds, options.linkSetLinks > 1);
    }
    if (!upload && !options.dynamicFileScheduling) {
        // Incoming server sessions are accepted independently of the sender's
        // channel index, so preserve shared leasing without sender-side affinity.
        const auto capacity = std::min<std::size_t>(
            256, std::max<std::size_t>(1, channelCount * dispatchWindow * 2));
        ready = std::make_unique<DynamicFileQueue>(
            std::vector<WorkItem>{}, channelCount, dispatchWindow, capacity, true, false,
            laneLinkIds, options.linkSetLinks > 1);
    }

    if (ready) {
        auto epoch = ready->setConnectionEpoch({static_cast<std::uint64_t>(options.reconnectAttempt) + 1});
        if (!epoch.isOk()) return epoch;
    }

    struct Channel {
        std::unique_ptr<ControlClient> ownedControl;
        ControlClient* control = nullptr;
        FramedDataSocket data;
        std::mutex dataMutex;
        std::vector<PersistentFileIdentity> files;
        PersistentTreeStats observed;
        std::uint32_t totalFiles = kUnknownPersistentFileCount;
        std::uint32_t expectedFileCount = kUnknownPersistentFileCount;
        std::uint32_t dataConnectCount = 0, localRecoveryAttempts = 0;
        double controlWaitSeconds = 0, prepareSeconds = 0, reconnectControlPrepareSeconds = 0;
        double connectSeconds = 0, remoteQueueWait = 0, remoteScan = 0;
        RdmaTransportStats rdmaTransport;
        bool dataConnected = false;
        LaneEndpoint endpoint;
        std::string linkId;
        std::size_t remoteQueueHigh = 0;
        std::uint32_t notSentLowat = 0;
        std::uint32_t sendBudget = 0;
        std::uint64_t splitDataFrames = 0, splitDataBytes = 0, tailEnabled = 0, tailChanges = 0, tailBytes = 0;
        common::Status status = common::Status::ok();
        bool capable = false;
        std::uint32_t compressionCodecsAccepted = 0;
    };
    const auto compressionRequest = compressionRequestMask(options, upload);
    std::uint32_t compressionCodecs = compressionRequest;
    std::vector<std::unique_ptr<Channel>> channels;
    channels.reserve(channelCount);
    for (std::uint32_t index = 0; index < channelCount; ++index) {
        auto channel = std::make_unique<Channel>();
        channel->linkId = laneLinkIds[index];
        if (index == 0 && connected != nullptr) {
            channel->control = connected;
        } else {
            channel->ownedControl = std::make_unique<ControlClient>();
            channel->control = channel->ownedControl.get();
        }
        channels.push_back(std::move(channel));
    }

    auto cancelAll = [&]() {
        if (ready) ready->cancel(common::Status::runtimeError("directory channels cancelled"));
        for (auto& channel : channels) {
            if (channel->control != nullptr) channel->control->cancel();
            std::lock_guard<std::mutex> lock(channel->dataMutex);
            if (channel->data.valid()) channel->data.shutdown();
        }
    };
    std::mutex failureMutex;
    common::Status firstFailure = common::Status::ok();
    common::Status firstFileFailure = common::Status::ok();
    auto recordFileFailure = [&](const common::Status& failure) {
        std::lock_guard<std::mutex> lock(failureMutex);
        if (firstFileFailure.isOk()) firstFileFailure = failure;
    };
    auto recordFailure = [&](const common::Status& failure) {
        bool first = false;
        {
            std::lock_guard<std::mutex> lock(failureMutex);
            if (firstFailure.isOk()) {
                firstFailure = failure;
                first = true;
            }
        }
        if (first) cancelAll();
    };

    std::jthread deadlineGuard([&](std::stop_token stop) {
        if (!options.transferDeadline) return;
        while (!stop.stop_requested()) {
            if (std::chrono::steady_clock::now() >= *options.transferDeadline) {
                recordFailure(common::Status::runtimeError("transfer total deadline exceeded"));
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });

    std::vector<std::thread> workers;
    workers.reserve(channelCount);
    for (std::uint32_t index = 0; index < channelCount; ++index) {
        workers.emplace_back([&, index]() {
            auto& channel = *channels[index];
            const auto preparing = std::chrono::steady_clock::now();
            if (!(index == 0 && connected != nullptr)) {
                channel.status = ensureControlReadyWithStats(channel.control, persistentOptions, stats,
                                                     index);
                if (!channel.status.isOk()) {
                    recordFailure(channel.status);
                    return;
                }
            }
            std::uint32_t actualWindow = 1, actualChannels = 1, acceptedCodecs = 0;
            auto capability = channel.control->negotiatePersistent(
                dispatchWindow, channelCount, options.checksumAlgorithm, options.resume,
                options.dataTlsMode, &actualWindow, &actualChannels, options.dynamicFileScheduling,
                options.linkSetLinks, options.linkSetCapabilityBits, options.dataTransport,
                options.dataFrameBytes, compressionRequest, &acceptedCodecs);
            channel.compressionCodecsAccepted =
                capability.isOk() && capability.value() ? acceptedCodecs : 0;
            if (!capability.isOk()) {
                channel.status = capability.status();
                recordFailure(channel.status);
                return;
            }
            channel.prepareSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now()-preparing).count();
            channel.capable = capability.value();
            if (channel.capable && (actualWindow != dispatchWindow ||
                actualChannels != channelCount)) {
                channel.status = common::Status::runtimeError(
                    "persistent channel negotiation returned mismatched limits");
                recordFailure(channel.status);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    if (!firstFailure.isOk()) return firstFailure;
    if (std::any_of(channels.begin(), channels.end(),
                    [](const auto& channel) { return !channel->capable; })) {
        return common::Status::invalidArgument(
            "server does not support the required V3 persistent tree capability");
    }
    for (const auto& channel : channels) compressionCodecs &= channel->compressionCodecsAccepted;
    if (compressionRequest != 0 && compressionCodecs == 0)
        return common::Status::invalidArgument("server accepted none of the requested compression codecs");
    stats->compressionNegotiated = compressionCodecs != 0;

    *used = true;
    stats->persistentData = true;
    stats->dynamicScheduling = options.dynamicFileScheduling;
    stats->pendingWindow = dispatchWindow;
    if (!upload) {
        std::error_code error;
        if (std::filesystem::is_symlink(std::filesystem::symlink_status(options.destDir, error)))
            return common::Status::invalidArgument("persistent local destination is a symlink");
        const auto absolute = std::filesystem::absolute(options.destDir);
        if (absolute != "/") {
            auto prepared = core::tree::ensureTreeDirectory("/",absolute.relative_path().generic_string());
            if (!prepared.isOk()) return prepared;
        }
        manifest->mode = core::tree::TreeTransferMode::Download;
        manifest->rootLogicalPath = options.sourceDir;
        manifest->checksumAlgorithm = options.checksumAlgorithm;
        manifest->createdAtUnixNanos = checkpoint::nowUnixNanos();
        auto saved = saveManifest(manifest, manifestPath, stats->treeManifestSerializer);
        if (!saved.isOk()) return saved;
    }
    for (const auto& file : files) {
        if (options.dynamicFileScheduling) break;
        const auto channelIndex = file.rangeId != 0
            ? static_cast<std::uint32_t>((file.rangeId - 1) % channelCount)
            : (file.fileId - 1) % channelCount;
        channels[channelIndex]->files.push_back(file);
    }

    DownloadChoice choice{TcpDownloadPlan::Compatible, "static-scheduling"};
    if (!upload && options.dynamicFileScheduling) {
        choice = localDownloadChoice(options);
        if (choice.plan != TcpDownloadPlan::Compatible &&
            (channelCount < 2 || channelCount > 8 || dispatchWindow != 2 || compressionCodecs ||
             !std::all_of(channels.begin(), channels.end(), [](const auto& lane) {
                 return lane->control->offersPlan();
             }))) choice = {TcpDownloadPlan::Compatible, "peer-or-lanes"};
    }
    stats->choice = choice;
    auto prepareData = [&](auto& channel, std::uint32_t index)
        -> common::Result<FramedDataSocket> {
        const auto preparing = std::chrono::steady_clock::now();
        auto port = channel.control->epsv();
        if (!port.isOk()) return port.status();
        if (options.siteManaged &&
            (port.value() < options.siteDataPortBase || port.value() >=
                static_cast<std::uint32_t>(options.siteDataPortBase) + 512))
            return common::Status::invalidArgument("V3 passive port is outside the paired site range");
        auto connect = [&]() -> common::Result<FramedDataSocket> {
            const auto started = std::chrono::steady_clock::now();
            auto data = connectData(index, port.value(), channel.endpoint);
            channel.connectSeconds += std::chrono::duration<double>(
                std::chrono::steady_clock::now() - started).count();
            return data;
        };
        FramedDataSocket prepared;
        if (options.siteManaged) {
            auto data = connect();
            if (!data.isOk()) return data.status();
            prepared = std::move(data.value());
            auto bound = channel.control->bindSiteData(prepared);
            if (!bound.isOk()) return bound;
        }
        auto started = channel.control->startDirectory(upload,
            upload ? options.destDir : options.sourceDir, index, channelCount, upload ? logicalFileCount : 0U,
            &channel.totalFiles, &channel.expectedFileCount, batchId,
            channel.control->offersPlan() ? choice.plan : TcpDownloadPlan::Compatible);
        if (!started.isOk()) return started;
        channel.prepareSeconds += std::chrono::duration<double>(
            std::chrono::steady_clock::now() - preparing).count();
        if (options.siteManaged) return prepared;
        return connect();
    };

    workers.clear();
    for (std::uint32_t index = 0; index < channelCount; ++index) {
        workers.emplace_back([&, index]() {
            auto& channel = *channels[index];
            auto data = prepareData(channel, index);
            if (!data.isOk()) {
                channel.status = data.status();
                recordFailure(channel.status);
                return;
            }
            channel.status = data.value().configureDataFrameBytes(options.dataFrameBytes);
            if (!channel.status.isOk()) {
                recordFailure(channel.status);
                return;
            }
            std::lock_guard<std::mutex> lock(channel.dataMutex);
            channel.data = std::move(data.value());
            observeLaneConnection(channel.endpoint, channel.control->socketFd(), channel.data);
            channel.dataConnected = true;
            channel.dataConnectCount = 1;
        });
    }
    for (auto& worker : workers) worker.join();
    for (const auto& channel : channels) {
        stats->controlPrepareSeconds += channel->prepareSeconds;
        stats->dataConnectSeconds += channel->connectSeconds;
        stats->persistentDataConnectCount += channel->dataConnectCount;
    }
    if (!firstFailure.isOk()) return firstFailure;

    std::uint32_t expectedTotalFiles = upload ? logicalFileCount :
        kUnknownPersistentFileCount;
    for (std::uint32_t index = 0; index < channelCount; ++index) {
        const auto& channel = *channels[index];
        if (channel.totalFiles != kUnknownPersistentFileCount) {
            if (expectedTotalFiles == kUnknownPersistentFileCount)
                expectedTotalFiles = channel.totalFiles;
            else if (channel.totalFiles != expectedTotalFiles) {
                recordFailure(common::Status::invalidArgument(
                    "persistent channels disagree on total file count"));
                break;
            }
        }
        if (!options.dynamicFileScheduling && channel.expectedFileCount != kUnknownPersistentFileCount) {
            const auto expected = expectedTotalFiles == kUnknownPersistentFileCount ? 0U :
                (index >= expectedTotalFiles ? 0U :
                 1U + (expectedTotalFiles - 1U - index) / channelCount);
            if (channel.expectedFileCount != expected) {
                recordFailure(common::Status::invalidArgument(
                    "persistent channel shard count does not match file IDs"));
                break;
            }
        }
    }
    if (!firstFailure.isOk()) return firstFailure;

    std::mutex manifestMutex;
    core::tree::TreeManifestWriterProfile writerProfile;
    std::vector<core::tree::TreeManifestProfileInterval> callbackWaits;
    if (stats->treeManifestProfileEnabled) {
        writerProfile.snapshotHolds.reserve(4096);
        callbackWaits.reserve(65536);
    }
    core::tree::TreeManifestWriter manifestWriter(*manifest, manifestMutex,
        [&](const auto& snapshot, std::uint64_t* bytes) {
            return core::tree::saveTreeManifestAtomic(manifestPath, snapshot, bytes, stats->treeManifestSerializer,
                stats->treeManifestProfileEnabled ? &stats->treeManifestSaveProfile : nullptr);
        }, options.treeManifestEventThreshold,
        std::chrono::milliseconds(options.treeManifestMaxDelayMs),
        stats->treeManifestProfileEnabled ? &writerProfile : nullptr);
    PersistentDirectoryTransfer directoryTransfer;
    directoryTransfer.entries = manifest->directories;
    std::unordered_map<std::string,std::size_t> directoryRecords;
    std::size_t directoryBytes = 0;
    for (std::size_t i = 0; i < manifest->directories.size(); ++i) {
        auto& d = manifest->directories[i];
        if (!directoryRecords.emplace(d.relativePath,i).second ||
            d.relativePath.size() > core::tree::kMaxTreeDirectoryBytes - directoryBytes)
            return common::Status::invalidArgument("directory manifest duplicate or budget exceeded");
        directoryBytes += d.relativePath.size(); d.status = core::tree::TreeFileStatus::Pending;
    }
    directoryTransfer.callback = [&](const core::tree::TreeDirectoryRecord& incoming, bool complete) {
        std::lock_guard lock(manifestMutex);
        auto found = directoryRecords.find(incoming.relativePath);
        if (found == directoryRecords.end()) {
            if (upload || complete || manifest->directories.size() >= core::tree::kMaxTreeDirectories ||
                incoming.relativePath.size() > core::tree::kMaxTreeDirectoryBytes - directoryBytes)
                return common::Status::invalidArgument("unexpected directory or metadata budget exceeded");
            if (std::any_of(manifest->files.begin(),manifest->files.end(),[&](const auto& f) { return f.relativePath == incoming.relativePath; }))
                return common::Status::invalidArgument("file/directory manifest conflict");
            directoryBytes += incoming.relativePath.size();
            auto index = manifest->directories.size();
            manifest->directories.push_back(incoming);
            found = directoryRecords.emplace(incoming.relativePath,index).first;
        }
        auto& record = manifest->directories[found->second];
        if (upload && record.transferId != incoming.transferId)
            return common::Status::invalidArgument("directory manifest identity mismatch");
        if (!upload && !complete) record.transferId = incoming.transferId;
        if (record.transferId != incoming.transferId)
            return common::Status::invalidArgument("directory completion identity mismatch");
        record.status = complete ? core::tree::TreeFileStatus::Completed : core::tree::TreeFileStatus::Transferring;
        record.error.clear();
        return manifestWriter.markDirtyLocked();
    };
    std::unordered_map<std::uint32_t, std::size_t> downloadRecords;
    struct ActiveIdentity {
        PersistentFileIdentity base;
        std::uint64_t rangeCount = 0;
        std::unordered_set<std::uint64_t> started;
        std::unordered_set<std::uint64_t> completed;
    };
    std::unordered_map<std::uint32_t, ActiveIdentity> activeIdentities;
    std::unordered_set<std::string> downloadPaths;
    auto callback = [&](const PersistentFileIdentity& id, const common::Status& fileStatus,
                        bool complete) {
        const auto lockStarted = std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> lock(manifestMutex);
        const auto lockAcquired = std::chrono::steady_clock::now();
        stats->treeManifestCallbackLockWaitSeconds += std::chrono::duration<double>(
            lockAcquired - lockStarted).count();
        if (stats->treeManifestProfileEnabled) {
            if (callbackWaits.size() == 65536) stats->treeManifestProfileTruncated = true;
            else callbackWaits.emplace_back(
                std::chrono::duration_cast<std::chrono::nanoseconds>(lockStarted.time_since_epoch()).count(),
                std::chrono::duration_cast<std::chrono::nanoseconds>(lockAcquired.time_since_epoch()).count());
        }
        // Sibling socket cancellation is a consequence of a terminal target
        // conflict. Preserve the semantic cause even if that cancellation was
        // observed first by a different worker.
        if (complete && !fileStatus.isOk() &&
            fileStatus.message().find("output already exists") != std::string::npos)
            recordFileFailure(fileStatus);
        {
            std::lock_guard failureLock(failureMutex);
            if (!firstFailure.isOk()) return firstFailure;
        }
        if (complete && !fileStatus.isOk() &&
            fileStatus.code() != common::StatusCode::TransportError) {
            // A quota failure is terminal for this destination. Another
            // lane may close after its active file identity has been retired.
            if (!options.dynamicFileScheduling || fileStatus.errorNumber() == EDQUOT ||
                fileStatus.errorNumber() == ENOSPC) recordFileFailure(fileStatus);
        }
        if (complete && fileStatus.code() == common::StatusCode::TransportError) {
            // Dynamic workers reconcile only their own leases after both IO threads
            // stop. Static scheduling keeps whole-batch cancellation.
            if (!options.dynamicFileScheduling) recordFailure(fileStatus);
            return fileStatus;
        }
        auto base = id;
        base.rangeId = base.rangeOffset = base.rangeLength = base.rangeCount = base.attempt = 0;
        auto active = activeIdentities.find(id.fileId);
        bool logicalComplete = id.rangeId == 0;
        if (!complete) {
            if (!id.generation) return common::Status::invalidArgument("duplicate persistent file begin");
            if (active == activeIdentities.end()) {
                ActiveIdentity value{base, id.rangeCount, {}, {}};
                active = activeIdentities.emplace(id.fileId, std::move(value)).first;
            } else if (!samePersistentIdentity(active->second.base, base) ||
                       active->second.rangeCount != id.rangeCount) {
                std::ostringstream detail;
                const auto& expected = active->second.base;
                detail << "persistent file begin identity mismatch file=" << id.fileId
                       << " expected_transfer=" << expected.transferId << " received_transfer=" << base.transferId
                       << " expected_generation=" << expected.generation << " received_generation=" << base.generation
                       << " expected_path=" << expected.relativePath << " received_path=" << base.relativePath
                       << " expected_size=" << expected.totalSize << " received_size=" << base.totalSize
                       << " expected_chunk=" << expected.chunkSize << " received_chunk=" << base.chunkSize
                       << " expected_mtime=" << expected.mtimeUnixSeconds << " received_mtime=" << base.mtimeUnixSeconds
                       << " expected_ranges=" << active->second.rangeCount << " received_ranges=" << id.rangeCount;
                return common::Status::invalidArgument(detail.str());
            }
            if (id.rangeId != 0) {
                const bool inserted = active->second.started.insert(id.rangeId).second;
                if (!inserted) {
                    // A local lane retry can replay a begin that the sender already
                    // emitted before the data socket reset. Keep the callback
                    // idempotent for retry attempts; the batch validates the same
                    // identity and range before accepting the replay.
                    if (id.attempt == 0)
                        return common::Status::invalidArgument("duplicate persistent range begin");
                    if (active->second.completed.contains(id.rangeId))
                        return common::Status::ok();
                }
            }
        } else {
            if (active == activeIdentities.end() || !samePersistentIdentity(active->second.base, base))
                return common::Status::invalidArgument("persistent completion identity mismatch");
            if (!fileStatus.isOk()) {
                activeIdentities.erase(active);
                logicalComplete = true;
            } else if (id.rangeId == 0) {
                logicalComplete = true;
                activeIdentities.erase(active);
            } else {
                if (!active->second.started.contains(id.rangeId) ||
                    !active->second.completed.insert(id.rangeId).second)
                    return common::Status::invalidArgument("persistent range completion identity mismatch");
                logicalComplete = active->second.completed.size() == active->second.rangeCount;
                if (logicalComplete) activeIdentities.erase(active);
            }
        }
        core::tree::TreeFileRecord* record = nullptr;
        if (upload) {
            if (id.fileId == 0 || id.fileId > manifest->files.size())
                return common::Status::invalidArgument("unexpected persistent file ID");
            record = &manifest->files[id.fileId - 1];
        } else if (!complete && (id.rangeId == 0 || active->second.started.size() == 1)) {
            if (id.fileId == 0 ||
                (expectedTotalFiles != kUnknownPersistentFileCount && id.fileId > expectedTotalFiles))
                return common::Status::invalidArgument("duplicate or out-of-range persistent file ID");
            const auto existing = downloadRecords.find(id.fileId);
            if (existing != downloadRecords.end()) {
                if (id.attempt == 0 || existing->second >= manifest->files.size())
                    return common::Status::invalidArgument("duplicate or out-of-range persistent file ID file=" +
                        std::to_string(id.fileId) + " attempt=" + std::to_string(id.attempt) +
                        " prior_transfer=" + (existing->second < manifest->files.size() ?
                            manifest->files[existing->second].transferId : "out-of-range") +
                        " received_transfer=" + id.transferId);
                // A local lane retry can begin the same file again on a new data
                // connection. Reuse its manifest record after identity validation below.
                record = &manifest->files[existing->second];
            } else {
                if (!downloadPaths.insert(id.relativePath).second)
                    return common::Status::invalidArgument("duplicate or out-of-range persistent file ID");
                const auto prior = priorDownloadRecords.find(id.relativePath);
                if (prior != priorDownloadRecords.end()) {
                    if (prior->second >= manifest->files.size())
                        return common::Status::invalidArgument("tree download manifest index is invalid");
                    record = &manifest->files[prior->second];
                    if (record->size != id.totalSize || record->mtimeUnixSeconds != id.mtimeUnixSeconds)
                        return common::Status::invalidArgument("persistent download source identity changed");
                    record->transferId = id.transferId;
                    downloadRecords.emplace(id.fileId, prior->second);
                } else {
                    downloadRecords.emplace(id.fileId, manifest->files.size());
                    manifest->files.push_back({id.relativePath, id.totalSize, id.mtimeUnixSeconds,
                        id.transferId, core::tree::TreeFileStatus::Pending, ""});
                    record = &manifest->files.back();
                }
            }
        } else {
            const auto found = downloadRecords.find(id.fileId);
            if (found == downloadRecords.end() || found->second >= manifest->files.size())
                return common::Status::invalidArgument("persistent completion has no matching file begin");
            record = &manifest->files[found->second];
        }
        if (record->relativePath != id.relativePath || record->transferId != id.transferId ||
            record->size != id.totalSize || record->mtimeUnixSeconds != id.mtimeUnixSeconds)
            return common::Status::invalidArgument("persistent tree manifest identity mismatch");
        if (logicalComplete || !complete) {
            record->status = complete ? (fileStatus.isOk() ? core::tree::TreeFileStatus::Completed :
                core::tree::TreeFileStatus::Failed) : core::tree::TreeFileStatus::Transferring;
            record->error = fileStatus.isOk() ? "" : fileStatus.message();
        }
        if (complete && logicalComplete && fileStatus.isOk()) stats->completedThisRun.fetch_add(1);
        if (!complete && id.rangeId == 0) stats->dataTransferCount.fetch_add(1);
        return manifestWriter.markDirtyLocked();
    };

    config::FileTransferOptions transferOptions;
    transferOptions.resume=options.resume;transferOptions.bufferSize=options.bufferSize;
    transferOptions.checksumBackend=options.checksumBackend;
    transferOptions.hotPathCompression=options.hotPathCompression;
    if (upload && options.compressionMode == config::CompressionMode::Auto) {
        transferOptions.hotPathCompression.enabled = true;
        transferOptions.hotPathCompression.candidate = true;
        if (transferOptions.hotPathCompression.maxPayloadBytes == 0)
            transferOptions.hotPathCompression.maxPayloadBytes = options.bufferSize;
        if (compressionCodecs != 0) {
            auto& compression = transferOptions.hotPathCompression;
            compression.codecMask = compressionCodecs;
            if ((compressionCodecs & core::protocol::compressionCodecBit(compression.codec)) == 0)
                compression.codec = preferredCompressionCodec(compressionCodecs);
        }
    }
    PersistentTransferPolicy receiverPolicy;
    receiverPolicy.options.hotPathCompression.codecMask = compressionCodecs;
    receiverPolicy.options.checksumBackend = options.checksumBackend;
    receiverPolicy.options.manifestFlushPolicy = options.manifestFlushPolicy;
    receiverPolicy.options.manifestFlushIntervalChunks = options.manifestFlushIntervalChunks;
    receiverPolicy.options.finalVerifyPolicy = options.finalVerifyPolicy;
    receiverPolicy.options.commitSyncPolicy = options.commitSyncPolicy;
    receiverPolicy.options.preallocateMode = options.preallocateMode;
    receiverPolicy.options.fileIo = options.fileIo;
    receiverPolicy.rangeCheckpointBatchChunks = options.rangeCheckpointBatchChunks;
    receiverPolicy.performanceDownload = options.tcpDownloadPolicy == config::TcpDownloadPolicy::Performance;
    receiverPolicy.automaticTcpDownload = !upload && options.automaticTcpDownload;
    if (receiverPolicy.automaticTcpDownload && !options.resume) {
        receiverPolicy.tmpfsMode = options.tmpfsMode;
        receiverPolicy.autoTmpfsHandoff = options.autoTmpfsHandoff && expectedTotalFiles == 1 &&
            options.linkSetLinks <= 1 && !options.reconnectAttempt &&
            (!std::getenv("CPNETFLUX_RECEIVE_LOCALITY") ||
             std::string_view(std::getenv("CPNETFLUX_RECEIVE_LOCALITY")) == "off");
        if (choice.plan != TcpDownloadPlan::Compatible) {
            receiverPolicy.downloadChannels = channelCount;
            if (expectedTotalFiles == 1 &&
                std::all_of(channels.begin(), channels.end(), [](const auto& lane) {
                    return lane->control->acceptedPlan();
                })) receiverPolicy.downloadPlan = choice.plan;
            else stats->choice = {TcpDownloadPlan::Compatible,
                                  expectedTotalFiles != 1 ? "file-count" : "work-window-or-server"};
        }
        receiverPolicy.receiveHandoffIntervalBytes = options.receiveHandoffIntervalBytes;
        receiverPolicy.receiveHandoffReprobeIntervalBytes = options.receiveHandoffReprobeIntervalBytes;
    }
    receiverPolicy.experimentalMappedDownload = !upload && options.experimentalMappedDownload;
    receiverPolicy.limits.taskDeadline = options.transferDeadline;
    auto transactions = makePersistentTransferContext(receiverPolicy);
    PersistentTransferLimits transferLimits;
    transferLimits.taskDeadline = options.transferDeadline;
    workers.clear();
    bool candidates = false, group = false;
#ifdef __linux__
    if (!upload && options.automaticTcpDownload && !options.resume &&
        receiveCpus.empty() && channelCount > 1 && channelCount <= receive_locality::maxLanes &&
        options.dataTransport == DataTransport::Tcp && options.dataTlsMode == DataTlsMode::Off) {
        const auto* raw = std::getenv("CPNETFLUX_RECEIVE_LOCALITY");
        const std::string_view mode = raw ? raw : "off";
        if (mode != "off" && mode != "group" && mode != "first") {
            cancelAll();
            return common::Status::invalidArgument("CPNETFLUX_RECEIVE_LOCALITY must be off, group or first");
        }
        // Only a scheduling hint. Eligibility for mapped writes is still
        // determined by fstatfs on the actual file under its lease.
        struct statfs fs{};
        candidates = mode != "off" && ::statfs(options.destDir.c_str(), &fs) == 0 &&
                     fs.f_type == 0x01021994;
        group = mode == "group";
    }
#endif
    auto runLane = [&](std::uint32_t index, int node, unsigned count) {
            auto& channel = *channels[index];
            channel.endpoint.receiveCandidates = count;
            channel.endpoint.receiveStartNode = node;
#ifdef __linux__
            if (!receiveCpus.empty()) {
                cpu_set_t selected;
                CPU_ZERO(&selected);
                CPU_SET(receiveCpus[index], &selected);
                if (::sched_setaffinity(0, sizeof(selected), &selected) != 0) {
                    recordFailure(common::Status::systemError("bind mapped receive lane", errno));
                    return;
                }
            }
#endif
            channel.observed.phaseTiming = options.phaseTiming;
            channel.observed.memberWorkProfile.enabled = stats->memberWorkProfileEnabled && !upload;
            channel.observed.senderWorkProfile.enabled = stats->senderWorkProfileEnabled && upload;
            std::uint32_t laneAttempt = 0;
            auto recordTransferOutcome = [&](const common::Status& outcome) {
                if (outcome.isOk()) return;
                if (outcome.message().find("output already exists") != std::string::npos)
                    recordFileFailure(outcome);
                {
                    std::lock_guard<std::mutex> lock(failureMutex);
                    if (!options.dynamicFileScheduling && !firstFileFailure.isOk() &&
                        firstFileFailure.code() == outcome.code() &&
                        firstFileFailure.message() == outcome.message()) {
                        return;
                    }
                }
                recordFailure(outcome);
            };
            auto parseTerminalTelemetry = [&](const std::string& terminal,
                                               common::Status* controlStatus) {
                if (!options.dynamicFileScheduling || !controlStatus->isOk()) return;
                std::istringstream fields(terminal);
                std::string field;
                bool sawQueueHigh = false, sawQueueWait = false, sawScan = false;
                while (fields >> field) {
                    const auto separator = field.find('=');
                    if (separator == std::string::npos) continue;
                    const auto name = field.substr(0,separator);
                    const auto value = field.substr(separator+1);
                    if (name == "send_budget") {
                        if (value == "524288") channel.sendBudget = 524288;
                        if (value == "393216") channel.sendBudget = 393216;
                    } else if (name == "notsent_lowat") {
                        std::uint32_t lowat = 0;
                        const auto end = value.data() + value.size();
                        const auto parsed = std::from_chars(value.data(), end, lowat);
                        if (parsed.ec == std::errc() && parsed.ptr == end && lowat <= 262144)
                            channel.notSentLowat = lowat;
                    } else if (name == "split_data_frames" || name == "split_data_bytes" ||
                               name == "tail_enabled" || name == "tail_changes" || name == "tail_bytes") {
                        std::uint64_t frames = 0;
                        const auto end = value.data() + value.size();
                        const auto parsed = std::from_chars(value.data(), end, frames);
                        if (parsed.ec == std::errc() && parsed.ptr == end) {
                            if (name == "split_data_frames") channel.splitDataFrames = frames;
                            else if (name == "split_data_bytes") channel.splitDataBytes = frames;
                            else if (name == "tail_enabled") channel.tailEnabled = frames == 1;
                            else if (name == "tail_changes") channel.tailChanges = frames;
                            else channel.tailBytes = frames;
                        }
                    } else if (name == "queue_high_watermark") {
                        std::size_t parsed = 0;
                        auto result = std::from_chars(value.data(),value.data()+value.size(),parsed);
                        if (result.ec != std::errc() || result.ptr != value.data()+value.size() || parsed > 256) {
                            *controlStatus = common::Status::runtimeError("invalid remote queue telemetry"); break;
                        }
                        channel.remoteQueueHigh = parsed;
                        sawQueueHigh = true;
                    } else if (name == "queue_wait_seconds" || name == "scan_seconds") {
                        double parsed = 0;
                        auto result = std::from_chars(value.data(),value.data()+value.size(),parsed);
                        if (result.ec != std::errc() || result.ptr != value.data()+value.size() || !std::isfinite(parsed) || parsed < 0) {
                            *controlStatus = common::Status::runtimeError("invalid remote duration telemetry"); break;
                        }
                        if (name == "queue_wait_seconds") { channel.remoteQueueWait = parsed; sawQueueWait = true; }
                        else { channel.remoteScan = parsed; sawScan = true; }
                    }
                }
                if (controlStatus->isOk() && !(sawQueueHigh && sawQueueWait && sawScan))
                    *controlStatus = common::Status::runtimeError("dynamic server omitted directory telemetry");
            };
            auto reconnectLane = [&](bool reconnectControl) -> common::Status {
                if (reconnectControl) {
                    const auto controlPreparing = std::chrono::steady_clock::now();
                    channel.control->reset();
                    stats->laneControlReconnectCount.fetch_add(1);
                    const auto connectedStatus = ensureControlReadyWithStats(
                        channel.control, persistentOptions, stats,
                        index);
                    if (!connectedStatus.isOk()) return connectedStatus;
                    std::uint32_t actualWindow = 1, actualChannels = 1, acceptedCodecs = 0;
                    auto capability = channel.control->negotiatePersistent(
                        dispatchWindow, channelCount, options.checksumAlgorithm, options.resume,
                        options.dataTlsMode, &actualWindow, &actualChannels,
                        options.dynamicFileScheduling, options.linkSetLinks,
                        options.linkSetCapabilityBits, options.dataTransport, options.dataFrameBytes,
                        compressionCodecs, &acceptedCodecs);
                    if (!capability.isOk()) return capability.status();
                    if (!capability.value() || actualWindow != dispatchWindow ||
                        actualChannels != channelCount || acceptedCodecs != compressionCodecs) {
                        return common::Status::runtimeError(
                            "persistent lane control reconnect negotiation failed");
                    }
                    channel.reconnectControlPrepareSeconds += std::chrono::duration<double>(
                        std::chrono::steady_clock::now() - controlPreparing).count();
                }
                auto data = prepareData(channel, index);
                if (!data.isOk()) return data.status();
                const auto configured = data.value().configureDataFrameBytes(options.dataFrameBytes);
                if (!configured.isOk()) return configured;
                {
                    std::lock_guard<std::mutex> lock(channel.dataMutex);
                    channel.data = std::move(data.value());
                    observeLaneConnection(channel.endpoint, channel.control->socketFd(), channel.data);
                }
                channel.dataConnected = true;
                ++channel.dataConnectCount;
                return common::Status::ok();
            };
            for (;;) {
                config::FileTransferOptions attemptOptions = transferOptions;
                attemptOptions.resume = options.resume || laneAttempt != 0;
                attemptOptions.reconnectAttempt = laneAttempt;
                std::string terminal;
                common::Status controlStatus;
                std::atomic<bool> dataFinished{false};
                bool controlInterruptedData = false;
                std::promise<void> controlDone;
                auto controlCompleted = controlDone.get_future();
                // The terminal reader owns this control socket until joined below.
                std::thread terminalReader([&] {
                    controlStatus = channel.control->waitTransferComplete({}, &terminal);
                    if (!controlStatus.isOk()) {
                        std::lock_guard<std::mutex> lock(channel.dataMutex);
                        if (!dataFinished.load(std::memory_order_acquire) && channel.data.valid()) {
                            controlInterruptedData = true;
                            channel.data.shutdown();
                        }
                    }
                    controlDone.set_value();
                });
                common::Status transferStatus = upload
                    ? sendPersistentTree(&channel.data, options.sourceDir, channel.files,
                        &channel.observed, callback, dispatchWindow, index, channelCount, ready.get(),
                        &attemptOptions, !options.dynamicFileScheduling, options.reconnectAttempts, transferLimits, &directoryTransfer)
                    : receivePersistentTree(&channel.data, options.destDir, true, options.sourceDir,
                        &channel.observed, callback, dispatchWindow, index, channelCount,
                        channel.expectedFileCount, options.dynamicFileScheduling,
                        attemptOptions.resume, transactions, ready.get(), options.reconnectAttempts, &directoryTransfer);
                dataFinished.store(true, std::memory_order_release);
                {
                    std::lock_guard<std::mutex> lock(channel.dataMutex);
                    addRdmaTransportStats(&channel.rdmaTransport, channel.data.rdmaStats());
                    channel.endpoint.tcpReceiveBufferBytes = channel.data.tcpReceiveBufferBytes();
                    channel.endpoint.tcpExactRead = channel.data.tcpExactReadStats();
                    observeLastIncoming(channel.endpoint, channel.data);
                    channel.data = FramedDataSocket{};
                }
                const auto waiting = std::chrono::steady_clock::now();
                if (!transferStatus.isOk() &&
                    transferStatus.code() != common::StatusCode::TransportError)
                    channel.control->cancel();
                const bool terminalTimedOut =
                    controlCompleted.wait_for(std::chrono::seconds(60)) != std::future_status::ready;
                if (terminalTimedOut)
                    channel.control->cancel();
                terminalReader.join();
                if (terminalTimedOut)
                    controlStatus = common::Status::transportError(
                        "persistent directory terminal reply timed out", ETIMEDOUT);
                channel.controlWaitSeconds += std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - waiting).count();
                if (controlInterruptedData &&
                    transferStatus.code() == common::StatusCode::TransportError &&
                    controlStatus.code() == common::StatusCode::TransportError)
                    transferStatus = controlStatus;
                if (!controlStatus.isOk() &&
                    controlStatus.message().find("output already exists") != std::string::npos) {
                    channel.status = controlStatus;
                    recordTransferOutcome(channel.status);
                    break;
                }
                const bool transferCanResume = transferStatus.isOk() ||
                    transferStatus.code() == common::StatusCode::TransportError;
                const bool transportDisconnected =
                    transferStatus.code() == common::StatusCode::TransportError ||
                    controlStatus.code() == common::StatusCode::TransportError;
                const bool committedOutputIntegrityFailure = !controlStatus.isOk() &&
                    controlStatus.message().find("committed output ") != std::string::npos;
                const common::Status transferOrControlStatus = committedOutputIntegrityFailure
                    ? controlStatus : (transferStatus.isOk() ? controlStatus : transferStatus);
                if (recoveryBudget && recoveryBudget->exhausted() &&
                    recoveryBudget->used() != 0 &&
                    transferStatus.message() == "work retry limit exceeded") {
                    channel.status = reconnectBudgetExhausted(transferOrControlStatus);
                    recordTransferOutcome(channel.status);
                    break;
                }
                // Reattaching a lane is safe only when the data operation itself
                // failed. If data completed but its final control reply was lost,
                // use the outer retry with a fresh batch identity.
                const bool retryEligible = options.dynamicFileScheduling && transferCanResume &&
                    transportDisconnected && !committedOutputIntegrityFailure &&
                    transferStatus.code() == common::StatusCode::TransportError;
                const bool canRetryWithoutBudget =
                    !recoveryBudget && laneAttempt < options.reconnectAttempts;
                if (retryEligible && (recoveryBudget || canRetryWithoutBudget)) {
                    if (recoveryBudget && !recoveryBudget->tryConsume()) {
                        channel.status = reconnectBudgetExhausted(transferOrControlStatus);
                        recordTransferOutcome(channel.status);
                        break;
                    }
                    ++laneAttempt;
                    channel.localRecoveryAttempts = laneAttempt;
                    stats->laneLocalRecoveryCount.fetch_add(1);
                    const bool reconnectControl =
                        controlStatus.code() == common::StatusCode::TransportError;
                    auto reconnected = reconnectLane(reconnectControl);
                    if (!reconnected.isOk()) {
                        channel.status = reconnected;
                        recordTransferOutcome(channel.status);
                        break;
                    }
                    continue;
                }
                parseTerminalTelemetry(terminal, &controlStatus);
                channel.status = committedOutputIntegrityFailure ? controlStatus :
                    (transferStatus.isOk() ? controlStatus : transferStatus);
                if (channel.status.isOk() && !controlStatus.isOk()) channel.status = controlStatus;
                if (!channel.status.isOk()) recordTransferOutcome(channel.status);
                break;
            }
    };
    if (candidates) {
        if (int error = receive_locality::run(channelCount, group, runLane)) {
            cancelAll();
            return common::Status::systemError("start receiver candidates", error);
        }
    } else {
        for (std::uint32_t index = 0; index < channelCount; ++index) {
            workers.emplace_back([&, index] {
                const int node = options.phaseTiming && !upload ? receive_locality::currentNode() : -1;
                runLane(index, node, 0);
            });
        }
        for (auto& worker : workers) worker.join();
    }
    for (const auto& channel : channels)
        stats->controlPrepareSeconds += channel->reconnectControlPrepareSeconds;

    stats->laneEndpoints.clear();
    stats->persistentLaneIds.clear();
    for (std::uint32_t index = 0; index < options.linkSetLinks; ++index) {
        stats->persistentLaneIds.push_back("link" + std::to_string(index));
    }
    stats->persistentLaneRangeCompletions.assign(options.linkSetLinks, 0);
    std::uint64_t transferredBytes = 0, wireBytes = 0;
    // Recompute after workers finish so lane-local reconnects are included.
    stats->persistentDataConnectCount = 0;
    double completeWaitSeconds = 0;
    std::uint32_t pendingHighWatermark = 0;
    std::uint64_t payloadPipelineBudgetBytes = 0, payloadPipelineHighWatermarkBytes = 0;
    std::uint64_t payloadPipelineProducerWaits = 0, payloadPipelineConsumerWaits = 0;
    for (std::size_t index = 0; index < channels.size(); ++index) {
        const auto& channel = channels[index];
        auto endpoint = channel->endpoint;
        endpoint.channelIndex = index;
        endpoint.laneIndex = index % options.linkSetLinks;
        endpoint.dataConnections = channel->dataConnectCount;
        stats->laneEndpoints.push_back(std::move(endpoint));
        stats->persistentDataConnectCount += channel->dataConnectCount;
        addRdmaTransportStats(&stats->rdmaTransport, channel->rdmaTransport);
        stats->resumeSkippedBytes += channel->observed.skippedBytes;
        stats->receiverRangeCheckpointBatchChunks = std::max(stats->receiverRangeCheckpointBatchChunks,
            channel->observed.receiverRangeCheckpointBatchChunks);
        stats->queueWaitSeconds += upload ? channel->observed.queueWaitSeconds : channel->remoteQueueWait;
        if (!upload && options.dynamicFileScheduling)
            stats->scanSeconds = std::max(stats->scanSeconds.value_or(0),channel->remoteScan);
        stats->queueHighWatermark = std::max(stats->queueHighWatermark,channel->remoteQueueHigh);
        stats->frameBackpressureLanes += channel->notSentLowat != 0;
        stats->boundedSendLanes += channel->sendBudget != 0;
        stats->maxSendBudget = std::max(stats->maxSendBudget, channel->sendBudget);
        stats->maxNotSentLowat = std::max(stats->maxNotSentLowat, channel->notSentLowat);
        stats->splitDataFrames += channel->splitDataFrames;
        stats->splitDataBytes += channel->splitDataBytes;
        // Queue snapshots are cumulative across lanes. Never sum them.
        stats->tailEnabled |= channel->tailEnabled;
        stats->tailChanges = std::max(stats->tailChanges, channel->tailChanges);
        stats->tailBytes = std::max(stats->tailBytes, channel->tailBytes);
        stats->fileTimings.insert(stats->fileTimings.end(),channel->observed.fileTimings.begin(),channel->observed.fileTimings.end());
        if (stats->memberWorkProfileEnabled && !upload)
            stats->memberWorkProfiles.push_back(std::move(channel->observed.memberWorkProfile));
        if (stats->senderWorkProfileEnabled && upload)
            stats->senderWorkProfiles.push_back(std::move(channel->observed.senderWorkProfile));
        stats->verifiedChunkCrcs.insert(stats->verifiedChunkCrcs.end(),
            channel->observed.verifiedChunkCrcs.begin(), channel->observed.verifiedChunkCrcs.end());
        stats->verifiedFileMetadata.insert(stats->verifiedFileMetadata.end(),
            channel->observed.verifiedFileMetadata.begin(), channel->observed.verifiedFileMetadata.end());
        const auto laneIndex = index % options.linkSetLinks;
        if (laneIndex < stats->persistentLaneRangeCompletions.size()) {
            stats->persistentLaneRangeCompletions[laneIndex] += channel->observed.rangeCompletions;
        }
        transferredBytes += channel->observed.payloadBytes;
        stats->planStats.add(channel->observed.planStats);
        stats->bufferedTmpfsBytes += channel->observed.bufferedTmpfsBytes;
        stats->workerReadvBytes += channel->observed.workerReadvBytes;
        stats->handoffReadvBytes += channel->observed.handoffReadvBytes;
        stats->handoffCopyBytes += channel->observed.handoffCopyBytes;
        stats->poolReadvBytes += channel->observed.poolReadvBytes;
        wireBytes += channel->observed.wireBytes;
        stats->compressionAttempts.fetch_add(channel->observed.runtime.compressionAttempts);
        stats->compressedFrames.fetch_add(channel->observed.runtime.compressedFrames);
        stats->rawFallbackFrames.fetch_add(channel->observed.runtime.rawFallbackFrames);
        stats->compressionFailures.fetch_add(channel->observed.runtime.compressionFailures);
        stats->decompressionFailures.fetch_add(channel->observed.runtime.decompressionFailures);
        stats->compressedLogicalBytes.fetch_add(channel->observed.runtime.compressedLogicalBytes);
        stats->compressedWireBytes.fetch_add(channel->observed.runtime.compressedWireBytes);
        for (std::size_t codec = 0; codec < core::protocol::kCompressionCodecCount; ++codec)
            stats->codecFrames[codec].fetch_add(channel->observed.runtime.codecFrames[codec]);
        for (std::size_t reason = 0; reason < core::io::kCompressionReasonCount; ++reason)
            stats->adaptiveFileReasons[reason].fetch_add(
                channel->observed.runtime.adaptiveFileReasons[reason]);
        stats->compressionSwitches.fetch_add(channel->observed.runtime.compressionSwitches);
        stats->compressionWorkersObserved.store(std::max<std::uint64_t>(
            stats->compressionWorkersObserved.load(), channel->observed.compressionWorkersObserved));
        stats->compressionMaxInFlightJobsObserved.store(std::max<std::uint64_t>(
            stats->compressionMaxInFlightJobsObserved.load(),
            channel->observed.compressionMaxInFlightJobsObserved));
        stats->compressionMaxInFlightBytesObserved.store(std::max<std::uint64_t>(
            stats->compressionMaxInFlightBytesObserved.load(),
            channel->observed.compressionMaxInFlightBytesObserved));
        completeWaitSeconds += channel->observed.completeWaitSeconds + channel->controlWaitSeconds;
        pendingHighWatermark = std::max(pendingHighWatermark,
            channel->observed.pendingHighWatermark);
        payloadPipelineBudgetBytes = std::max(payloadPipelineBudgetBytes,
            channel->observed.payloadPipelineBudgetBytes);
        payloadPipelineHighWatermarkBytes = std::max(payloadPipelineHighWatermarkBytes,
            channel->observed.payloadPipelineHighWatermarkBytes);
        payloadPipelineProducerWaits += channel->observed.payloadPipelineProducerWaits;
        payloadPipelineConsumerWaits += channel->observed.payloadPipelineConsumerWaits;
    }
    if (!upload) {
        const auto publishedFiles = persistentTreePublishedFiles(transactions);
        stats->verifiedFileMetadata.insert(stats->verifiedFileMetadata.end(),
            publishedFiles.begin(), publishedFiles.end());
    }
    stats->transferredBytes.fetch_add(transferredBytes);
    if (options.reconnectAttempt != 0) stats->recoveryPayloadBytes += transferredBytes;
    stats->wireBytes.fetch_add(wireBytes);
    stats->completeWaitSeconds += completeWaitSeconds;
    stats->pendingHighWatermark = pendingHighWatermark;
    stats->payloadPipelineBudgetBytes = payloadPipelineBudgetBytes;
    stats->payloadPipelineHighWatermarkBytes = payloadPipelineHighWatermarkBytes;
    stats->payloadPipelineProducerWaits = payloadPipelineProducerWaits;
    stats->payloadPipelineConsumerWaits = payloadPipelineConsumerWaits;
    if (ready) stats->queueHighWatermark = ready->highWatermark();

    common::Status result;
    {
        std::lock_guard<std::mutex> lock(failureMutex);
        const bool targetConflict = !firstFileFailure.isOk() &&
            firstFileFailure.message().find("output already exists") != std::string::npos;
        const bool spaceFailure = firstFileFailure.errorNumber() == EDQUOT ||
                                  firstFileFailure.errorNumber() == ENOSPC;
        result = targetConflict || spaceFailure || firstFailure.isOk() ? firstFileFailure : firstFailure;
    }
    checkpoint::OptionalManifestTimer finalReconcile(
        stats->treeManifestProfileEnabled ? &stats->treeManifestFinalReconcileSeconds : nullptr);
    {
        // Producers have stopped. The snapshot worker still owns disk writes,
        // so final sorting/failure reconciliation uses the same state mutex.
        std::lock_guard<std::mutex> lock(manifestMutex);
        if (!upload) {
            if (result.isOk() && expectedTotalFiles != kUnknownPersistentFileCount &&
                manifest->files.size() != expectedTotalFiles)
                result = common::Status::invalidArgument("persistent download file count mismatch");
            std::sort(manifest->files.begin(), manifest->files.end(),
                [](const auto& left, const auto& right) { return left.relativePath < right.relativePath; });
        }
        if (!result.isOk()) {
            for (auto& directory : manifest->directories) {
                if (directory.status == core::tree::TreeFileStatus::Transferring) {
                    directory.status = core::tree::TreeFileStatus::Failed;
                    directory.error = result.message();
                }
            }
            for (auto& file : manifest->files) {
                if (file.status == core::tree::TreeFileStatus::Transferring) {
                    file.status = core::tree::TreeFileStatus::Failed;
                    file.error = result.message();
                }
            }
        }
        (void)manifestWriter.markDirtyLocked();
    }
    finalReconcile.stop();
    checkpoint::OptionalManifestTimer finishBarrier(
        stats->treeManifestProfileEnabled ? &stats->treeManifestFinishBarrierSeconds : nullptr);
    const auto saved = manifestWriter.finish();
    finishBarrier.stop();
    if (stats->treeManifestProfileEnabled) {
        stats->treeManifestCallbackWaitIntervals += callbackWaits.size();
        auto blocking = core::tree::measureTreeManifestBlocking(std::move(callbackWaits),
                                                               std::move(writerProfile.snapshotHolds));
        if (!blocking.isOk()) return blocking.status();
        stats->treeManifestProfileTruncated |= writerProfile.truncated;
        stats->treeManifestSnapshotCopyRecords += writerProfile.snapshotCopyRecords;
        stats->treeManifestSnapshotCopySeconds += writerProfile.snapshotCopySeconds;
        stats->treeManifestSnapshotDestroySeconds += writerProfile.snapshotDestroySeconds;
        stats->treeManifestCallbackWaitUnionSeconds += blocking.value().callbackWaitUnionSeconds;
        stats->treeManifestSnapshotHoldUnionSeconds += blocking.value().snapshotHoldUnionSeconds;
        stats->treeManifestCallbackWaitOnSnapshotUnionSeconds += blocking.value().callbackWaitOnSnapshotUnionSeconds;
    }
    const auto writes = manifestWriter.stats();
    stats->treeManifestWrites.generation += writes.generation;
    stats->treeManifestWrites.persistedGeneration += writes.persistedGeneration;
    stats->treeManifestWrites.snapshots += writes.snapshots;
    stats->treeManifestWrites.serializedBytes += writes.serializedBytes;
    stats->treeManifestWrites.writeSeconds += writes.writeSeconds;
    stats->treeManifestWrites.stateLockWaitSeconds += writes.stateLockWaitSeconds;
    if (!saved.isOk()) return saved;
    if (globalScheduler) {
        const auto summaryStatus = writeGlobalSchedulerSummary(
            globalScheduler.get(), *manifest, *stats, TreeSchedulerSummaryCounts{}, result, persistentStarted);
        if (!summaryStatus.isOk()) return summaryStatus;
    }
    return result;
}


common::Status tryRecoveringPersistentDirectory(const config::TreeTransferOptions& options,
    core::tree::TreeManifest* manifest, const std::string& manifestPath, TreeRunStats* stats,
    bool upload, bool* used, ControlClient* connected = nullptr) {
    std::optional<TcpSourcePortPlan> loadedSourcePlan;
    if (!options.tcpDataSourcePortPlan.empty()) {
        if (upload || options.dataTransport!=DataTransport::Tcp || options.linkSetLinks!=1 ||
            options.localBindAddresses.size()!=1 || options.peerAddresses.size()>1)
            return common::Status::invalidArgument("TCP source port plan requires single-link IPv4 TCP download");
        auto loaded=TcpSourcePortPlan::load(options.tcpDataSourcePortPlan,
            localBindAddressFor(options,0),peerAddressFor(options,0),std::max(options.fileParallelism,options.linkSetLinks));
        if (!loaded.isOk()) return loaded.status();
        loadedSourcePlan=std::move(loaded.value());
        stats->tcpSourcePlanSnapshotSha=loadedSourcePlan->snapshotSha();
    }
    const auto* sourcePlan=loadedSourcePlan?&*loadedSourcePlan:nullptr;
    if (options.reconnectAttempts == 0) {
        auto status = tryPersistentDirectory(options, manifest, manifestPath, stats, upload, used, connected,nullptr,nullptr,sourcePlan);
        if (status.code() == common::StatusCode::TransportError ||
            status.message() == "work retry limit exceeded")
            return reconnectBudgetExhausted(status);
        if (status.isOk() && !*used)
            return common::Status::invalidArgument("V3 persistent tree executor was not selected");
        return status;
    }
    if (!persistentEligible(options) || !options.dynamicFileScheduling ||
        options.checksumAlgorithm == checksum::ChecksumAlgorithm::None)
        return common::Status::invalidArgument("automatic reconnect requires persistent dynamic scheduling with checksums");
    RecoveryBudget recoveryBudget(options.reconnectAttempts, &stats->recoveryBudgetUsed);
    config::TreeTransferOptions attemptOptions = options;
    std::string previousBatch;
    common::Status status;
    for (std::uint32_t attempt = 0;; ++attempt) {
        if (options.transferDeadline && std::chrono::steady_clock::now() >= *options.transferDeadline)
            return common::Status::runtimeError("transfer total deadline exceeded");
        stats->reconnectAttempts = attempt;
        stats->connectionEpoch = attempt + 1;
        attemptOptions.reconnectAttempt = attempt;
        if (attempt != 0) {
            if (connected) { connected->reset(); connected = nullptr; }
            stats->controlReconnectCount.fetch_add(options.fileParallelism);
            ControlClient reconciliation;
            status = ensureControlReadyWithStats(&reconciliation, attemptOptions, stats);
            if (status.isOk() && !previousBatch.empty()) {
                for (;;) {
                    auto drained = reconciliation.batchDrained(previousBatch, upload,
                        upload ? options.destDir : options.sourceDir);
                    if (!drained.isOk()) { status = drained.status(); break; }
                    if (drained.value()) break;
                    if (options.transferDeadline && std::chrono::steady_clock::now() >= *options.transferDeadline) {
                        status = common::Status::runtimeError("transfer total deadline exceeded waiting for old batch");
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
            attemptOptions.resume = true;
            if (status.isOk()) status = upload
                ? preflightUploadResume(attemptOptions, manifest, manifestPath, stats->treeManifestSerializer)
                : preflightDownloadResume(attemptOptions, manifest, manifestPath, stats, &reconciliation);
            if (status.isOk() && upload) {
                // Replay every identity, including uncertain FILE_RESULT. The receiver
                // must verify committed output/checkpoint before returning no missing bytes.
                for (auto& file : manifest->files) {
                    file.status = core::tree::TreeFileStatus::Pending;
                    file.error.clear();
                }
                status = saveManifest(manifest, manifestPath, stats->treeManifestSerializer);
            }
        }
        if (status.isOk())
            status = tryPersistentDirectory(attemptOptions, manifest, manifestPath, stats,
                                             upload, used, connected, &previousBatch,
                                             &recoveryBudget,sourcePlan);
        if (status.isOk() || status.code() != common::StatusCode::TransportError) return status;
        if (!recoveryBudget.tryConsume())
            return reconnectBudgetExhausted(status);
        if (options.schedulerMode == config::TreeSchedulerMode::Global) {
            auto paths = schedulerMetricsPaths(options, manifestPath, upload ? "upload" : "download");
            if (!paths.isOk()) return paths.status();
            for (const auto& path : {paths.value().summaryCsv, paths.value().eventsJsonl, paths.value().samplesCsv}) {
                std::error_code error;
                if (!std::filesystem::exists(path, error)) {
                    if (error) return common::Status::runtimeError("cannot inspect scheduler attempt evidence");
                    continue;
                }
                std::filesystem::copy_file(path, path + ".attempt-" + std::to_string(attempt),
                    std::filesystem::copy_options::overwrite_existing, error);
                if (error) return common::Status::runtimeError("cannot preserve scheduler attempt evidence");
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        status = common::Status::ok();
    }
    return status;
}

}  // namespace




common::Status runOnlineTreeUploadClient(const config::TreeTransferOptions& input) {
    using common::Status;
    using Clock = std::chrono::steady_clock;
    if (input.authMode != "token" || input.tls.mode != TlsMode::Required ||
        input.dataTlsMode != DataTlsMode::Required || input.dataTransport != DataTransport::Tcp ||
        input.connections != 1 || input.fileParallelism != 1 || input.linkSetLinks != 1 ||
        !input.reuseDataSession || input.resume || input.reconnectAttempts != 0 || input.siteManaged ||
        input.compressionMode != config::CompressionMode::Off || input.hotPathCompression.enabled ||
        input.schedulerMode != config::TreeSchedulerMode::Off || input.dataFrameBytes != 65532 ||
        input.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c || input.destDir.empty()) {
        return Status::invalidArgument("online batches require one V3 TCP lane, token, TLS and CRC32C");
    }
    constexpr std::uint32_t window = 2;
    constexpr std::uint64_t batchLimit = 70ULL << 20;
    constexpr std::uint32_t fileLimit = 8192;
    auto options = input;
    const auto started = Clock::now();
    options.transferDeadline = started + std::chrono::seconds(60);
    ControlClient control;
    if (auto status = ensureControlReady(&control, options); !status.isOk()) return status;
    std::uint32_t acceptedWindow, acceptedChannels;
    auto accepted = control.negotiatePersistent(window, 1, options.checksumAlgorithm, false,
        options.dataTlsMode, &acceptedWindow, &acceptedChannels);
    if (!accepted.isOk()) return accepted.status();
    if (!accepted.value() || acceptedWindow != window || acceptedChannels != 1)
        return Status::invalidArgument("server rejected online V3 configuration");
    auto port = control.epsv();
    if (!port.isOk()) return port.status();
    std::uint32_t remoteFiles, channelFiles;
    auto begin = control.startDirectory(true, options.destDir, 0, 1, 0, &remoteFiles, &channelFiles);
    if (!begin.isOk()) return begin;
    const auto dataStarted = Clock::now();
    auto connected = connectFramedDataSocket(peerAddressFor(options, 0).c_str(), port.value(),
        options.dataTlsMode, options.tls, tlsIdentityFor(options).c_str(), options.transferDeadline,
        localBindAddressFor(options, 0), options.dataTransport);
    if (!connected.isOk()) return connected.status();
    auto& data = connected.value();
    const auto dataReady = Clock::now();
    if (!data.tlsEnabled()) return Status::runtimeError("online V3 data TLS unavailable");

    DynamicFileQueue leases(std::vector<WorkItem>{}, 1, window, window);
    std::uint32_t offered = 0;
    auto next = [&]() -> common::Result<std::optional<PersistentFileIdentity>> {
        std::string line;
        while (line.size() < 48) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                *options.transferDeadline - Clock::now()).count();
            if (left <= 0) return Status::runtimeError("online batch deadline exceeded");
            pollfd fd{STDIN_FILENO, POLLIN, 0};
            const auto ready = ::poll(&fd, 1, static_cast<int>(left));
            if (ready < 0 && errno == EINTR) continue;
            if (ready <= 0) return Status::runtimeError("online batch input timed out");
            char ch;
            const auto n = ::read(STDIN_FILENO, &ch, 1);
            if (n < 0 && errno == EINTR) continue;
            if (n != 1) return Status::invalidArgument("online batch input closed before END");
            if (ch == '\n') break;
            line.push_back(ch);
        }
        if (line == "END" && offered > 0) return std::optional<PersistentFileIdentity>{};
        const auto expected = "batch-" + std::to_string(offered) + ".bacsfx";
        if (line != expected || offered >= fileLimit)
            return Status::invalidArgument("online batch name or order differs from the next expected batch");
        const auto path = std::filesystem::path(options.sourceDir) / line;
        struct stat info{};
        if (::lstat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode) || info.st_size <= 0 ||
            static_cast<std::uint64_t>(info.st_size) > batchLimit)
            return Status::invalidArgument("invalid or oversized online batch source");
        ++offered;
        return std::optional<PersistentFileIdentity>{PersistentFileIdentity{
            offered, offered, static_cast<std::uint64_t>(info.st_size), line, generateTransferId(),
            options.chunkSize, info.st_mtim.tv_sec, options.checksumAlgorithm, {}}};
    };
    auto receipt = [](const PersistentFileIdentity& id, const Status& status, bool complete) {
        if (!complete || !status.isOk()) return status;
        std::cout << "OK " << id.relativePath << ' ' << id.totalSize << std::endl;
        return std::cout ? Status::ok() : Status::runtimeError("online batch receipt output failed");
    };
    PersistentTreeStats stats;
    config::FileTransferOptions transfer;
    transfer.chunkSize = options.chunkSize;
    transfer.bufferSize = options.bufferSize;
    transfer.checksumAlgorithm = options.checksumAlgorithm;
    transfer.checksumBackend = options.checksumBackend;
    transfer.fileIo = options.fileIo;
    const PersistentDirectoryTransfer directories;
    auto sent = sendPersistentTree(&data, options.sourceDir, {}, &stats, receipt, window,
        0, 1, &leases, &transfer, false, 0, {}, &directories, next);
    if (!sent.isOk()) return sent;
    data = FramedDataSocket{};
    const auto waiting = Clock::now();
    const auto terminal = control.waitTransferComplete();
    if (!terminal.isOk()) return terminal;
    if (stats.files != offered) return Status::runtimeError("online V3 receipt count differs from admitted files");
    std::cout << std::setprecision(12)
              << "DONE " << stats.files << ' ' << stats.bytes << ' ' << stats.wireBytes
              << " 1 1 " << std::chrono::duration<double>(dataStarted - started).count()
              << ' ' << std::chrono::duration<double>(dataReady - dataStarted).count()
              << ' ' << std::chrono::duration<double>(Clock::now() - waiting).count()
              << std::endl;
    return std::cout ? Status::ok() : Status::runtimeError("online V3 terminal output failed");
}

common::Status runTreeUploadClient(const config::TreeTransferOptions& inputOptions) {
    const auto startedAt = std::chrono::steady_clock::now();
    const auto summaryPath = summaryPathModeFromEnvironment();
    if (!summaryPath.isOk()) return summaryPath.status();
    const auto serializer = treeManifestSerializerFromEnvironment();
    if (!serializer.isOk()) return serializer.status();
    const auto manifestProfile = treeManifestProfileFromEnvironment();
    if (!manifestProfile.isOk()) return manifestProfile.status();
    const auto memberProfile = memberWorkProfileFromEnvironment();
    if (!memberProfile.isOk()) return memberProfile.status();
    const auto senderProfile = senderWorkProfileFromEnvironment();
    if (!senderProfile.isOk()) return senderProfile.status();
    auto options = inputOptions;
    if (options.reconnectAttempts > 0 && options.transferTimeoutMs == 0) options.transferTimeoutMs = 300000;
    if (options.transferTimeoutMs != 0)
        options.transferDeadline = startedAt + std::chrono::milliseconds(options.transferTimeoutMs);
    const std::string manifestPath = core::tree::treeManifestPathForUpload(options.sourceDir);
    core::tree::TreeManifest manifest;
    std::optional<double> scanSeconds;
    if (options.resume) {
        auto loaded = core::tree::loadTreeManifest(manifestPath);
        if (!loaded.isOk()) {
            return loaded.status();
        }
        manifest = loaded.value();
        auto directories = core::tree::scanLocalDirectories(options.sourceDir);
        if (!directories.isOk()) return directories.status();
        if (manifest.version == 1) {
            manifest.version = core::tree::kTreeManifestSchemaVersion;
            for (const auto& path : directories.value()) manifest.directories.push_back({path,generateTransferId()});
        } else {
            std::vector<std::string> prior;
            for (const auto& d : manifest.directories) prior.push_back(d.relativePath);
            std::sort(prior.begin(),prior.end());
            if (prior != directories.value()) return common::Status::invalidArgument("upload source directory set changed");
        }
        if (manifest.mode != core::tree::TreeTransferMode::Upload ||
            manifest.rootLogicalPath != options.sourceDir ||
            manifest.checksumAlgorithm != options.checksumAlgorithm) {
            return common::Status::invalidArgument("tree upload manifest does not match request");
        }
    } else {
        const auto scanStarted = std::chrono::steady_clock::now();
        auto files = persistentEligible(options) ? scanPersistentTree(options.sourceDir)
                                                 : core::tree::scanLocalTree(options.sourceDir);
        scanSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now()-scanStarted).count();
        if (!files.isOk()) {
            return files.status();
        }
        manifest.mode = core::tree::TreeTransferMode::Upload;
        manifest.rootLogicalPath = options.sourceDir;
        manifest.checksumAlgorithm = options.checksumAlgorithm;
        manifest.createdAtUnixNanos = checkpoint::nowUnixNanos();
        manifest.updatedAtUnixNanos = manifest.createdAtUnixNanos;
        for (const auto& file : files.value()) {
            manifest.files.push_back(core::tree::TreeFileRecord{
                file.relativePath, file.size, file.mtimeUnixSeconds, generateTransferId(),
                core::tree::TreeFileStatus::Pending, ""});
        }
        auto directories = core::tree::scanLocalDirectories(options.sourceDir);
        if (!directories.isOk()) return directories.status();
        for (const auto& path : directories.value()) manifest.directories.push_back({path,generateTransferId()});
        const common::Status saveStatus = saveManifest(&manifest, manifestPath, serializer.value());
        if (!saveStatus.isOk()) {
            return saveStatus;
        }
    }

    TreeRunStats persistentStats;
    persistentStats.summaryPathMode = summaryPath.value();
    persistentStats.treeManifestSerializer = serializer.value();
    persistentStats.treeManifestProfileEnabled = manifestProfile.value();
    persistentStats.memberWorkProfileEnabled = memberProfile.value();
    persistentStats.senderWorkProfileEnabled = senderProfile.value();
    persistentStats.scanSeconds = scanSeconds;
    if (options.resume) {
        const auto preflight = preflightUploadResume(options, &manifest, manifestPath, persistentStats.treeManifestSerializer);
        if (!preflight.isOk())
            return emitTreeSummary("tree_upload_complete", "upload", preflight, options,
                                   manifest, persistentStats, startedAt);
    }
    bool usedPersistent = false;
    auto persistentStatus = tryRecoveringPersistentDirectory(options, &manifest, manifestPath,
        &persistentStats, true, &usedPersistent);
    return emitTreeSummary("tree_upload_complete", "upload", persistentStatus, options,
                           manifest, persistentStats, startedAt);
}

common::Status configureExperimentalDownloadWrite(config::TreeTransferOptions& options, std::string_view backend) {
    options.experimentalMappedDownload = false;
    if (backend.empty() || backend == "pwrite") return common::Status::ok();
    if (backend != "mmap")
        return common::Status::invalidArgument("experimental download write must be pwrite or mmap");
    const auto setting = [](const char* key, const char* expected, bool required = false) {
        const auto* value = std::getenv(key);
        return value ? std::string_view(value) == expected : !required;
    };
    const bool mappedEightLanes = options.connections == 8 &&
        options.dataTlsMode == DataTlsMode::Off &&
        (setting("CPNETFLUX_TCP_RECEIVE_BUFFER_BYTES", "1048576-eight-lane", true) ||
         setting("CPNETFLUX_TCP_RECEIVE_BUFFER_BYTES", "2097152-eight-lane", true));
    const bool mappedTenLanes = options.connections == 10 &&
        options.rangeCheckpointBatchChunks == 256 && options.dataTlsMode == DataTlsMode::Off &&
        setting("CPNETFLUX_TCP_RECEIVE_BUFFER_BYTES", "1048576-ten-lane", true);
    if ((!mappedEightLanes && !mappedTenLanes && options.connections != 4) ||
        options.fileParallelism != options.connections || options.linkSetLinks != 1 ||
        options.controlReuseMode != config::ControlReuseMode::Worker || !options.reuseDataSession ||
        options.dataTransport != DataTransport::Tcp ||
        options.compressionMode != config::CompressionMode::Off || options.hotPathCompression.enabled ||
        options.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c ||
        options.fileIo.backend != storage::FileIoBackendKind::Posix ||
        options.fileIo.posixWriteStrategy != storage::PosixWriteStrategy::Direct || options.fileIo.bufferSize ||
        options.preallocateMode != storage::PreallocateMode::Off ||
        options.commitSyncPolicy != session::CommitSyncPolicy::None ||
        !setting("CPNETFLUX_RECEIVER_PAYLOAD_EXECUTION", "inline", true) ||
        !setting("CPNETFLUX_STAGE_READ_CONCURRENCY", "0") ||
        !setting("CPNETFLUX_STAGE_WRITE_CONCURRENCY", "0") ||
        !setting("CPNETFLUX_RECEIVER_WRITE_BATCH", "1") ||
        !setting("CPNETFLUX_RANGE_DIRECT_WRITE", "parallel"))
        return common::Status::invalidArgument("experimental download write requires supported inline TCP POSIX direct lanes, worker control reuse, CRC32C, no stage workers, buffers, compression, preallocation or sync");
#ifndef __linux__
    return common::Status::invalidArgument("experimental download write requires Linux");
#else
    options.experimentalMappedDownload = true;
    return common::Status::ok();
#endif
}

common::Status runTreeDownloadClient(const config::TreeTransferOptions& inputOptions) {
    const auto startedAt = std::chrono::steady_clock::now();
    const auto summaryPath = summaryPathModeFromEnvironment(inputOptions.automaticTcpDownload);
    if (!summaryPath.isOk()) return summaryPath.status();
    const auto serializer = treeManifestSerializerFromEnvironment();
    if (!serializer.isOk()) return serializer.status();
    const auto manifestProfile = treeManifestProfileFromEnvironment();
    if (!manifestProfile.isOk()) return manifestProfile.status();
    const auto memberProfile = memberWorkProfileFromEnvironment();
    if (!memberProfile.isOk()) return memberProfile.status();
    const auto senderProfile = senderWorkProfileFromEnvironment();
    if (!senderProfile.isOk()) return senderProfile.status();
    auto options = inputOptions;
    if (options.reconnectAttempts > 0 && options.transferTimeoutMs == 0) options.transferTimeoutMs = 300000;
    if (options.transferTimeoutMs != 0)
        options.transferDeadline = startedAt + std::chrono::milliseconds(options.transferTimeoutMs);
    const std::string manifestPath = core::tree::treeManifestPathForDownload(options.destDir);
    core::tree::TreeManifest manifest;
    TreeRunStats stats;
    stats.summaryPathMode = summaryPath.value();
    stats.treeManifestSerializer = serializer.value();
    stats.treeManifestProfileEnabled = manifestProfile.value();
    stats.memberWorkProfileEnabled = memberProfile.value();
    stats.senderWorkProfileEnabled = senderProfile.value();
    ControlClient control;
    config::TreeTransferOptions controlOptions = options;
    if (options.resume && persistentEligible(options)) controlOptions.connections = 1;
    const bool needInitialControl = !persistentEligible(options) || options.resume;
    if (needInitialControl) {
        const common::Status readyStatus = ensureControlReadyWithStats(&control, controlOptions, &stats);
        if (!readyStatus.isOk()) return readyStatus;
    }
    if (options.resume && persistentEligible(options)) {
        auto loaded = core::tree::loadTreeManifest(manifestPath);
        if (!loaded.isOk()) return loaded.status();
        manifest = loaded.value();
        if (manifest.version < 2) return common::Status::invalidArgument("legacy file-only download manifest requires a fresh V3 directory transfer");
        if (manifest.mode != core::tree::TreeTransferMode::Download ||
            manifest.rootLogicalPath != options.sourceDir ||
            manifest.checksumAlgorithm != options.checksumAlgorithm) {
            return common::Status::invalidArgument("tree download manifest does not match request");
        }
        const common::Status preflight =
            preflightDownloadResume(controlOptions, &manifest, manifestPath, &stats, &control);
        if (!preflight.isOk()) {
            return emitTreeSummary("tree_download_complete", "download", preflight, options,
                                   manifest, stats, startedAt);
        }
    }

    bool usedPersistent = false;
    auto persistentStatus = tryRecoveringPersistentDirectory(options, &manifest, manifestPath,
        &stats, false, &usedPersistent, needInitialControl ? &control : nullptr);
    return emitTreeSummary("tree_download_complete", "download", persistentStatus, options,
                           manifest, stats, startedAt);
}

TreeAuthProbeResult runTreeAuthProbe(const config::TreeTransferOptions& options) {
    return runTreeAuthProbeInternal(options);
}

}  // namespace cpnetflux::core::io
