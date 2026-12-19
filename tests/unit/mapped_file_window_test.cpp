#include "cpnetflux/config/tmpfs_receive_mode.h"
#include "cpnetflux/core/io/detail/receive_placement.h"
#include "cpnetflux/core/io/receive_handoff.h"
#include "cpnetflux/core/io/persistent_tree_transfer.h"
#include "cpnetflux/storage/mapped_file_window.h"
#include "cpnetflux/storage/posix_file.h"

#include <gtest/gtest.h>
#include <array>
#include <filesystem>
#include <limits>
#include <sstream>
#include <utility>
#include <vector>
#include <unistd.h>

namespace {
struct WindowFile {
    std::string path;
    cpnetflux::storage::PosixFile file;
    WindowFile() {
        char name[] = "/tmp/cpnetflux-mapped-window-XXXXXX";
        const int fd = ::mkstemp(name);
        if (fd < 0) throw std::runtime_error("mkstemp");
        path = name;
        file = cpnetflux::storage::PosixFile(cpnetflux::core::io::UniqueFd(fd));
    }
    ~WindowFile() { std::error_code error; std::filesystem::remove(path, error); }
};
using cpnetflux::storage::MappedFileWindow;
}

TEST(MappedFileWindowTest, CrossesWindowBoundaryAndClosesBeforeDescriptor) {
    WindowFile temporary;
    constexpr auto bound = MappedFileWindow::kWindowBytes;
    ASSERT_TRUE(temporary.file.resize(bound + 9).isOk());
    MappedFileWindow window(temporary.file.fd(), bound + 9);
    std::array<std::uint8_t, 7> bytes{1, 2, 3, 4, 5, 6, 7}, actual{};
    ASSERT_TRUE(window.write(bound - 3, bytes).isOk());
    ASSERT_TRUE(temporary.file.readAtAll(bound - 3, actual.data(), actual.size()).isOk());
    EXPECT_EQ(actual, bytes);
    EXPECT_EQ(window.stats().mapCalls, 2U);
    EXPECT_EQ(window.stats().unmapCalls, 1U);
    EXPECT_EQ(window.stats().activeMappedBytes, 9U);
    EXPECT_EQ(window.stats().peakMappedBytes, bound);
    EXPECT_EQ(window.stats().writtenBytes, bytes.size());
    ASSERT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().activeMappedBytes, 0U);
    EXPECT_EQ(window.stats().unmapCalls, 2U);
    ASSERT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().unmapCalls, 2U);
}
TEST(MappedFileWindowTest, DirectReceiveFallsBackWhenPayloadCrossesWindow) {
    WindowFile temporary;
    constexpr auto bound = MappedFileWindow::kWindowBytes;
    ASSERT_TRUE(temporary.file.resize(bound + 8).isOk());
    MappedFileWindow window(temporary.file.fd(), bound + 8);
    const std::array<std::uint8_t, 8> bytes{1, 2, 3, 4, 5, 6, 7, 8};
    auto direct = window.writableSpan(bound - 4, bytes.size());
    ASSERT_TRUE(direct.isOk());
    EXPECT_EQ(direct.value().size(), 4U);
    ASSERT_TRUE(window.write(bound - 4, bytes).isOk());
    EXPECT_EQ(window.stats().directReceiveCalls, 0U);
    EXPECT_EQ(window.stats().directReceivedBytes, 0U);
    EXPECT_EQ(window.stats().writeCalls, 1U);
    EXPECT_EQ(window.stats().writtenBytes, bytes.size());
    EXPECT_EQ(window.stats().mapCalls, 2U);
    std::array<std::uint8_t, 8> actual{};
    ASSERT_TRUE(temporary.file.readAtAll(bound - 4, actual.data(), actual.size()).isOk());
    EXPECT_EQ(actual, bytes);
    ASSERT_TRUE(window.close().isOk());
}
TEST(MappedFileWindowTest, RejectsBackingFileTruncationAtNextWindowBeforeWrite) {
    WindowFile temporary;
    constexpr auto bound = MappedFileWindow::kWindowBytes;
    ASSERT_TRUE(temporary.file.resize(bound + 16).isOk());
    MappedFileWindow window(temporary.file.fd(), bound + 16);
    const std::array<std::uint8_t, 1> first{9}, next{7};
    ASSERT_TRUE(window.write(0, first).isOk());
    ASSERT_EQ(window.stats().activeMappedBytes, bound);
    ASSERT_EQ(::ftruncate(temporary.file.fd(), static_cast<off_t>(bound)), 0);

    const auto rejected = window.write(bound, next);
    EXPECT_FALSE(rejected.isOk());
    EXPECT_EQ(rejected.code(), cpnetflux::common::StatusCode::SystemError);
    EXPECT_EQ(rejected.message(), "experimental download write backing file truncated");
    EXPECT_EQ(window.stats().mapCalls, 2U);
    EXPECT_EQ(window.stats().mapFailures, 1U);
    EXPECT_EQ(window.stats().unmapCalls, 2U);
    EXPECT_EQ(window.stats().activeMappedBytes, 0U);
    EXPECT_EQ(window.stats().writtenBytes, first.size());
    ASSERT_TRUE(window.close().isOk());
}

TEST(MappedFileWindowTest, BorrowIsTentativeBoundedAndRetiresThePreviousWindow) {
    WindowFile temporary;
    constexpr auto bound = MappedFileWindow::kWindowBytes;
    ASSERT_TRUE(temporary.file.resize(bound + 9).isOk());
    MappedFileWindow window(temporary.file.fd(), bound + 9);
    auto first = window.writableSpan(bound - 3, 7);
    ASSERT_TRUE(first.isOk());
    ASSERT_EQ(first.value().size(), 3U);
    std::fill(first.value().begin(), first.value().end(), 37);
    auto second = window.writableSpan(bound, 4);
    ASSERT_TRUE(second.isOk());
    ASSERT_EQ(second.value().size(), 4U);
    std::fill(second.value().begin(), second.value().end(), 71);
    EXPECT_EQ(window.stats().mapCalls, 2U);
    EXPECT_EQ(window.stats().unmapCalls, 1U);
    EXPECT_EQ(window.stats().writtenBytes, 0U);
    EXPECT_EQ(window.stats().writeCalls, 0U);
    ASSERT_TRUE(window.close().isOk());
    std::array<std::uint8_t, 7> actual{};
    ASSERT_TRUE(temporary.file.readAtAll(bound-3, actual.data(), actual.size()).isOk());
    EXPECT_EQ(actual, (std::array<std::uint8_t, 7>{37,37,37,71,71,71,71}));
    EXPECT_EQ(window.stats().activeMappedBytes, 0U);
}

TEST(MappedFileWindowTest, BorrowRejectsZeroOverflowAndMapFailureWithoutCertifyingBytes) {
    MappedFileWindow window(-1, 8);
    EXPECT_FALSE(window.writableSpan(0, 0).isOk());
    EXPECT_FALSE(window.writableSpan(8, 1).isOk());
    EXPECT_FALSE(window.writableSpan(0, 9).isOk());
    EXPECT_FALSE(window.writableSpan(std::numeric_limits<std::uint64_t>::max(), 1).isOk());
    EXPECT_EQ(window.stats().mapCalls, 0U);
    EXPECT_FALSE(window.writableSpan(0, 8).isOk());
    EXPECT_EQ(window.stats().mapFailures, 1U);
    EXPECT_EQ(window.stats().writtenBytes + window.stats().activeMappedBytes, 0U);
}
TEST(MappedFileWindowTest, RejectsOverflowAndOutOfBoundsWithoutMapping) {
    WindowFile temporary;
    ASSERT_TRUE(temporary.file.resize(8).isOk());
    MappedFileWindow window(temporary.file.fd(), 8);
    const std::array<std::uint8_t, 2> bytes{5, 6};
    EXPECT_FALSE(window.write(7, bytes).isOk());
    EXPECT_FALSE(window.write(std::numeric_limits<std::uint64_t>::max(), bytes).isOk());
    EXPECT_TRUE(window.write(8, {}).isOk());
    EXPECT_EQ(window.stats().mapCalls, 0U);
    EXPECT_EQ(window.stats().writtenBytes, 0U);
}
TEST(MappedFileWindowTest, MapFailureDoesNotCertifyBytesOrRetainMapping) {
    MappedFileWindow window(-1, 8);
    const std::array<std::uint8_t, 2> bytes{5, 6};
    const auto status = window.write(0, bytes);
    EXPECT_FALSE(status.isOk());
    EXPECT_EQ(status.code(), cpnetflux::common::StatusCode::SystemError);
    EXPECT_EQ(window.stats().mapCalls, 1U);
    EXPECT_EQ(window.stats().mapFailures, 1U);
    EXPECT_EQ(window.stats().writtenBytes, 0U);
    EXPECT_EQ(window.stats().activeMappedBytes, 0U);
    EXPECT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().unmapCalls, 0U);
}

TEST(MappedFileWindowTest, ProfileDisabledLeavesEveryProfileCounterZero) {
    WindowFile temporary;
    ASSERT_TRUE(temporary.file.resize(65536).isOk());
    MappedFileWindow window(temporary.file.fd(), 65536);
    const std::array<std::uint8_t, 2> bytes{8, 9};
    ASSERT_TRUE(window.write(0, bytes).isOk());
    ASSERT_TRUE(window.close().isOk());
    const auto& p = window.stats().profile;
    EXPECT_FALSE(p.enabled);
    EXPECT_EQ(p.copyCalls + p.copyBytes + p.errors + p.copyMinorFaults + p.copyMajorFaults, 0U);
    EXPECT_EQ(p.mapCpuSeconds + p.mapWallSeconds + p.unmapCpuSeconds + p.unmapWallSeconds +
              p.copyCpuSeconds + p.copyWallSeconds, 0.0);
}

TEST(MappedFileWindowTest, ProfileColdAndWarmCopyOnSameLiveMappingPreservesContent) {
    WindowFile temporary;
    constexpr std::size_t length = 1024 * 1024;
    ASSERT_TRUE(temporary.file.resize(length).isOk());
    MappedFileWindow window(temporary.file.fd(), length, true);
    std::vector<std::uint8_t> bytes(length, 53), actual(length);
    ASSERT_TRUE(window.write(0, bytes).isOk());
    const auto cold = window.stats().profile;
    EXPECT_GT(cold.copyMinorFaults, 0U);
    EXPECT_EQ(cold.copyMajorFaults, 0U);
    std::fill(bytes.begin(), bytes.end(), 91);
    ASSERT_TRUE(window.write(0, bytes).isOk());
    ASSERT_TRUE(temporary.file.readAtAll(0, actual.data(), actual.size()).isOk());
    EXPECT_EQ(actual, bytes);
    EXPECT_EQ(window.stats().mapCalls, 1U);
    ASSERT_TRUE(window.close().isOk());
    const auto& p = window.stats().profile;
    EXPECT_TRUE(p.enabled);
    EXPECT_EQ(p.errors, 0U);
    EXPECT_EQ(p.copyCalls, 2U);
    EXPECT_EQ(p.copyBytes, 2 * length);
    EXPECT_GE(p.copyMinorFaults, cold.copyMinorFaults);
    EXPECT_EQ(p.copyMajorFaults, 0U);
    EXPECT_GT(p.copyCpuSeconds, cold.copyCpuSeconds);
    EXPECT_GT(p.mapCpuSeconds, 0);
    EXPECT_GT(p.unmapCpuSeconds, 0);
    EXPECT_GT(p.copyWallSeconds, 0);
}

TEST(MappedFileWindowTest, ProfileCountsSplitCopiesAndRejectsInvalidWrites) {
    WindowFile temporary;
    constexpr auto bound = MappedFileWindow::kWindowBytes;
    ASSERT_TRUE(temporary.file.resize(bound + 9).isOk());
    MappedFileWindow window(temporary.file.fd(), bound + 9, true);
    const std::array<std::uint8_t, 7> bytes{1, 2, 3, 4, 5, 6, 7};
    EXPECT_FALSE(window.write(bound + 8, bytes).isOk());
    ASSERT_TRUE(window.write(bound + 9, {}).isOk());
    EXPECT_EQ(window.stats().profile.copyCalls, 0U);
    ASSERT_TRUE(window.write(bound - 3, bytes).isOk());
    ASSERT_TRUE(window.close().isOk());
    const auto before = window.stats().profile;
    ASSERT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().profile.unmapCpuSeconds, before.unmapCpuSeconds);
    EXPECT_EQ(before.copyCalls, 2U);
    EXPECT_EQ(before.copyBytes, 7U);
    EXPECT_EQ(before.errors, 0U);
    EXPECT_EQ(window.stats().mapCalls, 2U);
    EXPECT_EQ(window.stats().unmapCalls, 2U);
}

TEST(MappedFileWindowTest, ProfileMapErrorDoesNotInventCopyOrUnmap) {
    MappedFileWindow window(-1, 8, true);
    const std::array<std::uint8_t, 2> bytes{1, 2};
    ASSERT_FALSE(window.write(0, bytes).isOk());
    ASSERT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().mapFailures, 1U);
    const auto& p = window.stats().profile;
    EXPECT_GT(p.mapCpuSeconds, 0);
    EXPECT_EQ(p.copyCalls + p.copyBytes + p.errors + p.copyMinorFaults + p.copyMajorFaults, 0U);
    EXPECT_EQ(p.copyCpuSeconds + p.unmapCpuSeconds, 0);
}

#include "../../tools/perf/mapped_window_collapse.h"
#include <cstring>
using cpnetflux::diagnostic::pmdBytes;
using cpnetflux::diagnostic::prepareCollapse;

TEST(MappedCollapseDiagnosticTest, PreservesExistingBytesAndOnlyPreparesOwnedInterior) {
    WindowFile temporary;
    constexpr std::size_t size = 8 * 1024 * 1024;
    ASSERT_TRUE(temporary.file.resize(size).isOk());
    std::vector<std::uint8_t> expected(size), actual(size);
    for (std::size_t i=0;i<size;++i) expected[i]=1+(i*31+i/4096)%251;
    ASSERT_TRUE(temporary.file.writeAtAll(0,expected.data(),size).isOk());
    MappedFileWindow writer(temporary.file.fd(),size);
    auto borrowed=writer.writableSpan(0,size); ASSERT_TRUE(borrowed.isOk());
    // Partial borrowed subrange: first/last pages and all alignment edges are guards.
    auto owned=borrowed.value().subspan(4096,size-8192);
    unsigned calls=0;
    auto report=prepareCollapse(owned,[&](void* p,std::size_t n,int kind) {
        const auto start=reinterpret_cast<std::uintptr_t>(p);
        EXPECT_EQ(start%pmdBytes,0U); EXPECT_EQ(n%pmdBytes,0U);
        EXPECT_GE(start,reinterpret_cast<std::uintptr_t>(owned.data()));
        EXPECT_LE(start+n,reinterpret_cast<std::uintptr_t>(owned.data())+owned.size());
        EXPECT_EQ(kind,++calls==1?MADV_HUGEPAGE:cpnetflux::diagnostic::collapseAdvice);
        return 0;
    });
    EXPECT_EQ(calls,2U); EXPECT_GE(report.eligibleBytes,2*pmdBytes);
    EXPECT_EQ(report.eligibleBytes+report.edgeBytes,owned.size());
    EXPECT_EQ(report.seeds,report.eligibleBytes/pmdBytes);
    EXPECT_EQ(writer.stats().writeCalls+writer.stats().writtenBytes,0U);
    ASSERT_TRUE(writer.close().isOk()); EXPECT_EQ(writer.stats().activeMappedBytes,0U);
    ASSERT_TRUE(temporary.file.readAtAll(0,actual.data(),size).isOk()); EXPECT_EQ(actual,expected);
}
TEST(MappedCollapseDiagnosticTest, CancellationAndAdviceFailuresDoNotCertifyAndCanClose) {
    for (int scenario=0;scenario<3;++scenario) {
        WindowFile temporary; constexpr std::size_t size=8*1024*1024;
        ASSERT_TRUE(temporary.file.resize(size).isOk());
        MappedFileWindow writer(temporary.file.fd(),size);
        auto view=writer.writableSpan(0,size); ASSERT_TRUE(view.isOk());
        unsigned calls=0,checks=0;
        EXPECT_THROW(prepareCollapse(view.value(),[&](void*,std::size_t,int) {
            ++calls; if (calls==static_cast<unsigned>(scenario)) {errno=EIO;return -1;} return 0;
        },[&] {return scenario==0 && ++checks==3;}),std::runtime_error);
        EXPECT_EQ(calls,scenario==2?2U:1U);
        EXPECT_EQ(writer.stats().writeCalls+writer.stats().writtenBytes,0U);
        ASSERT_TRUE(writer.close().isOk()); EXPECT_EQ(writer.stats().activeMappedBytes,0U);
        EXPECT_EQ(writer.stats().mapCalls,writer.stats().unmapCalls);
    }
}
TEST(MappedCollapseDiagnosticTest, RejectsEmptySmallOversizedAndOverflowSpansBeforeSyscalls) {
    unsigned calls=0;auto advice=[&](void*,std::size_t,int){++calls;return 0;};
    std::uint8_t value=0;
    EXPECT_THROW(prepareCollapse({},advice),std::invalid_argument);
    EXPECT_THROW(prepareCollapse({&value,1},advice),std::invalid_argument);
    EXPECT_THROW(prepareCollapse({&value,65ULL*1024*1024},advice),std::invalid_argument);
    EXPECT_THROW(prepareCollapse({reinterpret_cast<std::uint8_t*>(
        std::numeric_limits<std::uintptr_t>::max()-4096),pmdBytes},advice),std::invalid_argument);
    EXPECT_EQ(calls,0U);
}
TEST(MappedCollapseDiagnosticTest, ExplicitAlignmentStaysBoundedAcrossWindows) {
    WindowFile temporary;const auto size=MappedFileWindow::kWindowBytes+8*1024*1024;
    ASSERT_TRUE(temporary.file.resize(size).isOk());
    MappedFileWindow writer(temporary.file.fd(),size,false,
        cpnetflux::storage::MappedWindowAlignment::HugePage2MiB);
    for (const std::uint64_t offset:std::array<std::uint64_t,2>{0,MappedFileWindow::kWindowBytes}) {
        auto view=writer.writableSpan(offset,1); ASSERT_TRUE(view.isOk());
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(view.value().data())%pmdBytes,0U);
        EXPECT_LE(writer.stats().activeMappedBytes,MappedFileWindow::kWindowBytes);
    }
    ASSERT_TRUE(writer.close().isOk()); EXPECT_EQ(writer.stats().activeMappedBytes,0U);
    EXPECT_EQ(writer.stats().mapCalls,writer.stats().unmapCalls);
    EXPECT_EQ(writer.stats().writeCalls+writer.stats().writtenBytes,0U);
}

TEST(TmpfsPagePipeline, ParsesOnlySupportedLimits) {
    using cpnetflux::storage::PageWorkers;
    EXPECT_TRUE(PageWorkers::parseLimit("adaptive").isOk());
    EXPECT_EQ(PageWorkers::parseLimit("adaptive").value(), 0U);
    EXPECT_EQ(PageWorkers::parseLimit("1").value(), 1U);
    EXPECT_EQ(PageWorkers::parseLimit("8").value(), 8U);
    for (auto value : {"", "0", "9", "-1", "2x", "4 "}) {
        EXPECT_FALSE(PageWorkers::parseLimit(value).isOk());
    }
}

TEST(TmpfsPagePipeline, AdaptiveProbesRollbackAndStayBounded) {
    using cpnetflux::storage::PageConcurrency;
    PageConcurrency limit(0);
    limit.update(100, false, true);
    EXPECT_EQ(limit.limit(), 4U);
    limit.update(100, true, true);
    EXPECT_EQ(limit.limit(), 5U);
    limit.update(90, true, true);
    EXPECT_EQ(limit.limit(), 4U);
    for (int i = 0; i < 3; ++i) limit.update(110, true, true);
    EXPECT_EQ(limit.limit(), 4U);
    double rate = 110;
    for (int i = 0; i < 12; ++i) limit.update(rate *= 1.1, true, true);
    EXPECT_EQ(limit.limit(), 8U);
    for (int i = 0; i < 14; ++i) limit.update(rate *= 1.1, false, false);
    EXPECT_EQ(limit.limit(), 2U);
    PageConcurrency fixed(2);
    for (int i = 0; i < 12; ++i) fixed.update(rate *= 1.1, true, true);
    EXPECT_EQ(fixed.limit(), 2U);
}

TEST(TmpfsPagePipeline, AdaptiveGuardReportsCausesWindowsAndConcurrencyChanges) {
    using namespace cpnetflux::storage;
    PageConcurrency pressureCpu(0);
    const auto first = pressureCpu.update(100, true, true, 1.0, false);
    EXPECT_EQ(first.reasonMask, PageGuardPressureCpu);
    EXPECT_EQ(first.slowWindows, 1U);
    EXPECT_EQ(first.priorLimit, 4U);
    EXPECT_EQ(first.currentLimit, 5U);
    EXPECT_FALSE(first.stopped);

    const auto reset = pressureCpu.update(101, false, false, 0.2, false);
    EXPECT_EQ(reset.reasonMask, 0U);
    EXPECT_EQ(reset.slowWindows, 0U);
    EXPECT_FALSE(reset.stopped);

    PageConcurrency reorderedStarved(0);
    reorderedStarved.update(100, false, false, 0.1, false);
    const auto slow = reorderedStarved.update(80, true, false, 0.1, true);
    EXPECT_EQ(slow.reasonMask, PageGuardReorderedStarved);
    EXPECT_EQ(slow.slowWindows, 1U);
    EXPECT_FALSE(slow.stopped);
    const auto stop = reorderedStarved.update(81, true, false, 1.0, true);
    EXPECT_EQ(stop.reasonMask, PageGuardReorderedCpu | PageGuardReorderedStarved);
    EXPECT_EQ(stop.stopReasonMask, PageGuardReorderedCpu | PageGuardReorderedStarved);
    EXPECT_EQ(stop.slowWindows, 2U);
    EXPECT_TRUE(stop.stopped);

    PageConcurrency regression(0);
    regression.update(100, false, false, 0.1, false);
    const auto regressed = regression.update(80, true, true, 0.1, false);
    EXPECT_EQ(regressed.reasonMask, PageGuardPressureRegression);
}

TEST(TmpfsPagePipeline, RangeScopedGuardStopsOneRangeAndPreservesSharedWorkers) {
    using namespace cpnetflux::storage;
    auto workers = std::make_shared<PageWorkers>();
    auto file = std::make_shared<PageFile>(0, false, true);
    PageGuardRangeState slowRange;
    PageGuardRangeState siblingRange;
    PagePreparationStats slowStats;
    PagePreparationStats siblingStats;
    constexpr auto interval = std::uint64_t{128} << 20;
    ASSERT_TRUE(file->rangeScopedGuard());

    workers->observeBatch(*file, interval, 0.0001, slowStats, 0.1,
                         true, true, 0, &slowRange);
    EXPECT_EQ(slowRange.received, 0U);
    EXPECT_EQ(slowRange.guard.stopReasonMask(), PageGuardPressureCpu);
    EXPECT_FALSE(slowRange.guard.stopped());
    workers->observeBatch(*file, interval, 0.0001, slowStats, 0.1,
                         true, true, 0, &slowRange);
    EXPECT_TRUE(slowRange.guard.stopped());
    EXPECT_FALSE(siblingRange.guard.stopped());
    EXPECT_FALSE(file->bypass());
    EXPECT_EQ(slowStats.guardStopAfterSlowWindows, 2U);
    EXPECT_EQ(slowStats.guardStopReasonMask, PageGuardPressureCpu);
    EXPECT_GE(slowStats.limit, 4U);
    EXPECT_LE(slowStats.limit, PageWorkers::kMaximum);

    workers->observeBatch(*file, interval, 0, siblingStats, 0.1,
                         false, false, 0, &siblingRange);
    EXPECT_FALSE(siblingRange.guard.stopped());
    EXPECT_FALSE(file->bypass());

    WindowFile temp;
    constexpr auto batch = PageWorkers::kBatch;
    ASSERT_TRUE(temp.file.resize(batch).isOk());
    MappedFileWindow sibling(temp.file.fd(), batch);
    sibling.prepareAhead(workers, file, batch, -1);
    ASSERT_TRUE(sibling.writableSpan(0, 256).isOk());
    EXPECT_TRUE(sibling.close().isOk());
    EXPECT_EQ(sibling.stats().pages.bytes, batch);
}

TEST(TmpfsPagePipeline, ExportsGuardWindowTelemetryAsStructuredJson) {
    using namespace cpnetflux::storage;
    cpnetflux::core::io::PersistentFileTiming timing;
    timing.mappedWrite.pages.guardWindows.push_back({
        128ULL << 20, 42.0, 0.9, 0.08, PageGuardPressureCpu,
        1, 4, 5, true, true, false, false});
    timing.mappedWrite.pages.guardWindows.push_back({
        128ULL << 20, 39.0, 1.1, 0.12, PageGuardReorderedStarved,
        2, 5, 5, true, false, true, true});
    timing.mappedWrite.pages.guardWindowsDropped = 2;
    timing.mappedWrite.pages.collapseAttempts = 2;
    timing.mappedWrite.pages.collapsedBytes = kFolioBytes;
    timing.mappedWrite.pages.collapseError = ENOMEM;
    timing.mappedWrite.pages.guardStopReasonMask =
        PageGuardPressureCpu | PageGuardReorderedStarved;
    timing.mappedWrite.pages.guardStopAfterSlowWindows = 2;
    timing.mappedWrite.pages.guardStopLimit = 5;
    std::ostringstream json;
    cpnetflux::core::io::appendPersistentFileTimings(
        json, std::vector<cpnetflux::core::io::PersistentFileTiming>{std::move(timing)});
    EXPECT_NE(json.str().find("\"collapsed_bytes\":2097152"), std::string::npos);
    EXPECT_NE(json.str().find("\"collapse_attempts\":2"), std::string::npos);
    EXPECT_NE(json.str().find("\"collapse_errno\":" + std::to_string(ENOMEM)), std::string::npos);
    EXPECT_NE(json.str().find("\"guard_windows_dropped\":2"), std::string::npos);
    EXPECT_NE(json.str().find("\"guard_stop_after_slow_windows\":2"), std::string::npos);
    EXPECT_NE(json.str().find("\"reason_mask\":1"), std::string::npos);
    EXPECT_NE(json.str().find("\"cpu_seconds_per_gib\":0.9"), std::string::npos);
    EXPECT_NE(json.str().find("\"current_limit\":5"), std::string::npos);
    EXPECT_NE(json.str().find("\"stopped\":true"), std::string::npos);
}

TEST(TmpfsPagePipeline, LookaheadNeverWritesDataOrCertifiesItAndDrainsBeforeUnmap) {
    using namespace cpnetflux::storage;
    auto workers = std::make_shared<PageWorkers>();
    auto file = std::make_shared<PageFile>(1);
    WindowFile temp;
    constexpr auto batch = PageWorkers::kBatch;
    constexpr auto end = 2 * batch + 123;
    ASSERT_TRUE(temp.file.resize(end).isOk());
    const std::uint8_t marker = 0xb7;
    ASSERT_EQ(::pwrite(temp.file.fd(), &marker, 1, batch + 7), 1);
    MappedFileWindow window(temp.file.fd(), end);
    window.prepareAhead(workers, file, end, -1);
    auto view = window.writableSpan(0, 256);
    ASSERT_TRUE(view.isOk());
    if (window.stats().pages.failures) GTEST_SKIP() << "MADV_POPULATE_WRITE unavailable";
    ASSERT_EQ(window.stats().pages.bytes, batch);
    EXPECT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().pages.bytes, 2 * batch);
    EXPECT_GT(window.stats().pages.minorFaults + window.stats().pages.majorFaults, 0U);
    EXPECT_EQ(window.stats().pages.peak, 1U);
    EXPECT_EQ(window.stats().directReceivedBytes, 0U);
    EXPECT_EQ(window.stats().writtenBytes, 0U);
    EXPECT_EQ(window.stats().activeMappedBytes, 0U);
    std::uint8_t actual = 0;
    ASSERT_EQ(::pread(temp.file.fd(), &actual, 1, batch + 7), 1);
    EXPECT_EQ(actual, marker);
    EXPECT_TRUE(window.close().isOk());
}

TEST(TmpfsPagePipeline, CollapsePreparesOwnedPairsDrainsAndDoesNotCertify) {
    using namespace cpnetflux::storage;
    constexpr auto batch = PageWorkers::kBatch;
    constexpr auto end = 2 * batch + kFolioBytes + 37;
    WindowFile temp;
    ASSERT_TRUE(temp.file.resize(end).isOk());
    const std::uint8_t marker = 0xf1;
    ASSERT_EQ(::pwrite(temp.file.fd(), &marker, 1, batch), 1);
    auto workers = std::make_shared<PageWorkers>();
    auto file = std::make_shared<PageFile>(8, false, false, +[](void* p, std::size_t size) {
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(p) % kFolioBytes, 0U);
        EXPECT_EQ(size, kFolioBytes);
        return 0;
    });
    MappedFileWindow window(temp.file.fd(), end);
    window.prepareAhead(workers, file, end, -1);
    ASSERT_TRUE(window.writableSpan(0, 256).isOk());
    EXPECT_EQ(window.stats().pages.collapseAttempts, 2U);
    ASSERT_TRUE(window.writableSpan(batch, 256).isOk());
    EXPECT_EQ(window.stats().pages.collapsedBytes, 2 * batch);
    ASSERT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().pages.collapseAttempts, 5U);
    EXPECT_EQ(window.stats().pages.collapsedBytes, end - 37);
    EXPECT_EQ(window.stats().pages.bypassBytes, 37U);
    EXPECT_EQ(window.stats().activeMappedBytes, 0U);
    EXPECT_EQ(window.stats().directReceivedBytes, 0U);
    EXPECT_EQ(window.stats().writtenBytes, 0U);
    std::uint8_t value = 0;
    ASSERT_EQ(::pread(temp.file.fd(), &value, 1, batch), 1);
    EXPECT_EQ(value, marker);
}

TEST(TmpfsPagePipeline, CollapseErrorStopsSpeculationAndPreservesDirectReceive) {
    using namespace cpnetflux::storage;
    constexpr auto batch = PageWorkers::kBatch;
    WindowFile temp;
    ASSERT_TRUE(temp.file.resize(2 * batch).isOk());
    auto workers = std::make_shared<PageWorkers>();
    for (auto op : {+[](void*, std::size_t) { return ENOTSUP; },
                    +[](void*, std::size_t) { return ENOMEM; }}) {
        auto file = std::make_shared<PageFile>(8, false, false, op);
        MappedFileWindow window(temp.file.fd(), 2 * batch);
        window.prepareAhead(workers, file, 2 * batch, -1);
        for (unsigned i = 0; i != 2; ++i) {
            auto view = window.writableSpan(i * batch, batch);
            ASSERT_TRUE(view.isOk());
            ASSERT_EQ(view.value().size(), batch);
            view.value().front() = 0x71;
            window.recordDirectReceive(batch);
        }
        ASSERT_TRUE(window.close().isOk());
        EXPECT_TRUE(file->bypass());
        EXPECT_EQ(window.stats().pages.collapseError, op(nullptr, 0));
        EXPECT_EQ(window.stats().pages.failures, 1U);
        EXPECT_EQ(window.stats().pages.collapseAttempts, 1U);
        EXPECT_EQ(window.stats().pages.collapsedBytes, 0U);
        EXPECT_EQ(window.stats().pages.bypassBytes, 2 * batch);
        EXPECT_EQ(window.stats().directReceivedBytes, 2 * batch);
    }
}

TEST(TmpfsPagePipeline, CollapseRejectsMisalignmentBeforeAdvice) {
    using namespace cpnetflux::storage;
    auto file = std::make_shared<PageFile>(8, false, false, +[](void*, std::size_t) {
        ADD_FAILURE() << "misaligned seed";
        return 0;
    });
    std::vector<std::uint8_t> storage(kFolioBytes + 1);
    PageWorkers workers;
    auto result = workers.schedule(file, storage.data() + 1, kFolioBytes).get();
    EXPECT_EQ(result.error, EADDRNOTAVAIL);
    EXPECT_EQ(result.collapseAttempts, 0U);
    EXPECT_TRUE(file->bypass());
}

TEST(TmpfsPagePipeline, RangeTailAndWindowTransitionStayWithinTheLease) {
    using namespace cpnetflux::storage;
    constexpr auto edge = MappedFileWindow::kWindowBytes;
    constexpr auto end = edge + 31;
    WindowFile temp;
    ASSERT_TRUE(temp.file.resize(end + 8192).isOk());
    MappedFileWindow window(temp.file.fd(), end + 8192);
    window.prepareAhead(std::make_shared<PageWorkers>(), std::make_shared<PageFile>(2), end, -1);
    ASSERT_TRUE(window.writableSpan(edge - 4096, 4096).isOk());
    if (window.stats().pages.failures) GTEST_SKIP() << "MADV_POPULATE_WRITE unavailable";
    ASSERT_TRUE(window.writableSpan(edge, 31).isOk());
    EXPECT_FALSE(window.writableSpan(end, 1).isOk());
    EXPECT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().pages.bytes, 4096 + 31);
    EXPECT_EQ(window.stats().pages.batches, 2U);
    EXPECT_EQ(window.stats().pages.failures, 0U);
    EXPECT_EQ(window.stats().mapCalls, window.stats().unmapCalls);
    EXPECT_EQ(window.stats().peakMappedBytes, edge);
}

#ifdef __linux__
#include <linux/mempolicy.h>
#include <sys/syscall.h>
#if defined(SYS_get_mempolicy) && defined(SYS_set_mempolicy)
TEST(TmpfsPagePipeline, ScopedPreferenceRestoresAndRespectsCallerPolicy) {
    using cpnetflux::storage::PagePreference;
    EXPECT_FALSE(PagePreference(-1).active());
    const auto node = PagePreference::chooseNode();
    int mode = -1;
    auto readMode = [&] { return ::syscall(SYS_get_mempolicy, &mode, nullptr, 0UL, nullptr, 0); };
    if (node < 0 || readMode() != 0 || mode != MPOL_DEFAULT) {
        EXPECT_FALSE(PagePreference(node).active());
        return;
    }
    {
        PagePreference preferred(node);
        if (!preferred.active()) GTEST_SKIP() << "cannot set thread preference";
        ASSERT_EQ(readMode(), 0);
        ASSERT_EQ(mode, MPOL_PREFERRED);
        EXPECT_FALSE(PagePreference(node).active());
        ASSERT_EQ(readMode(), 0);
        EXPECT_EQ(mode, MPOL_PREFERRED);
    }
    EXPECT_EQ(readMode(), 0);
    EXPECT_EQ(mode, MPOL_DEFAULT);
}
#endif
#endif

TEST(TmpfsPagePipeline, ExitRequiresSustainedCostAndIsStickyPerFile) {
    using cpnetflux::storage::PageConcurrency;
    PageConcurrency adaptive(0), fixed(4), other(0);
    adaptive.update(100, true, true, 1.1);
    EXPECT_FALSE(adaptive.stopped());
    adaptive.update(101, false, false, 0.3);
    adaptive.update(92, true, true, 1.3);
    EXPECT_FALSE(adaptive.stopped());
    adaptive.update(80, true, false, 1.1, true);
    EXPECT_TRUE(adaptive.stopped());
    adaptive.update(120, false, false, 0.1);
    EXPECT_TRUE(adaptive.stopped());
    for (int i = 0; i < 8; ++i) {
        fixed.update(80, true, true, 2.5, true);
        other.update(90, true, true, 0.2);
    }
    EXPECT_FALSE(fixed.stopped());
    EXPECT_FALSE(other.stopped());
}

TEST(TmpfsPagePipeline, ExitDrainsOutstandingBatchAndSkipsLaterRanges) {
    using namespace cpnetflux::storage;
    constexpr auto batch = PageWorkers::kBatch;
    constexpr auto end = 4 * batch;
    WindowFile temp;
    ASSERT_TRUE(temp.file.resize(end).isOk());
    auto file = std::make_shared<PageFile>(0);
    auto workers = std::make_shared<PageWorkers>();
    MappedFileWindow window(temp.file.fd(), end);
    window.prepareAhead(workers, file, 3*batch, -1);
    ASSERT_TRUE(window.writableSpan(0,batch).isOk());
    if (window.stats().pages.failures) GTEST_SKIP() << "MADV_POPULATE_WRITE unavailable";
    window.recordDirectReceive(batch);
    PagePreparationStats probe;
    for (int i = 0; i < 2; ++i)
        workers->observeBatch(*file, 128ULL<<20, 0.01, probe, 0.5, true, false, 40);
    EXPECT_EQ(probe.exits, 1U);
    ASSERT_TRUE(file->bypass());
    EXPECT_FALSE(workers->schedule(file, nullptr, 0).valid());
    for (int i=1; i<3; ++i) {
        ASSERT_TRUE(window.writableSpan(i*batch,batch).isOk());
        window.recordDirectReceive(batch);
    }
    ASSERT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().pages.bytes, 2*batch);
    EXPECT_EQ(window.stats().pages.bypassBytes, batch);
    EXPECT_EQ(window.stats().directReceivedBytes, 3*batch);
    MappedFileWindow next(temp.file.fd(),end);
    next.prepareAhead(workers,file,end,-1);
    ASSERT_TRUE(next.writableSpan(3*batch,batch).isOk());
    next.recordDirectReceive(batch);
    ASSERT_TRUE(next.close().isOk());
    EXPECT_EQ(next.stats().pages.batches, 0U);
    EXPECT_EQ(next.stats().pages.bypassBytes, batch);
}

TEST(TmpfsPagePipeline, InlineOnlyPreparesCurrentPartitionAndClipsTail) {
    using namespace cpnetflux::storage;
    WindowFile temp;
    constexpr std::uint64_t end = (2U<<20)+17;
    ASSERT_TRUE(temp.file.resize(end+8192).isOk());
    MappedFileWindow window(temp.file.fd(),end+8192);
    window.prepareInline(std::make_shared<PageFile>(2),end);
    ASSERT_TRUE(window.writableSpan(1U<<20,4096).isOk());
    if (window.stats().pages.failures) GTEST_SKIP() << "MADV_POPULATE_WRITE unavailable";
    EXPECT_EQ(window.stats().pages.bytes, 1U<<20);
    EXPECT_FALSE(window.writableSpan(2U<<20,18).isOk());
    ASSERT_TRUE(window.writableSpan(2U<<20,17).isOk());
    ASSERT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().pages.bytes, (1U<<20)+17);
    EXPECT_EQ(window.stats().pages.inlineBatches, 2U);
    EXPECT_EQ(window.stats().pages.preferredBatches, 0U);
    EXPECT_EQ(window.stats().directReceivedBytes, 0U);
}

TEST(ReceiveLocality, AttributionKeepsUnknownMovingAndPartialFramesSeparate) {
    using namespace cpnetflux::core::io::receive_locality;
    ReadPlacement p;
    p.record(0, 0, 1, 262144, .25);
    p.record(0, 0, 1, 137, .125);
    p.record(0, 1, 1, 17, 1.);
    p.record(-1, 1, -1, 10, 0.);
    p.record(3, 3, 8, 9, 0.);
    EXPECT_EQ(p.get(0, 1).frames, 2u);
    EXPECT_EQ(p.get(0, 1).bytes, 262144u + 137);
    EXPECT_DOUBLE_EQ(p.get(0, 1).cpu, .375);
    EXPECT_EQ(p.get(3, 1).bytes, 17u);
    EXPECT_EQ(p.get(2, 2).bytes, 19u);
    EXPECT_EQ(p.get(1, 1).bytes, 0u);
    EXPECT_EQ(writtenPageNode(nullptr), -1);
}

TEST(ReceiveLocality, StableMajorityFillsEachLaneAndKeepsUnknownFallback) {
    using cpnetflux::core::io::receive_locality::assign;
    const std::array nodes{7, -1, 2, 1, 2, 2, 1, 7, 2};
    auto owners = assign(nodes, 3, true);
    EXPECT_EQ(owners[2], 0);
    EXPECT_EQ(owners[4], 1);
    EXPECT_EQ(owners[5], 2);
    EXPECT_EQ(std::count(owners.begin(), owners.end(), -1), 21);
    owners = assign(nodes, 5, true);
    EXPECT_EQ(owners[8], 3);
    EXPECT_EQ(owners[0], 4);
    owners = assign(nodes, 3, false);
    for (int i = 0; i < 3; ++i) EXPECT_EQ(owners[i], i);
    owners = assign(std::array{-1,-1,-1,-1}, 2, true);
    EXPECT_EQ(owners[0], 0);
    EXPECT_EQ(owners[1], 1);
    owners = assign(std::array{3,6,6,3}, 2, true);
    EXPECT_EQ(owners[0], 0);
    EXPECT_EQ(owners[3], 1);
}

TEST(ReceiveLocality, AutomaticHandoffChecksLimitsAndFallsBackBeforeReading) {
    using namespace cpnetflux::core::io::receive_locality;
    constexpr auto gib = 1ULL << 30;
    int probes = 0, starts = 0;
    auto available = [&] { ++probes; return 0; };
    auto fail = [&](unsigned) -> std::shared_ptr<HandoffPool> {
        ++starts;
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    };
    AutomaticHandoff decision;
    EXPECT_FALSE(decision.select(1, 8*gib, available, fail));
    EXPECT_FALSE(decision.select(8, gib - 1, available, fail));
    EXPECT_FALSE(decision.select(9, 16*gib + 1, available, fail));
    EXPECT_EQ(probes, 0);
    EXPECT_FALSE(decision.select(8, 8*gib, available, fail));
    EXPECT_FALSE(decision.select(8, 8*gib, available, fail));
    EXPECT_EQ(probes, 1);
    EXPECT_EQ(starts, 1);
    AutomaticHandoff single;
    EXPECT_FALSE(single.select(8, 16*gib, [] { return -1; }, fail));
    EXPECT_EQ(starts, 1);
    AutomaticHandoff allocation;
    EXPECT_FALSE(allocation.select(8, 16*gib, available,
        [](unsigned) -> std::shared_ptr<HandoffPool> { throw std::bad_alloc(); }));
    EXPECT_EQ(probes, 2);
    EXPECT_FALSE(allocation.pool);
    AutomaticHandoff large;
    EXPECT_FALSE(large.select(8, 32*gib+1, available, fail, true));
    EXPECT_FALSE(large.select(8, 32000000000ULL, available, fail));
    EXPECT_TRUE(large.attempted);
    EXPECT_FALSE(large.select(8, 32000000000ULL, available, fail, true));
    EXPECT_TRUE(large.attempted);
    EXPECT_EQ(probes, 3);
    AutomaticHandoff four;
    EXPECT_FALSE(four.select(4, 16*gib + 1, available, fail));
    EXPECT_TRUE(four.attempted);
}

TEST(ReceiveLocality, DeviceHintRequiresAnIdleCandidateAndKeepsThePreviousWorkerExcluded) {
    using namespace cpnetflux::core::io::receive_locality;
    std::array<std::optional<int>,5> nodes{7, 4, std::nullopt, 2, -1};
    auto idle = [&](unsigned i) { return nodes[i]; };
    WorkerHint hint{2};
    EXPECT_EQ(chooseIdle(5,5,4,&hint,idle),3U);
    EXPECT_TRUE(hint.used);
    EXPECT_FALSE(hint.exhausted);
    EXPECT_EQ(chooseIdle(5,3,4,&hint,idle),1U);
    EXPECT_TRUE(hint.exhausted);
    EXPECT_FALSE(hint.used);
    nodes[3].reset();
    EXPECT_EQ(chooseIdle(5,5,4,&hint,idle),1U);
    EXPECT_TRUE(hint.exhausted);
    EXPECT_EQ(chooseIdle(5,5,4,nullptr,idle),1U);
    hint.node = -1;
    EXPECT_EQ(chooseIdle(5,5,4,&hint,idle),1U);
    EXPECT_FALSE(hint.exhausted);
    EXPECT_FALSE(hint.used);
    nodes.fill(std::nullopt);
    EXPECT_EQ(chooseIdle(5,5,4,&hint,idle),5U);
    EXPECT_EQ(localDeviceNode(-1),-1);
}

TEST(ReceiveLocality, WorkerHintCannotChangeReprobeOrSplitPolicy) {
    using namespace cpnetflux::core::io::receive_locality;
    HandoffPool pool(2);
    WorkerHint hint{999999};
    HandoffCursor c;
    double wait = 0;
    auto work = [] { return cpnetflux::common::Status::ok(); };
    ASSERT_TRUE(pool.run(work,c,wait,{},false,-1,&hint).isOk());
    EXPECT_FALSE(hint.used);
    EXPECT_TRUE(hint.exhausted);
    EXPECT_EQ(c.preferred,pool.preferred());
    WorkerHint ignored{pool.preferred()};
    HandoffCursor probe(4ULL<<20,64ULL<<20);
    ASSERT_TRUE(pool.run(work,probe,wait,{},false,-1,&ignored).isOk());
    EXPECT_FALSE(ignored.used);
    EXPECT_FALSE(ignored.exhausted);
    HandoffCursor split;
    ASSERT_TRUE(pool.run(work,split,wait,{},false,3,&ignored).isOk());
    EXPECT_FALSE(ignored.used);
    EXPECT_FALSE(ignored.exhausted);
}

TEST(TmpfsPagePipeline, ControlledSwitchKeepsTheSameOffsetsAndOnlyPreparesOneFrameAhead) {
    using namespace cpnetflux::storage;
    constexpr auto frame = 256U << 10;
    constexpr auto edge = MappedFileWindow::kWindowBytes;
    constexpr auto cutoff = edge - kFolioBytes;
    constexpr auto end = edge + 3*frame + 17;
    for (bool ahead : {false,true}) for (bool overlap : {false,true}) {
        WindowFile tmp;
        ASSERT_TRUE(tmp.file.resize(end+frame).isOk());
        MappedFileWindow w(tmp.file.fd(),end+frame);
        auto file = std::make_shared<PageFile>(6,false,false,+[](void*,std::size_t){return 0;});
        w.prepareInline(file,end);
        w.enableFramePopulation();
        w.enableTransition(std::make_shared<PageWorkers>(),std::make_shared<PageFile>(8),overlap);
        w.setOrdinaryTail(cutoff,ahead);
        for (auto i = cutoff-kFolioBytes; i < end; i += frame) {
            const auto bytes = std::min<std::uint64_t>(frame,end-i);
            auto target = w.writableSpan(i,bytes);
            ASSERT_TRUE(target.isOk());
            EXPECT_EQ(w.stats().directReceivedBytes,i-(cutoff-kFolioBytes));
            EXPECT_EQ(target.value().size(),bytes);
            w.recordDirectReceive(bytes);
        }
        ASSERT_FALSE(w.writableSpan(end,frame).isOk());
        ASSERT_TRUE(w.close().isOk());
        const auto& p = w.stats().pages;
        EXPECT_EQ(p.plannedBaseOffset,cutoff);
        EXPECT_EQ(p.collapseAttempts,1U);
        EXPECT_EQ(p.collapsedBytes,kFolioBytes);
        EXPECT_EQ(p.failures,0U);
        EXPECT_EQ(p.firstRejectNs,0U);
        EXPECT_EQ(p.frameAttempts,12U);
        EXPECT_EQ(p.frameBytes,end-cutoff);
        EXPECT_EQ(p.bypassBytes,end-cutoff);
        EXPECT_EQ(p.ordinaryAhead,ahead ? 10U : 0U);
        EXPECT_FALSE(file->bypass());
        EXPECT_EQ(w.stats().unmapCalls,2U);
    }
}

TEST(TmpfsPagePipeline, DemandTailAccountsOnlyCompletedReadsAcrossMappingsAndRejection) {
    using namespace cpnetflux::storage;
    constexpr auto frame = 256U << 10;
    constexpr auto edge = MappedFileWindow::kWindowBytes;
    constexpr auto end = edge + frame + 17;
    for (bool fail : {false,true}) for (bool overlap : {false,true}) {
        WindowFile tmp;
        ASSERT_TRUE(tmp.file.resize(end + frame).isOk());
        MappedFileWindow w(tmp.file.fd(),end + frame);
        const auto ok = +[](void*,std::size_t){return 0;};
        const auto bad = +[](void*,std::size_t){return ENOMEM;};
        auto file = std::make_shared<PageFile>(6,false,false,fail ? bad : ok);
        w.prepareInline(file,end);
        w.enableFramePopulation();
        w.enableTransition(std::make_shared<PageWorkers>(),std::make_shared<PageFile>(8),overlap);
        w.setOrdinaryTail(edge-kFolioBytes,false,true);
        const auto start = edge-2*kFolioBytes;
        const auto cutoff = fail ? start : edge-kFolioBytes;
        for (auto pos=start; pos<end; pos+=frame) {
            const auto bytes = std::min<std::uint64_t>(frame,end-pos);
            auto span = w.writableSpan(pos,bytes);
            ASSERT_TRUE(span.isOk());
            EXPECT_EQ(w.stats().pages.demandBytes, pos > cutoff ? pos-cutoff : 0);
            std::fill(span.value().begin(),span.value().end(),17);
            w.recordDirectReceive(bytes);
        }
        EXPECT_FALSE(w.writableSpan(end,frame).isOk());
        ASSERT_TRUE(w.close().isOk());
        EXPECT_EQ(w.stats().pages.demandBytes,end-cutoff);
        EXPECT_EQ(w.stats().pages.bypassBytes,end-cutoff);
        EXPECT_EQ(w.stats().pages.collapsedBytes,cutoff-start);
        EXPECT_EQ(w.stats().pages.frameAttempts,0U);
        EXPECT_EQ(w.stats().pages.failures,fail ? 1U : 0U);
        EXPECT_EQ(w.stats().pages.ordinaryAhead,0U);
        EXPECT_EQ(w.stats().unmapCalls,2U);
    }
}

TEST(TmpfsPagePipeline, PartitionOrderHonorsWindowLeaseAndTailWithoutCertifyingData) {
    using namespace cpnetflux::storage;
    using Order=MappedFileWindow::Order;
    constexpr auto frame=256U<<10;
    const auto start=MappedFileWindow::kWindowBytes-3*kFolioBytes;
    const auto end=start+23*kFolioBytes+frame+137;
    for (auto order:{Order::Block,Order::Interleave,Order::Local}) {
        WindowFile tmp;
        ASSERT_TRUE(tmp.file.resize(end+frame).isOk());
        MappedFileWindow w(tmp.file.fd(),end+frame);
        w.prepareInline(std::make_shared<PageFile>(8,false,false,collapseTmpfsPage),end);
        w.enableFramePopulation();
        w.enableTransition(nullptr,std::make_shared<PageFile>(8),false);
        w.setOrdinaryTail(start,false);
        w.setPartitionOrder(order);
        for (auto i=start;i<end;i+=frame) {
            auto n=std::min<std::uint64_t>(frame,end-i);
            auto span=w.writableSpan(i,n);
            ASSERT_TRUE(span.isOk());
            ASSERT_EQ(span.value().size(),n);
            EXPECT_EQ(w.stats().directReceivedBytes,i-start);
            if (i==start) EXPECT_EQ(w.stats().pages.frameBytes,3*kFolioBytes);
            w.recordDirectReceive(n);
        }
        ASSERT_FALSE(w.writableSpan(end,1).isOk());
        EXPECT_TRUE(w.close().isOk());
        EXPECT_EQ(w.stats().pages.frameBytes,end-start);
        EXPECT_EQ(w.stats().pages.bypassBytes,end-start);
    }
}

TEST(TmpfsPagePipeline, DemandBorrowAbandonedBeforeReceiveHasNoPayloadCredit) {
    using namespace cpnetflux::storage;
    WindowFile tmp;
    ASSERT_TRUE(tmp.file.resize(kFolioBytes+17).isOk());
    MappedFileWindow w(tmp.file.fd(),kFolioBytes+17);
    w.prepareInline(std::make_shared<PageFile>(8,false,false,collapseTmpfsPage),kFolioBytes+17);
    w.enableFramePopulation();
    w.enableTransition(nullptr,std::make_shared<PageFile>(8),false);
    w.setOrdinaryTail(kFolioBytes,false,true);
    ASSERT_TRUE(w.writableSpan(kFolioBytes,17).isOk());
    ASSERT_TRUE(w.close().isOk());
    EXPECT_EQ(w.stats().pages.demandBytes,0U);
    EXPECT_EQ(w.stats().pages.frameAttempts,0U);
    EXPECT_EQ(w.stats().directReceivedBytes,0U);
}

TEST(TmpfsPagePipeline, OrdinaryProbeRelinquishesExactlyTwoCreditsOnRegression) {
    using namespace cpnetflux::storage;
    for (auto reason : {OrdinaryProbe::Wait,OrdinaryProbe::Slower,OrdinaryProbe::Cost,OrdinaryProbe::Error}) {
        OrdinaryProbe p;
        std::counting_semaphore<8> permits(8);
        PageBatch b;
        b.length = OrdinaryProbe::window;
        b.seconds = b.cpuSeconds = 1;
        b.peak = 8;
        p.observe(OrdinaryProbe::Baseline,b,0,1,permits);
        ASSERT_EQ(p.stage(),OrdinaryProbe::Six);
        for (int i=0;i<6;++i) ASSERT_TRUE(permits.try_acquire());
        EXPECT_FALSE(permits.try_acquire());
        permits.release(6);
        b.cpuSeconds = .8;
        p.observe(OrdinaryProbe::Six,b,0,2,permits);
        ASSERT_EQ(p.stage(),OrdinaryProbe::Six);
        b.cpuSeconds = reason == OrdinaryProbe::Cost ? 1 : .8;
        b.seconds = reason == OrdinaryProbe::Slower ? 1.2 : 1;
        b.error = reason == OrdinaryProbe::Error ? EIO : 0;
        p.observe(OrdinaryProbe::Six,b,reason == OrdinaryProbe::Wait ? .2 : 0,4,permits);
        EXPECT_EQ(p.stage(),OrdinaryProbe::Done);
        EXPECT_EQ(b.probeExit,reason);
        p.observe(OrdinaryProbe::Six,b,0,5,permits);
        EXPECT_EQ(b.probeTransitions,2U);
        for (int i=0;i<8;++i) ASSERT_TRUE(permits.try_acquire());
        EXPECT_FALSE(permits.try_acquire());
    }
}

TEST(TmpfsPagePipeline, OrdinaryProbeAllowsStaggeredLanesAndIgnoresStaleResults) {
    using namespace cpnetflux::storage;
    OrdinaryProbe p;
    std::counting_semaphore<8> permits(8);
    PageBatch b;
    b.length = OrdinaryProbe::window;
    b.peak = 2;
    b.seconds = b.cpuSeconds = 1;
    p.observe(OrdinaryProbe::Baseline,b,0,1,permits);
    ASSERT_EQ(p.stage(),OrdinaryProbe::Baseline);
    b.peak = 7;
    p.observe(OrdinaryProbe::Baseline,b,0,2,permits);
    ASSERT_EQ(p.stage(),OrdinaryProbe::Six);
    p.observe(OrdinaryProbe::Baseline,b,1,3,permits);
    EXPECT_EQ(p.stage(),OrdinaryProbe::Six);
    EXPECT_EQ(b.probeTransitions,1U);
}

TEST(TmpfsPagePipeline, OrdinaryProbeSkipsLowPressureAndNeverWaitsToShrink) {
    using namespace cpnetflux::storage;
    for (unsigned peak : {6U,8U}) {
        OrdinaryProbe p;
        std::counting_semaphore<8> permits(1);
        PageBatch b;
        b.length = OrdinaryProbe::window;
        b.peak = peak;
        b.seconds = b.cpuSeconds = 1;
        for (unsigned i=1;i<=64;++i) p.observe(OrdinaryProbe::Baseline,b,0,i,permits);
        EXPECT_EQ(p.stage(),OrdinaryProbe::Done);
        EXPECT_EQ(b.probeExit,peak == 6 ? OrdinaryProbe::NoPressure : OrdinaryProbe::Busy);
        ASSERT_TRUE(permits.try_acquire());
        EXPECT_FALSE(permits.try_acquire());
    }
}

TEST(ReceiveLocality, FirstAssignmentCapturesOnlyIdleCandidates) {
    using namespace cpnetflux::core::io::receive_locality;
    HandoffPool pool(2);
    HandoffCursor cursor;
    IdleNodes idle;
    double wait = 0;
    ASSERT_TRUE(pool.run([]{return cpnetflux::common::Status::ok();},cursor,wait,{},
                         false,-1,nullptr,&idle).isOk());
    EXPECT_EQ(idle.zero+idle.one+idle.other,6U);
    EXPECT_EQ(idle.chosen,pool.preferred());
}

TEST(TmpfsPagePipeline, PlannedTailDrainsOnAbortAndKeepsActualRejectionSeparate) {
    using namespace cpnetflux::storage;
    constexpr auto frame = 256U << 10;
    constexpr auto end = 3*kFolioBytes;
    for (bool fail : {false,true}) {
        WindowFile tmp;
        ASSERT_TRUE(tmp.file.resize(end).isOk());
        MappedFileWindow w(tmp.file.fd(),end);
        auto file = std::make_shared<PageFile>(6,false,false,+[](void*,std::size_t){return ENOMEM;});
        w.prepareInline(file,end);
        w.enableFramePopulation();
        w.enableTransition(std::make_shared<PageWorkers>(),std::make_shared<PageFile>(8),true);
        w.setOrdinaryTail(kFolioBytes,true);
        ASSERT_TRUE(w.writableSpan(fail ? 0 : kFolioBytes,frame).isOk());
        ASSERT_TRUE(w.close().isOk());
        EXPECT_EQ(w.stats().pages.failures,fail ? 1U : 0U);
        EXPECT_EQ(file->bypass(),fail);
        EXPECT_EQ(w.stats().directReceivedBytes,0U);
        EXPECT_EQ(w.stats().pages.frameBytes,frame);
    }
}

TEST(ReceiveLocality, ParsesOnlySupportedExperimentalHandoffIntervals) {
    using cpnetflux::config::parseExperimentalHandoffIntervalMiB;
    EXPECT_EQ(parseExperimentalHandoffIntervalMiB("4"), 4ULL << 20);
    EXPECT_EQ(parseExperimentalHandoffIntervalMiB("16"), 16ULL << 20);
    EXPECT_EQ(parseExperimentalHandoffIntervalMiB("64"), 64ULL << 20);
    EXPECT_FALSE(parseExperimentalHandoffIntervalMiB(""));
    EXPECT_FALSE(parseExperimentalHandoffIntervalMiB("8"));
    EXPECT_FALSE(parseExperimentalHandoffIntervalMiB("16x"));
    EXPECT_FALSE(parseExperimentalHandoffIntervalMiB("4294967296"));
    using cpnetflux::config::parseExperimentalHandoffReprobeMiB;
    EXPECT_EQ(parseExperimentalHandoffReprobeMiB("64"), 64ULL << 20);
    EXPECT_EQ(parseExperimentalHandoffReprobeMiB("256"), 256ULL << 20);
    EXPECT_FALSE(parseExperimentalHandoffReprobeMiB(""));
    EXPECT_FALSE(parseExperimentalHandoffReprobeMiB("16"));
    EXPECT_FALSE(parseExperimentalHandoffReprobeMiB("65"));
    EXPECT_FALSE(parseExperimentalHandoffReprobeMiB("64x"));
}

TEST(ReceiveLocality, SplitRejoinsOnceAfterFileFallbackWithoutChangingNormalCursor) {
    using namespace cpnetflux::core::io::receive_locality;
    HandoffCursor c;
    c.startOn(3, 1);
    EXPECT_EQ(c.preferred, 1);
    for (unsigned i = 0; i < HandoffCursor::maxMisses; ++i)
        c.afterFrame(c.interval, [] { return 3; });
    EXPECT_TRUE(c.localityStopped);
    EXPECT_TRUE(c.rejoin());
    EXPECT_EQ(c.preferred, 3);
    EXPECT_EQ(c.remaining, c.interval);
    EXPECT_FALSE(c.localityStopped);
    EXPECT_EQ(c.localityStopEvents, 1u);
    EXPECT_FALSE(c.rejoin());
    HandoffCursor single;
    single.startOn(3, -1);
    EXPECT_EQ(single.preferred, 3);
    EXPECT_FALSE(single.rejoin());
    HandoffCursor probe(4ULL << 20, 64ULL << 20);
    probe.startOn(3, 1);
    EXPECT_EQ(probe.preferred, 3);
    EXPECT_FALSE(probe.rejoin());
}

TEST(ReceiveLocality, HandoffCursorUsesConfiguredFrameCheckInterval) {
    using namespace cpnetflux::core::io::receive_locality;
    constexpr std::uint64_t interval = 16ULL << 20;
    HandoffCursor cursor(interval);
    EXPECT_EQ(cursor.interval, interval);
    EXPECT_EQ(cursor.remaining, interval);
    EXPECT_THROW(HandoffCursor(0), std::invalid_argument);
    cursor.preferred = 0;
    EXPECT_FALSE(cursor.afterFrame(interval - 1, [] { return 1; }));
    EXPECT_EQ(cursor.remaining, std::uint64_t{1});
    EXPECT_TRUE(cursor.afterFrame(1, [] { return 1; }));
    EXPECT_EQ(cursor.remaining, interval);
    HandoffCursor defaults;
    EXPECT_EQ(defaults.interval, 4ULL << 20);
    EXPECT_EQ(defaults.reprobeInterval, 0U);
    EXPECT_THROW(HandoffCursor(64ULL << 20, 16ULL << 20), std::invalid_argument);
}

TEST(ReceiveLocality, HandoffOnlyAtFrameBoundariesAndStopsAfterMisses) {
    using namespace cpnetflux::core::io::receive_locality;
    HandoffCursor c;
    c.preferred = 0;
    unsigned calls = 0;
    auto away = [&] { ++calls; return 1; };
    EXPECT_FALSE(c.afterFrame(c.interval - 1, away));
    EXPECT_EQ(calls, 0U);
    EXPECT_TRUE(c.afterFrame(1, away));
    EXPECT_FALSE(c.afterFrame(c.interval, [] { return 0; }));
    EXPECT_TRUE(c.afterFrame(c.interval, away));
    EXPECT_TRUE(c.afterFrame(c.interval, away));
    EXPECT_FALSE(c.afterFrame(c.interval, away));
    EXPECT_FALSE(c.afterFrame(c.interval, away));
    EXPECT_EQ(calls, 4U);
    EXPECT_EQ(c.yields, 3U);
    EXPECT_EQ(c.localityMissSamples, 4U);
    EXPECT_TRUE(c.localityStopped);
    HandoffCursor unknown;
    unknown.preferred = 0;
    EXPECT_FALSE(unknown.afterFrame(c.interval, [] { return -1; }));
    EXPECT_FALSE(unknown.afterFrame(c.interval, away));
    EXPECT_EQ(calls, 4U);
}

TEST(ReceiveLocality, HandoffReprobeRetriesAfterCooldownAndRecoversOnPreferredNode) {
    using namespace cpnetflux::core::io::receive_locality;
    HandoffCursor c(4ULL << 20, 64ULL << 20);
    c.preferred = 0;
    auto away = [] { return 1; };
    for (unsigned i = 0; i < HandoffCursor::maxMisses; ++i)
        EXPECT_EQ(c.afterFrame(c.interval, away), i + 1 < HandoffCursor::maxMisses);
    EXPECT_TRUE(c.localityStopped);
    EXPECT_TRUE(c.localityCoolingDown);
    EXPECT_EQ(c.localityStopEvents, 1U);
    for (unsigned i = 1; i < 16; ++i) EXPECT_FALSE(c.afterFrame(c.interval, away));
    EXPECT_FALSE(c.afterFrame(c.interval, [] { return 0; }));
    EXPECT_EQ(c.localityReprobeAttempts, 1U);
    EXPECT_EQ(c.localityReprobeSuccesses, 1U);
    EXPECT_EQ(c.localityReprobeFailures, 0U);
    EXPECT_FALSE(c.localityCoolingDown);
    EXPECT_FALSE(c.localityStopped);
    for (unsigned i = 0; i < HandoffCursor::maxMisses; ++i)
        c.afterFrame(c.interval, away);
    EXPECT_EQ(c.localityStopEvents, 2U);
    EXPECT_TRUE(c.localityCoolingDown);
}

TEST(ReceiveLocality, HandoffReprobeYieldsAndCountsFailedWorkerSelection) {
    using namespace cpnetflux::core::io::receive_locality;
    HandoffCursor c(4ULL << 20, 64ULL << 20);
    c.preferred = 0;
    auto away = [] { return 1; };
    for (unsigned i = 0; i < HandoffCursor::maxMisses; ++i) c.afterFrame(c.interval, away);
    for (unsigned i = 1; i < 16; ++i) EXPECT_FALSE(c.afterFrame(c.interval, away));
    EXPECT_TRUE(c.afterFrame(c.interval, away));
    EXPECT_EQ(c.localityReprobeAttempts, 1U);
    EXPECT_TRUE(c.localityReprobeInFlight);
    EXPECT_FALSE(c.afterFrame(c.interval, away));
    EXPECT_EQ(c.localityReprobeSuccesses, 0U);
    EXPECT_EQ(c.localityReprobeFailures, 1U);
    EXPECT_EQ(c.localityMissSamples, 5U);
    EXPECT_EQ(c.localityStopEvents, 2U);
    EXPECT_TRUE(c.localityCoolingDown);
}

TEST(ReceiveLocality, ReprobeFailuresUseExponentialBackoffAndStopAfterThree) {
    using namespace cpnetflux::core::io::receive_locality;
    constexpr std::uint64_t interval = 4ULL << 20;
    constexpr std::uint64_t reprobe = 64ULL << 20;
    HandoffCursor cursor(interval, reprobe);
    cursor.preferred = 0;
    auto away = [] { return 1; };

    EXPECT_TRUE(cursor.afterFrame(interval, away));
    EXPECT_TRUE(cursor.afterFrame(interval, away));
    EXPECT_FALSE(cursor.afterFrame(interval, away));

    const auto failedProbe = [&](std::uint64_t distance) {
        const auto frames = distance / interval;
        for (std::uint64_t i = 1; i < frames; ++i)
            EXPECT_FALSE(cursor.afterFrame(interval, away));
        EXPECT_TRUE(cursor.afterFrame(interval, away));
        EXPECT_FALSE(cursor.afterFrame(interval, away));
    };
    failedProbe(reprobe);
    EXPECT_EQ(cursor.localityReprobeConsecutiveFailures, 1U);
    EXPECT_EQ(cursor.reprobeRemaining, 2 * reprobe);
    failedProbe(2 * reprobe);
    EXPECT_EQ(cursor.localityReprobeConsecutiveFailures, 2U);
    EXPECT_EQ(cursor.reprobeRemaining, 4 * reprobe);
    failedProbe(4 * reprobe);
    EXPECT_EQ(cursor.localityReprobeAttempts, 3U);
    EXPECT_EQ(cursor.localityReprobeFailures, 3U);
    EXPECT_EQ(cursor.localityReprobeConsecutiveFailures, 3U);
    EXPECT_EQ(cursor.localityStopEvents, 4U);
    EXPECT_TRUE(cursor.localityStopped);
    EXPECT_TRUE(cursor.localityReprobeDisabled);
    EXPECT_FALSE(cursor.localityCoolingDown);
    unsigned extraSamples = 0;
    EXPECT_FALSE(cursor.afterFrame(interval, [&] { ++extraSamples; return 0; }));
    EXPECT_EQ(extraSamples, 0U);
}

TEST(ReceiveLocality, ReprobeSuccessResetsBackoffAndRecordsBoundedTimedEvents) {
    using namespace cpnetflux::core::io::receive_locality;
    constexpr std::uint64_t interval = 4ULL << 20;
    constexpr std::uint64_t reprobe = 64ULL << 20;
    HandoffCursor cursor(interval, reprobe);
    cursor.preferred = 0;
    auto away = [] { return 1; };
    EXPECT_TRUE(cursor.afterFrame(interval, away));
    EXPECT_TRUE(cursor.afterFrame(interval, away));
    EXPECT_FALSE(cursor.afterFrame(interval, away));
    for (std::uint64_t i = 1; i < reprobe / interval; ++i)
        EXPECT_FALSE(cursor.afterFrame(interval, away));
    EXPECT_TRUE(cursor.afterFrame(interval, away));
    EXPECT_FALSE(cursor.afterFrame(interval, away));
    ASSERT_EQ(cursor.localityReprobeConsecutiveFailures, 1U);
    ASSERT_EQ(cursor.reprobeRemaining, 2 * reprobe);

    for (std::uint64_t i = 1; i < (2 * reprobe) / interval; ++i)
        EXPECT_FALSE(cursor.afterFrame(interval, away));
    EXPECT_FALSE(cursor.afterFrame(interval, [] { return 0; }));
    EXPECT_EQ(cursor.localityReprobeConsecutiveFailures, 0U);
    EXPECT_EQ(cursor.reprobeRemaining, reprobe);
    ASSERT_FALSE(cursor.events.empty());
    for (std::size_t i = 1; i < cursor.events.size(); ++i) {
        EXPECT_LE(cursor.events[i - 1].offsetBytes, cursor.events[i].offsetBytes);
        EXPECT_LE(cursor.events[i - 1].elapsedMicroseconds, cursor.events[i].elapsedMicroseconds);
    }
    EXPECT_EQ(cursor.events.back().kind, HandoffEventKind::ReprobeSuccess);

    cpnetflux::core::io::PersistentFileTiming timing;
    timing.receiveHandoffLocalityEvents = cursor.events;
    timing.receiveHandoffLocalityReprobeEventsDropped = cursor.eventsDropped;
    std::ostringstream json;
    cpnetflux::core::io::appendPersistentFileTimings(
        json, std::vector<cpnetflux::core::io::PersistentFileTiming>{std::move(timing)});
    EXPECT_NE(json.str().find("\"receive_handoff_locality_events\""), std::string::npos);
    EXPECT_NE(json.str().find("\"event\":\"reprobe_failure\""), std::string::npos);
    EXPECT_NE(json.str().find("\"event\":\"reprobe_success\""), std::string::npos);
    EXPECT_NE(json.str().find("\"elapsed_us\":"), std::string::npos);
}

TEST(ReceiveLocality, UnknownNodeDisablesReprobeWithoutRepeatingAttempts) {
    using namespace cpnetflux::core::io::receive_locality;
    constexpr std::uint64_t interval = 4ULL << 20;
    HandoffCursor cursor(interval, 64ULL << 20);
    cursor.preferred = 0;
    auto away = [] { return 1; };
    EXPECT_TRUE(cursor.afterFrame(interval, away));
    EXPECT_TRUE(cursor.afterFrame(interval, away));
    EXPECT_FALSE(cursor.afterFrame(interval, away));
    for (unsigned frame = 1; frame < 16; ++frame)
        EXPECT_FALSE(cursor.afterFrame(interval, away));
    EXPECT_FALSE(cursor.afterFrame(interval, [] { return -1; }));
    EXPECT_EQ(cursor.localityReprobeAttempts, 1U);
    EXPECT_EQ(cursor.localityReprobeFailures, 1U);
    EXPECT_TRUE(cursor.localityReprobeDisabled);
    EXPECT_FALSE(cursor.localityCoolingDown);
    EXPECT_EQ(cursor.preferred, -1);
    EXPECT_FALSE(cursor.afterFrame(interval, away));
    EXPECT_EQ(cursor.localityReprobeAttempts, 1U);
    EXPECT_EQ(cursor.events.back().kind, HandoffEventKind::ReprobeDisabled);
}

TEST(ReceiveLocality, ReprobeEventTraceHasAFixedCapacity) {
    using namespace cpnetflux::core::io::receive_locality;
    constexpr std::uint64_t interval = 4ULL << 20;
    HandoffCursor cursor(interval, 64ULL << 20);
    cursor.preferred = 0;
    auto away = [] { return 1; };
    for (unsigned cycle = 0; cycle < 171; ++cycle) {
        EXPECT_TRUE(cursor.afterFrame(interval, away));
        EXPECT_TRUE(cursor.afterFrame(interval, away));
        EXPECT_FALSE(cursor.afterFrame(interval, away));
        for (unsigned frame = 1; frame < 16; ++frame)
            EXPECT_FALSE(cursor.afterFrame(interval, away));
        EXPECT_FALSE(cursor.afterFrame(interval, [] { return 0; }));
    }
    EXPECT_EQ(cursor.events.size(), HandoffCursor::maxTraceEvents);
    EXPECT_EQ(cursor.eventsDropped, 1U);
}

TEST(ReceiveLocality, OrdinaryGroupingNeedsCostAndIdleCapacityAndStopsOnMisses) {
    using namespace cpnetflux::core::io::receive_locality;
    using Action = OrdinaryGuide::Action;
    HandoffCursor cursor;
    OrdinaryGuide guide;
    std::atomic<int> shared{-1};
    int polls = 0;
    auto step = [&](unsigned i, double cost, bool more, bool ready, int here) {
        cursor.yielded = false;
        return guide.after(cursor, shared, i * guide.window, cost, more,
            [=]{ return here; }, [&]{ ++polls; return 3; },
            [&](int node){ EXPECT_EQ(node, 3); return ready; });
    };
    EXPECT_EQ(step(0, 0., true, true, 2), Action::Unchanged);
    EXPECT_EQ(step(1, .005, true, true, 2), Action::Unchanged);
    EXPECT_EQ(step(2, .020, false, true, 2), Action::Unchanged);
    EXPECT_EQ(polls, 0);
    EXPECT_EQ(step(2, .020, true, false, 2), Action::Keep);
    EXPECT_EQ(guide.busy, 1U);
    EXPECT_EQ(cursor.yields, 0U);
    EXPECT_EQ(step(3, .035, true, true, 2), Action::Move);
    EXPECT_EQ(cursor.preferred, 3);
    EXPECT_TRUE(cursor.yielded);
    EXPECT_EQ(step(4, .050, true, true, 2), Action::Move);
    EXPECT_EQ(step(5, .065, true, true, 2), Action::Unchanged);
    EXPECT_TRUE(guide.stopped);
    EXPECT_EQ(step(6, .080, true, true, 2), Action::Unchanged);
    EXPECT_EQ(cursor.yields, OrdinaryGuide::maxMoves);
    EXPECT_EQ(polls, 1);
}

TEST(ReceiveLocality, OrdinaryGroupingSharesTheInodeTargetAndStopsWithoutSavings) {
    using namespace cpnetflux::core::io::receive_locality;
    using Action = OrdinaryGuide::Action;
    std::atomic<int> shared{2};
    HandoffCursor cursor;
    for (int here : {-1, 3}) {
        OrdinaryGuide guide;
        const auto observe = [&](unsigned i, int execution) {
            return guide.after(cursor, shared, i * guide.window, .015 * i, true,
                [=]{ return execution; }, []{ ADD_FAILURE(); return 1; }, [](int){ return true; });
        };
        if (here < 0) EXPECT_EQ(observe(1, here), Action::Unchanged);
        else {
            EXPECT_EQ(observe(1, here), Action::Move);
            EXPECT_EQ(guide.target, 2);
            EXPECT_EQ(observe(2, 2), Action::Unchanged);
        }
        EXPECT_TRUE(guide.stopped);
        EXPECT_EQ(shared.load(), 2);
    }
}

TEST(TmpfsPagePipeline, MeasuredFallbackPreservesTheFrameTailAndLeaseAfterRejection) {
    using namespace cpnetflux::storage;
    constexpr std::size_t frame = 256U << 10;
    constexpr std::size_t end = 5 * kFolioBytes + 23;
    WindowFile tmp;
    ASSERT_TRUE(tmp.file.resize(end + frame).isOk());
    MappedFileWindow w(tmp.file.fd(), end + frame);
    auto file = std::make_shared<PageFile>(6, false, false, +[](void*,std::size_t){ return ENOMEM; });
    w.prepareInline(file, end);
    w.enableFramePopulation();
    w.measureOrdinaryCost();
    w.enableTransition(std::make_shared<PageWorkers>(), nullptr, true);
    for (std::size_t i = 0; i < end; i += frame) {
        const auto n = std::min(frame, end - i);
        ASSERT_TRUE(w.writableSpan(i, n).isOk());
        EXPECT_EQ(w.stats().directReceivedBytes, i);
        w.recordDirectReceive(n);
    }
    EXPECT_FALSE(w.writableSpan(end, frame).isOk());
    ASSERT_TRUE(w.close().isOk());
    const auto& p = w.stats().pages;
    EXPECT_EQ(p.frameBytes, end);
    EXPECT_EQ(p.bypassBytes, end);
    EXPECT_EQ(p.failures, 1U);
    EXPECT_EQ(p.collapsedBytes, 0U);
    EXPECT_GT(p.ordinaryCpu, 0.);
    EXPECT_EQ(w.stats().mapCalls, w.stats().unmapCalls);
}

TEST(ReceiveLocality, SocketIngressIsOpportunisticAndYieldsAtMostFourTimes) {
    using namespace cpnetflux::core::io::receive_locality;
    SocketIngress socket;
    EXPECT_EQ(socket.sample(-1), -1);
    HandoffCursor cursor;
    IngressGuide guide;
    int checks = 0, target = 1, here = 0;
    bool idle = true;
    const auto tick = [&](bool more, std::uint64_t bytes = IngressGuide::stride) {
        cursor.yielded = false;
        return guide.after(cursor, bytes, more, [&]{ ++checks; return target; },
                           [&]{ return here; }, [&](int node){ EXPECT_EQ(node, target); return idle; });
    };
    guide.start(-1, 0);
    EXPECT_FALSE(tick(true));
    guide.start(1, 0);
    EXPECT_FALSE(tick(false)); // no dispatch for FILE_END
    EXPECT_FALSE(tick(true, 1));
    EXPECT_EQ(checks, 0);
    idle = false;
    EXPECT_FALSE(tick(true));
    EXPECT_EQ(guide.busy, 1U);
    EXPECT_EQ(cursor.yields, 0U);
    idle = true;
    for (unsigned i = 0; i < IngressGuide::maxMoves; ++i) {
        EXPECT_TRUE(tick(true));
        EXPECT_TRUE(cursor.yielded);
        EXPECT_EQ(cursor.preferred, target);
        here = target;
        EXPECT_FALSE(tick(true));
        target ^= 1;
    }
    EXPECT_FALSE(tick(true));
    EXPECT_EQ(cursor.yields, IngressGuide::maxMoves);
    EXPECT_EQ(guide.aligned, IngressGuide::maxMoves);
    EXPECT_EQ(guide.failed, 0U);
    EXPECT_FALSE(guide.active);
    EXPECT_EQ(cursor.preferred, 0);
}

TEST(ReceiveLocality, SocketIngressReturnsToOriginalPolicyOnUnknownOrRepeatedMiss) {
    using namespace cpnetflux::core::io::receive_locality;
    for (bool missing : {false, true}) {
        HandoffCursor cursor;
        IngressGuide guide;
        guide.start(1, 0);
        const auto tick = [&](int incoming) {
            cursor.yielded = false;
            return guide.after(cursor, IngressGuide::stride, true, [=]{ return incoming; },
                               []{ return 0; }, [](int){ return true; });
        };
        EXPECT_TRUE(tick(1));
        if (missing) EXPECT_FALSE(tick(-1));
        else {
            EXPECT_TRUE(tick(1));
            EXPECT_FALSE(tick(1));
            EXPECT_EQ(guide.failed, 2U);
        }
        EXPECT_FALSE(tick(1));
        EXPECT_FALSE(guide.active);
        EXPECT_EQ(cursor.preferred, 0);
        EXPECT_FALSE(cursor.yielded);
    }
}

TEST(ReceiveLocality, HandoffResumesExclusivelyAndHonorsErrorsAndExpiry) {
    using namespace cpnetflux::core::io::receive_locality;
    using cpnetflux::common::Status;
    EXPECT_THROW(HandoffPool(0), std::invalid_argument);
    EXPECT_THROW(HandoffPool(9), std::invalid_argument);
    HandoffPool pool(8);
    EXPECT_EQ(pool.size(), 24U);
    std::vector<std::jthread> lanes;
    for (unsigned i = 0; i < 8; ++i) lanes.emplace_back([&] {
        double wait = 0;
        HandoffCursor cursor;
        std::thread::id previous;
        unsigned count = 0;
        auto job = [&] {
            EXPECT_NE(previous, std::this_thread::get_id());
            previous = std::this_thread::get_id();
            cursor.yielded = true;
            if (++count == 16) return Status::runtimeError("terminal");
            return Status::ok();
        };
        auto result = pool.run(job, cursor, wait, {});
        EXPECT_EQ(result.message(), "terminal");
        EXPECT_EQ(count, 16U);
        EXPECT_FALSE(pool.run(job, cursor, wait, std::chrono::steady_clock::now()).isOk());
        EXPECT_EQ(count, 16U);
        EXPECT_FALSE(pool.run([]() -> Status { throw 1; }, cursor, wait, {}).isOk());
        EXPECT_TRUE(pool.run([] { return Status::ok(); }, cursor, wait, {}).isOk());
    });
}

TEST(ReceiveLocality, RunsEachOwnerOnceAndJoinsBeforeReturning) {
    using cpnetflux::core::io::receive_locality::run;
    std::array<std::atomic<unsigned>, 8> calls{};
    auto work = [&](unsigned index, int, unsigned started) {
        ASSERT_LT(index, 8U);
        EXPECT_GE(started, 8U);
        EXPECT_LE(started, 24U);
        ++calls[index];
    };
    EXPECT_EQ(run(0, true, work), EINVAL);
    EXPECT_EQ(run(9, false, work), EINVAL);
    for (bool group : {false, true}) EXPECT_EQ(run(8, group, work), 0);
    for (auto& count : calls) EXPECT_EQ(count.load(), 2U);
}

TEST(TmpfsPagePipeline, TrialRequiresSlowMixedExecutionAndPaysForItself) {
    using namespace cpnetflux::storage;
    constexpr auto half = PageTrial::interval / 2;
    for (const auto node : {0, -1, 2}) {
        for (const auto elapsed : {0.01, 0.05}) {
            PageTrial probe;
            PagePreparationStats stats;
            probe.sample(half, 0, 0, elapsed, 0, stats);
            ASSERT_EQ(probe.state(), PageTrial::State::Direct);
            probe.sample(half, node, 0, elapsed, 0, stats);
            if (node != 2 || elapsed < 0.05) {
                EXPECT_EQ(probe.state(), PageTrial::State::Stopped);
                EXPECT_EQ(stats.probeStarts, 0U);
                EXPECT_EQ(stats.exits, 1U);
                continue;
            }
            ASSERT_EQ(probe.state(), PageTrial::State::Prepared);
            EXPECT_EQ(stats.probeStarts, 1U);
            probe.sample(2 * half, 0, 0.2, 0.07, 0, stats);
            EXPECT_EQ(probe.state(), PageTrial::State::Prepared);
            probe.sample(2 * half, 0, 0.2, 0.10, 0, stats);
            EXPECT_EQ(probe.state(), PageTrial::State::Stopped);
            probe.sample(2 * half, 0, 0.2, 0.01, 0, stats);
            EXPECT_EQ(stats.exits, 1U);
            EXPECT_EQ(stats.probeWindows, 2U);
        }
    }
}

TEST(TmpfsPagePipeline, TrialRejectsHighWorkerCpuOrReorderingWithMarginalGain) {
    using namespace cpnetflux::storage;
    for (bool expensive : {false, true}) {
        PageTrial probe;
        PagePreparationStats stats;
        probe.sample(PageTrial::interval/2, 1, 0, 0.05, 0, stats);
        probe.sample(PageTrial::interval/2, 0, 0, 0.05, 0, stats);
        probe.sample(PageTrial::interval, 0, expensive ? 0.5 : 0.2, 0.09, expensive ? 0 : 2048, stats);
        EXPECT_EQ(probe.state(), PageTrial::State::Stopped);
        EXPECT_EQ(stats.exits, 1U);
    }
}

TEST(TmpfsPagePipeline, TrialStartsDirectAcrossWindowEdgeAndHonorsTail) {
    using namespace cpnetflux::storage;
    WindowFile temp;
    constexpr auto edge = MappedFileWindow::kWindowBytes;
    constexpr auto end = edge + 23;
    ASSERT_TRUE(temp.file.resize(end).isOk());
    MappedFileWindow window(temp.file.fd(),end);
    window.prepareAhead(std::make_shared<PageWorkers>(),std::make_shared<PageFile>(8,true),end,-1);
    ASSERT_TRUE(window.writableSpan(edge-4096,4096).isOk());
    window.recordDirectReceive(4096);
    ASSERT_TRUE(window.writableSpan(edge,23).isOk());
    window.recordDirectReceive(23);
    EXPECT_FALSE(window.writableSpan(end,1).isOk());
    EXPECT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().pages.baselineBytes, 4096+23);
    EXPECT_EQ(window.stats().pages.batches, 0U);
    EXPECT_EQ(window.stats().mapCalls, window.stats().unmapCalls);
}

TEST(ReceiveLocality, HandoffCopyUsesTheSameOwnerWithABufferedSink) {
    using namespace cpnetflux::config;
    EXPECT_TRUE(usesReceiveWorker(TmpfsReceiveMode::HandoffCopy));
    EXPECT_TRUE(usesReceiveHandoff(TmpfsReceiveMode::HandoffCopy));
    EXPECT_TRUE(usesReceiveHandoff(TmpfsReceiveMode::HandoffReadv));
    EXPECT_TRUE(usesBufferedTmpfsCopy(TmpfsReceiveMode::HandoffCopy));
    EXPECT_FALSE(usesBufferedTmpfsCopy(TmpfsReceiveMode::HandoffReadv));
    EXPECT_FALSE(usesReceiveHandoff(TmpfsReceiveMode::InlineCopy));
    EXPECT_STREQ(tmpfsReceiveName(TmpfsReceiveMode::HandoffCopy), "tmpfs_handoff_copy");
}

TEST(TmpfsPagePipeline, StripeOnlyAcrossTwoAllowedNodesByAbsoluteOffset) {
    using namespace cpnetflux::storage;
    EXPECT_EQ(PagePreference::stripeNode(0, 0), -1);
    EXPECT_EQ(PagePreference::stripeNode(4, 0), -1);
    EXPECT_EQ(PagePreference::stripeNode(7, kFolioBytes), -1);
    EXPECT_EQ(PagePreference::stripeNode(0b10100, 0), 2);
    EXPECT_EQ(PagePreference::stripeNode(0b10100, kFolioBytes), 4);
    EXPECT_EQ(PagePreference::stripeNode(0b10100, 16ULL << 30), 2);
    EXPECT_EQ(PagePreference::stripeNode(0b10100, (16ULL << 30) + kFolioBytes), 4);
}

TEST(TmpfsPagePipeline, InlineFolioStopsOnRejectionAndAccountsForTail) {
    using namespace cpnetflux::storage;
    constexpr auto end = 2 * kFolioBytes + 91;
    WindowFile tmp;
    ASSERT_TRUE(tmp.file.resize(end).isOk());
    MappedFileWindow window(tmp.file.fd(), end);
    auto file = std::make_shared<PageFile>(8, false, false, +[](void*, std::size_t) {
        return EAGAIN;
    });
    window.prepareInline(file, end);
    for (std::size_t i = 0; i < end;) {
        const auto bytes = std::min<std::size_t>(256U << 10, end - i);
        auto view = window.writableSpan(i, bytes);
        ASSERT_TRUE(view.isOk());
        EXPECT_EQ(window.stats().directReceivedBytes, i);
        window.recordDirectReceive(bytes);
        i += bytes;
    }
    EXPECT_TRUE(window.close().isOk());
    EXPECT_TRUE(file->bypass());
    EXPECT_EQ(window.stats().pages.collapseAttempts, 1U);
    EXPECT_EQ(window.stats().pages.collapseError, EAGAIN);
    EXPECT_EQ(window.stats().pages.bypassBytes, end);
    EXPECT_EQ(window.stats().pages.bytes, 0U);
}

TEST(TmpfsPagePipeline, InlineFolioUsesOneExtentAcrossMappedWindows) {
    using namespace cpnetflux::storage;
    constexpr auto end = MappedFileWindow::kWindowBytes + kFolioBytes + 3;
    WindowFile tmp;
    ASSERT_TRUE(tmp.file.resize(end).isOk());
    MappedFileWindow window(tmp.file.fd(), end);
    auto file = std::make_shared<PageFile>(8, false, false, +[](void*, std::size_t n) {
        EXPECT_EQ(n, kFolioBytes);
        return 0;
    });
    window.prepareInline(file, end);
    for (std::size_t i = 0; i < end;) {
        const auto bytes = std::min<std::size_t>(256U << 10, end - i);
        ASSERT_TRUE(window.writableSpan(i, bytes).isOk());
        window.recordDirectReceive(bytes);
        i += bytes;
    }
    ASSERT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().pages.collapseAttempts, 33U);
    EXPECT_EQ(window.stats().pages.collapsedBytes, end - 3);
    EXPECT_EQ(window.stats().pages.bypassBytes, 3U);
    EXPECT_EQ(window.stats().unmapCalls, 2U);
}

TEST(TmpfsPagePipeline, BoundedRetrySkipsOrdinaryExtentsAndStopsAfterBudget) {
    using namespace cpnetflux::storage;
    constexpr std::uint64_t end = 256ULL << 20;
    WindowFile tmp;
    ASSERT_TRUE(tmp.file.resize(end).isOk());
    MappedFileWindow window(tmp.file.fd(),end);
    auto file = std::make_shared<PageFile>(8,false,false,+[](void*,std::size_t){return EAGAIN;});
    window.prepareInline(file,end);
    window.enableBoundedRetry();
    for (std::uint64_t i=0;i<end;i+=kFolioBytes) {
        auto view=window.writableSpan(i,kFolioBytes);
        ASSERT_TRUE(view.isOk());
        window.recordDirectReceive(kFolioBytes);
    }
    EXPECT_TRUE(window.close().isOk());
    EXPECT_EQ(window.stats().pages.failures,3u);
    EXPECT_EQ(window.stats().pages.bypassBytes,end);
    EXPECT_EQ(window.stats().pages.collapsedBytes,0u);
    EXPECT_TRUE(file->bypass());
}

TEST(TmpfsPagePipeline, PreparationPressureNeedsReorderingAndSpareConsumerCapacity) {
    using namespace cpnetflux::storage;
    EXPECT_FALSE(PageFile::conserve(0, false, false));
    EXPECT_FALSE(PageFile::conserve(64, true, false));
    EXPECT_FALSE(PageFile::conserve(64, false, true));
    EXPECT_TRUE(PageFile::conserve(64, false, false));
}

TEST(TmpfsPagePipeline, LimitedFramePopulationReleasesCreditOnPartialLastFrame) {
    using namespace cpnetflux::storage;
    constexpr auto tail = 25000000000ULL % (256U << 10);
    WindowFile file;
    ASSERT_TRUE(file.file.resize(tail).isOk());
    MappedFileWindow window(file.file.fd(), tail);
    auto gate = std::make_shared<FrameGate>(1);
    window.enableFramePopulation();
    window.limitFramePopulation(gate);
    auto span = window.writableSpan(0,tail);
    ASSERT_TRUE(span.isOk());
    ASSERT_TRUE(gate->try_acquire());
    gate->release();
    EXPECT_EQ(span.value().size(),tail);
    EXPECT_EQ(window.stats().pages.frameAttempts,1u);
    EXPECT_EQ(window.stats().directReceivedBytes,0u);
    ASSERT_TRUE(window.close().isOk());
}

TEST(TmpfsPagePipeline, TransitionRejectsOnceThenPreparesOnlyTheOwnedTail) {
    using namespace cpnetflux::storage;
    constexpr auto frame = 256U << 10;
    constexpr auto edge = MappedFileWindow::kWindowBytes;
    constexpr auto end = edge + 5 * frame;
    for (int mode = 0; mode < 2; ++mode) {
        WindowFile tmp;
        ASSERT_TRUE(tmp.file.resize(end + frame).isOk());
        MappedFileWindow w(tmp.file.fd(), end + frame);
        auto file = std::make_shared<PageFile>(8,false,false,+[](void*,std::size_t){return ENOMEM;});
        w.prepareInline(file, end);
        w.enableFramePopulation();
        w.enableTransition(mode ? std::make_shared<PageWorkers>() : nullptr,
                           std::make_shared<PageFile>(4), false);
        for (auto i = edge - kFolioBytes; i < end; i += frame) {
            auto view = w.writableSpan(i, frame);
            ASSERT_TRUE(view.isOk());
            EXPECT_EQ(view.value().size(), frame);
            EXPECT_EQ(w.stats().directReceivedBytes, i - (edge - kFolioBytes));
            w.recordDirectReceive(frame);
        }
        EXPECT_FALSE(w.writableSpan(end, frame).isOk());
        ASSERT_TRUE(w.close().isOk());
        const auto& p = w.stats().pages;
        EXPECT_EQ(p.collapseAttempts, 1U);
        EXPECT_EQ(p.bypassBytes, 13U * frame);
        EXPECT_EQ(p.frameAttempts, 4U);
        EXPECT_EQ(p.frameBytes, 13U * frame);
        EXPECT_EQ(p.aheadBatches, mode ? 2U : 0U);
        EXPECT_EQ(w.stats().unmapCalls, 2U);
    }
}

TEST(TmpfsPagePipeline, DelayedFolioRetiresBeforeUnmapAndNeverPreparesPartialTail) {
    using namespace cpnetflux::storage;
    constexpr auto frame = 256U << 10;
    constexpr auto edge = MappedFileWindow::kWindowBytes;
    constexpr auto start = edge - 2*kFolioBytes;
    constexpr auto end = edge + 2*kFolioBytes + 113152;
    for (unsigned frames : {5U, 7U, 33U}) {
        WindowFile tmp;
        ASSERT_TRUE(tmp.file.resize(end).isOk());
        static std::atomic<unsigned> seen;
        seen = 0;
        auto file = std::make_shared<PageFile>(6,false,false,+[](void*,std::size_t) {
            ++seen;
            return 0;
        });
        file->setPreparationGuard(true,false);
        MappedFileWindow w(tmp.file.fd(), end);
        w.prepareInline(file, end);
        w.enableFramePopulation();
        w.enableTransition(std::make_shared<PageWorkers>(), nullptr, true);
        for (unsigned n=0; n<frames; ++n) {
            const auto offset = start + n*frame;
            const auto len = std::min<std::uint64_t>(frame, end-offset);
            ASSERT_TRUE(w.writableSpan(offset, len).isOk());
            ASSERT_EQ(w.stats().directReceivedBytes, n*frame);
            w.recordDirectReceive(len);
        }
        ASSERT_TRUE(w.close().isOk());
        EXPECT_EQ(seen.load(), frames==5 ? 1U : frames==7 ? 2U : 4U);
        if (frames==33) {
            EXPECT_EQ(w.stats().pages.aheadBatches, 2U);
            EXPECT_EQ(w.stats().pages.collapsedBytes, 4*kFolioBytes);
            EXPECT_EQ(w.stats().directReceivedBytes, end-start);
            EXPECT_EQ(w.stats().unmapCalls, 2U);
        }
    }
}

TEST(TmpfsPagePipeline, OneFolioAheadDrainsBeforeCloseAndFallsBackOnLateRejection) {
    using namespace cpnetflux::storage;
    constexpr auto end = 4*kFolioBytes;
    constexpr auto frame = 256U << 10;
    for (bool stop : {false,true}) {
        WindowFile tmp;
        ASSERT_TRUE(tmp.file.resize(end).isOk());
        static std::atomic<int> seen;
        seen = 0;
        auto file = std::make_shared<PageFile>(8,false,false,+[](void*,std::size_t) {
            return ++seen == 2 ? EAGAIN : 0;
        });
        MappedFileWindow w(tmp.file.fd(),end);
        w.prepareInline(file,end);
        w.enableFramePopulation();
        w.enableTransition(std::make_shared<PageWorkers>(),nullptr,true);
        for (std::size_t i=0; i<end; i+=frame) {
            ASSERT_TRUE(w.writableSpan(i,frame).isOk());
            if (stop) break;
            w.recordDirectReceive(frame);
        }
        ASSERT_TRUE(w.close().isOk());
        EXPECT_EQ(seen.load(),2);
        EXPECT_TRUE(file->bypass());
        EXPECT_EQ(w.stats().directReceivedBytes,stop ? 0U : end);
        if (!stop) {
            EXPECT_EQ(w.stats().pages.collapsedBytes,kFolioBytes);
            EXPECT_EQ(w.stats().pages.bypassBytes,3*kFolioBytes);
            EXPECT_EQ(w.stats().pages.frameBytes,3*kFolioBytes);
            EXPECT_EQ(w.stats().pages.aheadBatches,1U);
        }
    }
}

TEST(TmpfsPagePipeline, PlacementCapsSkewPreservesReserveAndHandlesUnavailableSignals) {
    using cpnetflux::storage::PlacementBudget;
    PlacementBudget budget;
    EXPECT_FALSE(budget.initialize(1,500,500));
    EXPECT_EQ(budget.next(0,3),3);
    ASSERT_TRUE(budget.initialize(10,1200,700));
    unsigned first=0,second=0;
    for (int i=0;i<1644;++i) {
        const int node=budget.next(3,-1);
        ASSERT_TRUE(node==1 || node==3);
        if (node==1) ++first; else ++second;
        EXPECT_LE(second,first+256);
        EXPECT_LE(second,572U);
    }
    EXPECT_EQ(first,1072U);
    EXPECT_EQ(second,572U);
    EXPECT_EQ(budget.next(3,1),1);
    PlacementBudget asymmetric;
    ASSERT_TRUE(asymmetric.initialize(3,120,800));
    EXPECT_EQ(asymmetric.next(0,0),1);
    EXPECT_EQ(asymmetric.next(-1,0),0);
}

TEST(TmpfsPagePipeline, BoundedDrainRestoresReadvOnBacklogAndAfterOneBurst) {
    cpnetflux::storage::FrameDrain drain;
    for (int i=0;i<32;++i) drain.observe(true,false);
    EXPECT_FALSE(drain.wait());
    for (int i=0;i<32;++i) drain.observe(i<8,true);
    EXPECT_TRUE(drain.wait());
    for (int i=0;i<32;++i) drain.observe(true,true);
    EXPECT_FALSE(drain.wait());
    for (int i=0;i<32;++i) drain.observe(i<7,true);
    EXPECT_FALSE(drain.wait());
}

TEST(TmpfsPagePipeline, BlendRequiresTwoWindowsAndBoundsPressureAndRecovery) {
    cpnetflux::storage::ExtentControl control;
    control.start(false);
    control.observe(.001,0,false,true,false,0);
    EXPECT_FALSE(control.overlap());
    control.observe(.001,0,false,true,false,0);
    EXPECT_TRUE(control.overlap());
    control.observe(.001,0,true,false,false,0);
    EXPECT_FALSE(control.overlap());
    for (unsigned i=0;i<2;++i) {
        control.observe(.002,0,false,true,true,0);
        EXPECT_FALSE(control.paused());
        control.observe(.002,0,false,true,true,0);
        EXPECT_TRUE(control.paused());
        EXPECT_FALSE(control.ready((32ULL<<20<<i)-1));
        EXPECT_TRUE(control.ready(32ULL<<20<<i));
        control.resume();
    }
    EXPECT_FALSE(control.retry());
    control.pause(0);
    EXPECT_FALSE(control.ready(1ULL<<40));
}

TEST(TmpfsPagePipeline, BlendChargesEveryByteOnceAcrossAsyncRetryAndShortTail) {
    using namespace cpnetflux::storage;
    constexpr std::size_t end=40*kFolioBytes+129;
    constexpr std::size_t frame=256U<<10;
    for (int error : {EAGAIN, EINVAL}) {
        WindowFile tmp;
        ASSERT_TRUE(tmp.file.resize(end).isOk());
        static std::atomic<int> seen;
        static int fail;
        seen=0;
        fail=error;
        auto file=std::make_shared<PageFile>(6,false,false,+[](void*,std::size_t) {
            return ++seen==2 ? fail : 0;
        });
        MappedFileWindow w(tmp.file.fd(),end);
        w.prepareInline(file,end);
        w.enableFramePopulation();
        w.enableTransition(std::make_shared<PageWorkers>(),nullptr,true);
        w.enableBlend(-1,true);
        w.preferConsumer();
        for (std::size_t i=0;i<end;i+=frame) {
            const auto length=std::min(frame,end-i);
            ASSERT_TRUE(w.writableSpan(i,length).isOk());
            w.recordDirectReceive(length);
        }
        ASSERT_TRUE(w.close().isOk());
        const auto& pages=w.stats().pages;
        EXPECT_EQ(pages.failures,1U);
        EXPECT_EQ(pages.probeStarts,error==EAGAIN ? 1U : 0U);
        EXPECT_EQ(file->bypass(),error!=EAGAIN);
        EXPECT_EQ(pages.collapsedBytes,(error==EAGAIN ? 23U : 1U)*kFolioBytes);
        EXPECT_EQ(pages.bypassBytes+pages.collapsedBytes,end);
        EXPECT_EQ(pages.frameBytes,pages.bypassBytes);
        EXPECT_EQ(w.stats().directReceivedBytes,end);
    }
}

TEST(TmpfsPagePipeline, ReadFeedbackImmediatelyReleasesBackloggedStreams) {
    using namespace cpnetflux::storage;
    ReadFeedback feedback;
    EXPECT_FALSE(feedback.update(false,false));
    EXPECT_TRUE(feedback.update(true,false));
    EXPECT_TRUE(feedback.update(false,false));
    EXPECT_FALSE(feedback.update(false,false));
    EXPECT_TRUE(feedback.update(true,false));
    EXPECT_FALSE(feedback.update(false,true));
    EXPECT_FALSE(feedback.update(true,true));
}
