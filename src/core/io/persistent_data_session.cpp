#include "cpnetflux/core/io/persistent_data_session.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/tcp.h>
#include <netinet/in.h>

#include "cpnetflux/core/protocol/frame.h"
#include "cpnetflux/checkpoint/transfer_manifest.h"

namespace cpnetflux::core::io {

bool PersistentDataSession::safeRelativePath(const std::string& path) noexcept {
    if (path.empty() || path.size() > 4096 || path.front() == '/' ||
        path.find(char(0)) != std::string::npos || path.find('\\') != std::string::npos) {
        return false;
    }
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = path.find('/', start);
        const std::string part = path.substr(start, end == std::string::npos ? end : end - start);
        if (part.empty() || part == "." || part == "..") {
            return false;
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return true;
}

common::Status PersistentDataSession::begin(const protocol::FrameHeader& header,
                                             const std::string& relativePath,
                                             checksum::ChecksumAlgorithm checksumAlgorithm) {
    if (header.rangeId != 0) {
        return common::Status::invalidArgument("range FILE_BEGIN requires complete identity metadata");
    }
    PersistentFileIdentity identity;
    identity.fileId = header.streamId;
    identity.generation = header.chunkId;
    identity.totalSize = header.totalSize;
    identity.relativePath = relativePath;
    identity.checksumAlgorithm = checksumAlgorithm;
    return begin(header, identity);
}

common::Status PersistentDataSession::begin(const protocol::FrameHeader& header,
                                             const PersistentFileIdentity& identity) {
    if (active_) {
        return common::Status::runtimeError("persistent file already active");
    }
    const common::Status valid = protocol::validateFrameHeader(header, kMaxPayload);
    const std::uint64_t rangeEnd = identity.rangeId == 0 ? identity.totalSize :
        identity.rangeOffset + identity.rangeLength;
    if (!valid.isOk() || header.type != protocol::FrameType::FileBegin ||
        header.streamId != identity.fileId || header.chunkId != identity.generation ||
        header.rangeId != identity.rangeId || header.attempt != identity.attempt ||
        header.totalSize != identity.totalSize ||
        identity.fileId == 0 || identity.generation == 0 || identity.chunkSize == 0 ||
        identity.totalSize > static_cast<std::uint64_t>(INT64_MAX) ||
        (identity.checksumAlgorithm != checksum::ChecksumAlgorithm::None &&
         identity.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c) ||
        identity.rangeId != 0 && (identity.rangeLength == 0 || identity.rangeCount == 0 ||
                                  identity.rangeId > identity.rangeCount ||
                                  identity.rangeOffset > identity.totalSize ||
                                  identity.rangeLength > identity.totalSize - identity.rangeOffset) ||
        identity.rangeId == 0 && (identity.rangeOffset != 0 || identity.rangeLength != 0 ||
                                  identity.rangeCount != 0) ||
        rangeEnd > identity.totalSize || !safeRelativePath(identity.relativePath) ||
        (identity.rangeId == 0 &&
         (unordered_ ? (seenFiles_.contains(header.streamId) || seenGenerations_.contains(header.chunkId)) :
          (header.streamId <= lastFileId_ || header.chunkId <= lastGeneration_)))) {
        return common::Status::invalidArgument("invalid FILE_BEGIN identity or path");
    }
    if (identity.rangeId != 0) {
        const std::string key = std::to_string(identity.fileId) + ":" +
            std::to_string(identity.generation) + ":" + std::to_string(identity.rangeId) + ":" +
            std::to_string(identity.attempt);
        if (!seenRangeIdentities_.insert(key).second) {
            return common::Status::invalidArgument("duplicate persistent range identity");
        }
    } else {
        seenFiles_.insert(header.streamId);
        seenGenerations_.insert(header.chunkId);
    }
    sparse_ = false; missing_.clear(); missingIndex_ = 0;
    current_ = identity;
    checksumAlgorithm_ = identity.checksumAlgorithm;
    checksumComputer_ = checksum::ChecksumComputer(checksumAlgorithm_);
    receivedBytes_ = identity.rangeId == 0 ? 0 : identity.rangeOffset;
    active_ = true;
    lastFileId_ = std::max(lastFileId_, header.streamId);
    lastGeneration_ = std::max(lastGeneration_, header.chunkId);
    return common::Status::ok();
}

common::Status PersistentDataSession::setMissingRanges(
    const std::vector<core::chunk::CompletedRange>& missing) {
    if (!active_) return common::Status::invalidArgument("invalid sparse resume state");
    const auto begin=current_.rangeId ? current_.rangeOffset : 0;
    const auto end=current_.rangeId ? current_.rangeOffset+current_.rangeLength : current_.totalSize;
    std::uint64_t last = begin;
    for (const auto& r : missing) {
        if (r.begin < last || r.begin >= r.end || r.end > end)
            return common::Status::invalidArgument("invalid resume range mask");
        last = r.end;
    }
    sparse_ = true; missing_ = missing; missingIndex_ = 0;
    receivedBytes_ = missing.empty() ? end : missing[0].begin;
    return common::Status::ok();
}
common::Status PersistentDataSession::match(const protocol::FrameHeader& header) const {
    if (!active_ || header.streamId != current_.fileId || header.chunkId != current_.generation ||
        header.rangeId != current_.rangeId || header.attempt != current_.attempt ||
        header.totalSize != current_.totalSize) {
        return common::Status::invalidArgument("persistent file identity mismatch");
    }
    return common::Status::ok();
}

common::Status PersistentDataSession::data(const protocol::FrameHeader& header,
                                            std::size_t logicalBytes,
                                            const std::uint8_t* payload) {
    return acceptData(header, logicalBytes, payload, nullptr);
}

common::Status PersistentDataSession::dataWithChecksum(const protocol::FrameHeader& header,
                                                       std::size_t logicalBytes,
                                                       checksum::ChecksumValue verifiedChecksum) {
    return acceptData(header, logicalBytes, nullptr, &verifiedChecksum);
}

common::Status PersistentDataSession::acceptData(const protocol::FrameHeader& header,
                                                std::size_t logicalBytes,
                                                const std::uint8_t* payload,
                                                const checksum::ChecksumValue* verifiedChecksum) {
    const common::Status identity = match(header);
    if (!identity.isOk()) {
        return identity;
    }
    const std::uint64_t rangeEnd = current_.rangeId == 0 ? current_.totalSize :
        current_.rangeOffset + current_.rangeLength;
    if ((dataPayloadLimit_ != kMaxPayload && dataPayloadLimit_ != 262148) ||
        !protocol::validateFrameHeader(header, dataPayloadLimit_).isOk() ||
        (dataPayloadLimit_ > kMaxPayload && (logicalBytes > 262144 ||
            current_.chunkSize == 0 || logicalBytes > current_.chunkSize - header.offset % current_.chunkSize)) ||
        header.type != protocol::FrameType::Data || (header.flags & ~protocol::kDataCompressed) != 0 ||
        header.statusCode != protocol::FrameStatusCode::Ok ||
        header.offset != receivedBytes_ || logicalBytes == 0 || (header.flags == 0 && logicalBytes != header.payloadSize) ||
        (sparse_ && (missingIndex_ >= missing_.size() || logicalBytes > missing_[missingIndex_].end-receivedBytes_)) ||
        receivedBytes_ > rangeEnd || logicalBytes > rangeEnd - receivedBytes_) {
        return common::Status::invalidArgument("persistent DATA exceeds file boundary");
    }
    if (verifiedChecksum != nullptr) {
        if (checksumAlgorithm_ == checksum::ChecksumAlgorithm::None ||
            !checksumComputer_.combine(*verifiedChecksum, logicalBytes)) {
            return common::Status::invalidArgument("persistent DATA checksum algorithm mismatch");
        }
    } else {
        if (checksumAlgorithm_ != checksum::ChecksumAlgorithm::None && payload == nullptr)
            return common::Status::invalidArgument("persistent checksum payload missing");
        checksumComputer_.update(payload, logicalBytes);
    }
    receivedBytes_ += logicalBytes;
    if (sparse_ && receivedBytes_ == missing_[missingIndex_].end) {
        ++missingIndex_;
        receivedBytes_ = missingIndex_ == missing_.size()
            ? (current_.rangeId ? current_.rangeOffset+current_.rangeLength : current_.totalSize)
            : missing_[missingIndex_].begin;
    }
    return common::Status::ok();
}

common::Result<PersistentFileIdentity> PersistentDataSession::end(
    const protocol::FrameHeader& header, const std::uint8_t* digest, std::size_t digestSize) {
    const common::Status identity = match(header);
    if (!identity.isOk()) {
        return identity;
    }
    const std::uint64_t rangeEnd = current_.rangeId == 0 ? current_.totalSize :
        current_.rangeOffset + current_.rangeLength;
    const bool skipped = (header.flags & protocol::kRangeSkipped) != 0;
    if (!protocol::validateFrameHeader(header, 4).isOk() || header.type != protocol::FrameType::FileEnd ||
        header.offset != rangeEnd || (!skipped && receivedBytes_ != rangeEnd) ||
        (skipped && (digestSize != 0 ||
            (sparse_ ? !missing_.empty() : receivedBytes_ != current_.rangeOffset)))) {
        return common::Status::invalidArgument("persistent FILE_END is incomplete");
    }
    checksum::ChecksumValue expected{};
    if (!skipped) {
        expected = checksumComputer_.finalize();
        if (checksumAlgorithm_ != checksum::ChecksumAlgorithm::None) {
            if (digest == nullptr || digestSize != sizeof(std::uint32_t))
                return common::Status::invalidArgument("persistent FILE_END checksum missing");
            const std::uint32_t actual = (static_cast<std::uint32_t>(digest[0]) << 24U) |
                (static_cast<std::uint32_t>(digest[1]) << 16U) |
                (static_cast<std::uint32_t>(digest[2]) << 8U) | digest[3];
            if (actual != expected.value)
                return common::Status::invalidArgument("persistent FILE_END checksum mismatch");
        } else if (digestSize != 0) {
            return common::Status::invalidArgument("persistent FILE_END has unexpected checksum");
        }
    }
    PersistentFileIdentity completed = current_;
    completed.checksum = expected;
    active_ = false;
    current_ = {};
    receivedBytes_ = 0;
    checksumAlgorithm_ = checksum::ChecksumAlgorithm::None;
    return completed;
}

common::Status PersistentDataSession::fail(const protocol::FrameHeader& header,
                                           protocol::FrameStatusCode status) {
    const common::Status identity = match(header);
    if (!identity.isOk()) {
        return identity;
    }
    if (!protocol::validateFrameHeader(header, 0).isOk() ||
        header.type != protocol::FrameType::FileResult || header.statusCode != status ||
        status == protocol::FrameStatusCode::Ok) {
        return common::Status::invalidArgument("persistent FILE_RESULT is invalid");
    }
    active_ = false;
    current_ = {};
    receivedBytes_ = 0;
    return common::Status::ok();
}

}  // namespace cpnetflux::core::io


namespace cpnetflux::core::io {
namespace {
common::Status readHeader(FramedDataSocket* socket, protocol::FrameHeader* header,
                          std::uint32_t maxPayloadSize, HeaderLookahead* cached = nullptr,
                          TcpReadStats* stats = nullptr) {
    protocol::EncodedFrameHeader local{};
    auto& encoded = cached ? cached->bytes : local;
    const auto have = cached ? cached->used : 0;
    if (have > encoded.size() || (cached && (socket->tlsEnabled() || socket->transport() != DataTransport::Tcp)))
        return common::Status::invalidArgument("invalid TCP header lookahead");
    if (cached) cached->used = 0;
    auto status = socket->readAll(encoded.data() + have, encoded.size() - have, stats);
    if (!status.isOk()) return status;
    auto decoded = protocol::decodeFrameHeader(encoded);
    if (!decoded.isOk()) return decoded.status();
    auto limit = decoded.value().type == protocol::FrameType::Data
        ? std::min(maxPayloadSize, socket->dataPayloadLimit())
        : std::min(maxPayloadSize, PersistentDataSession::kMaxPayload);
    if (decoded.value().type == protocol::FrameType::FileBegin) limit = std::min(limit,8192U);
    status = protocol::validateFrameHeader(decoded.value(), limit);
    if (status.isOk() && socket->dataPayloadLimit() > PersistentDataSession::kMaxPayload &&
        decoded.value().type == protocol::FrameType::Data &&
        decoded.value().flags != protocol::kDataChecksum)
        return common::Status::invalidArgument("large DATA requires uncompressed CRC32C");
    if (!status.isOk()) return status;
    *header = decoded.value();
    return common::Status::ok();
}
common::Status validateHeaderForPayload(FramedDataSocket* socket, const protocol::FrameHeader& header,
                                       std::uint32_t maxPayloadSize) {
    if (!socket || !socket->valid() || maxPayloadSize > socket->dataPayloadLimit())
        return common::Status::invalidArgument("invalid persistent input");
    auto limit = header.type == protocol::FrameType::Data
        ? std::min(maxPayloadSize, socket->dataPayloadLimit())
        : std::min(maxPayloadSize, PersistentDataSession::kMaxPayload);
    if (header.type == protocol::FrameType::FileBegin) limit = std::min(limit, 8192U);
    auto status = protocol::validateFrameHeader(header, limit);
    if (status.isOk() && socket->dataPayloadLimit() > PersistentDataSession::kMaxPayload &&
        header.type == protocol::FrameType::Data && header.flags != protocol::kDataChecksum)
        return common::Status::invalidArgument("large DATA requires uncompressed CRC32C");
    return status;
}
}

common::Status PersistentDataSession::writeFrame(FramedDataSocket* socket,
                                                  protocol::FrameHeader header,
                                                  const std::uint8_t* payload,
                                                  std::size_t length) {
    return writeFrame(socket, header, nullptr, 0, payload, length);
}

common::Status PersistentDataSession::writeFrame(FramedDataSocket* socket,
                                                  protocol::FrameHeader header,
                                                  const std::uint8_t* prefix,
                                                  std::size_t prefixLength,
                                                  const std::uint8_t* payload,
                                                  std::size_t length) {
    const auto limit = socket && header.type == protocol::FrameType::Data
        ? socket->dataPayloadLimit() : kMaxPayload;
    if (socket == nullptr || !socket->valid() || prefixLength > limit ||
        length > limit - prefixLength ||
        (prefixLength != 0 && prefix == nullptr) ||
        (length != 0 && payload == nullptr)) {
        return common::Status::invalidArgument("invalid persistent frame output");
    }
    header.payloadSize = static_cast<std::uint32_t>(prefixLength + length);
    auto valid = protocol::validateFrameHeader(header, limit);
    if (!valid.isOk()) return valid;
    const auto encoded = protocol::encodeFrameHeader(header);
    if (prefixLength == 0 && socket->tlsEnabled()) {
        // Preserve the existing single TLS write for these small metadata frames.
        std::vector<std::uint8_t> bytes(encoded.begin(), encoded.end());
        if (length != 0) bytes.insert(bytes.end(), payload, payload + length);
        return socket->writeAll(bytes.data(), bytes.size());
    }
    return socket->writeFrame(encoded.data(), encoded.size(), prefix, prefixLength,
                              payload, length);
}

common::Status PersistentDataSession::writeBegin(FramedDataSocket* socket,
                                                  const PersistentFileIdentity& identity, bool resume) {
    if (identity.fileId == 0 || identity.generation == 0 || !safeRelativePath(identity.relativePath) ||
        (identity.checksumAlgorithm != checksum::ChecksumAlgorithm::None &&
         identity.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c) ||
        !checkpoint::isValidTransferId(identity.transferId) || identity.transferId.size() > 128 ||
        identity.totalSize > static_cast<std::uint64_t>(INT64_MAX)) {
        return common::Status::invalidArgument("invalid persistent file identity");
    }
    protocol::FrameHeader header;
    header.type = protocol::FrameType::FileBegin;
    if (resume) header.flags = protocol::kFileResume;
    header.streamId = identity.fileId;
    header.chunkId = identity.generation;
    header.rangeId = identity.rangeId;
    header.attempt = identity.attempt;
    header.totalSize = identity.totalSize;
    protocol::FileBeginMetadata metadata;
    metadata.transferId = identity.transferId;
    metadata.totalSize = identity.totalSize;
    metadata.chunkSize = identity.chunkSize;
    metadata.checksumAlgorithm = identity.checksumAlgorithm;
    metadata.sourcePath = identity.relativePath;
    metadata.rangeId = identity.rangeId;
    metadata.rangeOffset = identity.rangeOffset;
    metadata.rangeLength = identity.rangeLength;
    metadata.rangeCount = identity.rangeCount;
    metadata.attempt = identity.attempt;
    auto encoded = protocol::encodeFileBeginMetadata(metadata);
    if (!encoded.isOk()) return encoded.status();
    auto bytes = std::move(encoded.value());
    if (identity.mtimeUnixSeconds < 0 || bytes.size() > 8184)
        return common::Status::invalidArgument("invalid persistent metadata");
    for (int shift = 56; shift >= 0; shift -= 8)
        bytes.push_back(static_cast<std::uint8_t>(static_cast<std::uint64_t>(identity.mtimeUnixSeconds) >> shift));
    return writeFrame(socket, header, bytes.data(), bytes.size());
}

common::Status PersistentDataSession::writeData(FramedDataSocket* socket,
                                                 const PersistentFileIdentity& identity,
                                                 std::uint64_t offset,
                                                 const std::uint8_t* payload,
                                                 std::size_t length) {
    if (identity.fileId == 0 || identity.generation == 0 || (payload == nullptr && length != 0) ||
        length == 0 || !socket || length > socket->dataPayloadLimit() -
            (identity.checksumAlgorithm == checksum::ChecksumAlgorithm::None ? 0 : 4) ||
        (socket->dataPayloadLimit() > kMaxPayload &&
            (identity.checksumAlgorithm != checksum::ChecksumAlgorithm::Crc32c ||
             identity.chunkSize != 1048576 || length > identity.chunkSize - offset % identity.chunkSize)) ||
        (identity.rangeId != 0 && (identity.rangeLength == 0 || offset < identity.rangeOffset ||
            offset > identity.rangeOffset + identity.rangeLength ||
            length > identity.rangeOffset + identity.rangeLength - offset)) ||
        (identity.rangeId == 0 && (offset > identity.totalSize || length > identity.totalSize - offset))) {
        return common::Status::invalidArgument("invalid persistent data range");
    }
    protocol::FrameHeader header;
    header.type = protocol::FrameType::Data;
    header.streamId = identity.fileId;
    header.chunkId = identity.generation;
    header.rangeId = identity.rangeId;
    header.attempt = identity.attempt;
    header.offset = offset;
    header.totalSize = identity.totalSize;
    if (identity.checksumAlgorithm != checksum::ChecksumAlgorithm::None) {
        checksum::ChecksumComputer checksum(identity.checksumAlgorithm);
        checksum.update(payload, length);
        const auto value = checksum.finalize().value;
        const std::array<std::uint8_t, 4> prefix{
            static_cast<std::uint8_t>(value >> 24U), static_cast<std::uint8_t>(value >> 16U),
            static_cast<std::uint8_t>(value >> 8U), static_cast<std::uint8_t>(value)};
        header.flags = protocol::kDataChecksum;
        return writeFrame(socket, header, prefix.data(), prefix.size(), payload, length);
    }
    return writeFrame(socket, header, payload, length);
}

common::Status PersistentDataSession::writeEnd(FramedDataSocket* socket,
                                                const PersistentFileIdentity& identity,
                                                checksum::ChecksumValue checksum, bool skipped) {
    const std::uint64_t rangeEnd = identity.rangeId == 0 ? identity.totalSize :
        identity.rangeOffset + identity.rangeLength;
    if (skipped) {
        if (checksum.algorithm != checksum::ChecksumAlgorithm::None)
            return common::Status::invalidArgument("only a range can be skipped");
    } else if (checksum.algorithm != identity.checksumAlgorithm) {
        return common::Status::invalidArgument("persistent FILE_END checksum algorithm mismatch");
    }
    protocol::FrameHeader header;
    header.type = protocol::FrameType::FileEnd;
    header.streamId = identity.fileId;
    header.chunkId = identity.generation;
    header.rangeId = identity.rangeId;
    header.attempt = identity.attempt;
    header.totalSize = identity.totalSize;
    header.offset = rangeEnd;
    if (skipped) header.flags = protocol::kRangeSkipped;
    std::uint8_t digest[4]{};
    std::size_t digestSize = 0;
    if (!skipped && checksum.algorithm != checksum::ChecksumAlgorithm::None) {
        digest[0] = static_cast<std::uint8_t>(checksum.value >> 24U);
        digest[1] = static_cast<std::uint8_t>(checksum.value >> 16U);
        digest[2] = static_cast<std::uint8_t>(checksum.value >> 8U);
        digest[3] = static_cast<std::uint8_t>(checksum.value);
        digestSize = sizeof(digest);
    }
    return writeFrame(socket, header, digest, digestSize);
}

common::Status PersistentDataSession::writeResumeResponse(
    FramedDataSocket* socket, const PersistentFileIdentity& identity,
    const std::vector<core::chunk::CompletedRange>& missingRanges, protocol::FrameStatusCode statusCode) {
    constexpr std::size_t maxRangesPerPage = (kMaxPayload - 16) / 16;
    constexpr std::uint32_t maxPages = 1U << 20;
    std::vector<core::chunk::CompletedRange> normalized;
    auto maskStatus = common::Status::ok();
    const auto begin = identity.rangeId ? identity.rangeOffset : 0;
    auto end = identity.totalSize;
    if (identity.rangeId) {
        if (begin > end || identity.rangeLength > end - begin)
            maskStatus = common::Status::invalidArgument("resume mask has invalid range bounds");
        else end = begin + identity.rangeLength;
    }
    if (statusCode != protocol::FrameStatusCode::Ok) {
        maskStatus = common::Status::invalidArgument("resume response carries a non-success status");
    } else if (maskStatus.isOk()) {
        normalized.reserve(missingRanges.size());
        std::uint64_t last = begin;
        for (const auto& range : missingRanges) {
            if (range.begin < last || range.begin >= range.end || range.end > end) {
                maskStatus = common::Status::invalidArgument("resume mask exceeds claimed range");
                break;
            }
            if (!normalized.empty() && range.begin == normalized.back().end)
                normalized.back().end = range.end;
            else
                normalized.push_back(range);
            last = range.end;
        }
    }
    if (!maskStatus.isOk()) { normalized.clear(); statusCode = protocol::FrameStatusCode::InvalidFrame; }
    const auto pageCountSize = std::max<std::size_t>(1, (normalized.size() + maxRangesPerPage - 1) / maxRangesPerPage);
    if (pageCountSize > maxPages) return common::Status::invalidArgument("resume mask exceeds bounded page count");
    const auto pageCount = static_cast<std::uint32_t>(pageCountSize);
    for (std::uint32_t pageIndex = 0; pageIndex < pageCount; ++pageIndex) {
        const auto first = static_cast<std::size_t>(pageIndex) * maxRangesPerPage;
        const auto last = std::min(normalized.size(), first + maxRangesPerPage);
        protocol::ResumeResponsePayload payload;
        payload.statusCode = statusCode; payload.pageIndex = pageIndex; payload.pageCount = pageCount;
        if (first < last) payload.missingRanges.assign(normalized.begin() + first, normalized.begin() + last);
        auto encoded = protocol::encodeResumeResponsePayload(payload);
        if (!encoded.isOk()) return encoded.status();
        protocol::FrameHeader header;
        header.type = protocol::FrameType::ResumeResponse; header.streamId = identity.fileId;
        header.chunkId = identity.generation; header.rangeId = identity.rangeId; header.attempt = identity.attempt; header.totalSize = identity.totalSize;
        const auto written = writeFrame(socket, header, encoded.value().data(), encoded.value().size());
        if (!written.isOk()) return written;
    }
    return maskStatus;
}

common::Result<protocol::ResumeResponsePayload> PersistentDataSession::readResumeResponse(
    FramedDataSocket* socket, const PersistentFileIdentity& identity) {
    constexpr std::uint32_t maxPages = 1U << 20;
    protocol::ResumeResponsePayload combined;
    const auto begin = identity.rangeId ? identity.rangeOffset : 0;
    const auto end = identity.rangeId ? identity.rangeOffset + identity.rangeLength : identity.totalSize;
    for (std::uint32_t expectedPage = 0;; ++expectedPage) {
        auto frame = readNext(socket, kMaxPayload);
        if (!frame.isOk()) return frame.status();
        const auto& header = frame.value().header;
        if (header.type != protocol::FrameType::ResumeResponse || header.streamId != identity.fileId || header.chunkId != identity.generation || header.rangeId != identity.rangeId || header.attempt != identity.attempt || header.totalSize != identity.totalSize)
            return common::Status::invalidArgument("persistent range resume identity mismatch");
        auto decoded = protocol::decodeResumeResponsePayload(frame.value().payload.data(), frame.value().payload.size());
        if (!decoded.isOk()) return decoded.status();
        const auto& page = decoded.value();
        if (page.pageCount == 0 || page.pageCount > maxPages || page.pageIndex != expectedPage)
            return common::Status::invalidArgument("invalid resume response page sequence");
        if (expectedPage == 0) {
            combined.statusCode = page.statusCode; combined.pageCount = page.pageCount; combined.pageIndex = 0;
            if (page.statusCode != protocol::FrameStatusCode::Ok && page.pageCount != 1) return common::Status::invalidArgument("error resume response must be a single page");
        } else if (page.statusCode != combined.statusCode || page.pageCount != combined.pageCount) return common::Status::invalidArgument("inconsistent resume response pages");
        for (const auto& range : page.missingRanges) {
            if (range.begin < begin || range.begin >= range.end || range.end > end || (!combined.missingRanges.empty() && range.begin <= combined.missingRanges.back().end))
                return common::Status::invalidArgument("resume mask exceeds claimed range");
            combined.missingRanges.push_back(range);
        }
        if (expectedPage + 1 == page.pageCount) return combined;
    }
}

common::Status PersistentDataSession::writeResult(FramedDataSocket* socket,
                                                   const PersistentFileIdentity& identity,
                                                   protocol::FrameStatusCode statusCode) {
    protocol::FrameHeader header;
    header.type = protocol::FrameType::FileResult;
    header.streamId = identity.fileId;
    header.chunkId = identity.generation;
    header.rangeId = identity.rangeId;
    header.attempt = identity.attempt;
    header.totalSize = identity.totalSize;
    header.statusCode = statusCode;
    return writeFrame(socket, header, nullptr, 0);
}

common::Result<PersistentFrame> PersistentDataSession::readNext(FramedDataSocket* socket,
                                                                  std::uint32_t maxPayloadSize) {
    PersistentFrame frame;
    const auto status = readNext(socket, maxPayloadSize, &frame);
    if (!status.isOk()) return status;
    return frame;
}

common::Status PersistentDataSession::readNext(FramedDataSocket* socket,
                                               std::uint32_t maxPayloadSize,
                                               PersistentFrame* frame) {
    if (!frame) return common::Status::invalidArgument("missing persistent frame");
    frame->header = {};
    const auto fail = [&](common::Status status) {
        frame->payload.clear();
        return status;
    };
    if (!socket || !socket->valid() || maxPayloadSize > socket->dataPayloadLimit())
        return fail(common::Status::invalidArgument("invalid persistent input"));
    protocol::FrameHeader header;
    auto status = readHeader(socket, &header, maxPayloadSize);
    if (!status.isOk()) return fail(status);
    if (header.payloadSize > frame->payload.capacity()) {
        // Exact growth prevents vector::resize doubling capacity beyond the wire
        // bound. Repeated full DATA frames neither allocate nor value-initialize.
        std::vector<std::uint8_t>(header.payloadSize).swap(frame->payload);
    } else {
        frame->payload.resize(header.payloadSize);
    }
    if (!frame->payload.empty()) {
        status = socket->readAll(frame->payload.data(), frame->payload.size());
        if (!status.isOk()) return fail(status);
    }
    frame->header = header; // Publish only a complete, validated frame.
    return common::Status::ok();
}
common::Status PersistentDataSession::readNextHeader(FramedDataSocket* socket,
                                                       std::uint32_t maxPayloadSize,
                                                       protocol::FrameHeader* header,
                                                       HeaderLookahead* cached, TcpReadStats* stats) {
    if (!header) return common::Status::invalidArgument("missing persistent frame header");
    *header = {};
    if (!socket || !socket->valid() || maxPayloadSize > socket->dataPayloadLimit())
        return common::Status::invalidArgument("invalid persistent input");
    return readHeader(socket, header, maxPayloadSize, cached, stats);
}

common::Status PersistentDataSession::readPayload(FramedDataSocket* socket,
                                                   const protocol::FrameHeader& header,
                                                   std::uint32_t maxPayloadSize,
                                                   PersistentFrame* frame) {
    if (!frame) return common::Status::invalidArgument("missing persistent frame");
    frame->header = {};
    const auto fail = [&](common::Status status) {
        frame->payload.clear();
        return status;
    };
    auto status = validateHeaderForPayload(socket, header, maxPayloadSize);
    if (!status.isOk()) return fail(status);
    if (header.payloadSize > frame->payload.capacity())
        std::vector<std::uint8_t>(header.payloadSize).swap(frame->payload);
    else
        frame->payload.resize(header.payloadSize);
    if (!frame->payload.empty()) {
        status = socket->readAll(frame->payload.data(), frame->payload.size());
        if (!status.isOk()) return fail(status);
    }
    frame->header = header;
    return common::Status::ok();
}

common::Status PersistentDataSession::readDataPayloadInto(FramedDataSocket* socket,
                                                           const protocol::FrameHeader& header,
                                                           std::uint8_t* logicalPayload,
                                                           std::size_t logicalLength,
                                                           std::uint32_t* expectedChecksum,
                                                           bool waitForFrame,
                                                           HeaderLookahead* next, TcpReadStats* stats) {
    if (!socket || !socket->valid() || socket->tlsEnabled() ||
        socket->transport() != DataTransport::Tcp)
        return common::Status::invalidArgument("direct DATA receive requires plain TCP");
    if (!expectedChecksum || !logicalPayload || !logicalLength ||
        logicalLength > UINT32_MAX - 4 || header.payloadSize != logicalLength + 4 ||
        header.type != protocol::FrameType::Data || header.flags != protocol::kDataChecksum)
        return common::Status::invalidArgument("invalid direct DATA receive spans");
    const auto valid = validateHeaderForPayload(socket, header, socket->dataPayloadLimit());
    if (!valid.isOk()) return valid;
    std::uint8_t prefix[4]{};
    auto status = socket->readAllV(prefix, sizeof(prefix), logicalPayload, logicalLength, waitForFrame, next, stats);
    if (!status.isOk()) return status;
    *expectedChecksum = (static_cast<std::uint32_t>(prefix[0]) << 24) |
        (static_cast<std::uint32_t>(prefix[1]) << 16) |
        (static_cast<std::uint32_t>(prefix[2]) << 8) | prefix[3];
    return common::Status::ok();
}

common::Result<checksum::ChecksumValue> PersistentDataSession::verifyDataPayloadChecksum(
    const std::uint8_t* logicalPayload, std::size_t logicalLength, std::uint32_t expectedChecksum) {
    if (!logicalPayload || !logicalLength)
        return common::Status::invalidArgument("invalid direct DATA checksum input");
    checksum::ChecksumComputer checksum(checksum::ChecksumAlgorithm::Crc32c);
    checksum.update(logicalPayload, logicalLength);
    const auto actualChecksum = checksum.finalize().value;
    if (actualChecksum != expectedChecksum)
        return common::Status::invalidArgument("DATA checksum mismatch before write");
    return checksum::ChecksumValue{checksum::ChecksumAlgorithm::Crc32c, actualChecksum};
}

common::Result<PersistentFileIdentity> PersistentDataSession::decodeBegin(const PersistentFrame& frame) {
    if (!protocol::validateFrameHeader(frame.header, 8192).isOk() ||
        frame.header.type != protocol::FrameType::FileBegin || frame.payload.size() < 8 ||
        frame.payload.size() > 8192 || frame.payload.size() != frame.header.payloadSize)
        return common::Status::invalidArgument("invalid FILE_BEGIN metadata");
    auto metadata = protocol::decodeFileBeginMetadata(frame.payload.data(), frame.payload.size() - 8);
    if (!metadata.isOk()) return metadata.status();
    const auto& m = metadata.value();
    if (m.mode != protocol::SessionMode::New ||
        m.totalSize != frame.header.totalSize || m.totalSize > static_cast<std::uint64_t>(INT64_MAX) ||
        m.rangeId != frame.header.rangeId || m.attempt != frame.header.attempt ||
        !safeRelativePath(m.sourcePath) ||
        !checkpoint::isValidTransferId(m.transferId) || m.transferId.size() > 128)
        return common::Status::invalidArgument("unsupported FILE_BEGIN metadata");
    std::uint64_t mtime = 0;
    for (std::size_t i = frame.payload.size() - 8; i < frame.payload.size(); ++i)
        mtime = (mtime << 8) | frame.payload[i];
    if (mtime > static_cast<std::uint64_t>(INT64_MAX))
        return common::Status::invalidArgument("invalid persistent mtime");
    return PersistentFileIdentity{frame.header.streamId, frame.header.chunkId, m.totalSize,
                                  m.sourcePath, m.transferId, m.chunkSize, static_cast<std::int64_t>(mtime),
                                  m.checksumAlgorithm, {}, m.rangeId, m.rangeOffset, m.rangeLength,
                                  m.rangeCount, m.attempt};
}

common::Result<protocol::FrameStatusCode> PersistentDataSession::readResult(
    FramedDataSocket* socket, const PersistentFileIdentity& identity) {
    auto frame = readNext(socket, 0);
    if (!frame.isOk()) return frame.status();
    const auto& h = frame.value().header;
    if (h.type != protocol::FrameType::FileResult || h.streamId != identity.fileId ||
        h.chunkId != identity.generation || h.rangeId != identity.rangeId ||
        h.attempt != identity.attempt || h.totalSize != identity.totalSize)
        return common::Status::invalidArgument("FILE_RESULT identity mismatch");
    return h.statusCode;
}

common::Status PersistentDataSession::writeDirectoryEnd(FramedDataSocket* socket, std::uint64_t count) {
    protocol::FrameHeader header;
    header.type = protocol::FrameType::DirectoryEnd;
    header.totalSize = count;
    return writeFrame(socket, header, nullptr, 0);
}

common::Status PersistentDataSession::setTimeout(FramedDataSocket* socket, int seconds) {
    if (!socket || !socket->valid() || seconds < 1 || seconds > 3600)
        return common::Status::invalidArgument("invalid persistent timeout");
    if (socket->transport() == DataTransport::Rdma) return common::Status::ok();
    timeval timeout{seconds, 0};
    if (::setsockopt(socket->fd(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        ::setsockopt(socket->fd(), SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0)
        return common::Status::runtimeError("persistent socket timeout configuration failed");
    sockaddr_storage address{};
    socklen_t length = sizeof(address);
    if (::getsockname(socket->fd(), reinterpret_cast<sockaddr*>(&address), &length) != 0)
        return common::Status::runtimeError("persistent socket address lookup failed");
    if (address.ss_family == AF_INET || address.ss_family == AF_INET6) {
        int enabled = 1;
        if (::setsockopt(socket->fd(), IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) != 0)
            return common::Status::runtimeError("persistent TCP_NODELAY configuration failed");
    }
    return common::Status::ok();
}

}  // namespace cpnetflux::core::io
