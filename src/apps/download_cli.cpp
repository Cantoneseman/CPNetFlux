#include <iostream>
#include <chrono>
#include <cstdlib>
#include <sys/resource.h>

#include "cpnetflux/config/tree_transfer_options.h"
#include "cpnetflux/core/io/tree_transfer_client.h"
#include "cpnetflux/core/metrics/event_log.h"

#include "download_cli.h"

int cpnetflux::apps::download(int argc, char** argv, config::DownloadDefaults defaults) {
    // Preserve the opt-in experimental backend's own validation contract.
    if (defaults == config::DownloadDefaults::Standalone &&
        std::getenv("CPNETFLUX_EXPERIMENTAL_DOWNLOAD_WRITE"))
        defaults = config::DownloadDefaults::Standard;
    auto options = cpnetflux::config::parseTreeTransferOptions(
        argc, argv, cpnetflux::config::TreeTransferRole::Download, defaults);
    if (!options.isOk()) {
        std::cerr << options.status().message() << '\n'
                  << cpnetflux::config::treeTransferUsage(
                         argv[0], cpnetflux::config::TreeTransferRole::Download)
                  << '\n';
        return 2;
    }
    const auto* backend = options.value().automaticTcpDownload ? nullptr :
        std::getenv("CPNETFLUX_EXPERIMENTAL_DOWNLOAD_WRITE");
    const auto configured = cpnetflux::core::io::configureExperimentalDownloadWrite(
        options.value(), backend ? backend : "");
    if (!configured.isOk()) { std::cerr << configured.message() << '\n'; return 2; }
    using Mode = config::TmpfsReceiveMode;
    auto& mode = options.value().tmpfsMode;
    const auto* raw = std::getenv("CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE");
    options.value().autoTmpfsHandoff = !raw && options.value().automaticTcpDownload &&
                                       options.value().dataTlsMode == core::io::DataTlsMode::Off &&
                                       !options.value().resume;
    if (raw && options.value().automaticTcpDownload && !options.value().resume) {
        const std::string_view requested(raw);
        if (requested == "worker") mode = Mode::WorkerReadv;
        else if (requested == "handoff") mode = Mode::HandoffReadv;
        else if (requested == "handoff_copy") mode = Mode::HandoffCopy;
        else if (requested == "pool") mode = Mode::PoolReadv;
        else if (requested == "inline") mode = Mode::InlineCopy;
        else if (requested == "queue") mode = Mode::QueuedCopy;
        else if (requested == "pwrite") mode = Mode::QueuedPwrite;
        else if (requested != "off") {
            std::cerr << "CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE must be off, worker, pool, handoff, handoff_copy, inline, queue or pwrite\n";
            return 2;
        }
    }
    const auto* rawHandoffInterval = std::getenv("CPNETFLUX_EXPERIMENTAL_HANDOFF_INTERVAL_MIB");
    if (rawHandoffInterval) {
        const bool handoffSelected = options.value().automaticTcpDownload && !options.value().resume &&
            (options.value().autoTmpfsHandoff || config::usesReceiveHandoff(mode));
        const auto interval = cpnetflux::config::parseExperimentalHandoffIntervalMiB(rawHandoffInterval);
        if (!handoffSelected || !interval) {
            std::cerr << "CPNETFLUX_EXPERIMENTAL_HANDOFF_INTERVAL_MIB must be 4, 16 or 64 and requires an active TCP handoff download\n";
            return 2;
        }
        options.value().receiveHandoffIntervalBytes = *interval;
    }
    const auto* rawReprobeInterval = std::getenv("CPNETFLUX_EXPERIMENTAL_HANDOFF_REPROBE_MIB");
    if (rawReprobeInterval) {
        const bool handoffSelected = options.value().automaticTcpDownload && !options.value().resume &&
            (options.value().autoTmpfsHandoff || config::usesReceiveHandoff(mode));
        const auto interval = cpnetflux::config::parseExperimentalHandoffReprobeMiB(rawReprobeInterval);
        if (!handoffSelected || !interval) {
            std::cerr << "CPNETFLUX_EXPERIMENTAL_HANDOFF_REPROBE_MIB must be 64 or 256 and requires an active TCP handoff download\n";
            return 2;
        }
        options.value().receiveHandoffReprobeIntervalBytes = *interval;
    }
    // As with experimental mapped downloads, allocation failure on a store
    // can raise SIGBUS. Keep this opt-in confined to the download process.
    if (options.value().experimentalMappedDownload || config::usesBufferedTmpfsCopy(mode)) {
        const rlimit noCore{0, 0};
        if (::setrlimit(RLIMIT_CORE, &noCore)) {
            std::cerr << "experimental download write cannot disable core dumps\n";
            return 2;
        }
    }
    (void)cpnetflux::core::metrics::writeEventLog(
        options.value().eventLogPath,
        cpnetflux::core::metrics::EventRecord{"cpnetflux-tree-download-client",
                                             "tree_start",
                                             "",
                                             "download",
                                             options.value().destDir,
                                             "pass",
                                             cpnetflux::core::metrics::ErrorCode::Ok,
                                             "",
                                             0.0,
                                             0});
    const auto start = std::chrono::steady_clock::now();
    const auto status = cpnetflux::core::io::runTreeDownloadClient(options.value());
    (void)cpnetflux::core::metrics::writeEventLog(
        options.value().eventLogPath,
        cpnetflux::core::metrics::EventRecord{
            "cpnetflux-tree-download-client",
            "tree_complete",
            "",
            "download",
            options.value().destDir,
            status.isOk() ? "pass" : "fail",
            cpnetflux::core::metrics::classifyStatus(status),
            status.isOk() ? "" : status.message(),
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(),
            0});
    if (!status.isOk()) {
        std::cerr << status.message() << '\n';
        return 1;
    }
    return 0;
}
