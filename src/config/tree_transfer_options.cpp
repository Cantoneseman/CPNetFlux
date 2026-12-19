#include "cpnetflux/config/tree_transfer_options.h"

#include <arpa/inet.h>
#include <algorithm>
#include <thread>
#include <set>
#ifdef __linux__
#include <sched.h>
#endif
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <netdb.h>
#include <limits>
#include <string>
#include <string_view>

#include "cpnetflux/core/io/persistent_tree_transfer.h"
#include "cpnetflux/core/metrics/event_log.h"
#include "cpnetflux/core/tree/tree_scan.h"
#include "cpnetflux/protocol/control/control_auth.h"

namespace cpnetflux::config {
namespace {

constexpr std::uint32_t kMaxConnections = 64;
constexpr std::uint32_t kMaxFileParallelism = 16;
constexpr std::uint32_t kMaxBufferSize = 16 * 1024 * 1024;
constexpr std::uint64_t kMaxChunkSize = 1024ULL * 1024ULL * 1024ULL * 1024ULL;

common::Result<std::uint64_t> parseUnsigned(std::string_view value, std::string_view name) {
    if (value.empty()) {
        return common::Status::invalidArgument(std::string(name) + " must not be empty");
    }
    std::uint64_t parsed = 0;
    const char* begin = value.data();
    const char* end = value.data() + value.size();
    const auto result = std::from_chars(begin, end, parsed, 10);
    if (result.ec != std::errc() || result.ptr != end) {
        return common::Status::invalidArgument(std::string(name) + " must be a decimal integer");
    }
    return parsed;
}

common::Result<double> parsePositiveDouble(std::string_view value, std::string_view name) {
    if (value.empty()) {
        return common::Status::invalidArgument(std::string(name) + " must not be empty");
    }
    std::string text(value);
    char* end = nullptr;
    errno = 0;
    const double parsed = std::strtod(text.c_str(), &end);
    if (errno != 0 || end == text.c_str() || *end != '\0' || !std::isfinite(parsed)) {
        return common::Status::invalidArgument(std::string(name) + " must be a decimal number");
    }
    if (parsed <= 0.0) {
        return common::Status::invalidArgument(std::string(name) + " must be greater than zero");
    }
    return parsed;
}

common::Status requireValue(int argc, int index, std::string_view option) {
    if (index + 1 >= argc) {
        return common::Status::invalidArgument(std::string(option) + " requires a value");
    }
    return common::Status::ok();
}

common::Status appendLocalBindAddresses(std::vector<std::string>* addresses,
                                          std::string_view value,
                                          const std::string& option = "--local-bind-addresses") {
    if (value.empty()) {
        return common::Status::invalidArgument(option + " must not be empty");
    }
    std::size_t start = 0;
    while (start <= value.size()) {
        const auto comma = value.find(',', start);
        const auto token = value.substr(start, comma == std::string_view::npos
            ? value.size() - start : comma - start);
        if (token.empty()) {
            return common::Status::invalidArgument(
                option + " contains an empty address");
        }
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_flags = AI_NUMERICHOST;
        addrinfo* result = nullptr;
        const int status = ::getaddrinfo(std::string(token).c_str(), nullptr, &hints, &result);
        if (status != 0) {
            return common::Status::invalidArgument(
                option + " requires numeric IPv4/IPv6 addresses");
        }
        ::freeaddrinfo(result);
        addresses->emplace_back(token);
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    if (addresses->size() > 10) {
        return common::Status::invalidArgument(
            option + " supports at most 10 lane addresses");
    }
    return common::Status::ok();
}

common::Status validateLocalDirectory(const std::string& path, std::string_view option) {
    std::error_code error;
    if (!std::filesystem::exists(path, error) || error) {
        return common::Status::invalidArgument(std::string(option) + " must exist");
    }
    if (!std::filesystem::is_directory(path, error) || error) {
        return common::Status::invalidArgument(std::string(option) + " must be a directory");
    }
    return common::Status::ok();
}

common::Status validateRemoteDirArgument(const std::string& path, std::string_view option) {
    if (path.empty()) {
        return common::Status::invalidArgument(std::string(option) + " must not be empty");
    }
    if (path == "/") {
        return common::Status::ok();
    }
    return core::tree::validateTreeRelativePath(path);
}

std::filesystem::path absoluteLexical(const std::string& path) {
    std::error_code error;
    std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error) {
        absolute = std::filesystem::path(path);
    }
    return absolute.lexically_normal();
}

bool pathInsideOrEqual(const std::filesystem::path& candidate,
                       const std::filesystem::path& root) {
    auto candIt = candidate.begin();
    auto rootIt = root.begin();
    for (; rootIt != root.end(); ++rootIt, ++candIt) {
        if (candIt == candidate.end() || *candIt != *rootIt) {
            return false;
        }
    }
    return true;
}

common::Status validateSchedulerMetricsDir(const TreeTransferOptions& options,
                                           TreeTransferRole role) {
    if (options.schedulerMetricsDir.empty()) {
        return common::Status::ok();
    }
    const std::string& localRoot =
        role == TreeTransferRole::Upload ? options.sourceDir : options.destDir;
    const std::filesystem::path metrics = absoluteLexical(options.schedulerMetricsDir);
    const std::filesystem::path root = absoluteLexical(localRoot);
    if (pathInsideOrEqual(metrics, root)) {
        return common::Status::invalidArgument(
            "--scheduler-metrics-dir must be outside the local transfer root");
    }
    return common::Status::ok();
}

}  // namespace

common::Result<ControlReuseMode> parseControlReuseMode(std::string_view value) {
    if (value == "off") {
        return ControlReuseMode::Off;
    }
    if (value == "worker") {
        return ControlReuseMode::Worker;
    }
    return common::Status::invalidArgument("--control-reuse must be off or worker");
}

const char* controlReuseModeName(ControlReuseMode mode) noexcept {
    switch (mode) {
        case ControlReuseMode::Off:
            return "off";
        case ControlReuseMode::Worker:
            return "worker";
    }
    return "off";
}

common::Result<TreeSchedulerMode> parseTreeSchedulerMode(std::string_view value) {
    if (value == "off") {
        return TreeSchedulerMode::Off;
    }
    if (value == "global") {
        return TreeSchedulerMode::Global;
    }
    return common::Status::invalidArgument("--scheduler must be off or global");
}

const char* treeSchedulerModeName(TreeSchedulerMode mode) noexcept {
    switch (mode) {
        case TreeSchedulerMode::Off:
            return "off";
        case TreeSchedulerMode::Global:
            return "global";
    }
    return "off";
}

common::Result<TreeTransferOptions> parseTreeTransferOptions(int argc, const char* const* argv,
                                                             TreeTransferRole role,
                                                             DownloadDefaults defaults) {
    TreeTransferOptions options;
    std::set<std::string_view> specified;
    bool hasSourceDir = false;
    bool hasDestDir = false;
    int index = 1;
    while (index < argc) {
        const std::string_view option(argv[index]);
        specified.insert(option);
        if (option == "--resume") {
            options.resume = true;
            index += 1;
            continue;
        }
        if (option == "--auth-probe") {
            options.authProbe = true;
            index += 1;
            continue;
        }

        const common::Status valueStatus = requireValue(argc, index, option);
        if (!valueStatus.isOk()) {
            return valueStatus;
        }
        const std::string_view value(argv[index + 1]);

        const bool receiverOption = option == "--tcp-download-policy" || option == "--manifest-flush-policy" ||
            option == "--manifest-flush-interval-chunks" || option == "--final-verify-policy" ||
            option == "--commit-sync-policy" || option == "--preallocate" ||
            option == "--range-checkpoint-batch-chunks" ||
            option == "--file-io-buffer-size" || option == "--posix-write-strategy";
        if (receiverOption && role != TreeTransferRole::Download) {
            return common::Status::invalidArgument(std::string(option) +
                " is download-only; configure the upload receiver on the server");
        }

        if (option == "--tcp-download-policy") {
            if (value != "auto" && value != "performance" && value != "compatible")
                return common::Status::invalidArgument("--tcp-download-policy must be auto, performance or compatible");
            options.tcpDownloadPolicy = value == "compatible" ? TcpDownloadPolicy::Compatible :
                value == "performance" ? TcpDownloadPolicy::Performance : TcpDownloadPolicy::Auto;
        } else if (option == "--host") {
            if (value.empty()) {
                return common::Status::invalidArgument("--host must not be empty");
            }
            options.host = std::string(value);
        } else if (option == "--port") {
            auto parsed = parseUnsigned(value, "--port");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0 || parsed.value() > std::numeric_limits<std::uint16_t>::max()) {
                return common::Status::invalidArgument("--port must be in range 1..65535");
            }
            options.port = static_cast<std::uint16_t>(parsed.value());
        } else if (option == "--peer-addresses") {
            const auto status = appendLocalBindAddresses(&options.peerAddresses, value, "--peer-addresses");
            if (!status.isOk()) return status;
        } else if (option == "--local-bind-address" || option == "--local-bind-addresses") {
            const auto status = appendLocalBindAddresses(&options.localBindAddresses, value);
            if (!status.isOk()) return status;
        } else if (option == "--tcp-data-source-port-plan") {
            if (role != TreeTransferRole::Download || value.empty() || !options.tcpDataSourcePortPlan.empty())
                return common::Status::invalidArgument("--tcp-data-source-port-plan is explicit, unique and download-only");
            options.tcpDataSourcePortPlan=std::string(value);
        } else if (option == "--source-dir") {
            if (value.empty()) {
                return common::Status::invalidArgument("--source-dir must not be empty");
            }
            options.sourceDir = std::string(value);
            hasSourceDir = true;
        } else if (option == "--dest-dir") {
            if (value.empty()) {
                return common::Status::invalidArgument("--dest-dir must not be empty");
            }
            options.destDir = std::string(value);
            hasDestDir = true;
        } else if (option == "--connections") {
            auto parsed = parseUnsigned(value, "--connections");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0 || parsed.value() > kMaxConnections) {
                return common::Status::invalidArgument("--connections must be in range 1..64");
            }
            options.connections = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--file-parallelism") {
            auto parsed = parseUnsigned(value, "--file-parallelism");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0 || parsed.value() > kMaxFileParallelism) {
                return common::Status::invalidArgument(
                    "--file-parallelism must be in range 1..16");
            }
            options.fileParallelism = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--reconnect-attempts") {
            auto parsed = parseUnsigned(value, option);
            if (!parsed.isOk() || parsed.value() > 10)
                return common::Status::invalidArgument("--reconnect-attempts must be in range 0..10");
            options.reconnectAttempts = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--transfer-timeout-ms") {
            auto parsed = parseUnsigned(value, option);
            if (!parsed.isOk() || parsed.value() == 0 || parsed.value() > 86400000)
                return common::Status::invalidArgument("--transfer-timeout-ms must be in range 1..86400000");
            options.transferTimeoutMs = parsed.value();
        } else if (option == "--data-session-reuse") {
            if (value != "off" && value != "tree")
                return common::Status::invalidArgument("--data-session-reuse must be off or tree");
            options.reuseDataSession = true;
        } else if (option == "--file-scheduling") {
            if (value != "static" && value != "dynamic")
                return common::Status::invalidArgument("--file-scheduling must be static or dynamic");
            options.dynamicFileScheduling = value == "dynamic";
        } else if (option == "--data-pending-window") {
            if (value == "auto") {
                options.dataPendingWindow = 0;
            } else {
                auto parsed = parseUnsigned(value, "--data-pending-window");
                if (!parsed.isOk() || parsed.value() == 0 || parsed.value() > 16)
                    return common::Status::invalidArgument("--data-pending-window must be in range 1..16");
                options.dataPendingWindow = static_cast<std::uint32_t>(parsed.value());
            }
        } else if (option == "--link-set-links") {
            auto parsed = parseUnsigned(value, "--link-set-links");
            if (!parsed.isOk() || parsed.value() == 0 || parsed.value() > 10)
                return common::Status::invalidArgument("--link-set-links must be in range 1..10");
            options.linkSetLinks = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--link-set-capabilities") {
            auto parsed = parseUnsigned(value, "--link-set-capabilities");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.linkSetCapabilityBits = parsed.value();
        } else if (option == "--control-reuse") {
            auto parsed = parseControlReuseMode(value);
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.controlReuseMode = parsed.value();
        } else if (option == "--compression") {
            if (value == "off") {
                options.compressionMode = CompressionMode::Off;
            } else if (value == "auto") {
                options.compressionMode = CompressionMode::Auto;
            } else {
                return common::Status::invalidArgument("--compression must be off or auto");
            }
        } else if (option == "--compression-codec") {
            const auto supported = core::protocol::supportedCompressionCodecMask();
            if (value == "auto") {
                options.hotPathCompression.codecMask = supported;
                options.hotPathCompression.codec =
                    (supported & core::protocol::compressionCodecBit(core::protocol::CompressionCodec::Zstd))
                        ? core::protocol::CompressionCodec::Zstd
                        : core::protocol::CompressionCodec::Zlib;
            } else {
                const auto codec = core::protocol::parseCompressionCodec(value);
                if (!codec) {
                    return common::Status::invalidArgument(
                        "--compression-codec must be zlib, zstd, lz4 or auto");
                }
                if ((supported & core::protocol::compressionCodecBit(*codec)) == 0) {
                    return common::Status::invalidArgument(
                        std::string("--compression-codec ") + std::string(value) +
                        " is not built into this binary (available: " +
                        core::protocol::describeCompressionCodecMask(supported) + ")");
                }
                options.hotPathCompression.codec = *codec;
                options.hotPathCompression.codecMask = 0;
            }
        } else if (option == "--compression-level") {
            auto parsed = parseUnsigned(value, "--compression-level");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0 || parsed.value() > 19) {
                return common::Status::invalidArgument("--compression-level must be in range 1..19");
            }
            options.hotPathCompression.level = static_cast<int>(parsed.value());
        } else if (option == "--compression-policy") {
            if (value == "fixed") {
                options.hotPathCompression.adaptive = false;
            } else if (value == "adaptive") {
                options.hotPathCompression.adaptive = true;
            } else {
                return common::Status::invalidArgument("--compression-policy must be fixed or adaptive");
            }
        } else if (option == "--compression-link-mbps") {
            auto parsed = parsePositiveDouble(value, "--compression-link-mbps");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.hotPathCompression.linkBytesPerSecond = parsed.value() * 1000.0 * 1000.0 / 8.0;
        } else if (option == "--chunk-size") {
            auto parsed = parseUnsigned(value, "--chunk-size");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0 || parsed.value() > kMaxChunkSize) {
                return common::Status::invalidArgument(
                    "--chunk-size must be in range 1..1099511627776");
            }
            options.chunkSize = parsed.value();
        } else if (option == "--data-frame-bytes") {
            auto parsed = parseUnsigned(value, "--data-frame-bytes");
            if (!parsed.isOk() || (parsed.value() != 65532 && parsed.value() != 262144))
                return common::Status::invalidArgument("--data-frame-bytes must be 65532 or 262144");
            options.dataFrameBytes = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--buffer-size") {
            auto parsed = parseUnsigned(value, "--buffer-size");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0 || parsed.value() > kMaxBufferSize) {
                return common::Status::invalidArgument(
                    "--buffer-size must be in range 1..16777216");
            }
            options.bufferSize = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--checksum") {
            auto parsed = checksum::parseChecksumAlgorithm(value);
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.checksumAlgorithm = parsed.value();
        } else if (option == "--checksum-backend") {
            auto parsed = checksum::parseChecksumBackend(value);
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.checksumBackend = parsed.value();
        } else if (option == "--manifest-flush-policy") {
            auto parsed = core::session::parseManifestFlushPolicy(value);
            if (!parsed.isOk()) return parsed.status();
            options.manifestFlushPolicy = parsed.value();
        } else if (option == "--manifest-flush-interval-chunks") {
            auto parsed = parseUnsigned(value, option);
            if (!parsed.isOk() || parsed.value() == 0 || parsed.value() > 65536)
                return common::Status::invalidArgument(
                    "--manifest-flush-interval-chunks must be in range 1..65536");
            options.manifestFlushIntervalChunks = parsed.value();
        } else if (option == "--final-verify-policy") {
            auto parsed = core::session::parseFinalVerifyPolicy(value);
            if (!parsed.isOk()) return parsed.status();
            options.finalVerifyPolicy = parsed.value();
        } else if (option == "--commit-sync-policy") {
            auto parsed = core::session::parseCommitSyncPolicy(value);
            if (!parsed.isOk()) return parsed.status();
            options.commitSyncPolicy = parsed.value();
        } else if (option == "--preallocate") {
            auto parsed = storage::parsePreallocateMode(value);
            if (!parsed.isOk()) return parsed.status();
            options.preallocateMode = parsed.value();
        } else if (option == "--file-io-buffer-size") {
            auto parsed = parseUnsigned(value, option);
            if (!parsed.isOk() || parsed.value() > 67108864)
                return common::Status::invalidArgument(
                    "--file-io-buffer-size must be in range 0..67108864");
            options.fileIo.bufferSize = parsed.value();
        } else if (option == "--posix-write-strategy") {
            auto parsed = storage::parsePosixWriteStrategy(value);
            if (!parsed.isOk()) return parsed.status();
            options.fileIo.posixWriteStrategy = parsed.value();
        } else if (option == "--range-checkpoint-batch-chunks") {
            if (value == "auto") {
                options.rangeCheckpointBatchChunks = 0;
            } else {
                auto parsed = parseUnsigned(value, option);
                if (!parsed.isOk() || (parsed.value() != 1 && parsed.value() != 4 &&
                                       parsed.value() != 16 && parsed.value() != 256))
                    return common::Status::invalidArgument(
                        "--range-checkpoint-batch-chunks must be auto, 1, 4, 16 or 256");
                options.rangeCheckpointBatchChunks = static_cast<std::uint32_t>(parsed.value());
            }
        } else if (option == "--max-files") {
            return common::Status::invalidArgument(
                "--max-files is not supported by the V3 tree executor");
        } else if (option == "--auth-mode") {
            auto parsed = protocol::control::parseAuthMode(value);
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.authMode = protocol::control::authModeName(parsed.value());
        } else if (option == "--auth-token-file") {
            if (value.empty()) {
                return common::Status::invalidArgument("--auth-token-file must not be empty");
            }
            options.authTokenFile = std::string(value);
        } else if (option == "--user") {
            if (value.empty()) {
                return common::Status::invalidArgument("--user must not be empty");
            }
            options.user = std::string(value);
        } else if (option == "--password") {
            if (value.empty()) {
                return common::Status::invalidArgument("--password must not be empty");
            }
            options.password = std::string(value);
        } else if (option == "--planner-preset") {
            if (value.empty()) {
                return common::Status::invalidArgument("--planner-preset must not be empty");
            }
            options.plannerPreset = std::string(value);
        } else if (option == "--json-summary" || option == "--summary-json") {
            if (value.empty()) {
                return common::Status::invalidArgument(std::string(option) + " must not be empty");
            }
            options.jsonSummaryPath = std::string(value);
        } else if (option == "--event-log") {
            if (value.empty()) {
                return common::Status::invalidArgument("--event-log must not be empty");
            }
            options.eventLogPath = std::string(value);
        } else if (option == "--phase-timing") {
            if (value != "on" && value != "off") {
                return common::Status::invalidArgument("--phase-timing must be on or off");
            }
            options.phaseTiming = value == "on";
        } else if (option == "--control-pipeline-depth") {
            auto parsed = parseUnsigned(value, "--control-pipeline-depth");
            if (!parsed.isOk() ||
                (parsed.value() != 0 && parsed.value() != 1 &&
                 parsed.value() != 2 && parsed.value() != 4)) {
                return common::Status::invalidArgument(
                    "--control-pipeline-depth must be one of 0, 1, 2, or 4");
            }
            options.controlPipelineDepth = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--tree-manifest-event-threshold") {
            auto parsed = parseUnsigned(value, "--tree-manifest-event-threshold");
            if (!parsed.isOk() || parsed.value() == 0 || parsed.value() > 65536) {
                return common::Status::invalidArgument(
                    "--tree-manifest-event-threshold must be in range 1..65536");
            }
            options.treeManifestEventThreshold = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--tree-manifest-max-delay-ms") {
            auto parsed = parseUnsigned(value, "--tree-manifest-max-delay-ms");
            if (!parsed.isOk() || parsed.value() == 0 || parsed.value() > 500) {
                return common::Status::invalidArgument(
                    "--tree-manifest-max-delay-ms must be in range 1..500");
            }
            options.treeManifestMaxDelayMs = static_cast<std::uint32_t>(parsed.value());
        } else if (option == "--scheduler") {
            auto parsed = parseTreeSchedulerMode(value);
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.schedulerMode = parsed.value();
        } else if (option == "--scheduler-policy") {
            auto parsed = core::scheduler::parseSchedulerPolicy(value);
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.schedulerPolicy = parsed.value();
        } else if (option == "--scheduler-metrics-dir") {
            if (value.empty()) {
                return common::Status::invalidArgument("--scheduler-metrics-dir must not be empty");
            }
            options.schedulerMetricsDir = std::string(value);
        } else if (option == "--scheduler-link-id") {
            if (value.empty()) {
                return common::Status::invalidArgument("--scheduler-link-id must not be empty");
            }
            options.schedulerLinkId = std::string(value);
        } else if (option == "--scheduler-capacity-gbps") {
            auto parsed = parsePositiveDouble(value, "--scheduler-capacity-gbps");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.schedulerCapacityGbps = parsed.value();
        } else if (option == "--scheduler-workitem-min-bytes") {
            auto parsed = parseUnsigned(value, "--scheduler-workitem-min-bytes");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0) {
                return common::Status::invalidArgument(
                    "--scheduler-workitem-min-bytes must be greater than zero");
            }
            options.schedulerWorkItemMinBytes = parsed.value();
        } else if (option == "--scheduler-workitem-max-bytes") {
            auto parsed = parseUnsigned(value, "--scheduler-workitem-max-bytes");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0) {
                return common::Status::invalidArgument(
                    "--scheduler-workitem-max-bytes must be greater than zero");
            }
            options.schedulerWorkItemMaxBytes = parsed.value();
        } else if (option == "--scheduler-default-rtt-ms") {
            auto parsed = parseUnsigned(value, "--scheduler-default-rtt-ms");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            if (parsed.value() == 0) {
                return common::Status::invalidArgument(
                    "--scheduler-default-rtt-ms must be greater than zero");
            }
            options.schedulerDefaultRttMs = parsed.value();
        } else if (option == "--scheduler-min-compress-gbps") {
            auto parsed = parsePositiveDouble(value, "--scheduler-min-compress-gbps");
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.schedulerMinCompressGbps = parsed.value();
        } else if (option == "--tls-mode") {
            auto parsed = core::io::parseTlsMode(value);
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.tls.mode = parsed.value();
        } else if (option == "--tls-ca-file") {
            if (value.empty()) {
                return common::Status::invalidArgument("--tls-ca-file must not be empty");
            }
            options.tls.caFile = std::string(value);
        } else if (option == "--tls-peer-spki-sha256") {
            if (value.empty()) return common::Status::invalidArgument("--tls-peer-spki-sha256 must not be empty");
            options.tls.expectedPeerSpkiSha256 = std::string(value);
        } else if (option == "--tls-server-name") {
            if (value.empty()) {
                return common::Status::invalidArgument("--tls-server-name must not be empty");
            }
            options.tlsServerName = std::string(value);
        } else if (option == "--tls-cert-file") {
            if (value.empty()) {
                return common::Status::invalidArgument("--tls-cert-file must not be empty");
            }
            options.tls.certFile = std::string(value);
        } else if (option == "--tls-key-file") {
            if (value.empty()) {
                return common::Status::invalidArgument("--tls-key-file must not be empty");
            }
            options.tls.keyFile = std::string(value);
        } else if (option == "--site-managed") {
            if (value != "on" && value != "off")
                return common::Status::invalidArgument("--site-managed expects on|off");
            options.siteManaged = value == "on";
        } else if (option == "--site-data-port-base") {
            unsigned int base = 0;
            const auto result = std::from_chars(value.data(), value.data() + value.size(), base);
            if (result.ec != std::errc() || result.ptr != value.data() + value.size() ||
                base == 0 || base > 65536U - 512)
                return common::Status::invalidArgument("invalid --site-data-port-base");
            options.siteDataPortBase = static_cast<std::uint16_t>(base);
        } else if (option == "--data-tls-mode") {
            auto parsed = core::io::parseDataTlsMode(value);
            if (!parsed.isOk()) {
                return parsed.status();
            }
            options.dataTlsMode = parsed.value();
        } else if (option == "--data-transport") {
            auto parsed = core::io::parseDataTransport(value);
            if (!parsed.isOk()) return parsed.status();
            options.dataTransport = parsed.value();
        } else {
            return common::Status::invalidArgument("unknown option: " + std::string(option));
        }
        index += 2;
    }

    // Fill independent defaults only. The standalone client keeps its full
    // verification and checkpoint defaults even when opting into scheduling.
    const bool cli = defaults == DownloadDefaults::Automatic;
    const bool plain = options.tls.mode == core::io::TlsMode::Off &&
        options.dataTlsMode == core::io::DataTlsMode::Off;
    // Keep legacy specialised profiles (and their fixed framing) intact.
    const bool standalone = defaults == DownloadDefaults::Standalone && plain &&
        (!specified.contains("--control-reuse") || options.controlReuseMode == ControlReuseMode::Worker) &&
        (!specified.contains("--data-frame-bytes") || options.dataFrameBytes == 262144) &&
        options.linkSetLinks == 1 && options.tcpDataSourcePortPlan.empty();
    const bool automatic = role == TreeTransferRole::Download && !options.authProbe &&
        options.dataTransport == core::io::DataTransport::Tcp && !options.siteManaged &&
        (cli || standalone || specified.contains("--tcp-download-policy"));
    if (automatic) {
        auto cpus = std::thread::hardware_concurrency();
#ifdef __linux__
        cpu_set_t available;
        if (::sched_getaffinity(0, sizeof(available), &available) == 0)
            cpus = static_cast<unsigned>(CPU_COUNT(&available));
#endif
        options.automaticTcpDownload = true;
        const bool largeFrames = options.compressionMode == CompressionMode::Off && !options.hotPathCompression.enabled &&
            options.chunkSize == 1048576 && options.checksumAlgorithm == checksum::ChecksumAlgorithm::Crc32c &&
            options.reuseDataSession && options.dynamicFileScheduling;
        const bool standardLayout = largeFrames && plain && options.linkSetLinks == 1;
        if (!specified.contains("--file-parallelism")) {
            if (specified.contains("--connections"))
                options.fileParallelism = std::min(options.connections, core::io::kPersistentTreeMaxChannels);
            else if (standardLayout)
                options.fileParallelism = std::clamp(cpus / 2, 1U, 8U);
        }
        if (!specified.contains("--connections")) options.connections = options.fileParallelism;
        if (largeFrames && !specified.contains("--control-reuse"))
            options.controlReuseMode = ControlReuseMode::Worker;
        if (largeFrames && options.controlReuseMode == ControlReuseMode::Worker &&
            !specified.contains("--data-frame-bytes")) options.dataFrameBytes = 262144;
        if (standardLayout && options.controlReuseMode == ControlReuseMode::Worker) {
            if (!specified.contains("--posix-write-strategy") && !specified.contains("--file-io-buffer-size")) {
                options.fileIo.posixWriteStrategy = storage::PosixWriteStrategy::Direct;
                options.fileIo.bufferSize = 0;
            }
            if (cli && !specified.contains("--range-checkpoint-batch-chunks") &&
                !specified.contains("--manifest-flush-policy") && !specified.contains("--manifest-flush-interval-chunks"))
                options.rangeCheckpointBatchChunks = 256;
            if (cli && !specified.contains("--final-verify-policy"))
                options.finalVerifyPolicy = core::session::FinalVerifyPolicy::VerifiedChunks;
        }
    }
    if (options.dataFrameBytes != 65532 &&
        (options.dataTransport != core::io::DataTransport::Tcp ||
         options.compressionMode != CompressionMode::Off || options.hotPathCompression.enabled ||
         options.chunkSize != 1048576 || options.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c ||
         !options.reuseDataSession || options.controlReuseMode != ControlReuseMode::Worker))
        return common::Status::invalidArgument("large DATA requires V3 worker reuse, TCP, compression off, CRC32C and 1MiB chunks");
    const auto fileIoStatus = storage::validateFileIoConfig(options.fileIo);
    if (!fileIoStatus.isOk()) return fileIoStatus;
    if (!options.authProbe && !hasSourceDir) {
        return common::Status::invalidArgument("--source-dir is required");
    }
    if (!options.authProbe && !hasDestDir) {
        return common::Status::invalidArgument("--dest-dir is required");
    }
    if (options.authMode == "token") {
        if (options.authTokenFile.empty()) {
            return common::Status::invalidArgument("--auth-token-file is required in token mode");
        }
        auto token = protocol::control::loadTokenFile(options.authTokenFile);
        if (!token.isOk()) {
            return token.status();
        }
    }
    if (options.schedulerWorkItemMinBytes > options.schedulerWorkItemMaxBytes) {
        return common::Status::invalidArgument(
            "--scheduler-workitem-min-bytes must be <= --scheduler-workitem-max-bytes");
    }
    if (options.reuseDataSession &&
        options.fileParallelism > core::io::kPersistentTreeMaxChannels) {
        return common::Status::invalidArgument(
            "persistent tree channels are limited to " +
            std::to_string(core::io::kPersistentTreeMaxChannels));
    }
    options.requestedReuseDataSession = options.reuseDataSession;
    if (options.reuseDataSession && options.schedulerMode == TreeSchedulerMode::Global &&
        !options.dynamicFileScheduling) {
        return common::Status::invalidArgument(
            "persistent global scheduler requires dynamic file scheduling");
    }
    if (options.controlPipelineDepth != 0) {
        if (options.controlPipelineDepth != 1 && options.controlPipelineDepth != 2 &&
            options.controlPipelineDepth != 4) {
            return common::Status::invalidArgument(
                "--control-pipeline-depth must be one of 0, 1, 2, or 4");
        }
        if (options.reuseDataSession) {
            // Persistent V3 owns the data worker and its bounded dispatch queue.
            // The requested depth becomes a shared prefetch window; no second
            // control-pipeline state machine is created.
            if (options.maxFiles != 0 || !options.dynamicFileScheduling) {
                return common::Status::invalidArgument(
                    "persistent control pipeline requires dynamic scheduling");
            }
        } else {
            return common::Status::invalidArgument(
                "V3 control pipeline requires persistent tree execution");
        }
    }
    if (!options.authProbe && role == TreeTransferRole::Upload) {
        const common::Status sourceStatus = validateLocalDirectory(options.sourceDir, "--source-dir");
        if (!sourceStatus.isOk()) {
            return sourceStatus;
        }
        const common::Status destStatus = validateRemoteDirArgument(options.destDir, "--dest-dir");
        if (!destStatus.isOk()) {
            return destStatus;
        }
    } else if (!options.authProbe) {
        const common::Status sourceStatus = validateRemoteDirArgument(options.sourceDir, "--source-dir");
        if (!sourceStatus.isOk()) {
            return sourceStatus;
        }
        // Destination preparation belongs to the negotiated V3 executor. Parsing
        // must not create paths through an unvalidated ancestor symlink.

    }
    if (options.peerAddresses.size() > 1 && options.peerAddresses.size() != options.linkSetLinks) {
        return common::Status::invalidArgument(
            "--peer-addresses must contain one address or exactly --link-set-links addresses");
    }
    if (options.localBindAddresses.size() > 1 &&
        options.localBindAddresses.size() != options.linkSetLinks) {
        return common::Status::invalidArgument(
            "--local-bind-addresses must contain one address or exactly --link-set-links addresses");
    }
    if (!options.tcpDataSourcePortPlan.empty()) {
        in_addr address{};
        const auto& peer=options.peerAddresses.empty()?options.host:options.peerAddresses.front();
        if (options.dataTransport!=core::io::DataTransport::Tcp || options.linkSetLinks!=1 ||
            options.localBindAddresses.size()!=1 || options.peerAddresses.size()>1 ||
            ::inet_pton(AF_INET,options.localBindAddresses.front().c_str(),&address)!=1 ||
            ::inet_pton(AF_INET,peer.c_str(),&address)!=1)
            return common::Status::invalidArgument("--tcp-data-source-port-plan requires single-link TCP and explicit numeric IPv4 local/peer addresses");
    }
    const common::Status schedulerMetricsStatus = validateSchedulerMetricsDir(options, role);
    if (!schedulerMetricsStatus.isOk()) {
        return schedulerMetricsStatus;
    }
    const common::Status eventLogStatus =
        core::metrics::validateEventLogPath(options.eventLogPath);
    if (!eventLogStatus.isOk()) {
        return eventLogStatus;
    }
    if (options.siteManaged &&
        (options.tls.mode != core::io::TlsMode::Required ||
         options.tls.certFile.empty() || options.tls.keyFile.empty() ||
         options.tls.expectedPeerSpkiSha256.empty() ||
         options.dataTlsMode != core::io::DataTlsMode::Required ||
         options.dataTransport != core::io::DataTransport::Tcp ||
         (options.fileParallelism != 1 &&
          (options.fileParallelism != 4 || !options.dynamicFileScheduling ||
           !options.reuseDataSession || options.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c)) ||
         options.connections != options.fileParallelism || options.linkSetLinks != 1 ||
         options.localBindAddresses.size() != 1 || options.siteDataPortBase == 0))
        return common::Status::invalidArgument("V3 site binding requires pinned control/data mTLS, TCP and explicit local bind");
    if (options.siteManaged) {
        in_addr ip{};
        const auto& peer = options.peerAddresses.empty() ? options.host : options.peerAddresses.front();
        if (::inet_pton(AF_INET, peer.c_str(), &ip) != 1 || ip.s_addr == INADDR_ANY ||
            ::inet_pton(AF_INET, options.localBindAddresses.front().c_str(), &ip) != 1 || ip.s_addr == INADDR_ANY)
            return common::Status::invalidArgument("V3 site binding requires explicit source and destination IPv4");
    }
    const common::Status tlsStatus = core::io::validateTlsClientConfig(options.tls);
    if (!tlsStatus.isOk()) {
        return tlsStatus;
    }
    const common::Status dataTlsStatus =
        core::io::validateDataTlsClientConfig(options.dataTlsMode, options.tls);
    if (!dataTlsStatus.isOk()) {
        return dataTlsStatus;
    }
    if (options.dataTransport == core::io::DataTransport::Rdma &&
        options.dataTlsMode != core::io::DataTlsMode::Off) {
        return common::Status::invalidArgument("--data-transport rdma cannot be combined with data TLS");
    }
    if (options.reconnectAttempts > 0) {
        if (options.checksumAlgorithm == checksum::ChecksumAlgorithm::None)
            return common::Status::invalidArgument("automatic reconnect requires verified checksums");
        if (!options.reuseDataSession || !options.dynamicFileScheduling)
            return common::Status::invalidArgument("automatic reconnect requires persistent dynamic scheduling");
        if (options.transferTimeoutMs == 0) options.transferTimeoutMs = 300000;
    }
    if (!options.tcpDataSourcePortPlan.empty() && options.transferTimeoutMs==0) options.transferTimeoutMs=300000;
    return options;
}

std::string treeTransferUsage(const char* programName, TreeTransferRole role) {
    const char* sourceText = role == TreeTransferRole::Upload ? "<local_dir>" : "<remote_dir>";
    const char* destText = role == TreeTransferRole::Upload ? "<remote_dir>" : "<local_dir>";
    const std::string receiverUsage = role == TreeTransferRole::Download
        ? " [--tcp-download-policy auto|performance|compatible] [--tcp-data-source-port-plan <path>] [--final-verify-policy full|verified_chunks] "
          "[--manifest-flush-policy every_n_chunks|final_only] "
          "[--manifest-flush-interval-chunks 1..65536] "
          "[--commit-sync-policy none|fsync_file|fsync_file_and_dir] [--preallocate off|full] "
          "[--range-checkpoint-batch-chunks auto|1|4|16|256] "
          "[--file-io-buffer-size 0..67108864] [--posix-write-strategy auto|direct|coalesced]"
        : "";
    return std::string("Usage: ") + programName +
           " --host <server-ip> --port <port> --source-dir " + sourceText + " --dest-dir " +
           destText +
           " [--connections <N>] [--file-parallelism <N>] [--chunk-size <bytes>] "
           "[--buffer-size <bytes>] [--data-frame-bytes 65532|262144] [--checksum <crc32c|none>] "
           "[--checksum-backend <auto|software|hardware>] [--reconnect-attempts 0..10] [--transfer-timeout-ms N] [--resume] "
           "[--site-managed on|off] [--site-data-port-base <port>] [--auth-probe] [--local-bind-address <numeric-ip>] [--local-bind-addresses <ip,ip,...>] [--peer-addresses <ip,ip,...>] "
           "[--control-reuse off|worker] [--data-session-reuse off|tree] [--file-scheduling dynamic|static] [--data-pending-window auto|1..16] [--link-set-links 1..10] [--link-set-capabilities <bits>] [--compression off|auto] "
           "[--compression-codec zlib|zstd|lz4|auto] [--compression-level 1..19] "
           "[--compression-policy fixed|adaptive] [--compression-link-mbps <float>] "
           "[--planner-preset <name>] "
           "[--auth-mode anonymous|token] [--auth-token-file <path>] "
           "[--user <name>] [--password <password>] [--json-summary <path>] "
           "[--event-log <path>] [--phase-timing on|off] [--control-pipeline-depth 0|1|2|4] "
           "[--tree-manifest-event-threshold 1..65536] "
           "[--tree-manifest-max-delay-ms 1..500] [--scheduler off|global] "
           "[--scheduler-policy fixed|adaptive] [--scheduler-metrics-dir <dir>] "
           "[--scheduler-link-id <id>] [--scheduler-capacity-gbps <float>] "
           "[--scheduler-workitem-min-bytes <N>] [--scheduler-workitem-max-bytes <N>] "
           "[--scheduler-default-rtt-ms <N>] [--scheduler-min-compress-gbps <float>] "
           "[--tls-mode off|required] [--tls-server-name <name>] [--tls-ca-file <path>] [--tls-peer-spki-sha256 <hex>] "
           "[--tls-cert-file <path>] [--tls-key-file <path>] "
           "[--data-tls-mode off|required] [--data-transport tcp|rdma]" + receiverUsage;
}

}  // namespace cpnetflux::config
