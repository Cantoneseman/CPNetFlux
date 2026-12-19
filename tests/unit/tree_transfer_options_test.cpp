#include "cpnetflux/config/tree_transfer_options.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "cpnetflux/core/io/tls_socket.h"
#include "cpnetflux/core/io/persistent_tree_transfer.h"

TEST(TreeTransferOptionsTest, DownloadReceiverDefaultsMatchPersistentPolicy) {
    const char* argv[]{"cpnetflux-tree-download-client", "--auth-probe"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        std::size(argv), argv, cpnetflux::config::TreeTransferRole::Download);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    const auto& options = parsed.value();
    const cpnetflux::core::io::PersistentTransferPolicy runtime;
    EXPECT_EQ(options.finalVerifyPolicy, runtime.options.finalVerifyPolicy);
    EXPECT_EQ(options.manifestFlushPolicy, runtime.options.manifestFlushPolicy);
    EXPECT_EQ(options.manifestFlushIntervalChunks, runtime.options.manifestFlushIntervalChunks);
    EXPECT_EQ(options.commitSyncPolicy, runtime.options.commitSyncPolicy);
    EXPECT_EQ(options.fileIo.bufferSize, runtime.options.fileIo.bufferSize);
    EXPECT_EQ(options.fileIo.posixWriteStrategy, runtime.options.fileIo.posixWriteStrategy);
    EXPECT_EQ(options.rangeCheckpointBatchChunks, runtime.rangeCheckpointBatchChunks);
}

TEST(TreeTransferOptionsTest, ParsesDownloadReceiverPolicies) {
    const char* argv[]{"cpnetflux-tree-download-client", "--auth-probe",
        "--final-verify-policy", "verified_chunks", "--manifest-flush-policy", "final_only",
        "--manifest-flush-interval-chunks", "65536", "--commit-sync-policy", "fsync_file_and_dir",
        "--range-checkpoint-batch-chunks", "16"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        std::size(argv), argv, cpnetflux::config::TreeTransferRole::Download);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().finalVerifyPolicy, cpnetflux::core::session::FinalVerifyPolicy::VerifiedChunks);
    EXPECT_EQ(parsed.value().manifestFlushPolicy, cpnetflux::core::session::ManifestFlushPolicy::FinalOnly);
    EXPECT_EQ(parsed.value().manifestFlushIntervalChunks, 65536U);
    EXPECT_EQ(parsed.value().commitSyncPolicy, cpnetflux::core::session::CommitSyncPolicy::FsyncFileAndDir);
    EXPECT_EQ(parsed.value().rangeCheckpointBatchChunks, 16U);
}

TEST(TreeTransferOptionsTest, RejectsInvalidReceiverPoliciesAndUploadReceiverFlags) {
    const std::vector<std::pair<std::string, std::string>> valid{
        {"--final-verify-policy", "verified_chunks"},
        {"--manifest-flush-policy", "final_only"},
        {"--manifest-flush-interval-chunks", "16"},
        {"--commit-sync-policy", "none"},
        {"--range-checkpoint-batch-chunks", "auto"}};
    for (const auto& [option, value] : valid) {
        SCOPED_TRACE(option);
        const char* argv[]{"cpnetflux-tree-upload-client", "--auth-probe", option.c_str(), value.c_str()};
        auto parsed = cpnetflux::config::parseTreeTransferOptions(
            std::size(argv), argv, cpnetflux::config::TreeTransferRole::Upload);
        ASSERT_FALSE(parsed.isOk());
        EXPECT_NE(parsed.status().message().find("download-only"), std::string::npos);
    }
    const std::vector<std::pair<std::string, std::string>> invalid{
        {"--final-verify-policy", "off"}, {"--manifest-flush-policy", "off"},
        {"--commit-sync-policy", "auto"}, {"--manifest-flush-interval-chunks", "0"},
        {"--manifest-flush-interval-chunks", "65537"}, {"--manifest-flush-interval-chunks", "-1"},
        {"--manifest-flush-interval-chunks", "16x"}, {"--range-checkpoint-batch-chunks", "0"},
        {"--range-checkpoint-batch-chunks", "2"}, {"--range-checkpoint-batch-chunks", "-1"},
        {"--range-checkpoint-batch-chunks", "16x"}};
    for (const auto& [option, value] : invalid) {
        SCOPED_TRACE(option + "=" + value);
        const char* argv[]{"cpnetflux-tree-download-client", "--auth-probe", option.c_str(), value.c_str()};
        EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
            std::size(argv), argv, cpnetflux::config::TreeTransferRole::Download).isOk());
    }
}

TEST(TreeTransferOptionsTest, ReceiverPolicyUsageAndRangeOverridesAreRoleScoped) {
    for (const auto value : {"auto", "1", "4", "16", "256"}) {
        const char* argv[]{"cpnetflux-tree-download-client", "--auth-probe",
            "--range-checkpoint-batch-chunks", value};
        auto parsed = cpnetflux::config::parseTreeTransferOptions(
            std::size(argv), argv, cpnetflux::config::TreeTransferRole::Download);
        ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
        EXPECT_EQ(parsed.value().rangeCheckpointBatchChunks,
            std::string(value) == "auto" ? 0U : static_cast<std::uint32_t>(std::stoi(value)));
    }
    const auto download = cpnetflux::config::treeTransferUsage("client", cpnetflux::config::TreeTransferRole::Download);
    const auto upload = cpnetflux::config::treeTransferUsage("client", cpnetflux::config::TreeTransferRole::Upload);
    EXPECT_NE(download.find("--final-verify-policy"), std::string::npos);
    EXPECT_NE(download.find("--range-checkpoint-batch-chunks"), std::string::npos);
    EXPECT_EQ(upload.find("--final-verify-policy"), std::string::npos);
}

TEST(TreeTransferOptionsTest, DownloadPreallocationIsExplicitAndUploadReceiverScoped) {
    using cpnetflux::config::TreeTransferRole;
    for (const char* mode : {"off", "full"}) {
        const char* argv[]{"client", "--auth-probe", "--preallocate", mode};
        auto download = cpnetflux::config::parseTreeTransferOptions(std::size(argv), argv, TreeTransferRole::Download);
        ASSERT_TRUE(download.isOk()) << download.status().message();
        EXPECT_EQ(download.value().preallocateMode, std::string(mode) == "full"
            ? cpnetflux::storage::PreallocateMode::Full : cpnetflux::storage::PreallocateMode::Off);
        auto upload = cpnetflux::config::parseTreeTransferOptions(std::size(argv), argv, TreeTransferRole::Upload);
        EXPECT_FALSE(upload.isOk());
        EXPECT_NE(upload.status().message().find("download-only"), std::string::npos);
    }
    for (const char* mode : {"auto", "1", "", "FULL"}) {
        const char* argv[]{"client", "--auth-probe", "--preallocate", mode};
        EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(std::size(argv), argv, TreeTransferRole::Download).isOk());
    }
    const char* argv[]{"client", "--auth-probe"};
    auto defaults = cpnetflux::config::parseTreeTransferOptions(std::size(argv), argv, TreeTransferRole::Download);
    ASSERT_TRUE(defaults.isOk());
    EXPECT_EQ(defaults.value().preallocateMode, cpnetflux::core::io::PersistentTransferPolicy{}.options.preallocateMode);
    EXPECT_NE(cpnetflux::config::treeTransferUsage("client", TreeTransferRole::Download).find("--preallocate"), std::string::npos);
    EXPECT_EQ(cpnetflux::config::treeTransferUsage("client", TreeTransferRole::Upload).find("--preallocate"), std::string::npos);
}

TEST(TreeTransferOptionsTest, TreeManifestEventThresholdDefaultsAndValidates) {
    const char* defaultsArgv[]{"cpnetflux-tree-upload-client", "--auth-probe"};
    auto defaults = cpnetflux::config::parseTreeTransferOptions(
        std::size(defaultsArgv), defaultsArgv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(defaults.isOk()) << defaults.status().message();
    EXPECT_EQ(defaults.value().treeManifestEventThreshold, 32U);
    EXPECT_EQ(defaults.value().treeManifestMaxDelayMs, 100U);

    const char* candidateArgv[]{"cpnetflux-tree-upload-client", "--auth-probe",
        "--tree-manifest-event-threshold", "256"};
    auto candidate = cpnetflux::config::parseTreeTransferOptions(
        std::size(candidateArgv), candidateArgv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(candidate.isOk()) << candidate.status().message();
    EXPECT_EQ(candidate.value().treeManifestEventThreshold, 256U);

    const char* delayArgv[]{"cpnetflux-tree-upload-client", "--auth-probe",
        "--tree-manifest-max-delay-ms", "500"};
    auto delay = cpnetflux::config::parseTreeTransferOptions(
        std::size(delayArgv), delayArgv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(delay.isOk()) << delay.status().message();
    EXPECT_EQ(delay.value().treeManifestMaxDelayMs, 500U);

    for (const char* value : {"0", "501", "-1", "500x"}) {
        const char* invalidArgv[]{"cpnetflux-tree-upload-client", "--auth-probe",
            "--tree-manifest-max-delay-ms", value};
        auto invalid = cpnetflux::config::parseTreeTransferOptions(
            std::size(invalidArgv), invalidArgv, cpnetflux::config::TreeTransferRole::Upload);
        ASSERT_FALSE(invalid.isOk()) << value;
        EXPECT_NE(invalid.status().message().find("tree-manifest-max-delay-ms"),
                  std::string::npos);
    }

    for (const char* value : {"0", "65537", "-1", "256x"}) {
        const char* invalidArgv[]{"cpnetflux-tree-upload-client", "--auth-probe",
            "--tree-manifest-event-threshold", value};
        auto invalid = cpnetflux::config::parseTreeTransferOptions(
            std::size(invalidArgv), invalidArgv, cpnetflux::config::TreeTransferRole::Upload);
        ASSERT_FALSE(invalid.isOk()) << value;
        EXPECT_NE(invalid.status().message().find("tree-manifest-event-threshold"),
                  std::string::npos);
    }

    const auto usage = cpnetflux::config::treeTransferUsage(
        "client", cpnetflux::config::TreeTransferRole::Upload);
    EXPECT_NE(usage.find("--tree-manifest-event-threshold"), std::string::npos);
    EXPECT_NE(usage.find("--tree-manifest-max-delay-ms"), std::string::npos);
}

TEST(TreeTransferOptionsTest, AuthProbeDoesNotRequireTransferRoots) {
    const char* argv[] = {"cpnetflux-auth-probe", "--auth-probe",
                          "--host", "127.0.0.1", "--port", "2121",
                          "--auth-mode", "anonymous", "--tls-mode", "off",
                          "--data-tls-mode", "off"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv,
        cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_TRUE(parsed.value().authProbe);
    EXPECT_TRUE(parsed.value().sourceDir.empty());
    EXPECT_TRUE(parsed.value().destDir.empty());
}

TEST(TreeTransferOptionsTest, DownloadWriteBufferOptionsAreValidatedAndRoleScoped) {
    using cpnetflux::config::TreeTransferRole;
    const char* valid[]{"client", "--auth-probe", "--file-io-buffer-size", "262144",
        "--posix-write-strategy", "coalesced"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        std::size(valid), valid, TreeTransferRole::Download);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().fileIo.bufferSize, 262144U);
    EXPECT_EQ(parsed.value().fileIo.posixWriteStrategy, cpnetflux::storage::PosixWriteStrategy::Coalesced);
    for (const auto* size : {"0", "67108864"}) {
        const char* argv[]{"client", "--auth-probe", "--file-io-buffer-size", size,
            "--posix-write-strategy", "direct"};
        EXPECT_TRUE(cpnetflux::config::parseTreeTransferOptions(
            std::size(argv), argv, TreeTransferRole::Download).isOk());
    }
    const std::vector<std::pair<std::string, std::string>> invalid{
        {"--file-io-buffer-size", "-1"}, {"--file-io-buffer-size", "67108865"},
        {"--file-io-buffer-size", "256x"}, {"--posix-write-strategy", "unknown"},
        {"--posix-write-strategy", "coalesced"}};
    for (const auto& [option, value] : invalid) {
        const char* argv[]{"client", "--auth-probe", option.c_str(), value.c_str()};
        EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
            std::size(argv), argv, TreeTransferRole::Download).isOk()) << option << '=' << value;
    }
    for (const auto* option : {"--file-io-buffer-size", "--posix-write-strategy"}) {
        const char* argv[]{"client", "--auth-probe", option, "0"};
        auto upload = cpnetflux::config::parseTreeTransferOptions(
            std::size(argv), argv, TreeTransferRole::Upload);
        ASSERT_FALSE(upload.isOk());
        EXPECT_NE(upload.status().message().find("download-only"), std::string::npos);
        const auto downloadUsage = cpnetflux::config::treeTransferUsage("client", TreeTransferRole::Download);
        EXPECT_NE(downloadUsage.find(option), std::string::npos);
        EXPECT_EQ(cpnetflux::config::treeTransferUsage("client", TreeTransferRole::Upload).find(option),
            std::string::npos);
    }
}

TEST(TreeTransferOptionsTest, ParsesRdmaDataTransportForV3) {
    const char* argv[] = {"cpnetflux-auth-probe", "--auth-probe", "--host", "127.0.0.1",
                          "--data-transport", "rdma", "--data-tls-mode", "off"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().dataTransport, cpnetflux::core::io::DataTransport::Rdma);
    EXPECT_EQ(parsed.value().dataTlsMode, cpnetflux::core::io::DataTlsMode::Off);
}

TEST(TreeTransferOptionsTest, RejectsRdmaDataTransportWithDataTls) {
    const char* argv[] = {"cpnetflux-auth-probe", "--auth-probe", "--host", "127.0.0.1",
                          "--data-transport", "rdma", "--data-tls-mode", "required"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_FALSE(parsed.isOk());
    EXPECT_NE(parsed.status().message().find("cannot be combined with data TLS"), std::string::npos);
}

TEST(TreeTransferOptionsTest, ParsesTlsServerName) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-tls-name";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* argv[] = {"cpnetflux-tree-upload-client", "--host", "192.0.2.10",
                          "--port", "2121", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote", "--tls-mode", "required",
                          "--tls-server-name", "node.example"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv,
        cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().tlsServerName, "node.example");
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, ParsesUploadOptions) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-upload";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* argv[] = {"cpnetflux-tree-upload-client",
                          "--host",
                          "127.0.0.1",
                          "--port",
                          "2121",
                          "--source-dir",
                          rootText.c_str(),
                          "--dest-dir",
                          "remote/data",
                          "--connections",
                          "4",
                          "--file-parallelism",
                          "2",
                          "--chunk-size",
                          "4194304",
                          "--buffer-size",
                          "262144",
                          "--checksum",
                          "none",
                          "--checksum-backend",
                          "software",
                          "--user",
                          "alice",
                          "--password",
                          "secret",
                          "--auth-mode",
                          "anonymous",
                          "--control-reuse",
                          "worker",
                          "--planner-preset",
                          "cpnetflux_b1_control_reuse",
                          "--json-summary",
                          "/tmp/tree-summary.json",
                          "--event-log",
                          "/tmp/tree-events.jsonl",
                          "--scheduler",
                          "global",
                          "--scheduler-policy",
                          "adaptive",
                          "--scheduler-metrics-dir",
                          "/tmp/tree-scheduler-metrics",
                          "--scheduler-link-id",
                          "wan0",
                          "--scheduler-capacity-gbps",
                          "0.01",
                          "--scheduler-workitem-min-bytes",
                          "1048576",
                          "--scheduler-workitem-max-bytes",
                          "2097152",
                          "--scheduler-default-rtt-ms",
                          "20",
                          "--scheduler-min-compress-gbps",
                          "0.5",
                          "--compression",
                          "auto"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().destDir, "remote/data");
    EXPECT_EQ(parsed.value().connections, 4U);
    EXPECT_EQ(parsed.value().fileParallelism, 2U);
    EXPECT_EQ(parsed.value().chunkSize, 4194304U);
    EXPECT_EQ(parsed.value().bufferSize, 262144U);
    EXPECT_EQ(parsed.value().checksumAlgorithm, cpnetflux::checksum::ChecksumAlgorithm::None);
    EXPECT_EQ(parsed.value().authMode, "anonymous");
    EXPECT_EQ(parsed.value().tls.mode, cpnetflux::core::io::TlsMode::Off);
    EXPECT_EQ(parsed.value().dataTlsMode, cpnetflux::core::io::DataTlsMode::Off);
    EXPECT_EQ(parsed.value().controlReuseMode, cpnetflux::config::ControlReuseMode::Worker);
    EXPECT_EQ(cpnetflux::config::controlReuseModeName(parsed.value().controlReuseMode),
              std::string("worker"));
    EXPECT_EQ(parsed.value().plannerPreset, "cpnetflux_b1_control_reuse");
    EXPECT_EQ(parsed.value().user, "alice");
    EXPECT_EQ(parsed.value().jsonSummaryPath, "/tmp/tree-summary.json");
    EXPECT_EQ(parsed.value().eventLogPath, "/tmp/tree-events.jsonl");
    EXPECT_FALSE(parsed.value().phaseTiming);
    EXPECT_EQ(parsed.value().controlPipelineDepth, 0U);
    EXPECT_EQ(parsed.value().schedulerMode, cpnetflux::config::TreeSchedulerMode::Global);
    EXPECT_EQ(parsed.value().schedulerPolicy,
              cpnetflux::core::scheduler::SchedulerPolicy::Adaptive);
    EXPECT_EQ(parsed.value().schedulerMetricsDir, "/tmp/tree-scheduler-metrics");
    EXPECT_EQ(parsed.value().schedulerLinkId, "wan0");
    EXPECT_DOUBLE_EQ(parsed.value().schedulerCapacityGbps, 0.01);
    EXPECT_EQ(parsed.value().schedulerWorkItemMinBytes, 1048576U);
    EXPECT_EQ(parsed.value().schedulerWorkItemMaxBytes, 2097152U);
    EXPECT_EQ(parsed.value().schedulerDefaultRttMs, 20U);
    EXPECT_DOUBLE_EQ(parsed.value().schedulerMinCompressGbps, 0.5);
    EXPECT_EQ(parsed.value().compressionMode, cpnetflux::config::CompressionMode::Auto);
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, AllowsConcurrentWorkersForDepthOnePipeline) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-pipeline-fp8";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* argv[] = {"cpnetflux-tree-upload-client",
                          "--host", "127.0.0.1",
                          "--port", "2121",
                          "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote/data",
                          "--file-parallelism", "8",
                          "--control-reuse", "worker",
                          "--control-pipeline-depth", "1",
                          "--scheduler", "off"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    std::filesystem::remove_all(root);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().fileParallelism, 8U);
    EXPECT_EQ(parsed.value().controlPipelineDepth, 1U);
    EXPECT_TRUE(parsed.value().requestedReuseDataSession);
    EXPECT_TRUE(parsed.value().reuseDataSession);
    EXPECT_TRUE(parsed.value().modeFallbackReason.empty());
}

TEST(TreeTransferOptionsTest, ExplicitPersistentTreePipelineUsesSharedDispatchWindow) {
    const auto root = std::filesystem::temp_directory_path() / "cpnetflux-tree-options-explicit-pipeline";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto rootText = root.string();
    const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote", "--control-reuse", "worker",
                          "--control-pipeline-depth", "1", "--data-session-reuse", "tree"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_TRUE(parsed.value().reuseDataSession);
    EXPECT_TRUE(parsed.value().requestedReuseDataSession);
    EXPECT_EQ(parsed.value().controlPipelineDepth, 1U);
    EXPECT_TRUE(parsed.value().modeFallbackReason.empty());
    std::filesystem::remove_all(root);
}
TEST(TreeTransferOptionsTest, PersistentPipelineRequiresDynamicQueueScheduling) {
    const auto root = std::filesystem::temp_directory_path() / "cpnetflux-tree-options-pipeline-static";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const auto rootText = root.string();
    const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote", "--data-session-reuse", "tree",
                          "--file-scheduling", "static", "--control-pipeline-depth", "1"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    EXPECT_FALSE(parsed.isOk());
    EXPECT_NE(parsed.status().message().find("requires dynamic scheduling"), std::string::npos);
    std::filesystem::remove_all(root);
}
TEST(TreeTransferOptionsTest, DefaultsControlReuseOff) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-default-reuse";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote/data"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().controlReuseMode, cpnetflux::config::ControlReuseMode::Off);
    EXPECT_EQ(cpnetflux::config::controlReuseModeName(parsed.value().controlReuseMode),
              std::string("off"));
    EXPECT_TRUE(parsed.value().plannerPreset.empty());
    EXPECT_EQ(parsed.value().schedulerMode, cpnetflux::config::TreeSchedulerMode::Off);
    EXPECT_EQ(parsed.value().schedulerPolicy, cpnetflux::core::scheduler::SchedulerPolicy::Fixed);
    EXPECT_TRUE(parsed.value().schedulerMetricsDir.empty());
    EXPECT_EQ(parsed.value().schedulerLinkId, "link0");
    EXPECT_DOUBLE_EQ(parsed.value().schedulerCapacityGbps, 0.01);
    EXPECT_EQ(parsed.value().schedulerWorkItemMinBytes, 64ULL * 1024ULL * 1024ULL);
    EXPECT_EQ(parsed.value().schedulerWorkItemMaxBytes, 256ULL * 1024ULL * 1024ULL);
    EXPECT_EQ(parsed.value().schedulerDefaultRttMs, 10U);
    EXPECT_DOUBLE_EQ(parsed.value().schedulerMinCompressGbps, 1.0);
    EXPECT_EQ(parsed.value().compressionMode, cpnetflux::config::CompressionMode::Off);
    EXPECT_FALSE(parsed.value().phaseTiming);
    EXPECT_FALSE(parsed.value().hotPathCompression.enabled);
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, ParsesPhaseTimingFlagAndDefaultsOff) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-phase-timing-root";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote", "--phase-timing", "on"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_TRUE(parsed.value().phaseTiming);

    const char* invalid[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                             "--dest-dir", "remote", "--phase-timing", "yes"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     static_cast<int>(std::size(invalid)), invalid,
                     cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, ParsesBoundedDataPendingWindow) {
    const auto root = std::filesystem::temp_directory_path() / "cpnetflux-tree-options-window-root";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* valid[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                           "--dest-dir", "remote", "--data-session-reuse", "tree",
                           "--data-pending-window", "4"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(valid)), valid, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().dataPendingWindow, 4U);

    const char* invalid[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                             "--dest-dir", "remote", "--data-session-reuse", "tree",
                             "--data-pending-window", "17"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     static_cast<int>(std::size(invalid)), invalid,
                     cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());
    std::filesystem::remove_all(root);
}
TEST(TreeTransferOptionsTest, BoundsPersistentChannelCount) {
    const auto root = std::filesystem::temp_directory_path() / "cpnetflux-tree-options-channels";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    for (const char* count : {"1", "2", "4", "8", "10"}) {
        const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                              "--dest-dir", "remote", "--data-session-reuse", "tree",
                              "--file-parallelism", count};
        auto parsed = cpnetflux::config::parseTreeTransferOptions(
            static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
        ASSERT_TRUE(parsed.isOk()) << count << ": " << parsed.status().message();
        EXPECT_EQ(parsed.value().fileParallelism, static_cast<std::uint32_t>(std::stoul(count)));
    }
    const char* tooMany[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                             "--dest-dir", "remote", "--data-session-reuse", "tree",
                             "--file-parallelism", "11"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(tooMany)), tooMany,
        cpnetflux::config::TreeTransferRole::Upload).isOk());
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, ParsesControlPipelineDepthAndRejectsInvalidCombinations) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-pipeline-root";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* valid[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                           "--dest-dir", "remote", "--control-reuse", "worker",
                           "--control-pipeline-depth", "1"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(valid)), valid, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().controlPipelineDepth, 1U);

    const char* validLegacyAlias[] = {"cpnetflux-tree-upload-client", "--source-dir",
                                      rootText.c_str(), "--dest-dir", "remote",
                                      "--data-session-reuse", "off",
                                      "--control-pipeline-depth", "2"};
    auto aliasParsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(validLegacyAlias)), validLegacyAlias,
        cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(aliasParsed.isOk()) << aliasParsed.status().message();
    EXPECT_TRUE(aliasParsed.value().reuseDataSession);
    EXPECT_EQ(aliasParsed.value().controlPipelineDepth, 2U);
    const char* wrongMode[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                               "--dest-dir", "remote", "--data-session-reuse", "off",
                               "--file-scheduling", "static", "--control-pipeline-depth", "1"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     static_cast<int>(std::size(wrongMode)), wrongMode,
                     cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    for (const char* depth : {"0", "1", "2", "4"}) {
        const char* supported[] = {"cpnetflux-tree-upload-client", "--source-dir",
                                   rootText.c_str(), "--dest-dir", "remote",
                                   "--control-reuse", "worker", "--scheduler", "off",
                                   "--control-pipeline-depth", depth};
        auto supportedParsed = cpnetflux::config::parseTreeTransferOptions(
            static_cast<int>(std::size(supported)), supported,
            cpnetflux::config::TreeTransferRole::Upload);
        ASSERT_TRUE(supportedParsed.isOk()) << depth << ": "
                                            << supportedParsed.status().message();
        EXPECT_EQ(supportedParsed.value().controlPipelineDepth,
                  static_cast<std::uint32_t>(depth[0] - '0'));
    }

    const char* unsupported[] = {"cpnetflux-tree-upload-client", "--source-dir",
                                 rootText.c_str(), "--dest-dir", "remote",
                                 "--control-reuse", "worker", "--scheduler", "off",
                                 "--control-pipeline-depth", "3"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     static_cast<int>(std::size(unsupported)), unsupported,
                     cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, ParsesTlsClientOptions) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-tls-root";
    const std::filesystem::path ca =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-ca.pem";
    const std::filesystem::path cert =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-cert.pem";
    const std::filesystem::path key =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-key.pem";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    for (const auto& path : {ca, cert, key}) {
        std::ofstream output(path);
        output << "test fixture\n";
    }
    std::filesystem::permissions(key, std::filesystem::perms::owner_read |
                                       std::filesystem::perms::owner_write);
    const std::string rootText = root.string();
    const std::string caText = ca.string();
    const std::string certText = cert.string();
    const std::string keyText = key.string();
    const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote", "--tls-mode", "required",
                          "--tls-ca-file", caText.c_str(), "--tls-cert-file",
                          certText.c_str(), "--tls-key-file", keyText.c_str(),
                          "--data-tls-mode", "required"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    if (cpnetflux::core::io::tlsSupportAvailable()) {
        ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
        EXPECT_EQ(parsed.value().tls.mode, cpnetflux::core::io::TlsMode::Required);
        EXPECT_EQ(parsed.value().tls.caFile, caText);
        EXPECT_EQ(parsed.value().tls.certFile, certText);
        EXPECT_EQ(parsed.value().tls.keyFile, keyText);
        EXPECT_EQ(parsed.value().dataTlsMode, cpnetflux::core::io::DataTlsMode::Required);
    } else {
        EXPECT_FALSE(parsed.isOk());
        std::filesystem::remove(ca);
        std::filesystem::remove(cert);
        std::filesystem::remove(key);
    }

    const char* explicitTls[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                                 "--dest-dir", "remote", "--tls-mode", "explicit"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     static_cast<int>(std::size(explicitTls)), explicitTls,
                     cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    std::filesystem::remove_all(root);
    std::filesystem::remove(ca);
    std::filesystem::remove(cert);
    std::filesystem::remove(key);
}

TEST(TreeTransferOptionsTest, LargeDataProfileAcceptsValidatedTlsModes) {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "cpnetflux-large-data-tls-options";
    fs::remove_all(root);
    fs::create_directories(root);
    const auto ca = root / "ca.pem";
    const auto cert = root / "cert.pem";
    const auto key = root / "key.pem";
    for (const auto& path : {ca, cert, key}) {
        std::ofstream output(path);
        output << "test fixture\n";
    }
    fs::permissions(key, fs::perms::owner_read | fs::perms::owner_write);
    const auto parse = [&](bool dataTls) {
        std::vector<std::string> values{
            "cpnetflux-tree-upload-client", "--auth-probe", "--host", "localhost", "--port", "2121",
            "--tls-mode", "required", "--tls-ca-file", ca.string(), "--tls-server-name", "localhost",
            "--tls-cert-file", cert.string(), "--tls-key-file", key.string(),
            "--data-tls-mode", dataTls ? "required" : "off",
            "--data-frame-bytes", "262144", "--data-transport", "tcp",
            "--checksum", "crc32c", "--chunk-size", "1048576",
            "--data-session-reuse", "tree", "--control-reuse", "worker"};
        std::vector<const char*> argv;
        for (const auto& value : values) argv.push_back(value.c_str());
        return cpnetflux::config::parseTreeTransferOptions(
            static_cast<int>(argv.size()), argv.data(), cpnetflux::config::TreeTransferRole::Upload);
    };
    if (cpnetflux::core::io::tlsSupportAvailable()) {
        for (const bool dataTls : {false, true}) {
            auto parsed = parse(dataTls);
            ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
            EXPECT_EQ(parsed.value().dataFrameBytes, 262144U);
            EXPECT_EQ(parsed.value().dataTlsMode, dataTls
                ? cpnetflux::core::io::DataTlsMode::Required
                : cpnetflux::core::io::DataTlsMode::Off);
        }
    }
    fs::remove_all(root);
}

TEST(TreeTransferOptionsTest, ParsesTokenAuthOptions) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-token-root";
    const std::filesystem::path token =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-token.txt";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    {
        std::ofstream output(token);
        output << "tree-token\n";
    }
    std::filesystem::permissions(token, std::filesystem::perms::owner_read |
                                            std::filesystem::perms::owner_write);
    const std::string rootText = root.string();
    const std::string tokenText = token.string();
    const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote", "--auth-mode", "token",
                          "--auth-token-file", tokenText.c_str()};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().authMode, "token");
    EXPECT_EQ(parsed.value().authTokenFile, tokenText);

    const char* missingToken[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                                  "--dest-dir", "remote", "--auth-mode", "token"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     static_cast<int>(std::size(missingToken)), missingToken,
                     cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    std::filesystem::remove_all(root);
    std::filesystem::remove(token);
}

TEST(TreeTransferOptionsTest, ParsesDownloadOptionsWithoutPreparingDestination) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-download";
    std::filesystem::remove_all(root);
    const std::string rootText = root.string();
    const char* argv[] = {"cpnetflux-tree-download-client",
                          "--source-dir",
                          "remote/data",
                          "--dest-dir",
                          rootText.c_str(),
                          "--resume",
                          "--summary-json",
                          "/tmp/tree-download-summary.json"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Download);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_TRUE(parsed.value().resume);
    EXPECT_EQ(parsed.value().jsonSummaryPath, "/tmp/tree-download-summary.json");
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, RejectsInvalidOptions) {
    const char* missing[] = {"cpnetflux-tree-upload-client"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     1, missing, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* badParallelism[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                                    "--dest-dir", "remote", "--file-parallelism", "0"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     7, badParallelism, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* badRemote[] = {"cpnetflux-tree-download-client", "--source-dir", "../escape",
                               "--dest-dir", "/tmp/out"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     5, badRemote, cpnetflux::config::TreeTransferRole::Download)
                     .isOk());

    const char* missingSummary[] = {"cpnetflux-tree-upload-client",
                                    "--source-dir",
                                    "/tmp",
                                    "--dest-dir",
                                    "remote",
                                    "--json-summary"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     6, missingSummary, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* missingEventLog[] = {"cpnetflux-tree-upload-client",
                                     "--source-dir",
                                     "/tmp",
                                     "--dest-dir",
                                     "remote",
                                     "--event-log"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     6, missingEventLog, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* badAuth[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                             "--dest-dir", "remote", "--auth-mode", "oauth"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     7, badAuth, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* badDataTls[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                                "--dest-dir", "remote", "--data-tls-mode", "maybe"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     7, badDataTls, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* badReuse[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                              "--dest-dir", "remote", "--control-reuse", "session"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     7, badReuse, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* missingPreset[] = {"cpnetflux-tree-upload-client",
                                   "--source-dir",
                                   "/tmp",
                                   "--dest-dir",
                                   "remote",
                                   "--planner-preset"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     6, missingPreset, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* badSchedulerMode[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                                      "--dest-dir", "remote", "--scheduler", "cluster"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     7, badSchedulerMode, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* badSchedulerPolicy[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                                        "--dest-dir", "remote", "--scheduler-policy", "auto"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     7, badSchedulerPolicy, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());

    const char* badSchedulerBounds[] = {"cpnetflux-tree-upload-client",
                                        "--source-dir",
                                        "/tmp",
                                        "--dest-dir",
                                        "remote",
                                        "--scheduler-workitem-min-bytes",
                                        "16",
                                        "--scheduler-workitem-max-bytes",
                                        "8"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     9, badSchedulerBounds, cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());
}

TEST(TreeTransferOptionsTest, RejectsSchedulerMetricsInsideLocalRoot) {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "cpnetflux-tree-options-scheduler-root";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::filesystem::path metrics = root / "scheduler-metrics";
    const std::string rootText = root.string();
    const std::string metricsText = metrics.string();
    const char* argv[] = {"cpnetflux-tree-upload-client",
                          "--source-dir",
                          rootText.c_str(),
                          "--dest-dir",
                          "remote",
                          "--scheduler",
                          "global",
                          "--scheduler-metrics-dir",
                          metricsText.c_str()};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                     static_cast<int>(std::size(argv)), argv,
                     cpnetflux::config::TreeTransferRole::Upload)
                     .isOk());
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, AllowsPersistentDataWithSharedPipelineDispatch) {
    const char* argv[] = {"cpnetflux-tree-upload-client", "--host", "127.0.0.1",
        "--port", "2121", "--source-dir", "/tmp", "--dest-dir", "remote",
        "--control-reuse", "worker", "--control-pipeline-depth", "2",
        "--data-session-reuse", "tree", "--file-scheduling", "dynamic"};
    auto result = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(sizeof(argv) / sizeof(argv[0])), argv,
        cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(result.isOk()) << result.status().message();
    EXPECT_TRUE(result.value().reuseDataSession);
    EXPECT_TRUE(result.value().requestedReuseDataSession);
    EXPECT_EQ(result.value().controlPipelineDepth, 2U);
    EXPECT_TRUE(result.value().dynamicFileScheduling);
    EXPECT_TRUE(result.value().modeFallbackReason.empty());
}
TEST(TreeTransferOptionsTest, DefaultsToV3PersistentDynamicDispatch) {
    const auto root = std::filesystem::temp_directory_path() / "cpnetflux-tree-options-v3-defaults";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* args[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(args)), args, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_TRUE(parsed.value().reuseDataSession);
    EXPECT_TRUE(parsed.value().requestedReuseDataSession);
    EXPECT_TRUE(parsed.value().dynamicFileScheduling);
    EXPECT_EQ(parsed.value().dataPendingWindow, 2U);
    EXPECT_EQ(parsed.value().checksumAlgorithm, cpnetflux::checksum::ChecksumAlgorithm::Crc32c);
    EXPECT_EQ(parsed.value().controlPipelineDepth, 0U);
    EXPECT_EQ(parsed.value().schedulerMode, cpnetflux::config::TreeSchedulerMode::Off);
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, LegacyReuseOffInputMapsToV3PersistentExecutor) {
    const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                          "--dest-dir", "remote", "--data-session-reuse", "off",
                          "--file-scheduling", "static"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv,
        cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_TRUE(parsed.value().reuseDataSession);
    EXPECT_FALSE(parsed.value().dynamicFileScheduling);
    EXPECT_TRUE(parsed.value().modeFallbackReason.empty());
}

TEST(TreeTransferOptionsTest, RejectsLegacyPerFileMaxFilesLimit) {
    const char* argv[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                          "--dest-dir", "remote", "--max-files", "1"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv,
        cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_FALSE(parsed.isOk());
    EXPECT_NE(parsed.status().message().find("not supported by the V3 tree executor"),
              std::string::npos);
}

TEST(TreeTransferOptionsTest, DefaultsPersistentDataPendingWindowToTwo) {
    const auto root = std::filesystem::temp_directory_path() / "cpnetflux-tree-options-default-window-root";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string rootText = root.string();
    const char* args[] = {"cpnetflux-tree-upload-client", "--source-dir", rootText.c_str(),
                          "--dest-dir", "remote", "--data-session-reuse", "tree"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(args)), args, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().dataPendingWindow, 2U);
    std::filesystem::remove_all(root);
}

TEST(TreeTransferOptionsTest, AcceptsAutomaticSmallFilePendingWindow) {
    const char* args[] = {"cpnetflux-tree-upload-client", "--source-dir", "/tmp",
                          "--dest-dir", "remote", "--data-pending-window", "auto"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(args)), args,
        cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().dataPendingWindow, 0U);
    EXPECT_NE(cpnetflux::config::treeTransferUsage(
                  "client", cpnetflux::config::TreeTransferRole::Upload)
                  .find("--data-pending-window auto|1..16"),
              std::string::npos);
}

TEST(TreeTransferOptionsTest, AcceptsDynamicFileSchedulingForPersistentTree) {
    const char* argv[] = {"client", "--source-dir", "remote", "--dest-dir", "/tmp/cpnetflux-dynamic-option",
        "--data-session-reuse", "tree", "--checksum", "none", "--file-scheduling", "dynamic"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Download);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
}

TEST(TreeTransferOptionsTest, AllowsGlobalSchedulerWithPersistentSharedDispatch) {
    const char* argv[] = {"cpnetflux-tree-upload-client", "--host", "127.0.0.1",
        "--port", "2121", "--source-dir", "/tmp", "--dest-dir", "remote",
        "--control-reuse", "worker", "--control-pipeline-depth", "2",
        "--data-session-reuse", "tree", "--file-scheduling", "dynamic",
        "--scheduler", "global", "--scheduler-policy", "adaptive",
        "--scheduler-metrics-dir", "/var/tmp/cpnetflux-stage02-metrics"};
    auto result = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(sizeof(argv) / sizeof(argv[0])), argv,
        cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(result.isOk()) << result.status().message();
    EXPECT_EQ(result.value().schedulerMode, cpnetflux::config::TreeSchedulerMode::Global);
    EXPECT_EQ(result.value().schedulerPolicy, cpnetflux::core::scheduler::SchedulerPolicy::Adaptive);
    EXPECT_TRUE(result.value().reuseDataSession);
    EXPECT_TRUE(result.value().dynamicFileScheduling);
}

TEST(TreeTransferOptionsTest, RejectsGlobalSchedulerWithPersistentStaticDispatch) {
    const char* argv[] = {"cpnetflux-tree-upload-client", "--host", "127.0.0.1",
        "--port", "2121", "--source-dir", "/tmp", "--dest-dir", "remote",
        "--data-session-reuse", "tree", "--file-scheduling", "static",
        "--scheduler", "global", "--scheduler-metrics-dir", "/var/tmp/cpnetflux-stage02-static"};
    auto result = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(sizeof(argv) / sizeof(argv[0])), argv,
        cpnetflux::config::TreeTransferRole::Upload);
    EXPECT_FALSE(result.isOk());
}

TEST(TreeTransferOptionsTest, ReconnectBudgetAndTotalDeadlineAreBounded) {
    const char* valid[] = {"client", "--auth-probe", "--reconnect-attempts", "2"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(4, valid, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().reconnectAttempts, 2U);
    EXPECT_EQ(parsed.value().transferTimeoutMs, 300000U);
    for (const auto value : {"-1", "11", "abc"}) {
        const char* invalid[] = {"client", "--auth-probe", "--reconnect-attempts", value};
        EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(4, invalid, cpnetflux::config::TreeTransferRole::Upload).isOk());
    }
    for (const auto value : {"0", "86400001", "-1"}) {
        const char* invalid[] = {"client", "--auth-probe", "--transfer-timeout-ms", value};
        EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(4, invalid, cpnetflux::config::TreeTransferRole::Upload).isOk());
    }
    const char* incompatible[] = {"client", "--auth-probe", "--reconnect-attempts", "1", "--file-scheduling", "static"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(6, incompatible, cpnetflux::config::TreeTransferRole::Upload).isOk());
}

TEST(TreeTransferOptionsTest, AutomaticReconnectRejectsUnverifiedCheckpointMode) {
    const char* args[] = {"client", "--auth-probe", "--reconnect-attempts", "1", "--checksum", "none"};
    EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(6, args, cpnetflux::config::TreeTransferRole::Upload).isOk());
}

TEST(TreeTransferOptionsTest, ParsesExplicitLinkSetNegotiationOptions) {
    const char* args[] = {"client", "--auth-probe", "--link-set-links", "4",
                          "--link-set-capabilities", "9"};
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(args)), args, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    EXPECT_EQ(parsed.value().linkSetLinks, 4U);
    EXPECT_EQ(parsed.value().linkSetCapabilityBits, 9U);

    for (const auto value : {"0", "11", "abc"}) {
        const char* invalid[] = {"client", "--auth-probe", "--link-set-links", value};
        EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
            4, invalid, cpnetflux::config::TreeTransferRole::Upload).isOk());
    }
}

TEST(TreeTransferOptionsTest, AcceptsTenPersistentChannelsAndRejectsEleven) {
    for (const auto role : {cpnetflux::config::TreeTransferRole::Upload,
                            cpnetflux::config::TreeTransferRole::Download}) {
        const char* args[] = {"client", "--auth-probe", "--data-session-reuse", "tree",
                              "--file-parallelism", "10", "--link-set-links", "10"};
        auto parsed = cpnetflux::config::parseTreeTransferOptions(
            static_cast<int>(std::size(args)), args, role);
        ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
        EXPECT_EQ(parsed.value().fileParallelism, 10U);
        EXPECT_EQ(parsed.value().linkSetLinks, 10U);
        EXPECT_TRUE(parsed.value().reuseDataSession);
        for (const auto count : {"0", "11"}) {
            const char* invalid[] = {"client", "--auth-probe",
                                     "--file-parallelism", count};
            EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(
                static_cast<int>(std::size(invalid)), invalid, role).isOk());
        }
    }
}


TEST(TreeTransferOptionsTest, ParsesNumericPeerAddresses) {
    const char* argv[] = {"client", "--auth-probe", "--link-set-links", "2",
                          "--peer-addresses", "127.0.0.2,::1"};
    auto result = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(result.isOk()) << result.status().message();
    EXPECT_EQ(result.value().peerAddresses, (std::vector<std::string>{"127.0.0.2", "::1"}));
}

TEST(TreeTransferOptionsTest, RejectsInvalidPeerAddresses) {
    for (const char* value : {"", "peer.example", "127.0.0.1,", "127.0.0.1,,127.0.0.2",
                              "127.0.0.1,127.0.0.2,127.0.0.3"}) {
        const char* argv[] = {"client", "--auth-probe", "--link-set-links", "2",
                              "--peer-addresses", value};
        auto result = cpnetflux::config::parseTreeTransferOptions(
            static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
        EXPECT_FALSE(result.isOk()) << value;
    }
}

TEST(TreeTransferOptionsTest, ParsesNumericLocalBindAddresses) {
    const char* argv[] = {
        "cpnetflux-tree-upload-client",
        "--source-dir", "/tmp",
        "--dest-dir", "remote",
        "--local-bind-addresses", "192.0.2.10,2001:db8::10",
        "--link-set-links", "2"
    };
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    ASSERT_EQ(parsed.value().localBindAddresses.size(), 2U);
    EXPECT_EQ(parsed.value().localBindAddresses[0], "192.0.2.10");
    EXPECT_EQ(parsed.value().localBindAddresses[1], "2001:db8::10");
}

TEST(TreeTransferOptionsTest, RejectsNonNumericLocalBindAddress) {
    const char* argv[] = {
        "cpnetflux-tree-upload-client",
        "--source-dir", "/tmp",
        "--dest-dir", "remote",
        "--local-bind-address", "eth1"
    };
    auto parsed = cpnetflux::config::parseTreeTransferOptions(
        static_cast<int>(std::size(argv)), argv, cpnetflux::config::TreeTransferRole::Upload);
    ASSERT_FALSE(parsed.isOk());
}

TEST(TreeTransferOptionsTest, ExportsServerRdmaReceiveQueueObservations) {
    cpnetflux::core::io::PersistentFileTiming timing;
    timing.rdmaReceiveObservationAvailable = true;
    timing.rdmaTransportStats.receiveBytes = 65536;
    timing.rdmaTransportStats.negotiatedReceiveQueueDepth = 128;
    timing.rdmaTransportStats.negotiatedPathMtuBytes = 1024;
    timing.rdmaTransportStats.negotiatedMinRnrTimer = 12;
    timing.rdmaTransportStats.negotiatedRnrRetry = 7;
    timing.rdmaTransportStats.receiveCompletions = 1;
    timing.rdmaTransportStats.receivePostCalls = 129;
    timing.rdmaTransportStats.receiveReposts = 1;
    timing.rdmaTransportStats.receiveCompletionPollCalls = 8193;
    timing.rdmaTransportStats.receiveCompletionEmptyPollCalls = 8192;
    timing.rdmaTransportStats.receiveCompletionEventWaits = 12;
    timing.rdmaTransportStats.receiveCompletionWaitCount = 1;
    timing.rdmaTransportStats.receiveCompletionWaitNanoseconds = 250000;
    std::ostringstream json;
    cpnetflux::core::io::appendPersistentFileTimings(
        json, std::vector<cpnetflux::core::io::PersistentFileTiming>{timing});
    EXPECT_NE(json.str().find("\"rdma_receive_observation\""), std::string::npos);
    EXPECT_NE(json.str().find("\"negotiated_receive_queue_depth\":128"), std::string::npos);
    EXPECT_NE(json.str().find("\"negotiated_path_mtu_bytes\":1024"), std::string::npos);
    EXPECT_NE(json.str().find("\"negotiated_min_rnr_timer\":12"), std::string::npos);
    EXPECT_NE(json.str().find("\"negotiated_rnr_retry\":7"), std::string::npos);
    EXPECT_NE(json.str().find("\"receive_completion_empty_poll_calls\":8192"), std::string::npos);
    EXPECT_NE(json.str().find("\"receive_completion_event_waits\":12"), std::string::npos);
    EXPECT_NE(json.str().find("\"receive_completion_wait_seconds\":0.00025"), std::string::npos);
}

TEST(TreeTransferOptionsTest, TcpSourcePortPlanIsExplicitAndDownloadOnly) {
    const char* args[]{"client", "--auth-probe", "--local-bind-address", "127.0.0.1",
        "--host", "127.0.0.1", "--tcp-data-source-port-plan", "/tmp/cpnetflux-plan"};
    auto result=cpnetflux::config::parseTreeTransferOptions(std::size(args),args,
        cpnetflux::config::TreeTransferRole::Download);
    ASSERT_TRUE(result.isOk()) << result.status().message();
    auto upload=cpnetflux::config::parseTreeTransferOptions(std::size(args),args,
        cpnetflux::config::TreeTransferRole::Upload);
    EXPECT_FALSE(upload.isOk());
}

TEST(TreeTransferOptionsTest, RejectsAmbiguousTcpSourcePortPlanEndpoints) {
 using cpnetflux::config::TreeTransferRole;
 for (const char* local:{"::1",""}) {
  const char* args[]{"client","--auth-probe","--local-bind-address",local,"--tcp-data-source-port-plan","plan"};
  EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(std::size(args),args,TreeTransferRole::Download).isOk());
 }
 const char* rdma[]{"client","--auth-probe","--local-bind-address","127.0.0.1","--data-transport","rdma","--tcp-data-source-port-plan","plan"};
 EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(std::size(rdma),rdma,TreeTransferRole::Download).isOk());
 const char* dns[]{"client","--auth-probe","--local-bind-address","127.0.0.1","--host","localhost","--tcp-data-source-port-plan","plan"};
 EXPECT_FALSE(cpnetflux::config::parseTreeTransferOptions(std::size(dns),dns,TreeTransferRole::Download).isOk());
}

TEST(TreeTransferOptionsTest, DownloadParseDoesNotCreateThroughSymlinkAncestor) {
    namespace fs = std::filesystem;
    auto root = fs::temp_directory_path()/"cpnetflux-options-no-side-effects";
    fs::remove_all(root);fs::create_directories(root/"outside");
    fs::create_directory_symlink(root/"outside",root/"link");
    auto target=(root/"link"/"uncreated").string();
    const char* argv[]={"cpnetflux-tree-download-client","--source-dir","dataset","--dest-dir",target.c_str()};
    auto result=cpnetflux::config::parseTreeTransferOptions(std::size(argv),argv,cpnetflux::config::TreeTransferRole::Download);
    EXPECT_TRUE(result.isOk());
    EXPECT_TRUE(fs::is_empty(root/"outside"));
    fs::remove_all(root);
}

TEST(TreeTransferOptionsTest, AutomaticDownloadUsesAvailableLanesAndNoPortPlan) {
    using namespace cpnetflux::config;
    const char* argv[]{"download", "--host", "127.0.0.1", "--source-dir", "src",
        "--dest-dir", "target", "--local-bind-address", "127.0.0.1", "--resume"};
    auto parsed = parseTreeTransferOptions(std::size(argv), argv, TreeTransferRole::Download,
                                           DownloadDefaults::Automatic);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    const auto& o = parsed.value();
    EXPECT_TRUE(o.automaticTcpDownload);
    EXPECT_TRUE(o.resume);
    EXPECT_TRUE(o.tcpDataSourcePortPlan.empty());
    EXPECT_EQ(o.connections, o.fileParallelism);
    EXPECT_GE(o.connections, 1u);
    EXPECT_LE(o.connections, 8u);
    EXPECT_EQ(o.controlReuseMode, ControlReuseMode::Worker);
    EXPECT_EQ(o.dataFrameBytes, 262144u);
    EXPECT_EQ(o.checksumAlgorithm, cpnetflux::checksum::ChecksumAlgorithm::Crc32c);
    EXPECT_EQ(o.finalVerifyPolicy, cpnetflux::core::session::FinalVerifyPolicy::VerifiedChunks);
    EXPECT_EQ(o.rangeCheckpointBatchChunks, 256u);
}

TEST(TreeTransferOptionsTest, ManualDownloadPreservesExplicitPolicies) {
    using namespace cpnetflux::config;
    const char* argv[]{"download", "--source-dir", "src", "--dest-dir", "target",
        "--connections", "1", "--final-verify-policy", "full"};
    auto parsed = parseTreeTransferOptions(std::size(argv), argv, TreeTransferRole::Download,
                                           DownloadDefaults::Automatic);
    ASSERT_TRUE(parsed.isOk()) << parsed.status().message();
    const auto& o = parsed.value();
    EXPECT_TRUE(o.automaticTcpDownload);
    EXPECT_EQ(o.fileParallelism, 1u);
    EXPECT_EQ(o.dataFrameBytes, 262144u);
    EXPECT_EQ(o.finalVerifyPolicy, cpnetflux::core::session::FinalVerifyPolicy::Full);
}

TEST(TreeTransferOptionsTest, DownloadPlanPreservesOldAutomaticProfile) {
    using namespace cpnetflux::config;
    const char* args[]{"cpnetflux", "--host", "127.0.0.1", "--port", "45000",
                       "--source-dir", "src", "--dest-dir", "/tmp/out", "--tcp-download-policy", "compatible"};
    auto parse = [&] {
        return parseTreeTransferOptions(std::size(args), args, TreeTransferRole::Download,
                                        DownloadDefaults::Automatic);
    };
    auto opts = parse();
    ASSERT_TRUE(opts.isOk()) << opts.status().message();
    EXPECT_TRUE(opts.value().automaticTcpDownload);
    EXPECT_EQ(opts.value().tcpDownloadPolicy, TcpDownloadPolicy::Compatible);
    EXPECT_EQ(opts.value().rangeCheckpointBatchChunks, 256U);
    EXPECT_EQ(opts.value().manifestFlushIntervalChunks, 16U);
    args[10] = "auto";
    opts = parse();
    ASSERT_TRUE(opts.isOk());
    EXPECT_EQ(opts.value().tcpDownloadPolicy, TcpDownloadPolicy::Auto);
    args[10] = "performance";
    opts = parse();
    ASSERT_TRUE(opts.isOk());
    EXPECT_TRUE(opts.value().automaticTcpDownload);
    EXPECT_EQ(opts.value().tcpDownloadPolicy, TcpDownloadPolicy::Performance);
    args[10] = "force";
    EXPECT_FALSE(parse().isOk());
    args[10] = "auto";
    EXPECT_FALSE(parseTreeTransferOptions(std::size(args), args, TreeTransferRole::Upload).isOk());
}

TEST(TreeTransferOptionsTest, EqualFlagsKeepAutomaticAndRespectOverrides) {
    using namespace cpnetflux::config;
    const char* args[]{"download", "--source-dir", "src", "--dest-dir", "target",
        "--connections", "8", "--data-transport", "tcp", "--checksum", "crc32c",
        "--file-parallelism", "4", "--range-checkpoint-batch-chunks", "1",
        "--data-frame-bytes", "65532", "--final-verify-policy", "full",
        "--tcp-download-policy", "auto"};
    auto automatic = parseTreeTransferOptions(11, args, TreeTransferRole::Download, DownloadDefaults::Automatic);
    ASSERT_TRUE(automatic.isOk());
    EXPECT_TRUE(automatic.value().automaticTcpDownload);
    EXPECT_EQ(automatic.value().dataFrameBytes, 262144U);
    EXPECT_EQ(automatic.value().fileParallelism, 8U);
    EXPECT_EQ(automatic.value().rangeCheckpointBatchChunks, 256U);
    for (auto d : {DownloadDefaults::Automatic, DownloadDefaults::Standard}) {
        auto result = parseTreeTransferOptions(std::size(args), args, TreeTransferRole::Download, d);
        ASSERT_TRUE(result.isOk()) << result.status().message();
        const auto& o = result.value();
        EXPECT_TRUE(o.automaticTcpDownload);
        EXPECT_EQ(o.connections, 8U);
        EXPECT_EQ(o.fileParallelism, 4U);
        EXPECT_EQ(o.rangeCheckpointBatchChunks, 1U);
        EXPECT_EQ(o.dataFrameBytes, 65532U);
        EXPECT_EQ(o.finalVerifyPolicy, cpnetflux::core::session::FinalVerifyPolicy::Full);
    }
}

TEST(TreeTransferOptionsTest, StandalonePreservesFullAndReceivesAutomaticFrames) {
    using namespace cpnetflux::config;
    const char* args[]{"download", "--source-dir", "src", "--dest-dir", "target",
                       "--connections", "4", "--data-transport", "tcp", "--checksum", "crc32c"};
    auto parsed = parseTreeTransferOptions(std::size(args), args, TreeTransferRole::Download,
                                          DownloadDefaults::Standalone);
    ASSERT_TRUE(parsed.isOk());
    EXPECT_TRUE(parsed.value().automaticTcpDownload);
    EXPECT_EQ(parsed.value().fileParallelism, 4U);
    EXPECT_EQ(parsed.value().finalVerifyPolicy, cpnetflux::core::session::FinalVerifyPolicy::Full);
    EXPECT_EQ(parsed.value().rangeCheckpointBatchChunks, 0u);
    EXPECT_EQ(parsed.value().dataFrameBytes, 262144u);
    for (unsigned lanes : {2, 4, 6}) {
        cpnetflux::storage::PreparationGuard guard(false, true, lanes);
        EXPECT_EQ(guard.snapshot().limit, lanes);
    }
}

TEST(TreeTransferOptionsTest, QuotaIsIndependentOfMountFreeSpace) {
    using namespace cpnetflux::core::io;
    EXPECT_EQ(remainingHardQuota(0, 4096), UINT64_MAX);
    EXPECT_EQ(remainingHardQuota(UINT64_MAX, 1), UINT64_MAX);
    EXPECT_EQ(remainingHardQuota(5, 5120), 0U);
    EXPECT_EQ(remainingHardQuota(5, 5121), 0U);
    const auto free = remainingHardQuota(25815296, 1310720);
    EXPECT_EQ(free, 26433552384ULL);
    EXPECT_LT(free, 25ULL << 30);
    EXPECT_EQ(chooseDownload(2, free, 55ULL<<30, 16000, 25000000000ULL, 8).plan, TcpDownloadPlan::Striped);
    EXPECT_EQ(chooseDownload(2, free, 55ULL<<30, 16000, 25ULL<<30, 8).plan, TcpDownloadPlan::Compatible);
}

TEST(TreeTransferOptionsTest, DownloadPlanUsesActualSizeAndBoundedSupply) {
    using namespace cpnetflux::core::io;
    constexpr auto GiB = 1ULL << 30;
    EXPECT_EQ(chooseDownload(1, 2*GiB, 2*GiB, 384, GiB, 4).plan, TcpDownloadPlan::Inline);
    EXPECT_EQ(chooseDownload(2, 26*GiB, 29*GiB, 9216, 25000000000ULL, 8).plan, TcpDownloadPlan::Striped);
    for (auto c : {chooseDownload(0, 2*GiB, 2*GiB, 512, GiB, 4),
                   chooseDownload(1, GiB, 2*GiB, 512, GiB, 4),
                   chooseDownload(2, 2*GiB, GiB, 512, GiB, 4),
                   chooseDownload(2, 2*GiB, 2*GiB, 383, GiB, 4),
                   chooseDownload(1, UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX, 8)})
        EXPECT_EQ(c.plan, TcpDownloadPlan::Compatible);
}

TEST(TreeTransferOptionsTest, DownloadLeaseRandomLengthsAndSignedBoundaries) {
    using namespace cpnetflux::core::io;
    constexpr auto GiB = 1ULL << 30;
    std::uint64_t seed = 37;
    for (unsigned lanes = 2; lanes <= 8; ++lanes) {
        auto check = [lanes](std::uint64_t size) {
            const auto count = taperedRangeCount(size, lanes);
            ASSERT_GT(count, 0u);
            std::uint64_t offset = 0;
            for (unsigned i = 1; i <= count; ++i) {
                const auto end = taperedBoundary(size, i, lanes);
                ASSERT_GT(end, offset);
                ASSERT_LE(end, size);
                ASSERT_EQ(offset % (2ULL << 20), 0u);
                ASSERT_TRUE(matchesDownloadLease(size, i, count, offset, end-offset, lanes));
                ASSERT_FALSE(matchesDownloadLease(size, i, count, offset, end-offset-1, lanes));
                ASSERT_FALSE(matchesDownloadLease(size, i, count+1, offset, end-offset, lanes));
                ASSERT_FALSE(matchesDownloadLease(size, i, count, offset+1, end-offset, lanes));
                offset = end;
            }
            ASSERT_EQ(offset, size);
            EXPECT_FALSE(matchesDownloadLease(size, 0, count, 0, 0, lanes));
            EXPECT_FALSE(matchesDownloadLease(size, count, count, UINT64_MAX, 2, lanes));
        };
        const auto threshold = lanes * (16ULL << 20);
        EXPECT_FALSE(supportedDownloadSize(threshold, lanes));
        for (auto n : {threshold+1, 256ULL<<20, GiB, 4*GiB, 8*GiB, 16*GiB, 16*GiB+1,
                       25000000000ULL, 25*GiB, 32*GiB, 32*GiB+1, 0x7fffffffffffffffULL}) check(n);
        for (unsigned i=0; i<2048; ++i) {
            seed = seed * 6364136223846793005ULL + 1;
            check(threshold + 1 + seed % (i%2 ? 64*GiB : INT64_MAX-threshold));
        }
    }
    EXPECT_FALSE(supportedDownloadSize(0));
    EXPECT_FALSE(supportedDownloadSize(UINT64_MAX));
    EXPECT_FALSE(supportedDownloadSize(GiB, 0));
    EXPECT_FALSE(supportedDownloadSize(GiB, 9));
}

TEST(TmpfsPagePipeline, DownloadPressureAdaptsOncePerFreshInterval) {
    using namespace cpnetflux::storage;
    PreparationGuard guard(false, false);
    constexpr auto flags = ReceivePressure::Monitored;
    guard.observe(flags, {true, 100, 2});
    ASSERT_EQ(guard.snapshot().limit, 4U);
    for (unsigned i=0; i<8; ++i) guard.observe(flags, {true, 100, 2});
    EXPECT_EQ(guard.snapshot().limit, 8U);
    guard.observe(flags, {true, 5100, 2});
    for (unsigned i=0; i<64; ++i) guard.observe(flags, {false, 5100, 2});
    EXPECT_EQ(guard.snapshot().limit, 7U);
    for (unsigned i=1; i<=8; ++i) guard.observe(flags, {true, 5100+600*i, 2});
    EXPECT_EQ(guard.snapshot().minimum, 3U);
    EXPECT_EQ(guard.snapshot().oob, 9800U);
    EXPECT_EQ(guard.snapshot().down, 5U);
    for (unsigned i=0; i<10; ++i) guard.observe(flags, {true, 9900, 2});
    EXPECT_EQ(guard.snapshot().up, 9U);
    EXPECT_EQ(guard.snapshot().limit, 8U);
    EXPECT_FALSE(guard.snapshot().stop);
}

TEST(TmpfsPagePipeline, DownloadGuardOwnsLookaheadAndPhysicalStop) {
    using namespace cpnetflux::storage;
    PreparationGuard guard(true, false);
    constexpr auto flags = ReceivePressure::Monitored;
    EXPECT_EQ(guard.leadFrames(), 2U);
    for (unsigned i=0; i<3; ++i) guard.observe(flags, {true, 10, 50});
    EXPECT_EQ(guard.leadFrames(), 4U);
    guard.observe(flags, {true, 410, 50});
    EXPECT_EQ(guard.leadFrames(), 2U);
    guard.observe(flags, {true, 410, 51});
    for (unsigned i=0; i<6; ++i) guard.observe(flags, {true, 410, 51});
    EXPECT_STREQ(guard.snapshot().stop, "rx-physical-drop");
    EXPECT_EQ(guard.leadFrames(), 0U);
    EXPECT_EQ(guard.snapshot().physical, 1U);
    PageFile file(8);
    file.guardPreparation(-1, false, false);
    ASSERT_TRUE(file.bypass());
    EXPECT_STREQ(file.feedback().stop, "rx-counters-unavailable");
}

TEST(TmpfsPagePipeline, DownloadGuardCostsAndCounterReset) {
    using namespace cpnetflux::storage;
    constexpr auto flags = ReceivePressure::Monitored;
    PreparationGuard guard(true, true);
    guard.observe(flags, {true, 2, 3});
    EXPECT_EQ(guard.snapshot().limit, 6U);
    for (unsigned i=0; i<256; ++i) {
        guard.acquire();
        guard.release(.004);
    }
    guard.observe(flags,{true,2,3});
    EXPECT_EQ(guard.snapshot().limit,5U);
    guard.observe(flags,{true,1,3});
    EXPECT_STREQ(guard.snapshot().stop, "rx-counters-unavailable");
}

TEST(TmpfsPagePipeline, AdaptiveLeadStaysInsideCurrentExtent) {
    using namespace cpnetflux::storage;
    PreparationGuard guard(true, false);
    constexpr auto flags = ReceivePressure::Monitored;
    guard.observe(flags,{true,42,0});
    for (unsigned n=0; n<4; ++n) {
        EXPECT_EQ(guard.leadFrames(),2U+2*n);
        guard.observe(flags,{true,42,0});
        guard.observe(flags,{true,42,0});
    }
    EXPECT_EQ(guard.snapshot().late,3U);
    guard.observe(flags,{true,42,3});
    EXPECT_EQ(guard.leadFrames(),0U);
    EXPECT_EQ(guard.snapshot().suppressed,1U);
}

TEST(TmpfsPagePipeline, DownloadSeparatesLeadFromWorkerRecovery) {
    using namespace cpnetflux::storage;
    PreparationGuard guard(true, false);
    constexpr auto flags = ReceivePressure::Monitored;
    guard.observe(flags, {true, 0, 0});
    guard.acquire();
    guard.release(.001);
    for (unsigned i=1; i<=7; ++i) {
        guard.observe(flags, {true, 0, 0, 123});
        guard.observe(flags, {false, 0, 0, 123});
        EXPECT_EQ(guard.snapshot().limit, i < 2 ? 3U : i < 4 ? 4U : 5U);
        if (i==2) EXPECT_EQ(guard.leadFrames(),4U);
        if (i==6) EXPECT_EQ(guard.leadFrames(),8U);
    }
    EXPECT_EQ(guard.snapshot().limit,5U);
    guard.observe(flags, {true, 0, 0});
    EXPECT_EQ(guard.snapshot().limit,6U);
    guard.observe(flags, {true, 1, 0});
    EXPECT_EQ(guard.leadFrames(),6U);
    EXPECT_EQ(guard.snapshot().limit,6U);
    guard.observe(flags, {true, 150, 0});
    EXPECT_EQ(guard.snapshot().limit,5U);
    const auto state = guard.snapshot();
    EXPECT_EQ(state.windows[1].meanUs,1000U);
    EXPECT_EQ(state.windows[1].queued,123);
    EXPECT_EQ(state.windows[10].permits,6U);
    EXPECT_EQ(state.windows[10].frames,6U);
    EXPECT_EQ(state.windows[10].oob,149U);
    for (int i=0; i<150; ++i) guard.observe(flags, {true, 150, 0});
    EXPECT_EQ(guard.snapshot().recorded,128U);
    guard.observe(flags, {true, 151, 3});
    EXPECT_EQ(guard.snapshot().physical,3U);
    EXPECT_STREQ(guard.snapshot().stop,"rx-physical-drop");
}

TEST(TmpfsPagePipeline, DownloadLastWorkerNeedsConsecutiveQuietSamples) {
    using namespace cpnetflux::storage;
    constexpr auto flags = ReceivePressure::Monitored;
    PreparationGuard guard(true, false);
    for (unsigned i=0; i<=7; ++i) guard.observe(flags,{true,0,0,1<<20});
    EXPECT_EQ(guard.snapshot().limit,5U);
    guard.observe(flags,{true,1,0,1<<20});
    for (int i=0; i<3; ++i) guard.observe(flags,{true,1,0,1<<20});
    EXPECT_EQ(guard.snapshot().limit,5U);
    guard.observe(flags,{true,1,0,1<<20});
    EXPECT_EQ(guard.snapshot().limit,6U);
    guard.observe(flags,{true,129,0,1<<20});
    EXPECT_EQ(guard.snapshot().limit,5U);
    guard.observe(flags,{true,129,1,1<<20});
    EXPECT_STREQ(guard.snapshot().stop,"rx-physical-drop");
}

TEST(TmpfsPagePipeline, DownloadSingleNodeStartsBelowReference) {
    using namespace cpnetflux::storage;
    PreparationGuard guard(false, false), reference(false, true);
    EXPECT_EQ(reference.snapshot().limit,8U);
    for (unsigned i=0; i<5; ++i)
        guard.observe(ReceivePressure::Monitored,{true, i*512, 0});
    EXPECT_EQ(guard.snapshot().minimum,3U);
    EXPECT_EQ(guard.snapshot().windows[1].permits,4U);
    EXPECT_EQ(guard.snapshot().down,1U);
    EXPECT_EQ(guard.snapshot().up,0U);
}

TEST(TmpfsPagePipeline, DownloadQueuedConsumerRecoversThroughSmallInterfaceDeltas) {
    using namespace cpnetflux::storage;
    constexpr auto flags = ReceivePressure::Monitored;
    for (int queued : {-1, 0, (512 << 10)-1, 512 << 10}) {
        PreparationGuard guard(true, false);
        for (unsigned i=0; i<=24; ++i) {
            guard.observe(flags, {true, i*50, 0, queued});
            guard.observe(flags, {false, i*50, 0, queued});
        }
        const bool backed = queued >= (512 << 10);
        EXPECT_EQ(guard.snapshot().limit, backed ? 5U : 3U);
        EXPECT_EQ(guard.leadFrames(), backed ? 8U : 2U);
        guard.observe(flags,{true, 1328, 0, queued});
        EXPECT_EQ(guard.snapshot().limit, backed ? 4U : 3U);
        EXPECT_EQ(guard.leadFrames(), backed ? 6U : 2U);
        guard.observe(flags,{true, 1328, 12, queued});
        EXPECT_EQ(guard.leadFrames(),0U);
        EXPECT_STREQ(guard.snapshot().stop,"rx-physical-drop");
    }
}
