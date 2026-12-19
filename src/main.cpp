#include "apps/download_cli.h"
#include "cpnetflux/version.h"

#include <iostream>
#include <string_view>
#include <spdlog/spdlog.h>

int main(int argc, char** argv) {
    if (argc == 1 || std::string_view(argv[1]) == "--version") {
        spdlog::info("{} {}", cpnetflux::projectName(), cpnetflux::projectVersion());
        return 0;
    }
    const bool download = std::string_view(argv[1]) == "download";
    if (download && argc > 2 && std::string_view(argv[2]) != "--help") {
        return cpnetflux::apps::download(argc - 1, argv + 1, cpnetflux::config::DownloadDefaults::Automatic);
    }
    std::cout << "cpnetflux download --host HOST --source-dir REMOTE --dest-dir LOCAL "
                 "[--port PORT] [--local-bind-address IP] [--resume] [--json-summary PATH]\n"
                 "Automatic V3 TCP uses CRC32C verified chunks, up to 8 lanes and no explicit rate cap.\n"
                 "Compatible explicit flags preserve auto. Inspect tcp_download_plan in --json-summary.\n";
    if (download) std::cout << cpnetflux::config::treeTransferUsage(
        "cpnetflux download", cpnetflux::config::TreeTransferRole::Download) << '\n';
    return std::string_view(argv[1]) == "--help" ||
        (download && argc > 2 && std::string_view(argv[2]) == "--help") ? 0 : 2;
}
