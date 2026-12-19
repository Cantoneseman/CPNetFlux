#include "download_cli.h"

int main(int argc, char** argv) {
    return cpnetflux::apps::download(argc, argv, cpnetflux::config::DownloadDefaults::Standalone);
}
