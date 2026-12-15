#include <iostream>
#include <chrono>
#include <cstdlib>
#include <sys/resource.h>

#include "cpnetflux/config/tree_transfer_options.h"
#include "cpnetflux/core/io/tree_transfer_client.h"
#include "cpnetflux/core/metrics/event_log.h"

#include "download_cli.h"

int cpnetflux::apps::download(int argc, char** argv, config::DownloadDefaults defaults) {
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
    if (options.value().experimentalMappedDownload) {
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
