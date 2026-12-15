cmake_minimum_required(VERSION 3.20)

project(
    CPNetFlux
    VERSION 0.1.0
    DESCRIPTION "GridFTP-compatible high-performance transfer foundation"
    LANGUAGES C CXX
)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "CPNetFlux is Linux-only.")
endif()

option(CPNETFLUX_BUILD_DESKTOP "Build and package the Qt desktop and local agent" OFF)

option(CPNETFLUX_BUILD_TESTS "Build CPNetFlux tests" ON)
option(CPNETFLUX_ENABLE_ISAL "Enable Intel ISA-L CRC32C acceleration when available" ON)
option(CPNETFLUX_ENABLE_IO_URING "Enable optional file-IO-only io_uring backend" OFF)
option(CPNETFLUX_ENABLE_TLS "Enable optional OpenSSL control-plane TLS alpha support when available" ON)
option(CPNETFLUX_ENABLE_RDMA "Enable native RDMA data transport when rdma-core is available" ON)
option(CPNETFLUX_ENABLE_CROSS_DOMAIN_TESTS "Enable SSH-driven Shenzhen/Shanghai interoperability tests" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(CPNETFLUX_ZSTD QUIET IMPORTED_TARGET libzstd)
    pkg_check_modules(CPNETFLUX_LZ4 QUIET IMPORTED_TARGET liblz4)
endif()
if(NOT CPNETFLUX_ZSTD_FOUND)
    message(WARNING "libzstd was not found; zstd DATA compression is disabled")
endif()
if(NOT CPNETFLUX_LZ4_FOUND)
    message(WARNING "liblz4 was not found; lz4 DATA compression is disabled")
endif()
find_package(spdlog CONFIG QUIET)
if(CPNETFLUX_BUILD_TESTS)
    find_package(GTest CONFIG QUIET)
endif()

FetchContent_Declare(
    spdlog
    GIT_REPOSITORY https://github.com/gabime/spdlog.git
    GIT_TAG v1.17.0
)

set(CPNETFLUX_HAS_ISAL 0)
if(CPNETFLUX_ENABLE_ISAL AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i[3-6]86")
    FetchContent_Declare(
        isal
        GIT_REPOSITORY https://github.com/intel/isa-l.git
        GIT_TAG 7c3479e0a9dac17f448603ec1ad64c7c625f530c
    )
    set(ISAL_BUILD_TESTS OFF CACHE BOOL "Disable ISA-L tests in CPNetFlux" FORCE)
    set(ISAL_BUILD_PERF_TESTS OFF CACHE BOOL "Disable ISA-L perf tests in CPNetFlux" FORCE)
    set(ISAL_BUILD_FUZZ_TESTS OFF CACHE BOOL "Disable ISA-L fuzz tests in CPNetFlux" FORCE)
    set(ISAL_BUILD_ISAL_SHIM OFF CACHE BOOL "Disable ISA-L shim in CPNetFlux" FORCE)
    set(ISAL_BUILD_IGZIP_CLI OFF CACHE BOOL "Disable ISA-L CLI in CPNetFlux" FORCE)
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build ISA-L statically in CPNetFlux" FORCE)
    FetchContent_MakeAvailable(isal)
    if(TARGET isal)
        set(CPNETFLUX_HAS_ISAL 1)
        message(STATUS "CPNetFlux ISA-L CRC32C acceleration enabled")
    endif()
endif()
FetchContent_Declare(
    googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.17.0
)

if(NOT spdlog_FOUND)
    FetchContent_MakeAvailable(spdlog)
endif()

set(CPNETFLUX_CRC32C_HW_SOURCE src/checksum/crc32c_hw_stub.cpp)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i[3-6]86"
   AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(CPNETFLUX_CRC32C_HW_SOURCE src/checksum/crc32c_hw_x86.cpp)
    set_source_files_properties(src/checksum/crc32c_hw_x86.cpp
        PROPERTIES
            COMPILE_OPTIONS "-msse4.2"
    )
endif()

set(CPNETFLUX_FILE_IO_URING_SOURCE src/storage/file_io_uring_stub.cpp)
set(CPNETFLUX_HAS_IO_URING 0)
if(CPNETFLUX_ENABLE_IO_URING)
    find_path(CPNETFLUX_LIBURING_INCLUDE_DIR NAMES liburing.h)
    find_library(CPNETFLUX_LIBURING_LIBRARY NAMES uring)
    if(CPNETFLUX_LIBURING_INCLUDE_DIR AND CPNETFLUX_LIBURING_LIBRARY)
        set(CPNETFLUX_FILE_IO_URING_SOURCE src/storage/file_io_uring.cpp)
        set(CPNETFLUX_HAS_IO_URING 1)
        message(STATUS "CPNetFlux io_uring backend enabled")
    else()
        message(WARNING "CPNETFLUX_ENABLE_IO_URING=ON but liburing was not found; building unavailable backend stub")
    endif()
endif()

set(CPNETFLUX_TLS_SOURCE src/core/io/tls_socket_stub.cpp)
set(CPNETFLUX_HAS_TLS 0)
if(CPNETFLUX_ENABLE_TLS)
    find_package(OpenSSL QUIET)
    if(OpenSSL_FOUND)
        set(CPNETFLUX_TLS_SOURCE src/core/io/tls_socket.cpp)
        set(CPNETFLUX_HAS_TLS 1)
        message(STATUS "CPNetFlux control-plane TLS alpha enabled with OpenSSL")
    else()
        message(WARNING "OpenSSL development files were not found; building TLS unavailable stub")
    endif()
endif()

set(CPNETFLUX_HAS_RDMA 0)
if(CPNETFLUX_ENABLE_RDMA)
    find_path(CPNETFLUX_RDMA_INCLUDE_DIR NAMES rdma/rdma_cma.h)
    find_path(CPNETFLUX_IBVERBS_INCLUDE_DIR NAMES infiniband/verbs.h)
    find_library(CPNETFLUX_RDMACM_LIBRARY NAMES rdmacm)
    find_library(CPNETFLUX_IBVERBS_LIBRARY NAMES ibverbs)
    if(CPNETFLUX_RDMA_INCLUDE_DIR AND CPNETFLUX_IBVERBS_INCLUDE_DIR AND
       CPNETFLUX_RDMACM_LIBRARY AND CPNETFLUX_IBVERBS_LIBRARY)
        set(CPNETFLUX_HAS_RDMA 1)
        message(STATUS "CPNetFlux native RDMA data transport enabled")
    else()
        message(WARNING "CPNETFLUX_ENABLE_RDMA=ON but rdma-core development files were not found; building unavailable backend stub")
    endif()
endif()

add_library(cpnetflux_core STATIC
    src/checkpoint/download_manifest.cpp
    src/checkpoint/manifest_store.cpp
    src/checkpoint/transfer_manifest.cpp
    src/checksum/checksum.cpp
    src/checksum/crc32c.cpp
    ${CPNETFLUX_CRC32C_HW_SOURCE}
    src/checksum/crc32c_isal.cpp
    src/common/throughput_counter.cpp
    src/common/version.cpp
    src/config/file_transfer_options.cpp
    src/config/file_download_options.cpp
    src/config/tree_transfer_options.cpp
    src/config/sink_options.cpp
    src/core/chunk/chunk_planner.cpp
    src/core/chunk/range_planner.cpp
    src/core/chunk/range_list.cpp
    src/core/chunk/transfer_progress.cpp
    src/core/io/compression_controller.cpp
    src/core/io/connection_context.cpp
    src/core/io/file_download_client.cpp
    src/core/io/file_download_sender.cpp
    src/core/io/unified_file_transfer.cpp
    src/core/io/file_transfer_client.cpp
    src/core/io/file_transfer_server.cpp
    src/core/io/framed_data_socket.cpp
    src/core/io/data_transport.cpp
    src/core/io/rdma_data_socket.cpp
    src/core/io/persistent_data_session.cpp
    src/core/io/persistent_tree_transfer.cpp
    src/core/io/persistent_directory.cpp
    src/core/io/member_work_profile.cpp
    src/core/io/sender_work_profile.cpp
    src/core/io/payload_pipeline.cpp
    src/core/io/parallel_compression_executor.cpp
    src/core/io/transfer_stages.cpp
    src/core/io/dynamic_file_queue.cpp
    src/core/io/work_executor.cpp
    src/core/io/persistent_directory_batch.cpp
    src/core/io/tcp_source_port_plan.cpp
    src/core/io/socket_utils.cpp
    src/core/io/tcp_sink_client.cpp
    src/core/io/tcp_sink_server.cpp
    ${CPNETFLUX_TLS_SOURCE}
    src/core/io/tree_pipeline_control_io.cpp
    src/core/io/tree_transfer_client.cpp
    src/core/metrics/error_code.cpp
    src/core/metrics/event_log.cpp
    src/core/metrics/transfer_phase_stats.cpp
    src/core/protocol/compressed_data.cpp
    src/core/protocol/frame.cpp
    src/core/scheduler/compression_advisor.cpp
    src/core/scheduler/feedback_controller.cpp
    src/core/scheduler/link_manager.cpp
    src/core/scheduler/link_set.cpp
    src/core/scheduler/metrics_writer.cpp
    src/core/scheduler/scheduler.cpp
    src/core/scheduler/task_queue.cpp
    src/core/scheduler/work_item_planner.cpp
    src/core/session/download_session.cpp
    src/core/session/commit_sync_policy.cpp
    src/core/session/final_verify_policy.cpp
    src/core/session/manifest_flush_policy.cpp
    src/core/session/transfer_session.cpp
    src/core/tree/tree_manifest.cpp
    src/core/tree/tree_hash.cpp
    src/core/tree/tree_manifest_writer.cpp
    src/core/tree/tree_scan.cpp
    src/protocol/control/control_command.cpp
    src/protocol/control/control_auth.cpp
    src/protocol/control/control_options.cpp
    src/protocol/control/control_server.cpp
    src/protocol/control/site_policy.cpp
    src/storage/file_io.cpp
    src/storage/mapped_file_window.cpp
    src/storage/tmpfs_receive_pipeline.cpp
    ${CPNETFLUX_FILE_IO_URING_SOURCE}
    src/storage/posix_file.cpp
    src/storage/preallocate_mode.cpp
)

add_library(CPNetFlux::core ALIAS cpnetflux_core)

target_include_directories(cpnetflux_core
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
)

target_link_libraries(cpnetflux_core
    PUBLIC
        Threads::Threads
        spdlog::spdlog
    PRIVATE
        ZLIB::ZLIB
)
if(CPNETFLUX_HAS_ISAL)
    target_link_libraries(cpnetflux_core PRIVATE isal)
endif()
if(CPNETFLUX_ZSTD_FOUND)
    target_link_libraries(cpnetflux_core PRIVATE PkgConfig::CPNETFLUX_ZSTD)
    target_compile_definitions(cpnetflux_core PRIVATE CPNETFLUX_HAVE_ZSTD=1)
endif()
if(CPNETFLUX_LZ4_FOUND)
    target_link_libraries(cpnetflux_core PRIVATE PkgConfig::CPNETFLUX_LZ4)
    target_compile_definitions(cpnetflux_core PRIVATE CPNETFLUX_HAVE_LZ4=1)
endif()


target_compile_definitions(cpnetflux_core
    PUBLIC
        CPNETFLUX_HAS_IO_URING=${CPNETFLUX_HAS_IO_URING}

        CPNETFLUX_HAS_ISAL=${CPNETFLUX_HAS_ISAL}
        CPNETFLUX_HAS_TLS=${CPNETFLUX_HAS_TLS}
        CPNETFLUX_HAS_RDMA=${CPNETFLUX_HAS_RDMA}
)

if(CPNETFLUX_HAS_IO_URING)
    target_include_directories(cpnetflux_core
        PRIVATE
            ${CPNETFLUX_LIBURING_INCLUDE_DIR}
    )
    target_link_libraries(cpnetflux_core
        PRIVATE
            ${CPNETFLUX_LIBURING_LIBRARY}
    )
endif()

if(CPNETFLUX_HAS_TLS)
    target_link_libraries(cpnetflux_core
        PRIVATE
            OpenSSL::SSL
            OpenSSL::Crypto
    )
endif()

if(CPNETFLUX_HAS_RDMA)
    target_include_directories(cpnetflux_core PRIVATE
        ${CPNETFLUX_RDMA_INCLUDE_DIR}
        ${CPNETFLUX_IBVERBS_INCLUDE_DIR}
    )
    target_link_libraries(cpnetflux_core PRIVATE
        ${CPNETFLUX_RDMACM_LIBRARY}
        ${CPNETFLUX_IBVERBS_LIBRARY}
    )
endif()

target_compile_features(cpnetflux_core PUBLIC cxx_std_20)

add_executable(cpnetflux
    src/main.cpp
    src/apps/download_cli.cpp
)

target_link_libraries(cpnetflux
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-server
    src/apps/cpnetflux_server.cpp
)

target_link_libraries(cpnetflux-server
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-client
    src/apps/cpnetflux_client.cpp
)

target_link_libraries(cpnetflux-client
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-file-server
    src/apps/cpnetflux_file_server.cpp
)

target_link_libraries(cpnetflux-file-server
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-file-client
    src/apps/cpnetflux_file_client.cpp
)

target_link_libraries(cpnetflux-file-client
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-file-download-client
    src/apps/cpnetflux_file_download_client.cpp
)

target_link_libraries(cpnetflux-file-download-client
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-tree-upload-client
    src/apps/cpnetflux_tree_upload_client.cpp
)

target_link_libraries(cpnetflux-tree-upload-client
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-tree-download-client
    src/apps/cpnetflux_tree_download_client.cpp
    src/apps/download_cli.cpp
)

target_link_libraries(cpnetflux-tree-download-client
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-auth-probe
    src/apps/cpnetflux_auth_probe.cpp
)

target_link_libraries(cpnetflux-auth-probe
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-checksum-bench
    src/apps/cpnetflux_checksum_bench.cpp
)

target_link_libraries(cpnetflux-checksum-bench
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-storage-bench
    src/apps/cpnetflux_storage_bench.cpp
)

target_link_libraries(cpnetflux-storage-bench
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-rdma-socket-bench
    tools/perf/rdma_socket_bench.cpp
)

target_link_libraries(cpnetflux-rdma-socket-bench
    PRIVATE
        CPNetFlux::core
)

add_executable(cpnetflux-session-record-bench tools/perf/session_record_bench.cpp)
target_link_libraries(cpnetflux-session-record-bench PRIVATE CPNetFlux::core)
add_executable(cpnetflux-tree-manifest-serialization-bench tools/perf/tree_manifest_serialization_bench.cpp)
target_link_libraries(cpnetflux-tree-manifest-serialization-bench PRIVATE CPNetFlux::core)

add_executable(cpnetflux-tcp-frame-bench tools/perf/tcp_frame_bench.cpp)
target_link_libraries(cpnetflux-tcp-frame-bench PRIVATE CPNetFlux::core)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(CPNETFLUX_HAS_TLS)
        # OpenSSL supplies the independent SHA-256, the measured transport is plain TCP.
        add_executable(cpnetflux-v3-memory-bench tools/perf/cpnetflux_v3_memory_bench.cpp)
        target_link_libraries(cpnetflux-v3-memory-bench PRIVATE CPNetFlux::core OpenSSL::Crypto)
    endif()
    add_executable(cpnetflux-private-tmpfs-launcher tools/perf/private_tmpfs_launcher.cpp)
    target_compile_definitions(cpnetflux-private-tmpfs-launcher PRIVATE CPNETFLUX_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    add_executable(cpnetflux-offset-write-bench tools/perf/offset_write_bench.cpp)
    target_link_libraries(cpnetflux-offset-write-bench PRIVATE CPNetFlux::core)
    add_executable(cpnetflux-mapped-cost-bench tools/perf/cpnetflux_mapped_cost_bench.cpp
        tools/perf/mapped_window_lifecycle_bench.cpp)
    target_link_libraries(cpnetflux-mapped-cost-bench PRIVATE CPNetFlux::core)
    add_executable(cpnetflux-source-read-bench tools/perf/source_read_bench.cpp)
    target_link_libraries(cpnetflux-source-read-bench PRIVATE CPNetFlux::core)
    add_executable(cpnetflux-tcp-send-bench tools/perf/tcp_send_bench.cpp)
    target_link_libraries(cpnetflux-tcp-send-bench PRIVATE CPNetFlux::core)
endif()

add_executable(cpnetflux-gridftp-server
    src/apps/cpnetflux_gridftp_server.cpp
)

target_link_libraries(cpnetflux-gridftp-server
    PRIVATE
        CPNetFlux::core
)

if(CPNETFLUX_BUILD_TESTS)
    enable_testing()
    add_test(NAME cpnetflux_session_record_bench_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_session_record_bench_smoke.py
            --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_session_record_bench_smoke PROPERTIES TIMEOUT 20)
    if(NOT GTest_FOUND)
        FetchContent_MakeAvailable(googletest)
    endif()
    include(GoogleTest)

    add_executable(cpnetflux_unit_tests
        tests/unit/checksum_test.cpp
        tests/unit/tree_hash_test.cpp
        tests/unit/chunk_planner_test.cpp
        tests/unit/connection_context_test.cpp
        tests/unit/control_auth_test.cpp
        tests/unit/control_command_test.cpp
        tests/unit/control_options_test.cpp
        tests/unit/data_transport_test.cpp
        tests/unit/rdma_buffer_pool_test.cpp
        tests/unit/control_session_test.cpp
        tests/unit/compressed_data_test.cpp
        tests/unit/compression_controller_test.cpp
        tests/unit/parallel_compression_executor_test.cpp
        tests/unit/download_manifest_test.cpp
        tests/unit/manifest_serialization_work_test.cpp
        tests/unit/download_session_test.cpp
        tests/unit/event_log_test.cpp
        tests/unit/file_download_options_test.cpp
        tests/unit/file_io_test.cpp
        tests/unit/file_transfer_options_test.cpp
        tests/unit/frame_test.cpp
        tests/unit/range_planner_test.cpp
        tests/unit/persistent_data_session_test.cpp
        tests/unit/range_checkpoint_batch_test.cpp
        tests/unit/dynamic_file_queue_test.cpp
        tests/unit/hot_path_compression_test.cpp
        tests/unit/manifest_store_test.cpp
        tests/unit/posix_file_test.cpp
        tests/unit/range_list_test.cpp
        tests/unit/scheduler_compression_advisor_test.cpp
        tests/unit/scheduler_feedback_controller_test.cpp
        tests/unit/scheduler_link_manager_test.cpp
        tests/unit/scheduler_link_set_test.cpp
        tests/unit/scheduler_metrics_writer_test.cpp
        tests/unit/scheduler_task_queue_test.cpp
        tests/unit/scheduler_work_item_test.cpp
        tests/unit/sink_options_test.cpp
        tests/unit/tcp_source_port_plan_test.cpp
        tests/unit/socket_bind_test.cpp
        tests/unit/throughput_counter_test.cpp
        tests/unit/transfer_manifest_test.cpp
        tests/unit/transfer_session_test.cpp
        tests/unit/session_record_lookup_test.cpp
        tests/unit/transfer_stages_test.cpp
        tests/unit/transfer_progress_test.cpp
        tests/unit/tree_manifest_test.cpp
        tests/unit/tree_manifest_writer_test.cpp
        tests/unit/member_work_profile_test.cpp
        tests/unit/sender_work_profile_test.cpp
        tests/unit/tree_scan_test.cpp
        tests/unit/persistent_directory_test.cpp
        tests/unit/tree_transfer_options_test.cpp
        tests/unit/tree_pipeline_control_io_test.cpp
        tests/unit/tree_pipeline_state_test.cpp
        tests/unit/tree_pipeline_identity_test.cpp
        tests/unit/version_test.cpp
    )

    target_link_libraries(cpnetflux_unit_tests
        PRIVATE
            CPNetFlux::core
            GTest::gtest_main
    )

    gtest_discover_tests(cpnetflux_unit_tests)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME cpnetflux_source_port_plan_smoke COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/tools/test/run_cpnetflux_source_port_plan_smoke.py --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_source_port_plan_smoke PROPERTIES TIMEOUT 90)
    add_test(NAME cpnetflux_source_port_plan_generator COMMAND ${Python3_EXECUTABLE}
        ${CMAKE_SOURCE_DIR}/tools/test/test_cpnetflux_tcp_source_plan.py)


    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(cpnetflux_unit_tests PRIVATE tests/unit/gathered_write_test.cpp
            tests/unit/persistent_range_write_test.cpp
            tests/unit/mapped_file_window_test.cpp)
        target_link_options(cpnetflux_unit_tests PRIVATE "-Wl,--wrap=pwritev" "-Wl,--wrap=pwrite" "-Wl,--wrap=mmap")
        add_executable(cpnetflux_framed_socket_tests tests/unit/framed_data_socket_test.cpp)
        target_link_libraries(cpnetflux_framed_socket_tests PRIVATE CPNetFlux::core GTest::gtest_main)
        target_link_options(cpnetflux_framed_socket_tests PRIVATE
            "-Wl,--wrap=sendmsg" "-Wl,--wrap=send" "-Wl,--wrap=readv"
            "-Wl,--wrap=timerfd_settime" "-Wl,--wrap=read" "-Wl,--wrap=recv")
        if(CMAKE_SIZEOF_VOID_P EQUAL 8)
            target_compile_definitions(cpnetflux_framed_socket_tests PRIVATE CPNETFLUX_TEST_WRAP_NEW=1)
            target_link_options(cpnetflux_framed_socket_tests PRIVATE "-Wl,--wrap=_Znwm")
        endif()
        gtest_discover_tests(cpnetflux_framed_socket_tests)
        add_executable(cpnetflux_publication_tests tests/unit/publication_recovery_test.cpp)
        target_link_libraries(cpnetflux_publication_tests PRIVATE CPNetFlux::core GTest::gtest_main)
        target_link_options(cpnetflux_publication_tests PRIVATE
            "-Wl,--wrap=rename" "-Wl,--wrap=unlink" "-Wl,--wrap=fsync")
        gtest_discover_tests(cpnetflux_publication_tests PROPERTIES TIMEOUT 30)
        add_executable(cpnetflux_tcp_send_ownership_tests tests/unit/tcp_send_ownership_test.cpp)
        target_link_libraries(cpnetflux_tcp_send_ownership_tests PRIVATE GTest::gtest_main)
        gtest_discover_tests(cpnetflux_tcp_send_ownership_tests PROPERTIES TIMEOUT 30)
        add_library(cpnetflux_tcp_send_fault_shim SHARED tools/test/tcp_send_fault_shim.cpp)
        target_link_libraries(cpnetflux_tcp_send_fault_shim PRIVATE dl)
        add_test(NAME cpnetflux_tcp_send_bench_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_tcp_send_bench_smoke.py
                --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_tcp_send_bench_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    endif()

    add_test(NAME cpnetflux_checksum_combine_bench_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_checksum_combine_bench_smoke.py
            --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_checksum_combine_bench_smoke PROPERTIES TIMEOUT 60)

    if(TARGET cpnetflux-v3-memory-bench)
        add_test(NAME cpnetflux_v3_memory_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_v3_memory.py
                $<TARGET_FILE:cpnetflux-v3-memory-bench>)
        set_tests_properties(cpnetflux_v3_memory_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    endif()
    add_test(NAME cpnetflux_tcp_frame_bench_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_tcp_frame_bench_smoke.py
            --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_tcp_frame_bench_smoke PROPERTIES TIMEOUT 120)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME cpnetflux_direct_receive_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_direct_receive_smoke.py
                --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_direct_receive_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    endif()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_library(cpnetflux_offset_write_fault_shim SHARED tools/test/offset_write_fault_shim.cpp)
        add_library(cpnetflux_mapped_download_fault_shim SHARED tools/test/mapped_download_fault_shim.cpp)
        target_link_libraries(cpnetflux_mapped_download_fault_shim PRIVATE ${CMAKE_DL_LIBS})
        add_test(NAME cpnetflux_mapped_download_config_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_mapped_download_config_smoke.py
                $<TARGET_FILE:cpnetflux-tree-download-client>)
        add_test(NAME cpnetflux_automatic_download_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_automatic_download.py
                --build-dir ${CMAKE_BINARY_DIR}
                --fault-library $<TARGET_FILE:cpnetflux_mapped_download_fault_shim>)
        set_tests_properties(cpnetflux_automatic_download_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
        add_test(NAME cpnetflux_mapped_download_fault_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_mapped_download_fault_smoke.py
                --build-dir ${CMAKE_BINARY_DIR}
                --fault-library $<TARGET_FILE:cpnetflux_mapped_download_fault_shim>)
        set_tests_properties(cpnetflux_mapped_download_config_smoke PROPERTIES TIMEOUT 20)
        set_tests_properties(cpnetflux_mapped_download_fault_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
        foreach(mode IN ITEMS on off unobserved pwrite direct)
            set(profile_args --profile 1)
            if(mode STREQUAL "off")
                set(profile_args --profile 0)
            elseif(mode STREQUAL "unobserved")
                list(APPEND profile_args --observation off)
            elseif(mode STREQUAL "pwrite")
                list(APPEND profile_args --backend pwrite)
            elseif(mode STREQUAL "direct")
                list(APPEND profile_args --direct-receive on)
            endif()
            add_test(NAME cpnetflux_mapped_profile_${mode}_smoke
                COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_mapped_profile_smoke.py
                    --build-dir ${CMAKE_BINARY_DIR} ${profile_args})
            set_tests_properties(cpnetflux_mapped_profile_${mode}_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
        endforeach()
        add_test(NAME cpnetflux_mapped_cost_bench_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_mapped_cost_bench_smoke.py
                --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_mapped_cost_bench_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
        add_test(NAME cpnetflux_mapped_lifecycle_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_mapped_lifecycle_smoke.py
                --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_mapped_lifecycle_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
        add_test(NAME cpnetflux_source_read_bench_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_source_read_bench_smoke.py
                --build-dir ${CMAKE_BINARY_DIR}
                --fault-library $<TARGET_FILE:cpnetflux_source_read_fault_shim>)
        set_tests_properties(cpnetflux_source_read_bench_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
        add_test(NAME cpnetflux_small_file_baseline_driver_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_small_file_baseline_test.py)
        set_tests_properties(cpnetflux_small_file_baseline_driver_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_procfs_sampling_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_procfs_sampling_test.py)
        set_tests_properties(cpnetflux_procfs_sampling_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_summary_path_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_summary_path_smoke.py --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_summary_path_smoke PROPERTIES TIMEOUT 45 RUN_SERIAL TRUE)
        add_test(NAME cpnetflux_tree_serializer_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_tree_serializer_smoke.py --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_tree_serializer_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
        add_test(NAME cpnetflux_tree_serializer_ab_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_tree_serializer_ab_test.py)
        set_tests_properties(cpnetflux_tree_serializer_ab_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_tree_state_budget_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_tree_state_budget_test.py)
        set_tests_properties(cpnetflux_tree_state_budget_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_member_work_budget_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_member_work_budget_test.py)
        set_tests_properties(cpnetflux_member_work_budget_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_sender_credit_budget_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_sender_credit_budget_test.py)
        set_tests_properties(cpnetflux_sender_credit_budget_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_summary_path_ab_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_summary_path_ab_test.py)
        set_tests_properties(cpnetflux_summary_path_ab_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_summary_default_gate_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_summary_default_gate_test.py)
        set_tests_properties(cpnetflux_summary_default_gate_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_owned_process_profile_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_owned_process_profile_test.py)
        set_tests_properties(cpnetflux_owned_process_profile_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_small_file_fixed_work_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_small_file_fixed_work_test.py)
        set_tests_properties(cpnetflux_small_file_fixed_work_test PROPERTIES TIMEOUT 20)
        add_test(NAME cpnetflux_tree_manifest_serialization_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_tree_manifest_serialization_test.py
                --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_tree_manifest_serialization_test PROPERTIES TIMEOUT 30)
        add_library(cpnetflux_source_read_fault_shim SHARED tools/test/source_read_fault_shim.cpp)
        target_link_libraries(cpnetflux_source_read_fault_shim PRIVATE ${CMAKE_DL_LIBS})
        target_link_libraries(cpnetflux_offset_write_fault_shim PRIVATE ${CMAKE_DL_LIBS})
        add_test(NAME cpnetflux_offset_write_bench_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_offset_write_bench_smoke.py
                --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_offset_write_bench_smoke PROPERTIES TIMEOUT 60)
        add_test(NAME cpnetflux_offset_write_backend_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_offset_write_backend_smoke.py
                --build-dir ${CMAKE_BINARY_DIR}
                --fault-library $<TARGET_FILE:cpnetflux_offset_write_fault_shim>)
        set_tests_properties(cpnetflux_offset_write_backend_smoke PROPERTIES TIMEOUT 90)
    endif()

    add_test(NAME cpnetflux_rdma_duplex_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_rdma_duplex_smoke.py
            --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_rdma_duplex_smoke PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 240 RUN_SERIAL TRUE)

    add_test(NAME cpnetflux_rdma_control_loss_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_rdma_control_loss_smoke.py
            --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_rdma_control_loss_smoke PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 45 RUN_SERIAL TRUE)

    add_test(NAME cpnetflux_v1_retirement_gate
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/check_v1_retired.py)

    add_test(
        NAME cpnetflux_file_transfer_smoke
        COMMAND bash ${PROJECT_SOURCE_DIR}/tools/test/run_file_transfer_smoke.sh --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_file_resume_smoke
        COMMAND bash ${PROJECT_SOURCE_DIR}/tools/test/run_file_resume_smoke.sh --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_file_checksum_smoke
        COMMAND bash ${PROJECT_SOURCE_DIR}/tools/test/run_file_checksum_smoke.sh --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_control_stor_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_stor_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    if(CPNETFLUX_HAS_TLS)
        add_test(NAME cpnetflux_starlight_adapter
            COMMAND ${Python3_EXECUTABLE} -B ${PROJECT_SOURCE_DIR}/tools/starlight/test_adapter.py)
        set_tests_properties(cpnetflux_starlight_adapter PROPERTIES TIMEOUT 60)

        add_test(NAME cpnetflux_site_v3_pin
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/test/run_cpnetflux_site_v3_pin_test.py
                --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_site_v3_pin PROPERTIES TIMEOUT 45)

        add_test(NAME cpnetflux_site_binding
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/test/run_cpnetflux_site_binding_test.py
                    --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_site_binding PROPERTIES TIMEOUT 45)

        add_test(NAME cpnetflux_site_cards
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_site_test.py)
        add_test(NAME cpnetflux_site_agent_workflow
            COMMAND ${CMAKE_COMMAND} -E env CPNETFLUX_SITE_TEST_BUILD=${CMAKE_BINARY_DIR}
                python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_site_agent_test.py)
        set_tests_properties(cpnetflux_site_cards cpnetflux_site_agent_workflow PROPERTIES TIMEOUT 60)
        add_test(
            NAME cpnetflux_tls_large_data_comfort_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_tls_comfort_smoke.py
                --build-dir ${CMAKE_BINARY_DIR}
        )
        set_tests_properties(cpnetflux_tls_large_data_comfort_smoke PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_gridftp_control_mtls_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_mtls_smoke.py --build-dir ${CMAKE_BINARY_DIR}
        )
    endif()
    add_test(
        NAME cpnetflux_gridftp_control_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_resume_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_control_retr_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_retr_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_control_retr_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_retr_resume_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_control_retr_corrupt_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_retr_corrupt_resume_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_control_metadata_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_metadata_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_control_list_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_list_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_control_token_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_token_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_control_tls_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_control_tls_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_gridftp_data_tls_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_data_tls_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(NAME cpnetflux_reconnect_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_reconnect_smoke.py --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_reconnect_smoke PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_data_fault_recovery_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_reconnect_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --case upload-fixed-reset
            --case download-adaptive-reset
            --expect-lane-recovery
            --transfer-timeout-ms 10000
    )
    set_tests_properties(cpnetflux_data_fault_recovery_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_committed_output_integrity_audit_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_reconnect_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --case upload-fixed-corrupt
            --transfer-timeout-ms 10000
    )
    set_tests_properties(cpnetflux_committed_output_integrity_audit_smoke PROPERTIES TIMEOUT 20 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_terminal_reply_recovery_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_reconnect_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --case upload-fixed-terminal
            --case download-adaptive-terminal
            --expect-global-recovery
            --transfer-timeout-ms 10000
    )
    set_tests_properties(cpnetflux_terminal_reply_recovery_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_v3_stability_matrix
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_stability_matrix.py --build-dir ${CMAKE_BINARY_DIR} --rounds 8
    )
    add_test(
        NAME cpnetflux_event_log_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_event_log_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_upload_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_upload_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_lane_recovery_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(cpnetflux_lane_recovery_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_v3_logical_link_matrix
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_logical_link_matrix.py --build-dir ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(cpnetflux_v3_logical_link_matrix PROPERTIES TIMEOUT 420 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_peer_mapping_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_peer_mapping_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(cpnetflux_peer_mapping_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_fault_proxy_unit
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/test_cpnetflux_fault_proxy.py
    )
    set_tests_properties(cpnetflux_fault_proxy_unit PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
    if(CPNETFLUX_ENABLE_CROSS_DOMAIN_TESTS)
        add_test(
            NAME cpnetflux_lane_recovery_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-recovery-interop-evidence
        )
        set_tests_properties(cpnetflux_lane_recovery_interop PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_control_recovery_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-control-recovery-interop-evidence
                --fault-kind control
        )
        set_tests_properties(cpnetflux_lane_control_recovery_interop PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_control_recovery_download_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-control-recovery-download-interop-evidence
                --fault-kind control
                --transfer download
        )
        set_tests_properties(cpnetflux_lane_control_recovery_download_interop PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_recovery_budget_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-recovery-budget-interop-evidence
                --fault-kind control
                --server-side both
                --reconnect-attempts 1
                --control-reset-data-connection 2
                --control-reset-data-connection 3
                --expect-budget-exhausted
                --remote-bin /tmp/cpnetflux-runs/V3-LANE-RECOVERY-BUDGET-01/bin
        )
        set_tests_properties(cpnetflux_lane_recovery_budget_interop PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_recovery_budget_two_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-recovery-budget-two-interop-evidence
                --fault-kind control
                --server-side both
                --reconnect-attempts 2
                --control-reset-data-connection 2
                --control-reset-data-connection 3
                --control-reset-data-connection 4
                --expect-budget-exhausted
                --remote-bin /tmp/cpnetflux-runs/V3-LANE-RECOVERY-BUDGET-01/bin
        )
        set_tests_properties(cpnetflux_lane_recovery_budget_two_interop PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_recovery_budget_download_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-recovery-budget-download-interop-evidence
                --fault-kind control
                --server-side both
                --transfer download
                --reconnect-attempts 1
                --control-reset-data-connection 2
                --control-reset-data-connection 3
                --expect-budget-exhausted
                --remote-bin /tmp/cpnetflux-runs/V3-LANE-RECOVERY-BUDGET-01/bin
        )
        set_tests_properties(cpnetflux_lane_recovery_budget_download_interop PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_zero_recovery_budget_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-zero-recovery-budget-interop-evidence
                --fault-kind control
                --server-side both
                --reconnect-attempts 0
                --control-reset-data-connection 2
                --expect-no-recovery
                --remote-bin /tmp/cpnetflux-runs/V3-LANE-RECOVERY-BUDGET-01/bin
        )
        set_tests_properties(cpnetflux_zero_recovery_budget_interop PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_multi_fault_budget_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-multi-fault-budget-interop-evidence
                --fault-kind multi-data
                --server-side both
                --transfer both
                --multi-fault-budget-matrix
                --remote-bin /tmp/cpnetflux-runs/V3-LANE-MULTI-FAULT-BUDGET-01/bin
                --remote-root /tmp/cpnetflux-runs/V3-LANE-MULTI-FAULT-BUDGET-01/interop
        )
        set_tests_properties(cpnetflux_lane_multi_fault_budget_interop PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_mixed_fault_budget_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-mixed-fault-budget-interop-evidence
                --fault-kind mixed
                --server-side both
                --transfer both
                --mixed-fault-budget-matrix
                --remote-bin /tmp/cpnetflux-runs/V3-LANE-MIXED-FAULT-BUDGET-01/bin
                --remote-root /tmp/cpnetflux-runs/V3-LANE-MIXED-FAULT-BUDGET-01/interop
        )
        set_tests_properties(cpnetflux_lane_mixed_fault_budget_interop PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_fault_storm_budget_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-fault-storm-budget-interop-evidence
                --fault-kind sequential-data
                --server-side both
                --transfer both
                --fault-storm-budget-matrix
                --remote-bin /tmp/cpnetflux-runs/V3-LANE-FAULT-STORM-BUDGET-01/bin
                --remote-root /tmp/cpnetflux-runs/V3-LANE-FAULT-STORM-BUDGET-01/interop
        )
        set_tests_properties(cpnetflux_lane_fault_storm_budget_interop PROPERTIES TIMEOUT 1800 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_mixed_fault_storm_budget_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-mixed-fault-storm-budget-interop-evidence
                --fault-kind sequential-mixed
                --server-side both
                --transfer both
                --mixed-fault-storm-budget-matrix
                --remote-bin /tmp/cpnetflux-runs/V3-LANE-MIXED-FAULT-STORM-BUDGET-01/bin
                --remote-root /tmp/cpnetflux-runs/V3-LANE-MIXED-FAULT-STORM-BUDGET-01/interop
        )
        set_tests_properties(cpnetflux_lane_mixed_fault_storm_budget_interop PROPERTIES TIMEOUT 1800 RUN_SERIAL TRUE)
        add_test(
            NAME cpnetflux_lane_composition_stability_interop
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_lane_recovery_interop.py
                --build-dir ${CMAKE_BINARY_DIR}
                --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-lane-composition-stability-interop-evidence
                --fault-kind sequential-mixed-long
                --server-side both
                --transfer both
                --mixed-fault-storm-long-budget-matrix
                --remote-bin /tmp/cpnetflux-runs/V3-COMPOSITION-STABILITY-01/bin
                --remote-root /tmp/cpnetflux-runs/V3-COMPOSITION-STABILITY-01/interop
        )
        set_tests_properties(cpnetflux_lane_composition_stability_interop PROPERTIES TIMEOUT 2400 RUN_SERIAL TRUE)
    endif()
    add_test(
        NAME cpnetflux_tree_download_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_download_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_resume_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_parallel_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_parallel_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_data_reuse_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_tree_data_reuse_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_receiver_policy_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_tree_receiver_policy_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(cpnetflux_tree_receiver_policy_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_tree_pending_window_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_tree_pending_window_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_summary_crc_auto_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_summary_crc_auto_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(cpnetflux_summary_crc_auto_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_tree_manifest_coalesce_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_tree_manifest_coalesce_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(cpnetflux_tree_manifest_coalesce_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_range_observation_export_contract
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/perf/test_range_observation.py)
    add_test(NAME cpnetflux_raw_stage_analyzer_contract
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/perf/experiments/v3_gridftp_raw_stage_01/test_analyze.py)
    add_test(NAME cpnetflux_whole_file_observability_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_whole_file_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_whole_file_observability_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_stage_decoupling_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --stage-read 1 --stage-write 2)
    set_tests_properties(cpnetflux_stage_decoupling_smoke PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_range_observability_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_range_observability_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_sender_cpu_observability_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --sender-profile 1)
    add_test(NAME cpnetflux_sender_cpu_observability_disabled_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --sender-profile 1 --observation off)
    set_tests_properties(cpnetflux_sender_cpu_observability_smoke cpnetflux_sender_cpu_observability_disabled_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_receiver_cpu_observability_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --receiver-cpu-profile 1)
    add_test(NAME cpnetflux_receiver_cpu_inline_observability_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --receiver-cpu-profile 1 --receiver-execution inline --stage-read 0 --stage-write 0)
    add_test(NAME cpnetflux_receiver_cpu_queued_observability_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --receiver-cpu-profile 1 --stage-read 0 --stage-write 0)
    add_test(NAME cpnetflux_receiver_cpu_observability_disabled_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --receiver-cpu-profile 1 --observation off)
    set_tests_properties(cpnetflux_receiver_cpu_observability_smoke cpnetflux_receiver_cpu_inline_observability_smoke cpnetflux_receiver_cpu_queued_observability_smoke cpnetflux_receiver_cpu_observability_disabled_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_dynamic_download_local_executor_inline_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --receiver-cpu-profile 1 --receiver-execution inline --stage-read 0 --stage-write 0 --dynamic-download)
    add_test(NAME cpnetflux_dynamic_download_local_executor_queued_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --receiver-cpu-profile 1 --stage-read 0 --stage-write 0 --dynamic-download)
    set_tests_properties(cpnetflux_dynamic_download_local_executor_inline_smoke cpnetflux_dynamic_download_local_executor_queued_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_sender_inline_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --sender-profile 1 --sender-execution inline)
    add_test(NAME cpnetflux_sender_inline_observability_disabled_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --sender-profile 1 --sender-execution inline --observation off)
    add_test(NAME cpnetflux_sender_execution_invalid_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --sender-execution invalid)
    set_tests_properties(cpnetflux_sender_inline_smoke cpnetflux_sender_inline_observability_disabled_smoke cpnetflux_sender_execution_invalid_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_range_serial_observability_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --direct-write serial)
    set_tests_properties(cpnetflux_range_serial_observability_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_range_checkpoint_batch_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --checkpoint-batch 16)
    set_tests_properties(cpnetflux_range_checkpoint_batch_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_range_observability_disabled_smoke
        COMMAND ${CMAKE_COMMAND} -E env python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_range_observability_smoke.py --build-dir ${CMAKE_BINARY_DIR} --observation off)
    set_tests_properties(cpnetflux_range_observability_disabled_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_tree_control_reuse_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_control_reuse_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_pipeline_sidecar_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_pipeline_sidecar_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_changed_file_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_changed_file_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_scheduler_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_scheduler_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_v3_unified_executor_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_unified_executor_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_v3_interrupted_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_interrupted_resume_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-v3-interrupted-resume-evidence
    )
    set_tests_properties(cpnetflux_v3_interrupted_resume_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_large_data_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_large_data_smoke.py --build-dir ${CMAKE_BINARY_DIR})
    add_test(NAME cpnetflux_large_data_ab_test
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_large_data_ab_test.py)
    set_tests_properties(cpnetflux_large_data_ab_test PROPERTIES TIMEOUT 20)
    add_test(NAME cpnetflux_sender_pacing_driver_test
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_sender_pacing_test.py)
    add_test(NAME cpnetflux_tcp_exact_read_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_large_data_smoke.py
            --build-dir ${CMAKE_BINARY_DIR} --receive-buffer 1048576 --exact-read on)
    set_tests_properties(cpnetflux_tcp_exact_read_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_tcp_kernel_pacing_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_kernel_tcp_pacing_smoke.py
            --build-dir ${CMAKE_BINARY_DIR})
    set_tests_properties(cpnetflux_tcp_kernel_pacing_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME cpnetflux_private_setup_smoke
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_private_setup_smoke.py --build-dir ${CMAKE_BINARY_DIR})
        set_tests_properties(cpnetflux_private_setup_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
        add_test(NAME cpnetflux_private_sender_policy_test
            COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_private_sender_policy_test.py --build-dir ${CMAKE_BINARY_DIR})
    endif()
    add_test(NAME cpnetflux_private_m2_driver_test
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_private_m2_test.py)
    add_test(NAME cpnetflux_private_tmpfs_driver_test
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_private_tmpfs_test.py)
    add_test(NAME cpnetflux_tcp_exact_read_driver_test
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_tcp_exact_read_test.py)
    add_test(NAME cpnetflux_receive_network_test
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_receive_network_test.py)
    add_test(NAME cpnetflux_large_data_interrupted_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_interrupted_resume_smoke.py
            --build-dir ${CMAKE_BINARY_DIR} --data-frame-bytes 262144
            --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-large-data-interrupted-resume-evidence)
    set_tests_properties(cpnetflux_large_data_smoke cpnetflux_large_data_interrupted_resume_smoke
        PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_large_data_receive_buffer_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_large_data_smoke.py
            --build-dir ${CMAKE_BINARY_DIR} --receive-buffer 1048576)
    set_tests_properties(cpnetflux_large_data_receive_buffer_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_large_data_receive_buffer_resume_smoke
        COMMAND ${CMAKE_COMMAND} -E env CPNETFLUX_TCP_RECEIVE_BUFFER_BYTES=1048576
            python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_interrupted_resume_smoke.py
            --build-dir ${CMAKE_BINARY_DIR} --data-frame-bytes 262144
            --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-large-data-buffer-resume-evidence)
    set_tests_properties(cpnetflux_large_data_receive_buffer_resume_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_v3_service_restart_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_service_restart_resume_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-v3-service-restart-resume-evidence
    )
    set_tests_properties(cpnetflux_v3_service_restart_resume_smoke PROPERTIES TIMEOUT 360 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_v3_timeout_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_timeout_resume_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-v3-timeout-resume-evidence
    )
    set_tests_properties(cpnetflux_v3_timeout_resume_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_corrupt_checkpoint_cleanup_test
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_corrupt_checkpoint_cleanup_test.py)
    set_tests_properties(cpnetflux_corrupt_checkpoint_cleanup_test PROPERTIES TIMEOUT 30)
    add_test(
        NAME cpnetflux_v3_corrupt_partial_checkpoint_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_corrupt_partial_checkpoint_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-v3-corrupt-partial-checkpoint-evidence
    )
    set_tests_properties(cpnetflux_v3_corrupt_partial_checkpoint_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_v3_target_conflict_idempotency_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_v3_target_conflict_idempotency_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-v3-target-conflict-idempotency-evidence
    )
    set_tests_properties(cpnetflux_v3_target_conflict_idempotency_smoke PROPERTIES TIMEOUT 240 RUN_SERIAL TRUE)
    add_test(NAME cpnetflux_publication_resume_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_publication_resume_smoke.py
            --build-dir ${CMAKE_BINARY_DIR}
            --evidence-dir ${CMAKE_BINARY_DIR}/cpnetflux-publication-resume-evidence)
    set_tests_properties(cpnetflux_publication_resume_smoke PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_directory_semantics_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_directory_semantics_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(cpnetflux_directory_semantics_smoke PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_tree_edge_cases_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_edge_cases_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_tree_manifest_corrupt_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_gridftp_tree_manifest_corrupt_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    add_test(
        NAME cpnetflux_release_hygiene
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/release/test_public_hygiene.py
    )
    add_test(
        NAME cpnetflux_source_release_behavior
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/release/test_source_release.py
    )
    add_test(
        NAME cpnetflux_alpha_release_helper_behavior
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/release/test_alpha_release_helpers.py
    )
    add_test(
        NAME cpnetflux_alpha_artifact_sync_behavior
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/release/test_alpha_release_helpers.py
    )
    add_test(
        NAME cpnetflux_alpha_demo_helper_behavior
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/demo/test_alpha_demo.py
    )
    add_test(
        NAME cpnetflux_alpha_soak_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_alpha_soak_smoke.py --build-dir ${CMAKE_BINARY_DIR} --iterations 1 --results-dir ${CMAKE_BINARY_DIR}/alpha-soak-smoke
    )
    add_test(
        NAME cpnetflux_alpha_soak_helper_behavior
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/test_alpha_soak_smoke.py
    )
    add_test(
        NAME cpnetflux_storage_read_smoke
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/test/run_cpnetflux_storage_read_smoke.py --build-dir ${CMAKE_BINARY_DIR}
    )
    set_tests_properties(cpnetflux_storage_read_smoke PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
    add_test(
        NAME cpnetflux_storage_bench_wrapper_behavior
        COMMAND python3 ${PROJECT_SOURCE_DIR}/tools/benchmark/test_run_storage_bench.py --script ${PROJECT_SOURCE_DIR}/tools/benchmark/run_storage_bench.py
    )
endif()

if(CPNETFLUX_BUILD_DESKTOP)
    add_subdirectory(desktop)
endif()
include(cmake/LinuxPackaging.cmake)
if(CPNETFLUX_BUILD_TESTS)
    add_test(NAME cpnetflux_service_config COMMAND python3 -B ${PROJECT_SOURCE_DIR}/packaging/tests/test_service.py)
    add_test(NAME cpnetflux_server_setup_config COMMAND python3 -B ${PROJECT_SOURCE_DIR}/packaging/tests/test_server_setup.py)
endif()
