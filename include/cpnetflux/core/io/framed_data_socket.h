#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "cpnetflux/common/status.h"
#include "cpnetflux/core/protocol/frame.h"
#include "cpnetflux/core/io/data_transport.h"
#include "cpnetflux/core/io/rdma_data_socket.h"
#include "cpnetflux/core/io/socket_utils.h"
#include "cpnetflux/core/io/tls_socket.h"

namespace cpnetflux::core::io {

// Per-range diagnostics for successful plain TCP header and direct DATA reads.
// A short return means the required bytes (excluding optional lookahead) did not fit.
struct TcpReadStats {
    std::uint64_t calls = 0, bytes = 0, shortReturns = 0, interruptions = 0;
    std::uint64_t fullHeaders = 0, partialHeaders = 0, extraBytes = 0;
};

// Owned by the current receive lease, including across worker handoffs.
struct HeaderLookahead {
    protocol::EncodedFrameHeader bytes{};
    std::size_t used = 0;
};

struct TcpExactReadStats {
    bool enabled = false;
    std::uint64_t largeReadCalls = 0, recvCalls = 0, shortReturns = 0;
    std::uint64_t bytes = 0, interruptions = 0;
};

struct TcpKernelPacingStats {
    bool enabled = false;
    std::uint64_t requestedBytesPerSecond = 0, effectiveBytesPerSecond = 0;
};

class FramedDataSocket {
   public:
    FramedDataSocket();
    ~FramedDataSocket();
    explicit FramedDataSocket(UniqueFd fd);
    explicit FramedDataSocket(TlsConnection connection);
    explicit FramedDataSocket(RdmaDataSocket connection);

    FramedDataSocket(const FramedDataSocket&) = delete;
    FramedDataSocket& operator=(const FramedDataSocket&) = delete;
    FramedDataSocket(FramedDataSocket&& other) noexcept;
    FramedDataSocket& operator=(FramedDataSocket&& other) noexcept;

    [[nodiscard]] int fd() const noexcept;
    [[nodiscard]] bool valid() const noexcept;
    [[nodiscard]] bool tlsEnabled() const noexcept;
    [[nodiscard]] common::Result<std::string> peerSpkiSha256() const;
    [[nodiscard]] DataTransport transport() const noexcept;
    [[nodiscard]] RdmaTransportStats rdmaStats() const noexcept;
    // Install the control-negotiated V3 limit once, before handing off to IO.
    [[nodiscard]] common::Status configureDataFrameBytes(std::uint32_t logicalBytes);
    [[nodiscard]] std::uint32_t dataPayloadLimit() const noexcept { return dataPayloadLimit_; }
    // Optional, only on a dedicated, negotiated plain TCP sending socket.
    // Returns the read-back threshold in bytes, or zero for unchanged policy.
    [[nodiscard]] std::uint32_t useFrameWriteBackpressure() noexcept;
    // Only dedicated short-RTT download sockets opt in. The kernel charges
    // memory for both unsent data and transmissions awaiting ACKs.
    [[nodiscard]] std::uint32_t useShortPathSendBudget(bool striped) noexcept;
    [[nodiscard]] std::uint64_t splitDataBytes() const noexcept { return splitDataBytes_; }
    [[nodiscard]] std::uint64_t splitDataFrames() const noexcept { return splitDataFrames_; }
    [[nodiscard]] common::Status configureTcpReceiveBuffer(std::uint32_t requestedBytes);
    [[nodiscard]] std::uint32_t tcpReceiveBufferBytes() const noexcept { return tcpReceiveBufferBytes_; }
    // Explicit plain TCP/256KiB DATA experiment. Small reads keep readSome semantics.
    [[nodiscard]] common::Status configureTcpExactRead(bool enabled);
    [[nodiscard]] TcpExactReadStats tcpExactReadStats() const noexcept { return tcpExactRead_; }
    // Explicit Linux per-socket pacing; 0 restores the pre-experiment ceiling.
    // A ceiling readback is configuration evidence, not an achieved sending rate.
    [[nodiscard]] common::Status configureTcpKernelPacing(std::uint64_t bytesPerSecond,
        bool allowTls = false);
    [[nodiscard]] TcpKernelPacingStats tcpKernelPacingStats() const noexcept { return tcpKernelPacing_; }
    void shutdown() noexcept;
    void close() noexcept;
    [[nodiscard]] common::Status writeAll(const std::uint8_t* data, std::size_t length);
    [[nodiscard]] common::Status writeFrame(const std::uint8_t* header,
                                            std::size_t headerLength,
                                            const std::uint8_t* payload,
                                            std::size_t payloadLength);
    [[nodiscard]] common::Result<std::size_t> readSome(std::uint8_t* data, std::size_t length);
    [[nodiscard]] common::Status readAll(std::uint8_t* data, std::size_t length,
                                         TcpReadStats* stats = nullptr);
    // Plain TCP only. Both destinations remain caller-owned until completion.
    // Partial reads may mutate either span on failure; callers must not certify it.
    [[nodiscard]] common::Status readAllV(std::uint8_t* prefix, std::size_t prefixLength,
                                         std::uint8_t* payload, std::size_t payloadLength,
                                         bool waitForFrame = false,
                                         HeaderLookahead* next = nullptr, TcpReadStats* stats = nullptr);

    [[nodiscard]] common::Status writeFrame(const std::uint8_t* header,
                                            std::size_t headerLength,
                                            const std::uint8_t* prefix,
                                            std::size_t prefixLength,
                                            const std::uint8_t* payload,
                                            std::size_t payloadLength);
    [[nodiscard]] common::Status writeFrameBuffered(const std::uint8_t* header,
                                                    std::size_t headerLength,
                                                    const std::uint8_t* prefix,
                                                    std::size_t prefixLength,
                                                    const std::uint8_t* payload,
                                                    std::size_t payloadLength);
   private:
    bool splitPayload_ = false;
    std::uint64_t splitDataFrames_ = 0, splitDataBytes_ = 0;
    std::uint32_t dataPayloadLimit_ = 65536;
    bool dataLimitConfigured_ = false;
    std::uint32_t tcpReceiveBufferBytes_ = 0;
    TcpExactReadStats tcpExactRead_;
    TcpKernelPacingStats tcpKernelPacing_;
    std::uint64_t tcpKernelPacingOriginalLimit_ = 0;
    bool tlsMode_ = false;
    bool rdmaMode_ = false;
    UniqueFd fd_;
    TlsConnection tls_;
    RdmaDataSocket rdma_;
};

[[nodiscard]] common::Result<FramedDataSocket> connectFramedDataSocket(
    const char* host, std::uint16_t port, DataTlsMode dataTlsMode, const TlsConfig& tlsConfig,
    const char* tlsServerName = nullptr, SocketDeadline deadline = {},
    std::string_view localBindAddress = {}, DataTransport transport = DataTransport::Tcp,
    std::span<const std::uint16_t> sourcePorts = {}, std::uint32_t* sourceBindAttempts = nullptr);

[[nodiscard]] common::Result<FramedDataSocket> acceptFramedDataSocket(
    UniqueFd fd, DataTlsMode dataTlsMode, const TlsConfig& tlsConfig);

}  // namespace cpnetflux::core::io
