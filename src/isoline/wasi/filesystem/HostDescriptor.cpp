// SPDX-License-Identifier: Apache-2.0
// wasi:filesystem's descriptor I/O and metadata (P14a Task 14), and its preopens.
#include <isoline/wasi/filesystem/HostDescriptor.hpp>

#include <array>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/WasiContext.hpp>

namespace isoline::wasi::filesystem
{

namespace
{
    /// The failure of a call the host had no memory for.
    [[nodiscard]] isoline::api::HostFailure outOfMemory() noexcept
    {
        return hostFailure(WasiHostFailure::HostMemoryExhausted);
    }

    /// The failure of a call whose stream or future the store refused.
    [[nodiscard]] isoline::api::HostFailure endRefused() noexcept
    {
        return hostFailure(WasiHostFailure::HostEndRefused);
    }

    /// A result of nothing, or @p result's error.
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, ErrorCode>> unitOf(
        core::fs::FsResult<void> const& result)
    {
        if (!result)
            return std::expected<typed::Unit, ErrorCode> { std::unexpect, fsErrorOf(result.error()) };
        return std::expected<typed::Unit, ErrorCode> { typed::Unit {} };
    }

    /// What the pump of a file's stream counts against.
    [[nodiscard]] PumpBudget<ErrorCode> budgetOf(typed::HostCall& call)
    {
        return PumpBudget<ErrorCode> { .bytes = call.state<WasiContext>().streamBytes(),
                                       .refused = fsErrorOf(core::fs::FsErrorCode::InsufficientMemory) };
    }

    /// The largest offset a file can have: POSIX's `off_t` and Windows' `LARGE_INTEGER` are signed 64-bit.
    constexpr auto MaxFileOffset = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

    /// The error of a descriptor that is not one the call can act on: POSIX's `EBADF`.
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, ErrorCode>> badDescriptor()
    {
        return std::expected<typed::Unit, ErrorCode> { std::unexpect,
                                                       fsErrorOf(core::fs::FsErrorCode::BadDescriptor) };
    }

    /// One row of DescriptorTypeRows.
    struct DescriptorTypeRow
    {
        core::fs::DescriptorType from = core::fs::DescriptorType::Unknown; ///< core-cpp's; the row's index.
        std::size_t to = 0; ///< The case of WIT's descriptor-type.
    };

    /// Every core::fs::DescriptorType, one row each, in enumerator order: Unknown is `other` (7).
    constexpr auto DescriptorTypeRows = std::to_array<DescriptorTypeRow>({
        { .from = core::fs::DescriptorType::Unknown, .to = 7 },
        { .from = core::fs::DescriptorType::BlockDevice, .to = 0 },
        { .from = core::fs::DescriptorType::CharacterDevice, .to = 1 },
        { .from = core::fs::DescriptorType::Directory, .to = 2 },
        { .from = core::fs::DescriptorType::Fifo, .to = 3 },
        { .from = core::fs::DescriptorType::SymbolicLink, .to = 4 },
        { .from = core::fs::DescriptorType::RegularFile, .to = 5 },
        { .from = core::fs::DescriptorType::Socket, .to = 6 },
    });
    static_assert(meta::firstMisplacedRow<core::fs::DescriptorType::Socket>(DescriptorTypeRows,
                                                                            &DescriptorTypeRow::from)
                      == meta::NoMisplacedRow,
                  "DescriptorTypeRows must hold one row per DescriptorType, at the index of its enumerator");

    /// The descriptor-type of case @p Index.
    template <std::size_t Index>
    [[nodiscard]] types::DescriptorType typeCase()
    {
        return types::DescriptorType { std::in_place_index<Index>,
                                       std::variant_alternative_t<Index, types::DescriptorType> {} };
    }

    /// One row of FlagRows: a flag of core-cpp's and its WIT bit.
    struct FlagRow
    {
        core::fs::DescriptorFlags core = core::fs::DescriptorFlags::None; ///< core-cpp's flag.
        uint32_t wit = 0;                                                 ///< WIT's bit.
    };

    /// Every descriptor flag, in both spellings.
    constexpr auto FlagRows = std::to_array<FlagRow>({
        { .core = core::fs::DescriptorFlags::Read, .wit = types::DescriptorFlags::Read },
        { .core = core::fs::DescriptorFlags::Write, .wit = types::DescriptorFlags::Write },
        { .core = core::fs::DescriptorFlags::FileIntegritySync,
          .wit = types::DescriptorFlags::FileIntegritySync },
        { .core = core::fs::DescriptorFlags::DataIntegritySync,
          .wit = types::DescriptorFlags::DataIntegritySync },
        { .core = core::fs::DescriptorFlags::RequestedWriteSync,
          .wit = types::DescriptorFlags::RequestedWriteSync },
        { .core = core::fs::DescriptorFlags::MutateDirectory,
          .wit = types::DescriptorFlags::MutateDirectory },
    });

    /// @p time as WIT's instant.
    [[nodiscard]] types::Instant instantOf(core::fs::FileTime time) noexcept
    {
        return types::Instant { .seconds = time.seconds, .nanoseconds = time.nanoseconds };
    }

    /// WIT's advice @p advice as core-cpp's: the two enums' enumerators are in one order.
    [[nodiscard]] core::fs::Advice adviceOf(types::Advice advice) noexcept
    {
        return static_cast<core::fs::Advice>(std::to_underlying(advice));
    }
    static_assert(std::to_underlying(types::Advice::NoReuse) == std::to_underlying(core::fs::Advice::NoReuse)
                      && std::to_underlying(types::Advice::WillNeed)
                             == std::to_underlying(core::fs::Advice::WillNeed),
                  "WIT's advice and core::fs::Advice must list their enumerators in one order");
} // namespace

DescriptorEnvironment descriptorEnvironment(WasiServices const& services,
                                            WasiLimits const& limits,
                                            generated::ResourceTypes const& types) noexcept
{
    return DescriptorEnvironment {
        .loop = &services.loop, .limits = limits, .types = &types, .pathPolicy = &services.pathPolicy
    };
}

core::async::Task<std::expected<ByteChunk, ErrorCode>> FileSource::read(std::size_t maxBytes)
{
    // read-via-stream is `pread`, which refuses an offset its signed `off_t` cannot hold (`EINVAL`): the
    // stream ends with `invalid` rather than reading nothing.
    if (_offset > MaxFileOffset)
        co_return std::unexpected { fsErrorOf(core::fs::FsErrorCode::Invalid) };
    auto chunk = co_await _descriptor->read(maxBytes, _offset);
    if (!chunk)
        co_return std::unexpected { fsErrorOf(chunk.error()) };
    _offset += chunk->bytes.size();
    // Before the bytes move: a chunk that was moved from is empty, and would end every stream.
    auto const end = chunk->end == core::fs::StreamEnd::Reached || chunk->bytes.empty() ? ChunkEnd::Reached
                                                                                        : ChunkEnd::More;
    co_return ByteChunk { .bytes = std::move(chunk->bytes), .end = end };
}

core::async::Task<std::expected<std::size_t, ErrorCode>> FileSink::write(HeldBytes chunk)
{
    auto written = _mode == FileWrite::Append ? co_await _descriptor->append(std::move(chunk.bytes))
                                              : co_await _descriptor->write(std::move(chunk.bytes), _offset);
    if (!written)
        co_return std::unexpected { fsErrorOf(written.error()) };
    _offset += *written;
    co_return *written;
}

core::async::Task<std::expected<void, ErrorCode>> FileSink::finish()
{
    co_return std::expected<void, ErrorCode> {};
}

types::DescriptorType descriptorTypeOf(core::fs::DescriptorType type)
{
    using Maker = types::DescriptorType (*)();
    static constexpr auto Makers = std::to_array<Maker>({ &typeCase<0>,
                                                          &typeCase<1>,
                                                          &typeCase<2>,
                                                          &typeCase<3>,
                                                          &typeCase<4>,
                                                          &typeCase<5>,
                                                          &typeCase<6>,
                                                          &typeCase<7> });
    static_assert(Makers.size() == std::variant_size_v<types::DescriptorType>);
    auto const index = static_cast<std::size_t>(type);
    return Makers.at(index < DescriptorTypeRows.size() ? DescriptorTypeRows.at(index).to : 7)();
}

types::DescriptorFlags descriptorFlagsOf(core::fs::DescriptorFlags flags) noexcept
{
    auto bits = uint32_t { 0 };
    for (auto const& row: FlagRows)
        if (core::fs::hasFlag(flags, row.core))
            bits |= row.wit;
    return types::DescriptorFlags { .bits = bits };
}

core::fs::DescriptorFlags coreDescriptorFlagsOf(types::DescriptorFlags flags) noexcept
{
    auto result = core::fs::DescriptorFlags::None;
    for (auto const& row: FlagRows)
        if ((flags.bits & row.wit) != 0)
            result = result | row.core;
    return result;
}

types::DescriptorStat descriptorStatOf(core::fs::DescriptorStat const& stat)
{
    return types::DescriptorStat { .type = descriptorTypeOf(stat.type),
                                   .linkCount = stat.linkCount,
                                   .size = stat.size,
                                   .dataAccessTimestamp = stat.accessed.transform(instantOf),
                                   .dataModificationTimestamp = stat.modified.transform(instantOf),
                                   .statusChangeTimestamp = stat.statusChanged.transform(instantOf) };
}

core::fs::NewTimestamp newTimestampOf(types::NewTimestamp const& timestamp) noexcept
{
    switch (timestamp.index())
    {
        case 0: return core::fs::NoChange {};
        case 1: return core::fs::SetToNow {};
        default: break;
    }
    auto const instant = std::get<2>(timestamp).value;
    return core::fs::FileTime { .seconds = instant.seconds, .nanoseconds = instant.nanoseconds };
}

HostDescriptor::HostDescriptor(std::shared_ptr<core::fs::IDescriptor> descriptor,
                               DescriptorEnvironment environment) noexcept:
    _descriptor { std::move(descriptor) }, _environment { environment }
{
}

typed::HostResult<std::tuple<component::api::HostStream<uint8_t>, FsFuture>> HostDescriptor::readViaStream(
    typed::HostCall& call, types::Filesize offset) noexcept
{
    try
    {
        auto streams = pumpToGuest<ErrorCode>(call.context().store(),
                                              *_environment.loop,
                                              std::make_shared<FileSource>(_descriptor, offset),
                                              _environment.limits.maxReadChunk,
                                              budgetOf(call));
        if (!streams)
            return std::unexpected { endRefused() };
        return std::move(*streams);
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { outOfMemory() };
    }
}

typed::HostResult<FsFuture> HostDescriptor::writeViaStream(typed::HostCall& call,
                                                           component::api::typed::PassedStream<uint8_t> data,
                                                           types::Filesize offset) noexcept
{
    try
    {
        auto future =
            pumpFromGuest<ErrorCode>(call.context().store(),
                                     *_environment.loop,
                                     data,
                                     std::make_shared<FileSink>(_descriptor, FileWrite::AtOffset, offset),
                                     _environment.limits.maxReadChunk,
                                     budgetOf(call));
        if (!future)
            return std::unexpected { endRefused() };
        return std::move(*future);
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { outOfMemory() };
    }
}

typed::HostResult<FsFuture> HostDescriptor::appendViaStream(
    typed::HostCall& call, component::api::typed::PassedStream<uint8_t> data) noexcept
{
    try
    {
        auto future = pumpFromGuest<ErrorCode>(call.context().store(),
                                               *_environment.loop,
                                               data,
                                               std::make_shared<FileSink>(_descriptor, FileWrite::Append, 0),
                                               _environment.limits.maxReadChunk,
                                               budgetOf(call));
        if (!future)
            return std::unexpected { endRefused() };
        return std::move(*future);
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { outOfMemory() };
    }
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::advise(
    typed::HostCall /*call*/, types::Filesize offset, types::Filesize length, types::Advice advice)
{
    auto const descriptor = _descriptor;
    // advise is advice on a range of a file's data, which a directory has none of: its descriptor is not one
    // the call can act on (`bad-descriptor`, as wasmtime answers it too).
    if (auto const type = co_await descriptor->type(); type && *type == core::fs::DescriptorType::Directory)
        co_return badDescriptor();
    co_return unitOf(co_await descriptor->advise(offset, length, adviceOf(advice)));
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::syncData(
    typed::HostCall /*call*/)
{
    auto const descriptor = _descriptor;
    co_return unitOf(co_await descriptor->syncData());
}

core::async::Task<typed::HostResult<std::expected<types::DescriptorFlags, ErrorCode>>> HostDescriptor::
    getFlags(typed::HostCall /*call*/)
{
    co_return std::expected<types::DescriptorFlags, ErrorCode> { descriptorFlagsOf(_descriptor->flags()) };
}

core::async::Task<typed::HostResult<std::expected<types::DescriptorType, ErrorCode>>> HostDescriptor::getType(
    typed::HostCall /*call*/)
{
    auto const descriptor = _descriptor;
    auto const type = co_await descriptor->type();
    if (!type)
        co_return std::expected<types::DescriptorType, ErrorCode> { std::unexpect, fsErrorOf(type.error()) };
    co_return std::expected<types::DescriptorType, ErrorCode> { descriptorTypeOf(*type) };
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::setSize(
    typed::HostCall /*call*/, types::Filesize size)
{
    auto const descriptor = _descriptor;
    // set-size is `ftruncate`, whose answer for a descriptor not open for writing is `EBADF` (or `EINVAL`),
    // never `EPERM`, which core-cpp's missing right would be.
    if (!core::fs::hasFlag(descriptor->flags(), core::fs::DescriptorFlags::Write))
        co_return badDescriptor();
    co_return unitOf(co_await descriptor->setSize(size));
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::setTimes(
    typed::HostCall /*call*/,
    types::NewTimestamp dataAccessTimestamp,
    types::NewTimestamp dataModificationTimestamp)
{
    auto const descriptor = _descriptor;
    co_return unitOf(co_await descriptor->setTimes(newTimestampOf(dataAccessTimestamp),
                                                   newTimestampOf(dataModificationTimestamp)));
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::sync(
    typed::HostCall /*call*/)
{
    auto const descriptor = _descriptor;
    co_return unitOf(co_await descriptor->sync());
}

core::async::Task<typed::HostResult<std::expected<types::DescriptorStat, ErrorCode>>> HostDescriptor::stat(
    typed::HostCall /*call*/)
{
    auto const descriptor = _descriptor;
    auto const stat = co_await descriptor->stat();
    if (!stat)
        co_return std::expected<types::DescriptorStat, ErrorCode> { std::unexpect, fsErrorOf(stat.error()) };
    co_return std::expected<types::DescriptorStat, ErrorCode> { descriptorStatOf(*stat) };
}

core::async::Task<typed::HostResult<std::expected<types::MetadataHashValue, ErrorCode>>> HostDescriptor::
    metadataHash(typed::HostCall /*call*/)
{
    auto const descriptor = _descriptor;
    auto const hash = co_await descriptor->metadataHash();
    if (!hash)
        co_return std::expected<types::MetadataHashValue, ErrorCode> { std::unexpect,
                                                                       fsErrorOf(hash.error()) };
    co_return std::expected<types::MetadataHashValue, ErrorCode> { types::MetadataHashValue {
        .lower = hash->lower, .upper = hash->upper } };
}

typed::HostResult<std::vector<std::tuple<typed::Own<types::IDescriptor>, std::string>>> HostPreopens::
    getDirectories(typed::HostCall& call) noexcept
{
    try
    {
        auto directories = std::vector<std::tuple<typed::Own<types::IDescriptor>, std::string>> {};
        for (auto const& preopen: call.state<WasiContext>().preopens())
        {
            auto own = call.adopt<types::IDescriptor>(
                _environment.types->filesystemTypesDescriptor,
                std::make_unique<HostDescriptor>(preopen.descriptor, _environment));
            if (!own)
                return std::unexpected { own.error() };
            directories.emplace_back(std::move(*own), preopen.guestPath);
        }
        return directories;
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { outOfMemory() };
    }
}

} // namespace isoline::wasi::filesystem
