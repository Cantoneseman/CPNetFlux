#include "cpnetflux/core/io/dynamic_file_queue.h"
#include "cpnetflux/core/io/persistent_tree_transfer.h"
#include "cpnetflux/core/io/work_executor.h"
#include "cpnetflux/core/io/persistent_directory_batch.h"
#include <gtest/gtest.h>
#include <atomic>
#include <thread>
#include <future>
#include <sys/socket.h>
#include <unistd.h>
#include <poll.h>
#include <netinet/in.h>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include "cpnetflux/core/scheduler/work_item.h"
#include "cpnetflux/core/scheduler/work_item_planner.h"
#include "cpnetflux/core/scheduler/scheduler.h"
using namespace cpnetflux::core::io;
using cpnetflux::common::Status;
namespace {
std::vector<PersistentFileIdentity> tasks(std::uint32_t n) {
    std::vector<PersistentFileIdentity> out;
    for (std::uint32_t i=1; i<=n; ++i) out.push_back({i,i,i,"f"+std::to_string(i),"t"+std::to_string(i),64,12});
    return out;
}
}
TEST(DynamicFileQueueTest, RingWrapsAndIdleChannelClaimsBeyondOldShard) {
    DynamicFileQueue q(tasks(20),2,1,3);
    for (std::uint32_t i=20; i>0; --i) {
        auto next=q.claim(0); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
        EXPECT_EQ(next.value()->file.fileId,i);
        EXPECT_GE(next.value()->queueWaitSeconds,0);
        ASSERT_TRUE(q.markInFlight(0,next.value()->file).isOk());
        ASSERT_TRUE(q.markCommitPending(0,next.value()->file).isOk());
        EXPECT_TRUE(q.complete(0,next.value()->file).isOk());
    }
    EXPECT_FALSE(q.claim(1).value());
    EXPECT_EQ(q.highWatermark(),3U);
    EXPECT_EQ(q.outstanding(),0U);
}
TEST(DynamicFileQueueTest, ReadyObservationIgnoresCreditAndCountsUnadmittedMetadata) {
    DynamicFileQueue q(tasks(4),1,1,1);
    auto owner=q.worker(0); ASSERT_TRUE(owner.isOk());
    EXPECT_EQ(q.observeReadyIgnoringCredit(owner.value()).remaining,4U);
    auto first=q.claim(owner.value()); ASSERT_TRUE(first.isOk()); ASSERT_TRUE(first.value());
    EXPECT_FALSE(q.claim(owner.value()).isOk());
    const auto observed=q.observeReadyIgnoringCredit(owner.value());
    EXPECT_TRUE(observed.monotone); EXPECT_EQ(observed.remaining,3U);
    ASSERT_TRUE(q.stopClaims().isOk()); EXPECT_FALSE(q.observeReadyIgnoringCredit(owner.value()).monotone);
}
TEST(DynamicFileQueueTest, ReadyObservationRejectsAffinityCancelAndStaleOrDrainingOwner) {
    DynamicFileQueue affinity(tasks(4),2,1,2,false,true);
    EXPECT_FALSE(affinity.observeReadyIgnoringCredit(affinity.worker(0).value()).monotone);
    DynamicFileQueue q(tasks(4),2,1,2);
    auto owner=q.worker(0).value(); auto stale=owner; ++stale.epoch.value;
    EXPECT_FALSE(q.observeReadyIgnoringCredit(stale).monotone);
    ASSERT_TRUE(q.requestDrain(owner).isOk()); EXPECT_FALSE(q.observeReadyIgnoringCredit(owner).monotone);
    auto other=q.worker(1).value(); q.cancel(Status::runtimeError("cancel"));
    EXPECT_FALSE(q.observeReadyIgnoringCredit(other).monotone);
}
TEST(DynamicFileQueueTest, ReadyObservationCannotProveMonotonicityAfterRequeue) {
    DynamicFileQueue q(tasks(3),2,1,2);
    auto owner=q.worker(0).value(); auto claimed=q.claim(owner);
    ASSERT_TRUE(claimed.isOk()); ASSERT_TRUE(claimed.value());
    ASSERT_TRUE(q.disconnect(owner).isOk());
    ASSERT_TRUE(q.requeue(*claimed.value()).isOk());
    EXPECT_FALSE(q.observeReadyIgnoringCredit(q.worker(1).value()).monotone);
}
TEST(DynamicFileQueueTest, ReadyObservationCannotProveMonotonicityAfterMissingRecovery) {
    DynamicFileQueue q(tasks(3),2,1,2);
    auto owner=q.worker(0).value(); auto claimed=q.claim(owner);
    ASSERT_TRUE(claimed.isOk()); ASSERT_TRUE(claimed.value());
    ASSERT_TRUE(q.disconnect(owner).isOk());
    ASSERT_TRUE(q.recover(owner,{{*claimed.value(),WorkRecoveryDisposition::Missing}},3).isOk());
    EXPECT_FALSE(q.observeReadyIgnoringCredit(q.worker(1).value()).monotone);
}
TEST(DynamicFileQueueTest, CompletionChecksAllIdentityFieldsAndChannelCredit) {
    DynamicFileQueue q(tasks(3),2,1,1);
    auto next=q.claim(0); ASSERT_TRUE(next.isOk()); auto id=next.value()->file;
    EXPECT_FALSE(q.claim(0).isOk());
    EXPECT_FALSE(q.complete(0,id).isOk());
    EXPECT_FALSE(q.markInFlight(1,id).isOk());
    for (int field=0;field<15;++field) {
        auto stale=id;
        if(field==0)++stale.generation;
        if(field==1)++stale.totalSize;
        if(field==2)stale.relativePath="other";
        if(field==3)stale.transferId="other";
        if(field==4)++stale.chunkSize;
        if(field==5)++stale.mtimeUnixSeconds;
        if(field==6)++stale.fileId;
        if(field==7)stale.checksumAlgorithm=cpnetflux::checksum::ChecksumAlgorithm::Crc32c;
        if(field==8)stale.checksum.algorithm=cpnetflux::checksum::ChecksumAlgorithm::Crc32c;
        if(field==9)++stale.checksum.value;
        if(field==10)++stale.rangeId;
        if(field==11)++stale.rangeOffset;
        if(field==12)++stale.rangeLength;
        if(field==13)++stale.rangeCount;
        if(field==14)++stale.attempt;
        EXPECT_FALSE(q.markInFlight(0,stale).isOk()) << field;
    }
    ASSERT_TRUE(q.markInFlight(0,id).isOk());
    EXPECT_FALSE(q.markInFlight(0,id).isOk());
    EXPECT_FALSE(q.complete(0,id).isOk());
    EXPECT_FALSE(q.markCommitPending(1,id).isOk());
    auto stale=id; ++stale.attempt;
    EXPECT_FALSE(q.markCommitPending(0,stale).isOk());
    ASSERT_TRUE(q.markCommitPending(0,id).isOk());
    EXPECT_FALSE(q.markCommitPending(0,id).isOk());
    EXPECT_TRUE(q.complete(0,id).isOk());
    EXPECT_FALSE(q.complete(0,id).isOk());
    EXPECT_TRUE(q.claim(0).isOk());
}
TEST(DynamicFileQueueTest, SharedDispatchWindowBoundsOutstandingLeasesAndReleasesOnResult) {
    DynamicFileQueue q(tasks(4),1,2,4);
    auto first=q.claim(0); ASSERT_TRUE(first.isOk()); ASSERT_TRUE(first.value());
    auto second=q.claim(0); ASSERT_TRUE(second.isOk()); ASSERT_TRUE(second.value());
    EXPECT_FALSE(q.claim(0).isOk());
    ASSERT_TRUE(q.markInFlight(0,first.value()->file).isOk());
    ASSERT_TRUE(q.markCommitPending(0,first.value()->file).isOk());
    EXPECT_TRUE(q.complete(0,first.value()->file).isOk());
    auto third=q.claim(0); ASSERT_TRUE(third.isOk()); ASSERT_TRUE(third.value());
    EXPECT_TRUE(q.markInFlight(0,second.value()->file).isOk());
    EXPECT_TRUE(q.markCommitPending(0,second.value()->file).isOk());
    EXPECT_TRUE(q.complete(0,second.value()->file).isOk());
    EXPECT_TRUE(q.markInFlight(0,third.value()->file).isOk());
    EXPECT_TRUE(q.markCommitPending(0,third.value()->file).isOk());
    EXPECT_TRUE(q.complete(0,third.value()->file).isOk());
    EXPECT_EQ(q.outstanding(),0U);
}

TEST(DynamicFileQueueTest, CancellationInvalidatesOutstandingLease) {
    DynamicFileQueue q(tasks(1),1,1,1);
    auto next=q.claim(0); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    const auto id=next.value()->file;
    ASSERT_TRUE(q.markInFlight(0,id).isOk());
    q.cancel(Status::runtimeError("cancel"));
    EXPECT_FALSE(q.markCommitPending(0,id).isOk());
    EXPECT_FALSE(q.complete(0,id).isOk());
    EXPECT_EQ(q.outstanding(),0U);
}
TEST(DynamicFileQueueTest, ConcurrentClaimsAreUniqueAndCancellationStopsAllClaims) {
    DynamicFileQueue q(tasks(1000),8,2,16);
    std::atomic<unsigned> count{0};std::atomic<unsigned> failures{0};std::vector<std::thread> workers;
    for(unsigned c=0;c<8;++c)workers.emplace_back([&,c] {
        for(;;) {
            auto next=q.claim(c);
            if(!next.isOk() || !next.value())break;
            if(!q.markInFlight(c,next.value()->file).isOk() ||
                !q.markCommitPending(c,next.value()->file).isOk() ||
                !q.complete(c,next.value()->file).isOk()) ++failures;
            ++count;
        }
    });
    for(auto& t:workers)t.join();
    EXPECT_EQ(count,1000U); EXPECT_EQ(failures,0U); EXPECT_LE(q.highWatermark(),16U);
    q.cancel(Status::runtimeError("cancel"));
    EXPECT_FALSE(q.claim(0).isOk());EXPECT_EQ(q.outstanding(),0U);
}
TEST(DynamicFileQueueTest, RejectsInvalidBoundsAndDuplicateSourceMetadata) {
    auto duplicate=tasks(2);duplicate[1]=duplicate[0];
    DynamicFileQueue q(duplicate,2,2,2); EXPECT_FALSE(q.claim(0).isOk());
    DynamicFileQueue zero(tasks(1),1,1,0); EXPECT_FALSE(zero.claim(0).isOk());
    DynamicFileQueue large(tasks(1),1,1,257); EXPECT_FALSE(large.claim(0).isOk());
}
TEST(PersistentDirectoryBatchTest, RejectsDuplicatePathsForeignAndStaleCompletions) {
    PersistentDirectoryBatch batch(2,2);
    ASSERT_TRUE(batch.attach(0).isOk());ASSERT_TRUE(batch.attach(1).isOk());
    batch.bind(0,-1,-1);batch.bind(1,-1,-1);
    auto files=tasks(2);
    ASSERT_TRUE(batch.fileEvent(0,files[0],Status::ok(),false).isOk());
    auto samePath=files[1];samePath.relativePath=files[0].relativePath;
    EXPECT_FALSE(batch.fileEvent(1,samePath,Status::ok(),false).isOk());
    EXPECT_FALSE(batch.fileEvent(1,files[0],Status::ok(),true).isOk());
    auto stale=files[0];++stale.generation;
    EXPECT_FALSE(batch.fileEvent(0,stale,Status::ok(),true).isOk());
    ASSERT_TRUE(batch.fileEvent(0,files[0],Status::ok(),true).isOk());
    EXPECT_FALSE(batch.fileEvent(0,files[0],Status::ok(),true).isOk());
}
TEST(PersistentDirectoryBatchTest, ManagedLaneRetainsOwnershipUntilItsWorkerDetaches) {
    PersistentDirectoryBatch batch(0, 1, true);
    ASSERT_TRUE(batch.attach(0).isOk());
    batch.bind(0, -1, -1);
    ASSERT_TRUE(batch.failChannel(0, Status::transportError("data disconnected")).isOk());
    EXPECT_FALSE(batch.allChannelsDetached());
    EXPECT_FALSE(batch.attach(0).isOk());
    EXPECT_TRUE(batch.status().isOk());
    batch.unbind(0);
    EXPECT_TRUE(batch.allChannelsDetached());
    ASSERT_TRUE(batch.attach(0).isOk());
    batch.bind(0, -1, -1);
    EXPECT_TRUE(batch.waitReady(0, std::chrono::milliseconds(10)).isOk());
    EXPECT_TRUE(batch.finish(0, std::chrono::milliseconds(10)).isOk());
    batch.unbind(0);
    EXPECT_TRUE(batch.completeAndDetached());
}
TEST(PersistentDirectoryBatchTest, MissingParticipantTimesOutAndReleasesSockets) {
    int fds[2]; ASSERT_EQ(::socketpair(AF_UNIX,SOCK_STREAM,0,fds),0);
    PersistentDirectoryBatch batch(0,2);ASSERT_TRUE(batch.attach(0).isOk());batch.bind(0,fds[0],-1);
    EXPECT_FALSE(batch.waitReady(0,std::chrono::milliseconds(10)).isOk());
    char byte; EXPECT_EQ(::recv(fds[1],&byte,1,0),0);
    batch.unbind(0);::close(fds[0]);::close(fds[1]);
}
TEST(PersistentDirectoryBatchTest, TargetConflictStopsDataButAllowsTerminalControlReply) {
    int control[2], data[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, control), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, data), 0);
    PersistentDirectoryBatch batch(1, 1);
    ASSERT_TRUE(batch.attach(0).isOk());
    batch.bind(0, control[0], data[0]);
    batch.markDataActive(0);
    batch.cancel(Status::invalidArgument("persistent output already exists: existing.bin"));

    char byte;
    EXPECT_EQ(::recv(data[1], &byte, 1, MSG_DONTWAIT), 0);
    const std::string reply = "550 persistent output already exists\r\n";
    EXPECT_EQ(::send(control[0], reply.data(), reply.size(), MSG_NOSIGNAL),
              static_cast<ssize_t>(reply.size()));
    char received[128]{};
    const auto count = ::recv(control[1], received, sizeof(received), MSG_DONTWAIT);
    EXPECT_EQ(count, static_cast<ssize_t>(reply.size()));
    if (count > 0) EXPECT_EQ(std::string(received, static_cast<std::size_t>(count)), reply);
    EXPECT_FALSE(batch.status().isOk());
    batch.unbind(0);
    ::close(control[0]); ::close(control[1]); ::close(data[0]); ::close(data[1]);
}
TEST(PersistentDirectoryBatchTest, WholeBatchCompletionRequiresEveryFileAndChannel) {
    PersistentDirectoryBatch batch(1,2);
    for(unsigned c=0;c<2;++c){ASSERT_TRUE(batch.attach(c).isOk());batch.bind(c,-1,-1);}
    auto file=tasks(1)[0];
    ASSERT_TRUE(batch.fileEvent(1,file,Status::ok(),false).isOk());
    ASSERT_TRUE(batch.fileEvent(1,file,Status::ok(),true).isOk());
    Status left;
    std::thread t([&]{left=batch.finish(0,std::chrono::seconds(1));});
    EXPECT_TRUE(batch.finish(1,std::chrono::seconds(1)).isOk());t.join();EXPECT_TRUE(left.isOk());
    EXPECT_TRUE(batch.finish(1,std::chrono::seconds(1)).isOk());
    PersistentDirectoryBatch missing(1,1);ASSERT_TRUE(missing.attach(0).isOk());missing.bind(0,-1,-1);
    EXPECT_FALSE(missing.finish(0,std::chrono::milliseconds(1)).isOk());
}

TEST(PersistentDirectoryBatchTest, CompletedLaneMayDisconnectBeforeSiblingFinishes) {
    int control[2], data[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, control), 0);
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, data), 0);
    PersistentDirectoryBatch batch(1, 2);
    ASSERT_TRUE(batch.attach(0).isOk());
    ASSERT_TRUE(batch.attach(1).isOk());
    batch.bind(0, control[0], data[0]);
    batch.bind(1, -1, -1);
    batch.markDataActive(0);
    auto file = tasks(1)[0];
    ASSERT_TRUE(batch.fileEvent(0, file, Status::ok(), false).isOk());
    ASSERT_TRUE(batch.fileEvent(0, file, Status::ok(), true).isOk());
    ::close(data[1]);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    ASSERT_TRUE(batch.status().isOk());
    ASSERT_TRUE(batch.finish(0, std::chrono::seconds(1)).isOk());
    ::close(control[1]);
    ASSERT_TRUE(batch.status().isOk());
    EXPECT_TRUE(batch.finish(1, std::chrono::seconds(1)).isOk());
    EXPECT_TRUE(batch.status().isOk());
    batch.unbind(0);
    ::close(control[0]);::close(data[0]);
}

TEST(PersistentDirectoryBatchTest, ActiveControlDisconnectReclaimsIdleDataSocket) {
    int control[2], data[2];
    ASSERT_EQ(::socketpair(AF_UNIX,SOCK_STREAM,0,control),0);
    ASSERT_EQ(::socketpair(AF_UNIX,SOCK_STREAM,0,data),0);
    PersistentDirectoryBatch batch(1,1);
    ASSERT_TRUE(batch.attach(0).isOk());
    batch.bind(0,control[0],data[0]);
    ASSERT_TRUE(batch.waitReady(0,std::chrono::seconds(1)).isOk());
    ::close(control[1]);
    pollfd descriptor{data[1],POLLIN,0};
    EXPECT_GT(::poll(&descriptor,1,1000),0) << "control disconnect must interrupt data without waiting for payload timeout";
    batch.unbind(0);
    ::close(control[0]);::close(data[0]);::close(data[1]);
}

TEST(DynamicFileQueueTest, InterleaveIsBoundedAndKeepsCompletePartitions) {
    auto files = tasks(4);
    files[0].totalSize = 256ULL << 20;
    files[1].totalSize = 320ULL << 20;
    files[2].totalSize = 192ULL << 20;
    auto expanded = expandPersistentFileRanges(files, 2);
    ASSERT_TRUE(expanded.isOk());
    auto& work = expanded.value();
    interleaveDownloadRanges(work, 2);
    ASSERT_EQ(work.size(), 13u);
    DynamicFileQueue queue(std::move(work), 2, 1, 4, true);
    for (unsigned i = 0; i < 13; ++i) {
        auto lease = queue.claim(i % 2);
        ASSERT_TRUE(lease.isOk()) << lease.status().message();
        ASSERT_TRUE(lease.value());
        const auto& id = lease.value()->file;
        EXPECT_EQ(id.fileId, i < 8 ? 2 - i % 2 : i < 12 ? 3 : 4);
        EXPECT_EQ(id.rangeId, i < 8 ? i / 2 + 1 : i < 12 ? i - 7 : 0);
        ASSERT_TRUE(queue.markInFlight(i % 2, id).isOk());
        ASSERT_TRUE(queue.markCommitPending(i % 2, id).isOk());
        ASSERT_TRUE(queue.complete(i % 2, id).isOk());
    }
    EXPECT_EQ(queue.outstanding(), 0u);
}

TEST(DynamicFileQueueTest, RangesMustShareBaseIdentityAndPartitionOneFile) {
    auto first = tasks(1)[0];
    first.totalSize = 8; first.rangeId = 1; first.rangeLength = 4; first.rangeCount = 2;
    auto second = first; second.rangeId = 2; second.rangeOffset = 4;
    for (int mismatch = 0; mismatch < 6; ++mismatch) {
        auto wrong = second;
        if (mismatch == 0) wrong.relativePath = "other";
        if (mismatch == 1) ++wrong.generation;
        if (mismatch == 2) ++wrong.chunkSize;
        if (mismatch == 3) ++wrong.mtimeUnixSeconds;
        if (mismatch == 4) wrong.rangeOffset = 2;
        if (mismatch == 5) wrong.fileId = 2;
        DynamicFileQueue q({first,wrong},2,1,2);
        EXPECT_FALSE(q.claim(0).isOk()) << mismatch;
    }
    DynamicFileQueue valid({first,second},2,1,2);
    EXPECT_TRUE(valid.claim(0).isOk());
    DynamicFileQueue gap({first},2,1,2);
    EXPECT_FALSE(gap.claim(0).isOk());
}

TEST(PersistentDirectoryBatchTest, OneFileRangesHaveIndependentChannelLeases) {
    PersistentDirectoryBatch batch(1,2);
    for (unsigned c=0;c<2;++c) { ASSERT_TRUE(batch.attach(c).isOk()); batch.bind(c,-1,-1); }
    auto a=tasks(1)[0]; a.totalSize=8; a.rangeId=1; a.rangeLength=4; a.rangeCount=2;
    auto b=a; b.rangeId=2; b.rangeOffset=4;
    ASSERT_TRUE(batch.fileEvent(0,a,Status::ok(),false).isOk());
    ASSERT_TRUE(batch.fileEvent(1,b,Status::ok(),false).isOk());
    EXPECT_FALSE(batch.fileEvent(0,b,Status::ok(),true).isOk());
    ASSERT_TRUE(batch.fileEvent(1,b,Status::ok(),true).isOk());
    ASSERT_TRUE(batch.fileEvent(0,a,Status::ok(),true).isOk());
    Status left;
    std::jthread worker([&] {left=batch.finish(0,std::chrono::seconds(1));});
    EXPECT_TRUE(batch.finish(1,std::chrono::seconds(1)).isOk()); worker.join();
    EXPECT_TRUE(left.isOk());
}


// The same executor contract applies to all three input shapes.
namespace {
enum class WorkShape { SingleFile, DirectoryFile, DirectoryRange };
class WorkLeaseContractTest : public ::testing::TestWithParam<WorkShape> {
 protected:
    std::vector<PersistentFileIdentity> input() const {
        auto file = tasks(1).front();
        file.totalSize = 8;
        if (GetParam() != WorkShape::SingleFile) file.relativePath = "nested/file.bin";
        if (GetParam() != WorkShape::DirectoryRange) return {file};
        file.rangeId = 1; file.rangeLength = 4; file.rangeCount = 2;
        auto second = file; second.rangeId = 2; second.rangeOffset = 4;
        return {file, second};
    }
    const WorkClock::time_point now = WorkClock::time_point(std::chrono::seconds(100));
    const std::chrono::milliseconds ttl{100};
};
}
TEST_P(WorkLeaseContractTest, LeaseBindsWorkOwnerEpochAndDeadline) {
    DynamicFileQueue queue(input(), 2, 1, 2);
    auto owner = queue.worker(0); ASSERT_TRUE(owner.isOk());
    auto next = queue.claim(owner.value(), now, ttl);
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    const auto& lease = *next.value();
    EXPECT_GT(lease.leaseId, 0U);
    EXPECT_EQ(lease.taskId, lease.file.transferId);
    EXPECT_EQ(lease.owner.workerId, 0U);
    EXPECT_EQ(lease.owner.linkId, "link0");
    EXPECT_EQ(lease.owner.epoch.value, 1U);
    EXPECT_EQ(lease.deadline, now + ttl);
    EXPECT_EQ(lease.state, WorkLeaseState::Claimed);
}
TEST_P(WorkLeaseContractTest, PayloadAndResultMustDrainBeforeCreditOrConnectionCut) {
    DynamicFileQueue queue(input(), 1, 1, 2);
    auto owner = queue.worker(0); ASSERT_TRUE(owner.isOk());
    auto next = queue.claim(owner.value(), now, ttl);
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); auto lease = *next.value();
    EXPECT_FALSE(queue.commit(lease, now).isOk());
    ASSERT_TRUE(queue.begin(lease, now).isOk());
    ASSERT_TRUE(queue.startIo(lease, 8, now).isOk());
    ASSERT_TRUE(queue.requestDrain(owner.value()).isOk());
    EXPECT_FALSE(queue.claim(owner.value(), now, ttl).isOk());
    EXPECT_FALSE(queue.awaitResult(lease, now).isOk());
    EXPECT_FALSE(queue.cutReady(owner.value()).value());
    EXPECT_FALSE(queue.reopen(owner.value()).isOk());
    ASSERT_TRUE(queue.finishIo(lease, 8, now).isOk());
    ASSERT_TRUE(queue.awaitResult(lease, now).isOk());
    EXPECT_EQ(queue.outstanding(), 1U);
    EXPECT_FALSE(queue.cutReady(owner.value()).value());
    ASSERT_TRUE(queue.commit(lease, now).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
    EXPECT_FALSE(queue.commit(lease, now).isOk());
    ASSERT_TRUE(queue.cutReady(owner.value()).value());
    auto reopened = queue.reopen(owner.value()); ASSERT_TRUE(reopened.isOk());
    EXPECT_EQ(reopened.value().epoch.value, 2U);
    EXPECT_FALSE(queue.claim(owner.value(), now, ttl).isOk());
}
TEST_P(WorkLeaseContractTest, RejectsForgedIdentityLeaseWorkerLinkAndEpochAtEveryBoundary) {
    DynamicFileQueue queue(input(), 2, 1, 2);
    auto next = queue.claim(queue.worker(0).value(), now, ttl);
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); const auto lease = *next.value();
    for (int field = 0; field < 10; ++field) {
        auto wrong = lease;
        if (field == 0) ++wrong.leaseId;
        if (field == 1) ++wrong.owner.workerId;
        if (field == 2) wrong.owner.linkId = "foreign";
        if (field == 3) ++wrong.owner.epoch.value;
        if (field == 4) ++wrong.file.generation;
        if (field == 5) ++wrong.file.attempt;
        if (field == 6) ++wrong.file.rangeOffset;
        if (field == 7) ++wrong.file.checksum.value;
        if (field == 8) wrong.taskId = "foreign";
        if (field == 9) ++wrong.file.rangeId;
        EXPECT_FALSE(queue.begin(wrong, now).isOk()) << field;
        EXPECT_FALSE(queue.startIo(wrong, 8, now).isOk()) << field;
        EXPECT_FALSE(queue.finishIo(wrong, 8, now).isOk()) << field;
        EXPECT_FALSE(queue.awaitResult(wrong, now).isOk()) << field;
        EXPECT_FALSE(queue.commit(wrong, now).isOk()) << field;
        EXPECT_FALSE(queue.reject(wrong).isOk()) << field;
        EXPECT_FALSE(queue.requeue(wrong, now).isOk()) << field;
    }
    ASSERT_TRUE(queue.begin(lease, now).isOk());
    EXPECT_FALSE(queue.begin(lease, now).isOk());
    ASSERT_TRUE(queue.awaitResult(lease, now).isOk());
    ASSERT_TRUE(queue.commit(lease, now).isOk());
}
TEST_P(WorkLeaseContractTest, ExpiryStopsClaimsAndRetainsIoUntilExplicitDrain) {
    DynamicFileQueue queue(input(), 2, 1, 2);
    auto owner = queue.worker(0).value();
    auto next = queue.claim(owner, now, ttl);
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); auto lease = *next.value();
    ASSERT_TRUE(queue.begin(lease, now).isOk());
    ASSERT_TRUE(queue.startIo(lease, 8, now).isOk());
    EXPECT_EQ(queue.expire(now + ttl - std::chrono::milliseconds(1)), 0U);
    EXPECT_EQ(queue.expire(now + ttl), 1U);
    EXPECT_EQ(queue.expire(now + ttl), 0U);
    auto state = queue.snapshot(lease); ASSERT_TRUE(state.isOk());
    EXPECT_EQ(state.value().state, WorkLeaseState::Reclaimable);
    EXPECT_EQ(state.value().inflightFrames, 1U);
    EXPECT_EQ(state.value().inflightBytes, 8U);
    EXPECT_FALSE(queue.commit(lease, now + ttl).isOk());
    EXPECT_FALSE(queue.claim(owner, now + ttl, ttl).isOk());
    EXPECT_FALSE(queue.requeue(lease, now + ttl).isOk());
    ASSERT_TRUE(queue.finishIo(lease, 8, now + ttl).isOk());
    EXPECT_FALSE(queue.requeue(lease, now + ttl).isOk()) << "old transport must be closed before retry";
    ASSERT_TRUE(queue.disconnect(owner).isOk());
    ASSERT_TRUE(queue.requeue(lease, now + ttl).isOk());
    EXPECT_FALSE(queue.snapshot(lease).isOk());
    auto retry = queue.claim(queue.worker(1).value(), now + ttl, ttl);
    ASSERT_TRUE(retry.isOk()); ASSERT_TRUE(retry.value());
    EXPECT_NE(retry.value()->leaseId, lease.leaseId);
    EXPECT_EQ(retry.value()->file.attempt, lease.file.attempt + 1);
    EXPECT_EQ(retry.value()->file.rangeId, lease.file.rangeId);
    EXPECT_FALSE(queue.commit(lease, now).isOk());
}
TEST_P(WorkLeaseContractTest, DeadlineRejectsLateResultEvenWithoutWatchdogTick) {
    DynamicFileQueue queue(input(), 1, 1, 2);
    auto next = queue.claim(queue.worker(0).value(), now, ttl);
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); auto lease = *next.value();
    ASSERT_TRUE(queue.begin(lease, now).isOk());
    ASSERT_TRUE(queue.awaitResult(lease, now).isOk());
    EXPECT_FALSE(queue.commit(lease, now + ttl).isOk());
    EXPECT_EQ(queue.outstanding(), 1U);
    EXPECT_EQ(queue.expire(now + ttl), 1U);
    EXPECT_EQ(queue.snapshot(lease).value().state, WorkLeaseState::Reclaimable);
}
TEST_P(WorkLeaseContractTest, DisconnectInvalidatesOldEpochAndRequeuesOnlyUncommittedWork) {
    DynamicFileQueue queue(input(), 1, 1, 2);
    auto owner = queue.worker(0).value();
    auto next = queue.claim(owner, now, ttl);
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); auto lease = *next.value();
    ASSERT_TRUE(queue.begin(lease, now).isOk());
    ASSERT_TRUE(queue.startIo(lease, 8, now).isOk());
    ASSERT_TRUE(queue.disconnect(owner).isOk());
    EXPECT_FALSE(queue.commit(lease, now).isOk());
    EXPECT_FALSE(queue.reopen(owner).isOk());
    ASSERT_TRUE(queue.requeue(lease, now).isOk());
    auto reopened = queue.reopen(owner); ASSERT_TRUE(reopened.isOk());
    auto retry = queue.claim(reopened.value(), now, ttl);
    ASSERT_TRUE(retry.isOk()); ASSERT_TRUE(retry.value());
    EXPECT_EQ(retry.value()->owner.epoch.value, 2U);
    EXPECT_FALSE(queue.begin(lease, now).isOk());
    ASSERT_TRUE(queue.begin(*retry.value(), now).isOk());
    ASSERT_TRUE(queue.awaitResult(*retry.value(), now).isOk());
    ASSERT_TRUE(queue.commit(*retry.value(), now).isOk());
    EXPECT_FALSE(queue.requeue(*retry.value(), now).isOk());
}
TEST_P(WorkLeaseContractTest, CancellationInvalidatesAllHandlesAndStopsRequeue) {
    DynamicFileQueue queue(input(), 1, 1, 2);
    auto owner = queue.worker(0).value();
    auto next = queue.claim(owner, now, ttl);
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); auto lease = *next.value();
    ASSERT_TRUE(queue.begin(lease, now).isOk());
    queue.cancel(Status::runtimeError("cancel"));
    EXPECT_FALSE(queue.commit(lease, now).isOk());
    EXPECT_FALSE(queue.requeue(lease, now).isOk());
    EXPECT_FALSE(queue.reopen(owner).isOk());
    EXPECT_FALSE(queue.claim(owner, now, ttl).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
}
INSTANTIATE_TEST_SUITE_P(AllInputShapes, WorkLeaseContractTest,
    ::testing::Values(WorkShape::SingleFile, WorkShape::DirectoryFile, WorkShape::DirectoryRange));


TEST(WorkExecutionAdapterTest, BindsPlannerProjectionToFullV3Identity) {
    auto file = tasks(1).front(); file.totalSize = 8;
    cpnetflux::core::scheduler::WorkItem plan;
    plan.taskId = "batch"; plan.fileId = file.transferId; plan.relativePath = file.relativePath;
    plan.length = 8; plan.checksumAlgorithm = file.checksumAlgorithm;
    auto bound = bindScheduledWork(plan, file); ASSERT_TRUE(bound.isOk());
    EXPECT_EQ(bound.value().taskId, "batch");
    DynamicFileQueue boundQueue(std::vector<cpnetflux::core::io::WorkItem>{bound.value()}, 1, 1, 1);
    auto boundLease = boundQueue.claim(boundQueue.worker(0).value());
    ASSERT_TRUE(boundLease.isOk()); ASSERT_TRUE(boundLease.value());
    EXPECT_EQ(boundLease.value()->taskId, "batch");
    EXPECT_TRUE(samePersistentIdentity(bound.value().file, file));
    for (int field = 0; field < 9; ++field) {
        auto wrong = plan;
        if (field == 0) wrong.taskId.clear();
        if (field == 1) wrong.fileId = "foreign";
        if (field == 2) wrong.relativePath = "foreign";
        if (field == 3) wrong.offset = 1;
        if (field == 4) wrong.length = 7;
        if (field == 5) wrong.resumeGeneration = 9;
        if (field == 6) wrong.retryCount = 1;
        if (field == 7) wrong.checksumAlgorithm = cpnetflux::checksum::ChecksumAlgorithm::Crc32c;
        if (field == 8) wrong.dispatchable = false;
        EXPECT_FALSE(bindScheduledWork(wrong, file).isOk()) << field;
    }
}
TEST(WorkLeaseEdgeTest, RejectsInvalidWorkerTimeoutAndDeadlineOverflow) {
    DynamicFileQueue queue(tasks(2), 1, 1, 2);
    auto owner = queue.worker(0).value();
    EXPECT_FALSE(queue.worker(1).isOk());
    auto wrong = owner; wrong.linkId = "foreign";
    EXPECT_FALSE(queue.claim(wrong).isOk());
    EXPECT_FALSE(queue.claim(owner, WorkClock::now(), std::chrono::milliseconds(0)).isOk());
    EXPECT_FALSE(queue.claim(owner, WorkClock::time_point::max(), std::chrono::milliseconds(1)).isOk());
}
TEST(WorkLeaseEdgeTest, IoUnderflowOverflowAndResultRejectionPreserveLease) {
    DynamicFileQueue queue(tasks(2), 1, 1, 2);
    auto next = queue.claim(queue.worker(0).value());
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); auto lease = *next.value();
    EXPECT_FALSE(queue.startIo(lease, 1).isOk());
    ASSERT_TRUE(queue.begin(lease).isOk());
    EXPECT_FALSE(queue.startIo(lease, 0).isOk());
    EXPECT_FALSE(queue.finishIo(lease, 1).isOk());
    ASSERT_TRUE(queue.startIo(lease, UINT64_MAX).isOk());
    EXPECT_FALSE(queue.startIo(lease, 1).isOk());
    EXPECT_FALSE(queue.finishIo(lease, 1).isOk());
    EXPECT_EQ(queue.snapshot(lease).value().inflightBytes, UINT64_MAX);
    ASSERT_TRUE(queue.finishIo(lease, UINT64_MAX).isOk());
    ASSERT_TRUE(queue.awaitResult(lease).isOk());
    ASSERT_TRUE(queue.reject(lease).isOk());
    EXPECT_FALSE(queue.commit(lease).isOk());
    EXPECT_FALSE(queue.claim(queue.worker(0).value()).isOk());
    EXPECT_FALSE(queue.requeue(lease).isOk());
    ASSERT_TRUE(queue.disconnect(lease.owner).isOk());
    ASSERT_TRUE(queue.requeue(lease).isOk());
    auto reopened = queue.reopen(lease.owner); ASSERT_TRUE(reopened.isOk());
    auto retry = queue.claim(reopened.value()); ASSERT_TRUE(retry.isOk()); ASSERT_TRUE(retry.value());
    EXPECT_EQ(retry.value()->file.attempt, 1U);
}
TEST(WorkLeaseEdgeTest, SuccessfulIoRenewsIdleDeadlineWithoutRevivingExpiredWork) {
    const auto now = WorkClock::time_point(std::chrono::seconds(100));
    DynamicFileQueue queue(tasks(1), 1, 1, 1);
    auto next = queue.claim(queue.worker(0).value(), now, std::chrono::milliseconds(100));
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); auto lease = *next.value();
    ASSERT_TRUE(queue.begin(lease, now).isOk());
    ASSERT_TRUE(queue.startIo(lease, 1, now).isOk());
    ASSERT_TRUE(queue.finishIo(lease, 1, now + std::chrono::milliseconds(99)).isOk());
    EXPECT_EQ(queue.expire(now + std::chrono::milliseconds(100)), 0U);
    ASSERT_TRUE(queue.startIo(lease, 1, now + std::chrono::milliseconds(100)).isOk());
    ASSERT_TRUE(queue.finishIo(lease, 1, now + std::chrono::milliseconds(199)).isOk());
    EXPECT_FALSE(queue.awaitResult(lease, now + std::chrono::milliseconds(199)).isOk());
    EXPECT_EQ(queue.expire(now + std::chrono::milliseconds(199)), 1U);
}
TEST(WorkLeaseResultTest, LongActiveResultUsesIndependentFiniteBudget) {
    const auto now = WorkClock::time_point(std::chrono::seconds(100));
    DynamicFileQueue queue(tasks(1), 1, 1, 1);
    WorkExecutor executor(queue, queue.worker(0).value());
    auto next = executor.claim(now);
    ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value()); const auto lease = *next.value();
    ASSERT_TRUE(executor.begin(lease, now).isOk());
    const auto deadline = now + std::chrono::minutes(5);
    ASSERT_TRUE(executor.awaitResult(lease, now, deadline).isOk());
    EXPECT_EQ(queue.snapshot(lease).value().deadline, deadline);
    EXPECT_EQ(queue.expire(now + std::chrono::seconds(172)), 0U);
    EXPECT_TRUE(executor.finalize(lease, Status::ok(), now + std::chrono::seconds(172)).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
}
TEST(WorkLeaseResultTest, ExactDeadlineAndRepeatedExtensionAreRejected) {
    const auto now = WorkClock::time_point(std::chrono::seconds(100));
    DynamicFileQueue queue(tasks(1), 1, 1, 1);
    WorkExecutor executor(queue, queue.worker(0).value());
    auto next = executor.claim(now); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    const auto lease = *next.value();
    ASSERT_TRUE(executor.begin(lease, now).isOk());
    const auto deadline = now + std::chrono::seconds(10);
    EXPECT_FALSE(executor.awaitResult(lease, now, now).isOk());
    EXPECT_EQ(queue.snapshot(lease).value().state, WorkLeaseState::InFlight);
    ASSERT_TRUE(executor.awaitResult(lease, now, deadline).isOk());
    EXPECT_FALSE(executor.awaitResult(lease, now, deadline + std::chrono::hours(1)).isOk());
    EXPECT_FALSE(executor.finalize(lease, Status::ok(), deadline).isOk());
    EXPECT_EQ(queue.expire(deadline), 1U);
    EXPECT_FALSE(executor.finalize(lease, Status::ok(), deadline + std::chrono::seconds(1)).isOk());
}
TEST(WorkLeaseResultTest, ResultBudgetCannotReviveExpiredOrBusyPayload) {
    const auto now = WorkClock::time_point(std::chrono::seconds(100));
    DynamicFileQueue queue(tasks(1), 1, 1, 1);
    WorkExecutor executor(queue, queue.worker(0).value());
    auto next = executor.claim(now); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    const auto lease = *next.value();
    ASSERT_TRUE(executor.begin(lease, now).isOk());
    ASSERT_TRUE(executor.startIo(lease, 1, now).isOk());
    EXPECT_FALSE(executor.awaitResult(lease, now, now + std::chrono::minutes(5)).isOk());
    ASSERT_TRUE(executor.finishIo(lease, 1, now).isOk());
    EXPECT_FALSE(executor.awaitResult(lease, now + std::chrono::seconds(30),
        now + std::chrono::minutes(5)).isOk());
}
TEST(WorkLeaseResultTest, CancelAndRecoveredEpochFenceLateSuccess) {
    const auto now = WorkClock::time_point(std::chrono::seconds(100));
    for (bool cancel : {false, true}) {
        DynamicFileQueue queue(tasks(1), 1, 1, 1);
        WorkExecutor executor(queue, queue.worker(0).value());
        auto next = executor.claim(now); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
        const auto lease = *next.value();
        ASSERT_TRUE(executor.begin(lease, now).isOk());
        ASSERT_TRUE(executor.awaitResult(lease, now, now + std::chrono::minutes(5)).isOk());
        if (cancel) {
            queue.cancel(Status::runtimeError("task cancelled"));
        } else {
            ASSERT_TRUE(queue.disconnect(executor.owner()).isOk());
            auto recovered = executor.recover({{lease, WorkRecoveryDisposition::Missing}}, 3, now);
            ASSERT_TRUE(recovered.isOk());
            auto retry = executor.claim(now); ASSERT_TRUE(retry.isOk()); ASSERT_TRUE(retry.value());
            EXPECT_GT(retry.value()->file.attempt, lease.file.attempt);
            EXPECT_NE(retry.value()->owner.epoch, lease.owner.epoch);
            ASSERT_TRUE(executor.begin(*retry.value(), now).isOk());
        }
        EXPECT_FALSE(executor.finalize(lease, Status::ok(), now + std::chrono::seconds(172)).isOk());
        EXPECT_FALSE(executor.awaitResult(lease, now, now + std::chrono::minutes(10)).isOk());
    }
}
TEST(WorkLeaseEdgeTest, TcpResetMakesOnlyUncommittedLeaseReclaimable) {
    const int listener = ::socket(AF_INET, SOCK_STREAM, 0); ASSERT_GE(listener, 0);
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
    ASSERT_EQ(::listen(listener, 1), 0); socklen_t size = sizeof(address);
    ASSERT_EQ(::getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size), 0);
    const int client = ::socket(AF_INET, SOCK_STREAM, 0); ASSERT_GE(client, 0);
    ASSERT_EQ(::connect(client, reinterpret_cast<sockaddr*>(&address), size), 0);
    const int peer = ::accept(listener, nullptr, nullptr); ASSERT_GE(peer, 0); ::close(listener);
    DynamicFileQueue queue(tasks(2), 1, 1, 2); auto owner = queue.worker(0).value();
    auto first = queue.claim(owner); ASSERT_TRUE(first.isOk()); ASSERT_TRUE(first.value());
    ASSERT_TRUE(queue.begin(*first.value()).isOk());
    ASSERT_TRUE(queue.awaitResult(*first.value()).isOk());
    ASSERT_TRUE(queue.commit(*first.value()).isOk());
    auto pending = queue.claim(owner); ASSERT_TRUE(pending.isOk()); ASSERT_TRUE(pending.value());
    ASSERT_TRUE(queue.begin(*pending.value()).isOk());
    ASSERT_TRUE(queue.startIo(*pending.value(), 8).isOk());
    linger reset{1, 0}; ASSERT_EQ(::setsockopt(peer, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset)), 0);
    ::close(peer); pollfd descriptor{client, POLLIN, 0}; ASSERT_GT(::poll(&descriptor, 1, 1000), 0);
    char byte; EXPECT_EQ(::recv(client, &byte, 1, 0), -1); EXPECT_EQ(errno, ECONNRESET); ::close(client);
    ASSERT_TRUE(queue.disconnect(owner).isOk());
    EXPECT_FALSE(queue.requeue(*first.value()).isOk());
    ASSERT_TRUE(queue.requeue(*pending.value()).isOk());
    auto reopened = queue.reopen(owner); ASSERT_TRUE(reopened.isOk());
    auto retry = queue.claim(reopened.value()); ASSERT_TRUE(retry.isOk()); ASSERT_TRUE(retry.value());
    EXPECT_EQ(retry.value()->file.fileId, pending.value()->file.fileId);
    EXPECT_FALSE(queue.commit(*pending.value()).isOk());
}

TEST(WorkLeaseEdgeTest, ForeignQueueCannotReuseHandleForIdenticalWork) {
    DynamicFileQueue left(tasks(1), 1, 1, 1), right(tasks(1), 1, 1, 1);
    auto a = left.claim(left.worker(0).value()), b = right.claim(right.worker(0).value());
    ASSERT_TRUE(a.isOk()); ASSERT_TRUE(a.value()); ASSERT_TRUE(b.isOk()); ASSERT_TRUE(b.value());
    EXPECT_NE(a.value()->leaseId, b.value()->leaseId);
    EXPECT_FALSE(right.begin(*a.value()).isOk());
    EXPECT_TRUE(right.begin(*b.value()).isOk());
}
TEST(WorkExecutionAdapterTest, RejectsMalformedFullIdentityAndIncompleteRangePartition) {
    auto file = tasks(1).front();
    cpnetflux::core::scheduler::WorkItem plan;
    plan.taskId = "batch"; plan.fileId = file.transferId; plan.relativePath = file.relativePath;
    plan.length = file.totalSize; plan.checksumAlgorithm = file.checksumAlgorithm;
    for (int field = 0; field < 5; ++field) {
        auto wrong = file;
        if (field == 0) wrong.fileId = 0;
        if (field == 1) wrong.generation = 0;
        if (field == 2) wrong.chunkSize = 0;
        if (field == 3) wrong.rangeLength = 1;
        if (field == 4) wrong.rangeCount = 1;
        EXPECT_FALSE(bindScheduledWork(plan, wrong).isOk()) << field;
        DynamicFileQueue queue(std::vector<PersistentFileIdentity>{wrong}, 1, 1, 1);
        EXPECT_FALSE(queue.claim(0).isOk()) << field;
    }
}

TEST(WorkExecutionAdapterTest, PreservesGlobalSchedulerPlanOrderInTheSharedQueue) {
    auto first = tasks(2);
    first[0].totalSize = 8;
    first[1].totalSize = 16;
    cpnetflux::core::scheduler::FilePlan planA;
    planA.taskId = "global"; planA.fileId = first[0].transferId; planA.relativePath = first[0].relativePath;
    planA.totalBytes = first[0].totalSize; planA.resumeGeneration = first[0].generation;
    planA.checksumAlgorithm = first[0].checksumAlgorithm; planA.workItems.push_back({"global", first[0].transferId,
        first[0].relativePath, 0, first[0].totalSize, cpnetflux::core::scheduler::SchedulerDirection::Upload,
        first[0].checksumAlgorithm, {}, 0, first[0].generation, true});
    cpnetflux::core::scheduler::FilePlan planB = planA;
    planB.fileId = first[1].transferId; planB.relativePath = first[1].relativePath;
    planB.totalBytes = first[1].totalSize; planB.resumeGeneration = first[1].generation;
    planB.workItems.front().fileId = first[1].transferId; planB.workItems.front().relativePath = first[1].relativePath;
    planB.workItems.front().length = first[1].totalSize;
    auto bound = bindScheduledPlans({planB, planA}, first);
    ASSERT_TRUE(bound.isOk()) << bound.status().message();
    DynamicFileQueue queue(bound.value(), 1, 1, 2, true);
    auto lease = queue.claim(queue.worker(0).value());
    ASSERT_TRUE(lease.isOk()); ASSERT_TRUE(lease.value());
    EXPECT_EQ(lease.value()->file.fileId, first[1].fileId);
}

TEST(WorkExecutionAdapterTest, IncomingLeaseUsesSchedulerIdentityAndEpoch) {
    cpnetflux::core::scheduler::SchedulerConfig config;
    config.taskId = "incoming-global";
    config.linkId = "research-link";
    config.initialConnections = 1;
    config.maxConnections = 1;
    auto scheduler = cpnetflux::core::scheduler::GlobalScheduler::create(config);
    ASSERT_TRUE(scheduler.isOk());
    DynamicFileQueue queue(std::vector<WorkItem>{}, 1, 1, 1, true);
    ASSERT_TRUE(queue.setConnectionEpoch(ConnectionEpoch{7}).isOk());
    ASSERT_TRUE(queue.attachScheduler(&scheduler.value()).isOk());
    auto owner = queue.worker(0);
    ASSERT_TRUE(owner.isOk());
    auto file = tasks(1).front();
    auto incoming = queue.claimIncoming(owner.value(), WorkItem{file, scheduler.value().taskId()});
    ASSERT_TRUE(incoming.isOk());
    EXPECT_EQ(incoming.value().owner.epoch.value, 7U);
    ASSERT_TRUE(queue.begin(incoming.value()).isOk());
    ASSERT_TRUE(queue.awaitResult(incoming.value()).isOk());
    ASSERT_TRUE(queue.commit(incoming.value()).isOk());
    EXPECT_FALSE(queue.commit(incoming.value()).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
}

TEST(WorkExecutionAdapterTest, GlobalSchedulerUsesQueueLeaseOwnerAndEpoch) {
    cpnetflux::core::scheduler::SchedulerConfig config;
    config.taskId = "shared-global"; config.linkId = "research-link";
    config.initialConnections = 1; config.maxConnections = 2;
    config.policy = cpnetflux::core::scheduler::SchedulerPolicy::Adaptive;
    auto scheduler = cpnetflux::core::scheduler::GlobalScheduler::create(config);
    ASSERT_TRUE(scheduler.isOk());
    DynamicFileQueue queue(tasks(2), 2, 1, 2);
    ASSERT_TRUE(queue.setConnectionEpoch(ConnectionEpoch{2}).isOk());
    ASSERT_TRUE(queue.attachScheduler(&scheduler.value()).isOk());
    auto worker = queue.worker(0); ASSERT_TRUE(worker.isOk());
    EXPECT_EQ(worker.value().linkId, "research-link"); EXPECT_EQ(worker.value().epoch.value, 2U);
    auto next = queue.claim(worker.value()); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    ASSERT_TRUE(queue.begin(*next.value()).isOk()); ASSERT_TRUE(queue.awaitResult(*next.value()).isOk());
    ASSERT_TRUE(queue.commit(*next.value()).isOk());
    EXPECT_FALSE(queue.attachScheduler(&scheduler.value()).isOk());
    EXPECT_FALSE(queue.setConnectionEpoch(ConnectionEpoch{3}).isOk());
}

TEST(WorkExecutorTest, FinalizeSharesSuccessAndFailureLeaseTransitions) {
    DynamicFileQueue queue(tasks(2), 1, 1, 2);
    auto owner = queue.worker(0); ASSERT_TRUE(owner.isOk());
    WorkExecutor executor(queue, owner.value());
    auto first = executor.claim(); ASSERT_TRUE(first.isOk()); ASSERT_TRUE(first.value());
    ASSERT_TRUE(executor.begin(*first.value()).isOk());
    ASSERT_TRUE(executor.finalize(*first.value(), Status::ok()).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
    auto second = executor.claim(); ASSERT_TRUE(second.isOk()); ASSERT_TRUE(second.value());
    ASSERT_TRUE(executor.begin(*second.value()).isOk());
    ASSERT_TRUE(executor.finalize(*second.value(), Status::runtimeError("receiver failed")).isOk());
    EXPECT_EQ(queue.outstanding(), 1U);
    EXPECT_EQ(queue.snapshot(*second.value()).value().state, WorkLeaseState::Reclaimable);
}

TEST(WorkExecutorTest, TerminalFailureReleasesCreditAndAllowsNextFile) {
    DynamicFileQueue queue(tasks(2), 1, 1, 2);
    WorkExecutor executor(queue, queue.worker(0).value());

    auto first = executor.claim();
    ASSERT_TRUE(first.isOk());
    ASSERT_TRUE(first.value());
    ASSERT_TRUE(executor.begin(*first.value()).isOk());
    ASSERT_TRUE(executor.awaitResult(*first.value()).isOk());
    const auto failed = Status::runtimeError("file rejected");
    ASSERT_TRUE(executor.failTerminal(*first.value(), failed).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
    EXPECT_FALSE(executor.finalize(*first.value(), Status::ok()).isOk());

    auto second = executor.claim();
    ASSERT_TRUE(second.isOk());
    ASSERT_TRUE(second.value());
    EXPECT_NE(second.value()->file.fileId, first.value()->file.fileId);
    ASSERT_TRUE(executor.begin(*second.value()).isOk());
    ASSERT_TRUE(executor.finalize(*second.value(), Status::ok()).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
    EXPECT_FALSE(executor.claim().value().has_value());
}

TEST(WorkExecutorTest, StaticAffinityKeepsPersistentChannelOwnership) {
    DynamicFileQueue queue(tasks(4), 2, 1, 4, true, true);
    WorkExecutor left(queue, queue.worker(0).value());
    WorkExecutor right(queue, queue.worker(1).value());

    for (std::uint32_t expected = 1; expected <= 4; ++expected) {
        auto& executor = expected % 2 == 1 ? left : right;
        auto next = executor.claim();
        ASSERT_TRUE(next.isOk());
        ASSERT_TRUE(next.value());
        EXPECT_EQ(next.value()->file.fileId, expected);
        ASSERT_TRUE(executor.begin(*next.value()).isOk());
        ASSERT_TRUE(executor.finalize(*next.value(), Status::ok()).isOk());
    }
    EXPECT_EQ(queue.outstanding(), 0U);
}

TEST(WorkExecutorTest, StaticAffinityPreservesPerChannelFileOrderAcrossInterleaving) {
    DynamicFileQueue queue(tasks(6), 2, 4, 2, true, true);
    EXPECT_EQ(queue.highWatermark(), 6U);
    auto worker0 = queue.worker(0);
    auto worker1 = queue.worker(1);
    ASSERT_TRUE(worker0.isOk());
    ASSERT_TRUE(worker1.isOk());

    auto rightFirst = queue.claim(worker1.value());
    ASSERT_TRUE(rightFirst.isOk());
    ASSERT_TRUE(rightFirst.value());
    EXPECT_EQ(rightFirst.value()->file.fileId, 2U);

    auto leftFirst = queue.claim(worker0.value());
    ASSERT_TRUE(leftFirst.isOk());
    ASSERT_TRUE(leftFirst.value());
    EXPECT_EQ(leftFirst.value()->file.fileId, 1U);

    auto rightSecond = queue.claim(worker1.value());
    ASSERT_TRUE(rightSecond.isOk());
    ASSERT_TRUE(rightSecond.value());
    EXPECT_EQ(rightSecond.value()->file.fileId, 4U);

    auto leftSecond = queue.claim(worker0.value());
    ASSERT_TRUE(leftSecond.isOk());
    ASSERT_TRUE(leftSecond.value());
    EXPECT_EQ(leftSecond.value()->file.fileId, 3U);
}

TEST(WorkExecutorTest, StaticIncomingLeaseRejectsWrongChannel) {
    DynamicFileQueue queue(std::vector<WorkItem>{}, 2, 1, 2, true, true);
    WorkExecutor left(queue, queue.worker(0).value());
    WorkExecutor right(queue, queue.worker(1).value());
    const auto file = tasks(1).front();
    EXPECT_FALSE(right.claimIncoming(WorkItem{file, file.transferId}).isOk());
    auto accepted = left.claimIncoming(WorkItem{file, file.transferId});
    ASSERT_TRUE(accepted.isOk());
    ASSERT_TRUE(left.begin(accepted.value()).isOk());
    ASSERT_TRUE(left.finalize(accepted.value(), Status::ok()).isOk());
}

TEST(WorkExecutorTest, StopClaimsKeepsActiveLeaseUntilWorkerQuiesces) {
    DynamicFileQueue queue(tasks(2), 1, 1, 2);
    WorkExecutor executor(queue, queue.worker(0).value());
    auto active = executor.claim();
    ASSERT_TRUE(active.isOk());
    ASSERT_TRUE(active.value());
    ASSERT_TRUE(executor.begin(*active.value()).isOk());

    ASSERT_TRUE(queue.stopClaims().isOk());
    auto stopped = executor.claim();
    ASSERT_TRUE(stopped.isOk());
    EXPECT_FALSE(stopped.value());
    EXPECT_EQ(queue.outstanding(), 1U);
    ASSERT_TRUE(executor.finalize(*active.value(), Status::ok()).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
}

TEST(WorkRecoveryTest, ReconcilesOnlyMissingActiveWorkAndAdvancesEpochAndAttempt) {
    DynamicFileQueue queue(tasks(2), 1, 2, 2);
    auto owner = queue.worker(0); ASSERT_TRUE(owner.isOk());
    auto first = queue.claim(owner.value()); ASSERT_TRUE(first.isOk()); ASSERT_TRUE(first.value());
    auto second = queue.claim(owner.value()); ASSERT_TRUE(second.isOk()); ASSERT_TRUE(second.value());
    ASSERT_TRUE(queue.begin(*first.value()).isOk());
    ASSERT_TRUE(queue.begin(*second.value()).isOk());
    ASSERT_TRUE(queue.disconnect(owner.value()).isOk());
    auto reopened = queue.recover(owner.value(), {
        {*first.value(), WorkRecoveryDisposition::Committed},
        {*second.value(), WorkRecoveryDisposition::Missing}}, 3);
    ASSERT_TRUE(reopened.isOk()) << reopened.status().message();
    EXPECT_EQ(reopened.value().epoch.value, owner.value().epoch.value + 1);
    EXPECT_EQ(queue.outstanding(), 0U);
    auto retry = queue.claim(reopened.value()); ASSERT_TRUE(retry.isOk()); ASSERT_TRUE(retry.value());
    EXPECT_EQ(retry.value()->file.fileId, second.value()->file.fileId);
    EXPECT_EQ(retry.value()->file.attempt, second.value()->file.attempt + 1);
    EXPECT_FALSE(queue.begin(*second.value()).isOk());
    ASSERT_TRUE(queue.begin(*retry.value()).isOk());
    ASSERT_TRUE(queue.awaitResult(*retry.value()).isOk());
    ASSERT_TRUE(queue.commit(*retry.value()).isOk());
}

TEST(WorkRecoveryTest, RejectsRetryBeyondBoundWithoutMutatingQueue) {
    DynamicFileQueue queue(tasks(1), 1, 1, 1);
    auto owner = queue.worker(0).value();
    auto first = queue.claim(owner); ASSERT_TRUE(first.isOk()); ASSERT_TRUE(first.value());
    ASSERT_TRUE(queue.begin(*first.value()).isOk());
    ASSERT_TRUE(queue.disconnect(owner).isOk());
    auto reopened = queue.recover(owner, {{*first.value(), WorkRecoveryDisposition::Missing}}, 1);
    ASSERT_TRUE(reopened.isOk());
    auto retry = queue.claim(reopened.value()); ASSERT_TRUE(retry.isOk()); ASSERT_TRUE(retry.value());
    ASSERT_TRUE(queue.begin(*retry.value()).isOk());
    ASSERT_TRUE(queue.disconnect(reopened.value()).isOk());
    auto bounded = queue.recover(reopened.value(), {{*retry.value(), WorkRecoveryDisposition::Missing}}, 1);
    EXPECT_FALSE(bounded.isOk());
    EXPECT_EQ(queue.outstanding(), 1U);
    EXPECT_FALSE(queue.claim(reopened.value()).isOk());
}

TEST(WorkExecutorTest, RejectsAnotherWorkersValidLeaseAtEveryBoundary) {
    DynamicFileQueue queue(tasks(2), 2, 1, 2);
    WorkExecutor left(queue, queue.worker(0).value());
    WorkExecutor right(queue, queue.worker(1).value());
    auto next = right.claim(); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    const auto lease = *next.value();
    EXPECT_FALSE(left.begin(lease).isOk());
    ASSERT_TRUE(right.begin(lease).isOk());
    EXPECT_FALSE(left.startIo(lease, 1).isOk());
    ASSERT_TRUE(right.startIo(lease, 1).isOk());
    EXPECT_FALSE(left.finishIo(lease, 1).isOk());
    ASSERT_TRUE(right.finishIo(lease, 1).isOk());
    EXPECT_FALSE(left.awaitResult(lease).isOk());
    ASSERT_TRUE(right.awaitResult(lease).isOk());
    EXPECT_FALSE(left.commit(lease).isOk());
    EXPECT_FALSE(left.reject(lease).isOk());
    EXPECT_FALSE(left.finalize(lease, Status::ok()).isOk());
    ASSERT_TRUE(right.commit(lease).isOk());
}

TEST(WorkRecoveryTest, RejectsAlteredFullIdentityAndForeignWorkerBeforeMutation) {
    DynamicFileQueue queue(tasks(3), 2, 2, 3);
    auto owner = queue.worker(0).value();
    auto first = queue.claim(owner); ASSERT_TRUE(first.isOk()); ASSERT_TRUE(first.value());
    auto foreign = queue.claim(queue.worker(1).value()); ASSERT_TRUE(foreign.isOk()); ASSERT_TRUE(foreign.value());
    ASSERT_TRUE(queue.disconnect(owner).isOk());
    for (int field = 0; field < 7; ++field) {
        auto changed = *first.value();
        if (field == 0) ++changed.file.totalSize;
        if (field == 1) ++changed.file.chunkSize;
        if (field == 2) ++changed.file.mtimeUnixSeconds;
        if (field == 3) ++changed.file.rangeOffset;
        if (field == 4) ++changed.file.checksum.value;
        if (field == 5) ++changed.file.generation;
        if (field == 6) ++changed.file.attempt;
        EXPECT_FALSE(queue.recover(owner, {{changed, WorkRecoveryDisposition::Missing}}, 3).isOk()) << field;
    }
    EXPECT_FALSE(queue.recover(owner, {{*foreign.value(), WorkRecoveryDisposition::Missing}}, 3).isOk());
    EXPECT_EQ(queue.outstanding(), 2U);
    EXPECT_EQ(queue.worker(0).value(), owner);
}

TEST(WorkRecoveryTest, RequiresCompleteUniqueLedgerAndConfirmedTeardown) {
    DynamicFileQueue queue(tasks(2), 1, 2, 2);
    auto owner = queue.worker(0).value();
    auto a = queue.claim(owner), b = queue.claim(owner);
    ASSERT_TRUE(a.isOk()); ASSERT_TRUE(a.value());
    ASSERT_TRUE(b.isOk()); ASSERT_TRUE(b.value());
    const WorkRecoveryDecision first{*a.value(), WorkRecoveryDisposition::Missing};
    const WorkRecoveryDecision second{*b.value(), WorkRecoveryDisposition::Committed};
    EXPECT_FALSE(queue.recover(owner, {first, second}).isOk());
    ASSERT_TRUE(queue.requestDrain(owner).isOk());
    EXPECT_FALSE(queue.recover(owner, {first, second}).isOk());
    ASSERT_TRUE(queue.disconnect(owner).isOk());
    EXPECT_FALSE(queue.recover(owner, {first}).isOk());
    EXPECT_FALSE(queue.recover(owner, {first, first}).isOk());
    auto forged = first; ++forged.lease.leaseId;
    EXPECT_FALSE(queue.recover(owner, {forged, second}).isOk());
    auto invalid = first; invalid.disposition = static_cast<WorkRecoveryDisposition>(9);
    EXPECT_FALSE(queue.recover(owner, {invalid, second}).isOk());
    EXPECT_EQ(queue.outstanding(), 2U);
    EXPECT_EQ(queue.worker(0).value(), owner);
    ASSERT_TRUE(queue.recover(owner, {first, second}).isOk());
    EXPECT_FALSE(queue.commit(*a.value()).isOk());
    EXPECT_FALSE(queue.commit(*b.value()).isOk());
}

TEST(WorkRecoveryTest, ZeroRetryBudgetAllowsConfirmedCommitButNeverMissingWork) {
    DynamicFileQueue queue(tasks(1), 1, 1, 1);
    auto owner = queue.worker(0).value();
    auto next = queue.claim(owner); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    ASSERT_TRUE(queue.disconnect(owner).isOk());
    EXPECT_FALSE(queue.recover(owner, {{*next.value(), WorkRecoveryDisposition::Missing}}, 0).isOk());
    auto recovered = queue.recover(owner, {{*next.value(), WorkRecoveryDisposition::Committed}}, 0);
    ASSERT_TRUE(recovered.isOk());
    auto empty = queue.claim(recovered.value()); ASSERT_TRUE(empty.isOk()); EXPECT_FALSE(empty.value());
    EXPECT_EQ(queue.outstanding(), 0U);
}

TEST(WorkRecoveryTest, EpochExhaustionAndCancellationLeaveRecoveryUnavailable) {
    DynamicFileQueue queue(tasks(1), 1, 1, 1);
    ASSERT_TRUE(queue.setConnectionEpoch({UINT64_MAX}).isOk());
    auto owner = queue.worker(0).value();
    auto next = queue.claim(owner); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    ASSERT_TRUE(queue.disconnect(owner).isOk());
    const std::vector<WorkRecoveryDecision> ledger{{*next.value(), WorkRecoveryDisposition::Committed}};
    EXPECT_FALSE(queue.recover(owner, ledger).isOk());
    EXPECT_EQ(queue.outstanding(), 1U);
    EXPECT_EQ(queue.worker(0).value().epoch.value, UINT64_MAX);
    queue.cancel(Status::runtimeError("explicit cancellation"));
    EXPECT_FALSE(queue.recover(owner, ledger).isOk());
}

TEST(WorkExecutorTest, RecoveredExecutorClaimsNewEpochAndRejectsOldHandles) {
    DynamicFileQueue queue(tasks(1), 1, 1, 1);
    WorkExecutor executor(queue, queue.worker(0).value());
    auto next = executor.claim(); ASSERT_TRUE(next.isOk()); ASSERT_TRUE(next.value());
    ASSERT_TRUE(executor.begin(*next.value()).isOk());
    ASSERT_TRUE(queue.disconnect(executor.owner()).isOk());
    ASSERT_TRUE(executor.recover({{*next.value(), WorkRecoveryDisposition::Missing}}, 1).isOk());
    EXPECT_EQ(executor.owner().epoch.value, 2U);
    EXPECT_FALSE(executor.finalize(*next.value(), Status::ok()).isOk());
    auto retried = executor.claim(); ASSERT_TRUE(retried.isOk()); ASSERT_TRUE(retried.value());
    ASSERT_TRUE(executor.begin(*retried.value()).isOk());
    ASSERT_TRUE(executor.startIo(*retried.value(), 1).isOk());
    EXPECT_FALSE(executor.finalize(*retried.value(), Status::ok()).isOk());
    ASSERT_TRUE(executor.finishIo(*retried.value(), 1).isOk());
    ASSERT_TRUE(executor.awaitResult(*retried.value()).isOk());
    ASSERT_TRUE(executor.finalize(*retried.value(), Status::ok()).isOk());
    EXPECT_FALSE(executor.finalize(*retried.value(), Status::ok()).isOk());
}

TEST(WorkRecoveryTest, SchedulerAccountingTracksReconciliationAndMissingRetries) {
    char pattern[] = "/tmp/cpnetflux-recovery-metrics-XXXXXX";
    const char* created = ::mkdtemp(pattern); ASSERT_NE(created, nullptr);
    struct Cleanup {
        std::filesystem::path root;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(root, error); }
    } cleanup{created};
    for (const bool rejected : {false, true}) {
        cpnetflux::core::scheduler::SchedulerConfig config;
        const auto eventPath = cleanup.root / (rejected ? "rejected.jsonl" : "disconnected.jsonl");
        config.taskId = "recovery-test"; config.metricsPaths.eventsJsonl = eventPath.string();
        auto scheduler = cpnetflux::core::scheduler::GlobalScheduler::create(config);
        ASSERT_TRUE(scheduler.isOk());
        DynamicFileQueue queue(tasks(3), 1, 2, 3);
        ASSERT_TRUE(queue.attachScheduler(&scheduler.value()).isOk());
        auto owner = queue.worker(0).value();
        auto a = queue.claim(owner), b = queue.claim(owner);
        ASSERT_TRUE(a.isOk()); ASSERT_TRUE(a.value());
        ASSERT_TRUE(b.isOk()); ASSERT_TRUE(b.value());
        const auto* link = scheduler.value().linkManager().link("link0");
        ASSERT_NE(link, nullptr);
        EXPECT_EQ(link->inflightBytes, a.value()->file.totalSize + b.value()->file.totalSize);
        if (rejected) ASSERT_TRUE(queue.reject(*a.value()).isOk());
        ASSERT_TRUE(queue.disconnect(owner).isOk());
        auto recovered = queue.recover(owner, {
            {*a.value(), WorkRecoveryDisposition::Missing},
            {*b.value(), WorkRecoveryDisposition::Committed}});
        ASSERT_TRUE(recovered.isOk()) << recovered.status().message();
        EXPECT_EQ(link->inflightBytes, 0U);
        EXPECT_EQ(link->retryCount, 1U);
        EXPECT_EQ(link->readyBytes, a.value()->file.totalSize + 1U);
        auto retried = queue.claim(recovered.value());
        ASSERT_TRUE(retried.isOk()); ASSERT_TRUE(retried.value());
        EXPECT_EQ(retried.value()->file.fileId, a.value()->file.fileId);
        WorkExecutor executor(queue, recovered.value());
        ASSERT_TRUE(executor.begin(*retried.value()).isOk());
        ASSERT_TRUE(executor.finalize(*retried.value(), Status::ok()).isOk());
        auto untouched = executor.claim();
        ASSERT_TRUE(untouched.isOk()); ASSERT_TRUE(untouched.value());
        EXPECT_EQ(untouched.value()->file.fileId, 1U);
        ASSERT_TRUE(executor.begin(*untouched.value()).isOk());
        ASSERT_TRUE(executor.finalize(*untouched.value(), Status::ok()).isOk());
        EXPECT_EQ(link->readyBytes, 0U); EXPECT_EQ(link->inflightBytes, 0U);
        std::ifstream events(eventPath);
        const std::string text((std::istreambuf_iterator<char>(events)), {});
        EXPECT_NE(text.find("\"event\":\"workitem_reconciled\""), std::string::npos);
        EXPECT_NE(text.find("\"reason\":\"manifest_confirmed_commit\""), std::string::npos);
        EXPECT_NE(text.find("\"event\":\"workitem_retry\""), std::string::npos);
        EXPECT_NE(text.find("\"connection_epoch\":2"), std::string::npos);
    }
}
TEST(DynamicFileQueueTest, RangeAffinityAssignsDistinctLaneIds) {
    auto file = tasks(1).front();
    file.totalSize = 8;
    file.rangeId = 1; file.rangeOffset = 0; file.rangeLength = 4; file.rangeCount = 2;
    auto second = file;
    second.rangeId = 2; second.rangeOffset = 4;
    DynamicFileQueue queue(
        std::vector<PersistentFileIdentity>{file, second}, 2, 1, 2, true, false,
        std::vector<std::string>{"link0", "link1"}, true);
    auto first = queue.claim(queue.worker(0).value());
    ASSERT_TRUE(first.isOk()) << first.status().message();
    ASSERT_TRUE(first.value());
    EXPECT_EQ(first.value()->file.rangeId, 1U);
    EXPECT_EQ(first.value()->owner.linkId, "link0");
    auto secondLease = queue.claim(queue.worker(1).value());
    ASSERT_TRUE(secondLease.isOk()) << secondLease.status().message();
    ASSERT_TRUE(secondLease.value());
    EXPECT_EQ(secondLease.value()->file.rangeId, 2U);
    EXPECT_EQ(secondLease.value()->owner.linkId, "link1");
}
TEST(DynamicFileQueueTest, GlobalSchedulerSelectsHealthyLogicalLaneAndPublishesRecovery) {
    cpnetflux::core::scheduler::SchedulerConfig config;
    config.taskId = "flowcut-queue";
    config.linkId = "link0";
    config.capacityGbps = 100.0;
    config.initialConnections = 2;
    config.maxConnections = 2;
    config.linkSetLinks = 2;
    auto schedulerResult = cpnetflux::core::scheduler::GlobalScheduler::create(config);
    ASSERT_TRUE(schedulerResult.isOk()) << schedulerResult.status().message();
    auto scheduler = std::move(schedulerResult.value());

    auto fileSet = tasks(1);
    fileSet[0].rangeId = 1;
    fileSet[0].rangeOffset = 0;
    fileSet[0].rangeLength = fileSet[0].totalSize;
    fileSet[0].rangeCount = 1;
    DynamicFileQueue queue(fileSet, 2, 1, 2, true, false,
                           std::vector<std::string>{"link0", "link1"}, true);
    ASSERT_TRUE(queue.attachScheduler(&scheduler).isOk());
    ASSERT_TRUE(scheduler.linkSet().setRuntime("link0", 1000, 10, 100).isOk());
    ASSERT_TRUE(scheduler.linkSet().setRuntime("link1", 1, 10, 100).isOk());

    auto laneOne = queue.worker(1);
    ASSERT_TRUE(laneOne.isOk());
    auto lease = queue.claim(laneOne.value());
    ASSERT_TRUE(lease.isOk()) << lease.status().message();
    ASSERT_TRUE(lease.value());
    EXPECT_EQ(lease.value()->owner.linkId, "link1");
    ASSERT_TRUE(queue.begin(*lease.value()).isOk());
    ASSERT_TRUE(queue.awaitResult(*lease.value()).isOk());
    ASSERT_TRUE(queue.commit(*lease.value()).isOk());

    ASSERT_TRUE(queue.requestDrain(laneOne.value()).isOk());
    EXPECT_TRUE(scheduler.linkSet().runtime("link1")->draining);
    ASSERT_TRUE(queue.disconnect(laneOne.value()).isOk());
    EXPECT_FALSE(scheduler.linkSet().runtime("link1")->healthy);

    auto recovered = queue.recover(laneOne.value(), {});
    ASSERT_TRUE(recovered.isOk()) << recovered.status().message();
    EXPECT_EQ(recovered.value().epoch.value, laneOne.value().epoch.value + 1);
    EXPECT_TRUE(scheduler.linkSet().runtime("link1")->healthy);
    EXPECT_FALSE(scheduler.linkSet().runtime("link1")->draining);
    EXPECT_EQ(scheduler.linkSet().runtime("link1")->connectionEpoch,
              recovered.value().epoch.value);
}
TEST(DynamicFileQueueTest, GlobalSchedulerTracksLeaseLoadAndChoosesIdleLane) {
    cpnetflux::core::scheduler::SchedulerConfig config;
    config.taskId = "lane-load-accounting";
    config.linkId = "link0";
    config.capacityGbps = 100.0;
    config.initialConnections = 2;
    config.maxConnections = 2;
    config.linkSetLinks = 2;
    auto schedulerResult = cpnetflux::core::scheduler::GlobalScheduler::create(config);
    ASSERT_TRUE(schedulerResult.isOk()) << schedulerResult.status().message();
    auto scheduler = std::move(schedulerResult.value());

    auto files = tasks(2);
    for (auto& file : files) file.totalSize = 64;
    DynamicFileQueue queue(files, 2, 1, 2, true, false,
                           std::vector<std::string>{"link0", "link1"}, true);
    ASSERT_TRUE(queue.attachScheduler(&scheduler).isOk());
    auto laneZero = queue.worker(0);
    auto laneOne = queue.worker(1);
    ASSERT_TRUE(laneZero.isOk());
    ASSERT_TRUE(laneOne.isOk());

    auto first = queue.claim(laneZero.value());
    ASSERT_TRUE(first.isOk()) << first.status().message();
    ASSERT_TRUE(first.value());
    EXPECT_EQ(first.value()->owner.linkId, "link0");
    EXPECT_EQ(scheduler.linkSet().runtime("link0")->inflightBytes, 64U);

    auto second = queue.claim(laneOne.value());
    ASSERT_TRUE(second.isOk()) << second.status().message();
    ASSERT_TRUE(second.value());
    EXPECT_EQ(second.value()->owner.linkId, "link1");
    EXPECT_EQ(scheduler.linkSet().runtime("link1")->inflightBytes, 64U);

    for (const auto* lease : {&*first.value(), &*second.value()}) {
        ASSERT_TRUE(queue.begin(*lease).isOk());
        ASSERT_TRUE(queue.awaitResult(*lease).isOk());
        ASSERT_TRUE(queue.commit(*lease).isOk());
    }
    EXPECT_EQ(scheduler.linkSet().runtime("link0")->inflightBytes, 0U);
    EXPECT_EQ(scheduler.linkSet().runtime("link1")->inflightBytes, 0U);
}
TEST(DynamicFileQueueTest, DisconnectedLaneRetriesUnfinishedWorkOnHealthyLane) {
    cpnetflux::core::scheduler::SchedulerConfig config;
    config.taskId = "lane-failover";
    config.linkId = "link0";
    config.capacityGbps = 100.0;
    config.initialConnections = 2;
    config.maxConnections = 2;
    config.linkSetLinks = 2;
    auto schedulerResult = cpnetflux::core::scheduler::GlobalScheduler::create(config);
    ASSERT_TRUE(schedulerResult.isOk()) << schedulerResult.status().message();
    auto scheduler = std::move(schedulerResult.value());

    DynamicFileQueue queue(tasks(3), 2, 1, 3, true, false,
                           std::vector<std::string>{"link0", "link1"}, true);
    ASSERT_TRUE(queue.attachScheduler(&scheduler).isOk());
    const auto failedOwner = queue.worker(0).value();
    const auto healthyOwner = queue.worker(1).value();

    auto failed = queue.claim(failedOwner);
    ASSERT_TRUE(failed.isOk());
    ASSERT_TRUE(failed.value());
    ASSERT_EQ(failed.value()->owner.linkId, "link0");
    ASSERT_TRUE(queue.begin(*failed.value()).isOk());
    ASSERT_TRUE(queue.startIo(*failed.value(), 8).isOk());

    auto committed = queue.claim(healthyOwner);
    ASSERT_TRUE(committed.isOk());
    ASSERT_TRUE(committed.value());
    ASSERT_EQ(committed.value()->owner.linkId, "link1");
    ASSERT_TRUE(queue.begin(*committed.value()).isOk());
    ASSERT_TRUE(queue.awaitResult(*committed.value()).isOk());
    ASSERT_TRUE(queue.commit(*committed.value()).isOk());

    ASSERT_TRUE(queue.disconnect(failedOwner).isOk());
    EXPECT_FALSE(scheduler.linkSet().runtime("link0")->healthy);
    ASSERT_TRUE(queue.requeue(*failed.value()).isOk());
    EXPECT_EQ(scheduler.linkSet().runtime("link0")->inflightBytes, 0U);
    EXPECT_FALSE(queue.commit(*failed.value()).isOk());

    auto retry = queue.claim(healthyOwner);
    ASSERT_TRUE(retry.isOk());
    ASSERT_TRUE(retry.value());
    EXPECT_EQ(retry.value()->owner.linkId, "link1");
    EXPECT_EQ(retry.value()->file.fileId, failed.value()->file.fileId);
    EXPECT_EQ(retry.value()->file.attempt, failed.value()->file.attempt + 1);
    ASSERT_TRUE(queue.begin(*retry.value()).isOk());
    ASSERT_TRUE(queue.awaitResult(*retry.value()).isOk());
    ASSERT_TRUE(queue.commit(*retry.value()).isOk());

    auto recovered = queue.recover(failedOwner, {});
    ASSERT_TRUE(recovered.isOk()) << recovered.status().message();
    EXPECT_EQ(recovered.value().epoch.value, failedOwner.epoch.value + 1);
    EXPECT_TRUE(scheduler.linkSet().runtime("link0")->healthy);
    EXPECT_EQ(scheduler.linkSet().runtime("link0")->connectionEpoch,
              recovered.value().epoch.value);

    auto final = queue.claim(recovered.value());
    ASSERT_TRUE(final.isOk());
    ASSERT_TRUE(final.value());
    EXPECT_NE(final.value()->file.fileId, failed.value()->file.fileId);
    ASSERT_TRUE(queue.begin(*final.value()).isOk());
    ASSERT_TRUE(queue.awaitResult(*final.value()).isOk());
    ASSERT_TRUE(queue.commit(*final.value()).isOk());
    EXPECT_EQ(queue.outstanding(), 0U);
}


TEST(DynamicFileQueueTest, GlobalSchedulerCancellationReleasesLinkSetLeaseLoad) {
    cpnetflux::core::scheduler::SchedulerConfig config;
    config.taskId = "lane-cancel-accounting";
    config.linkId = "link0";
    config.capacityGbps = 100.0;
    config.initialConnections = 2;
    config.maxConnections = 2;
    config.linkSetLinks = 2;
    auto schedulerResult = cpnetflux::core::scheduler::GlobalScheduler::create(config);
    ASSERT_TRUE(schedulerResult.isOk()) << schedulerResult.status().message();
    auto scheduler = std::move(schedulerResult.value());

    auto files = tasks(1);
    files.front().totalSize = 64;
    DynamicFileQueue queue(files, 2, 1, 1, true, false,
                           std::vector<std::string>{"link0", "link1"}, true);
    ASSERT_TRUE(queue.attachScheduler(&scheduler).isOk());
    auto owner = queue.worker(0);
    ASSERT_TRUE(owner.isOk());

    auto lease = queue.claim(owner.value());
    ASSERT_TRUE(lease.isOk());
    ASSERT_TRUE(lease.value());
    EXPECT_EQ(scheduler.linkSet().runtime("link0")->inflightBytes, 64U);

    queue.cancel(cpnetflux::common::Status::runtimeError("test cancellation"));
    EXPECT_EQ(scheduler.linkSet().runtime("link0")->inflightBytes, 0U);
}

TEST(PersistentDirectoryBatchTest, TenLanesCommitDistinctRangesAndFinishTogether) {
    PersistentDirectoryBatch batch(1, 10);
    ASSERT_TRUE(batch.status().isOk()) << batch.status().message();
    for (std::uint32_t lane = 0; lane < 10; ++lane) {
        ASSERT_TRUE(batch.attach(lane).isOk());
        batch.bind(lane, -1, -1);
    }
    ASSERT_TRUE(batch.waitReady(9, std::chrono::seconds(1)).isOk());
    for (std::uint32_t range = 0; range < 20; ++range) {
        auto file = tasks(1)[0];
        file.totalSize = 20 * 64;
        file.chunkSize = 64;
        file.rangeId = range + 1;
        file.rangeOffset = range * 64;
        file.rangeLength = 64;
        file.rangeCount = 20;
        const auto lane = range % 10;
        ASSERT_TRUE(batch.fileEvent(lane, file, Status::ok(), false).isOk());
        ASSERT_TRUE(batch.fileEvent(lane, file, Status::ok(), true).isOk());
    }
    std::vector<Status> results(10);
    std::vector<std::jthread> finishers;
    for (std::uint32_t lane = 0; lane < 10; ++lane)
        finishers.emplace_back([&, lane] { results[lane] = batch.finish(lane, std::chrono::seconds(2)); });
    for (auto& worker : finishers) worker.join();
    for (const auto& result : results) EXPECT_TRUE(result.isOk()) << result.message();
}
TEST(PersistentDirectoryBatchTest, RejectsZeroAndAboveTenLanes) {
    for (const std::uint32_t count : {0U, 11U}) {
        PersistentDirectoryBatch batch(0, count);
        EXPECT_FALSE(batch.status().isOk());
    }
}

TEST(DynamicFileQueueTest, RangeAffinityWaitsForUnadmittedWorkInsteadOfEndingLane) {
    auto files = tasks(2);
    std::swap(files[0], files[1]); // ring holds lane 1; lane 0's file is not admitted yet
    DynamicFileQueue queue(std::move(files), 2, 1, 1, true, false, {"link0", "link1"}, true);
    const auto owner = queue.worker(0).value();
    auto waiting = std::async(std::launch::async, [&] {
        return queue.claim(owner, WorkClock::now(), std::chrono::seconds(2));
    });
    EXPECT_EQ(waiting.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    auto sibling = queue.claim(queue.worker(1).value());
    ASSERT_TRUE(sibling.isOk());
    ASSERT_TRUE(sibling.value());
    EXPECT_EQ(sibling.value()->file.fileId, 2U);
    auto next = waiting.get();
    ASSERT_TRUE(next.isOk()) << next.status().message();
    ASSERT_TRUE(next.value()) << "unadmitted lane work must not become EOF";
    EXPECT_EQ(next.value()->file.fileId, 1U);
    EXPECT_EQ(next.value()->owner, owner);
    EXPECT_EQ(queue.highWatermark(), 1U);
}
TEST(DynamicFileQueueTest, RangeAffinityAdmissionWaitHonorsCancellationAndTimeout) {
    for (bool cancel : {false, true}) {
        auto files = tasks(2);
        std::swap(files[0], files[1]);
        DynamicFileQueue queue(std::move(files), 2, 1, 1, true, false, {"link0", "link1"}, true);
        auto waiting = std::async(std::launch::async, [&] {
            return queue.claim(queue.worker(0).value(), WorkClock::now(),
                               std::chrono::milliseconds(100));
        });
        if (cancel) {
            EXPECT_EQ(waiting.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
            queue.cancel(Status::runtimeError("test admission cancellation"));
        }
        auto next = waiting.get();
        EXPECT_FALSE(next.isOk()) << "waiting for future admission must not report successful EOF";
        if (cancel) EXPECT_EQ(next.status().message(), "test admission cancellation");
        EXPECT_EQ(queue.outstanding(), 0U);
    }
}

TEST(PersistentDirectoryBatchTest, FailedWorkReconciliationPreservesLaneAndRejectsForeignLease) {
    PersistentDirectoryBatch batch(1,2);
    for(unsigned c=0;c<2;++c){ASSERT_TRUE(batch.attach(c).isOk());batch.bind(c,-1,-1);}
    auto id=tasks(1).front();
    ASSERT_TRUE(batch.fileEvent(0,id,Status::ok(),false).isOk());
    EXPECT_FALSE(batch.releaseFailedWork(1,id).isOk());
    auto stale=id;stale.attempt=1;EXPECT_FALSE(batch.releaseFailedWork(0,stale).isOk());
    ASSERT_TRUE(batch.releaseFailedWork(0,id).isOk());
    ASSERT_TRUE(batch.releaseFailedWork(0,id).isOk());
    // Reconciliation must not detach or make the healthy control lane unready.
    EXPECT_TRUE(batch.waitReady(1,std::chrono::milliseconds(1)).isOk());
    id.attempt=1;ASSERT_TRUE(batch.fileEvent(1,id,Status::ok(),false).isOk());
    EXPECT_FALSE(batch.releaseFailedWork(0,id).isOk());
    EXPECT_TRUE(batch.fileEvent(1,id,Status::ok(),true).isOk());
}

TEST(DynamicFileQueueTest, TaperedQueueDrainsOddSizesAcrossLaneCounts) {
    auto f = tasks(1);
    f[0].chunkSize = 1ULL << 20;
    for (unsigned lanes : {2, 4, 6, 8}) {
        for (auto bytes : {256ULL<<20, (1ULL<<30)+1, (16ULL<<30)+1, 32ULL<<30, (97ULL<<30)+12345}) {
            f[0].totalSize = bytes;
            auto result = expandPersistentFileRanges(f, lanes, 2, true);
            ASSERT_TRUE(result.isOk());
            const auto count = result.value().size();
            // Scheduling may select a shorter unissued lease out of order.
            // Check identity and exact coverage independently of claim order.
            const auto& frozen = result.value();
            DynamicFileQueue q(frozen, lanes, 2, 4*lanes);
            std::vector<bool> seen(count);
            if (count == 4*lanes && lanes >= 4) ASSERT_TRUE(q.enableServiceAwareTail().isOk());
            std::uint64_t offset = 0;
            for (unsigned i=0; i<count; ++i) {
                unsigned lane = i % lanes;
                auto next = q.claim(lane);
                ASSERT_TRUE(next.isOk() && next.value());
                const auto id = next.value()->file;
                ASSERT_GE(id.rangeId, 1u);
                ASSERT_LE(id.rangeId, count);
                ASSERT_FALSE(seen[id.rangeId-1]);
                seen[id.rangeId-1] = true;
                ASSERT_TRUE(samePersistentRangeIdentity(id, frozen[id.rangeId-1]));
                ASSERT_TRUE(q.markInFlight(lane,id).isOk());
                ASSERT_TRUE(q.markCommitPending(lane,id).isOk());
                ASSERT_TRUE(q.complete(lane,id).isOk());
            }
            for (unsigned i=0; i<count; ++i) {
                ASSERT_TRUE(seen[i]);
                ASSERT_EQ(frozen[i].rangeOffset, offset);
                ASSERT_GT(frozen[i].rangeLength, 0u);
                offset += frozen[i].rangeLength;
            }
            EXPECT_EQ(offset, bytes);
            EXPECT_EQ(q.outstanding(), 0U);
        }
    }
}

TEST(DynamicFileQueueTest, TaperedRangesKeepIdentitiesAndDrainOnAvailableLanes) {
    auto f = tasks(1);
    f[0].totalSize = 16ULL << 30;
    f[0].chunkSize = 1ULL << 20;
    auto plan = expandPersistentFileRanges(f, 8, 2, true);
    ASSERT_TRUE(plan.isOk());
    auto& ranges = plan.value();
    ASSERT_EQ(ranges.size(), 32u);
    std::uint64_t offset = 0;
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        EXPECT_EQ(ranges[i].rangeOffset, offset);
        EXPECT_EQ(ranges[i].rangeId, i+1);
        EXPECT_EQ(ranges[i].rangeCount, ranges.size());
        EXPECT_EQ(ranges[i].rangeLength, (i < 8 ? 1280ULL : i < 16 ? 512ULL : 128ULL) << 20);
        offset += ranges[i].rangeLength;
    }
    EXPECT_EQ(offset, f[0].totalSize);
    DynamicFileQueue q(std::move(ranges), 8, 2, 16);
    for (unsigned i = 0; i < 32; ++i) {
        unsigned lane = i < 8 ? i : i%5;
        auto picked = q.claim(lane);
        ASSERT_TRUE(picked.isOk() && picked.value());
        const auto id = picked.value()->file;
        EXPECT_EQ(id.rangeId, i+1);
        ASSERT_TRUE(q.markInFlight(lane,id).isOk());
        ASSERT_TRUE(q.markCommitPending(lane,id).isOk());
        ASSERT_TRUE(q.complete(lane,id).isOk());
    }
    EXPECT_EQ(q.outstanding(), 0U);
    f[0].totalSize++;
    auto odd = expandPersistentFileRanges(f,8,2,true);
    ASSERT_TRUE(odd.isOk());
    EXPECT_EQ(odd.value().size(),32u);
}

TEST(DynamicFileQueueTest, SnapshotCanSeeDeliveryBeforeCommitWithoutChangingServiceChoice) {
    for (const bool complete : {false, true}) {
        auto f = tasks(1);
        f.front().totalSize = 25000000000ULL;
        f.front().chunkSize = 1U << 20;
        auto ranges = expandPersistentFileRanges(f, 8, 2, true);
        ASSERT_TRUE(ranges.isOk());
        DynamicFileQueue q(ranges.value(), 8, 2, 32);
        ASSERT_TRUE(q.enableServiceAwareTail(false, false, true).isOk());
        const auto start = WorkClock::now();
        for (unsigned i = 0; i < 8; ++i) {
            auto lease = q.claim(q.worker(i).value(), start);
            ASSERT_TRUE(lease.isOk() && lease.value());
            const auto work = *lease.value();
            ASSERT_TRUE(q.begin(work, start).isOk());
            // Deliberately disagree with completed-service speed.
            ASSERT_TRUE(q.observeDelivery(work, i == 4 ? 20 : 10));
            EXPECT_FALSE(q.observeDelivery(work, 12));
            if (i < 4 || (i == 4 && complete)) {
                const auto end = start+std::chrono::milliseconds(i == 4 ? 1500 : 1000);
                ASSERT_TRUE(q.awaitResult(work, end).isOk());
                ASSERT_TRUE(q.commit(work, end).isOk());
            }
        }
        // Without a returned result the fifth lane owns a further credit.
        // After commit its slow service can still pick the adjacent short
        // medium range even though its own ACK rate is the highest.
        auto next = q.claim(4);
        ASSERT_TRUE(next.isOk() && next.value());
        EXPECT_EQ(next.value()->file.rangeId, complete ? 10U : 9U);
    }
}

TEST(DynamicFileQueueTest, DeliveryOnlyCorroboratesSlowCompletedLongLeases) {
    for (int kind : {0,1,2}) {
        auto f=tasks(1);
        f[0].totalSize=25000000000ULL;
        f[0].chunkSize=1U<<20;
        auto ranges=expandPersistentFileRanges(f,8,2,true);
        ASSERT_TRUE(ranges.isOk());
        DynamicFileQueue q(ranges.value(),8,2,32);
        ASSERT_TRUE(q.enableServiceAwareTail(false,true).isOk());
        const auto start=WorkClock::now();
        std::vector<WorkLease> first;
        for (unsigned i=0;i<8;++i) {
            auto lease=q.claim(q.worker(i).value(),start);
            ASSERT_TRUE(lease.isOk() && lease.value());
            first.push_back(*lease.value());
            EXPECT_FALSE(q.observeDelivery(first.back(),1));
            ASSERT_TRUE(q.begin(first.back(),start).isOk());
        }
        ASSERT_LT(ranges.value()[9].rangeLength,ranges.value()[8].rangeLength);
        for (unsigned i=0;i<5;++i) {
            const auto& work=first[i];
            auto stale=work;
            ++stale.leaseId;
            EXPECT_FALSE(q.observeDelivery(stale,1));
            EXPECT_FALSE(q.observeDelivery(work,0));
            EXPECT_TRUE(q.observeDelivery(work,i==4 && kind!=0 ? 5 : 10));
            EXPECT_FALSE(q.observeDelivery(work,1));
            const auto end=start+std::chrono::milliseconds(i==4 && kind!=1 ? 1500 : 1000);
            ASSERT_TRUE(q.awaitResult(work,end).isOk());
            ASSERT_TRUE(q.commit(work,end).isOk());
            EXPECT_FALSE(q.observeDelivery(work,1));
        }
        auto next=q.claim(4);
        ASSERT_TRUE(next.isOk() && next.value());
        EXPECT_EQ(next.value()->file.rangeId,kind==2 ? 17U : 9U);
    }
}

TEST(DynamicFileQueueTest, ServiceTimeCanOnlyReorderUnclaimedTaperedWork) {
    for (bool adaptive : {false, true}) {
        auto f = tasks(1);
        f[0].totalSize = 16ULL << 30;
        f[0].chunkSize = 1U << 20;
        auto ranges = expandPersistentFileRanges(f, 8, 2, true);
        ASSERT_TRUE(ranges.isOk());
        DynamicFileQueue q(ranges.value(), 8, 2, 32);
        if (adaptive) ASSERT_TRUE(q.enableServiceAwareTail().isOk());
        const auto start = WorkClock::now();
        std::vector<WorkLease> first;
        for (unsigned i = 0; i < 8; ++i) {
            auto lease = q.claim(q.worker(i).value(), start);
            ASSERT_TRUE(lease.isOk() && lease.value());
            first.push_back(*lease.value());
            ASSERT_TRUE(q.begin(first.back(), start).isOk());
        }
        EXPECT_FALSE(q.enableServiceAwareTail().isOk());
        for (unsigned i = 0; i < 5; ++i) {
            const auto end = start + std::chrono::milliseconds(i == 4 ? 1500 : 1000);
            ASSERT_TRUE(q.awaitResult(first[i], end).isOk());
            ASSERT_TRUE(q.commit(first[i], end).isOk());
        }
        auto next = q.claim(4);
        ASSERT_TRUE(next.isOk() && next.value());
        EXPECT_EQ(next.value()->file.rangeId, adaptive ? 17U : 9U);
        const auto snapshot = q.tailStats();
        EXPECT_EQ(snapshot.enabled, adaptive);
        EXPECT_EQ(snapshot.changes, adaptive ? 1U : 0U);
        EXPECT_EQ(snapshot.bytes, adaptive ? next.value()->file.rangeLength : 0ULL);
        std::vector<bool> seen(33);
        auto finish = [&](const WorkLease& lease) {
            auto id = lease.file.rangeId;
            ASSERT_LT(id, seen.size());
            ASSERT_NE(id, 0u);
            ASSERT_FALSE(seen[id]);
            seen[id] = true;
            ASSERT_TRUE(samePersistentRangeIdentity(lease.file, ranges.value()[id-1]));
            ASSERT_TRUE(q.begin(lease).isOk());
            ASSERT_TRUE(q.awaitResult(lease).isOk());
            ASSERT_TRUE(q.commit(lease).isOk());
        };
        finish(*next.value());
        for (unsigned i = 0; i < 8; ++i) {
            seen[i+1] = true;
            if (i < 5) continue;
            ASSERT_TRUE(q.awaitResult(first[i]).isOk());
            ASSERT_TRUE(q.commit(first[i]).isOk());
        }
        while (true) {
            auto work = q.claim(1);
            ASSERT_TRUE(work.isOk());
            if (!work.value()) break;
            finish(*work.value());
        }
        EXPECT_EQ(std::count(seen.begin(), seen.end(), true), 32);
        EXPECT_EQ(q.outstanding(), 0U);
    }
    DynamicFileQueue ordinary(tasks(32), 8, 2, 32);
    EXPECT_FALSE(ordinary.enableServiceAwareTail().isOk());
}

TEST(DynamicFileQueueTest, ForecastReservesShortWorkAndGivesAtMostOneEarlySwap) {
    for (bool later : {false,true}) {
        auto f=tasks(1);
        f[0].totalSize=16ULL<<30;
        f[0].chunkSize=1U<<20;
        auto plan=expandPersistentFileRanges(f,8,2,true);
        ASSERT_TRUE(plan.isOk());
        DynamicFileQueue q(plan.value(),8,2,32);
        ASSERT_TRUE(q.enableServiceAwareTail(true).isOk());
        auto start=WorkClock::now();
        auto take = [&](unsigned i) {
            auto next=q.claim(q.worker(i).value(),start);
            EXPECT_TRUE(next.isOk() && next.value());
            return *next.value();
        };
        auto finish = [&](const WorkLease& job, int ms) {
            ASSERT_TRUE(q.begin(job,start).isOk());
            const auto t=start+std::chrono::milliseconds(ms);
            ASSERT_TRUE(q.awaitResult(job,t).isOk());
            ASSERT_TRUE(q.commit(job,t).isOk());
        };
        for (int i=0;i<8;++i) finish(take(i),i==7 ? 1500 : 1000);
        if (later) for (int i=0;i<6;++i) finish(take(i),400);
        const auto offered=take(7);
        EXPECT_EQ(offered.file.rangeId,later ? 17U : 9U);
        // A later medium sample can reverse the initial slow classification.
        finish(offered, later ? 100 : 400);
        const auto next=take(7);
        EXPECT_EQ(next.file.rangeId,later ? 16U : 10U);
        finish(next,400);
        unsigned count=later ? 16 : 10;
        while (count<32) {
            auto job=take(7);
            if (++count==32) EXPECT_EQ(job.file.rangeId,32U);
            finish(job,100);
        }
        EXPECT_EQ(q.outstanding(),0U);
    }
}

TEST(DynamicFileQueueTest, LargeTaperKeepsAllPartialTailBytesAndAlignedStarts) {
    for (const auto n : {25000000000ULL, 32000000000ULL, 17ULL << 30, (27ULL << 30) + 1, 32ULL << 30}) {
        auto f = tasks(1);
        f[0].totalSize = n;
        f[0].chunkSize = 1U << 20;
        auto plan = expandPersistentFileRanges(f, 8, 2, true);
        ASSERT_TRUE(plan.isOk());
        ASSERT_EQ(plan.value().size(), 32u);
        std::uint64_t pos = 0;
        for (const auto& r : plan.value()) {
            EXPECT_EQ(r.rangeOffset, pos);
            EXPECT_EQ(pos % (2U << 20), 0u);
            EXPECT_GT(r.rangeLength, 0u);
            pos += r.rangeLength;
        }
        EXPECT_EQ(pos, n);
        DynamicFileQueue q(plan.value(),8,2,32);
        EXPECT_TRUE(q.enableServiceAwareTail().isOk());
        auto ordinary = expandPersistentFileRanges(f, 8, 2, false);
        ASSERT_TRUE(ordinary.isOk());
        EXPECT_EQ(ordinary.value().size(),16u);
    }
}
