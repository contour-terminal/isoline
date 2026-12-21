// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:filesystem's descriptor (P14a Tasks 14–15, D7, D9): the guest's handle over one shared
// core::fs::IDescriptor that descends from a preopen. Every operation is core-cpp's on that descriptor, so
// every path resolves beneath it and every right is its own; a stream or a pending call keeps its own share,
// so the guest may drop the handle under it.

#include <core/fs/Descriptor.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/net/EventLoop.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/WasiLimits.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/filesystem/ErrorMapping.hpp>
#include <isoline/wasi/generated/ResourceTypes.hpp>
#include <isoline/wasi/generated/filesystem/preopens.hpp>
#include <isoline/wasi/generated/filesystem/types.hpp>

namespace isoline::wasi::filesystem
{

namespace types = generated::filesystem::types;

/// What a `future<result<_, error-code>>` of wasi:filesystem is.
using FsFuture = PumpFuture<ErrorCode>;

/// What every descriptor of a host shares: the loop its streams run on, the caps, the world's resource types
/// and the host file system's name rules. Each outlives every descriptor.
struct DescriptorEnvironment
{
    core::net::EventLoop* loop = nullptr;             ///< Where streams run.
    WasiLimits limits {};                             ///< The caps.
    generated::ResourceTypes const* types = nullptr;  ///< The world's resource types.
    core::fs::PathPolicy const* pathPolicy = nullptr; ///< The host file system's name rules.
};

/// @p services' and @p limits' environment for descriptors over @p types.
[[nodiscard]] DescriptorEnvironment descriptorEnvironment(WasiServices const& services,
                                                          WasiLimits const& limits,
                                                          generated::ResourceTypes const& types) noexcept;

/// A symbolic link's @p target as the guest reads it: every one of @p policy's target separators spelled `/`,
/// WASI's only separator. Under the Windows rules `a\b` reads `a/b`; under the POSIX rules `\` is a name's
/// byte and stays. It reads the target only: whether it is rooted is asked of the target as stored, before.
/// @param target The link's target, as stored.
/// @param policy The host file system's name rules.
/// @return The target, spelled with `/`.
[[nodiscard]] std::string guestLinkTarget(std::string target, core::fs::PathPolicy const& policy);

/// A file read at advancing offsets: a pump's source. It holds a share of the descriptor (D7).
class FileSource final: public IByteSource<ErrorCode>
{
  public:
    /// @param descriptor The file.
    /// @param offset Where to start.
    FileSource(std::shared_ptr<core::fs::IDescriptor> descriptor, uint64_t offset) noexcept:
        _descriptor { std::move(descriptor) }, _offset { offset }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<ByteChunk, ErrorCode>> read(std::size_t maxBytes) override;

    /// Forgets @p bytes: the file holds them still, and a new stream reads them at its own offset.
    void unread(std::vector<std::byte> bytes) noexcept override { bytes.clear(); }

    /// A file's read never waits on anyone: it ends by itself.
    void abandon() noexcept override {} // uncovered(read-abandoned-in-flight)

  private:
    std::shared_ptr<core::fs::IDescriptor> _descriptor;
    uint64_t _offset;
};

/// Where a FileSink writes.
enum class FileWrite : uint8_t
{
    AtOffset, ///< At advancing offsets from the one given.
    Append,   ///< At the file's end.
};

/// A file written at advancing offsets or appended to: a pump's sink. It holds a share of the descriptor
/// (D7).
class FileSink final: public IByteSink<ErrorCode>
{
  public:
    /// @param descriptor The file.
    /// @param mode Where it writes.
    /// @param offset Where to start, for FileWrite::AtOffset.
    FileSink(std::shared_ptr<core::fs::IDescriptor> descriptor, FileWrite mode, uint64_t offset) noexcept:
        _descriptor { std::move(descriptor) }, _mode { mode }, _offset { offset }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<std::size_t, ErrorCode>> write(
        std::vector<std::byte> bytes) override;
    [[nodiscard]] core::async::Task<std::expected<void, ErrorCode>> finish() override;

  private:
    std::shared_ptr<core::fs::IDescriptor> _descriptor;
    FileWrite _mode;
    uint64_t _offset;
};

/// @p type as WIT's descriptor-type: Unknown is `other(none)`.
[[nodiscard]] types::DescriptorType descriptorTypeOf(core::fs::DescriptorType type);

/// @p flags as WIT's descriptor-flags.
[[nodiscard]] types::DescriptorFlags descriptorFlagsOf(core::fs::DescriptorFlags flags) noexcept;

/// WIT's descriptor-flags @p flags as core-cpp's; bits WIT has and core-cpp has not are dropped.
[[nodiscard]] core::fs::DescriptorFlags coreDescriptorFlagsOf(types::DescriptorFlags flags) noexcept;

/// @p stat as WIT's descriptor-stat.
[[nodiscard]] types::DescriptorStat descriptorStatOf(core::fs::DescriptorStat const& stat);

/// WIT's new-timestamp @p timestamp as core-cpp's.
[[nodiscard]] core::fs::NewTimestamp newTimestampOf(types::NewTimestamp const& timestamp) noexcept;

/// The guest's descriptor (D7): a handle over one shared core-cpp descriptor.
class HostDescriptor final: public types::IDescriptor
{
  public:
    /// @param descriptor The core-cpp descriptor; shared with every stream and call over it.
    /// @param environment What every descriptor shares.
    HostDescriptor(std::shared_ptr<core::fs::IDescriptor> descriptor,
                   DescriptorEnvironment environment) noexcept;

    /// The core-cpp descriptor.
    [[nodiscard]] std::shared_ptr<core::fs::IDescriptor> const& share() const noexcept { return _descriptor; }

    [[nodiscard]] typed::HostResult<std::tuple<component::api::HostStream<uint8_t>, FsFuture>> readViaStream(
        typed::HostCall& call, types::Filesize offset) noexcept override;
    [[nodiscard]] typed::HostResult<FsFuture> writeViaStream(
        typed::HostCall& call,
        component::api::typed::PassedStream<uint8_t> data,
        types::Filesize offset) noexcept override;
    [[nodiscard]] typed::HostResult<FsFuture> appendViaStream(
        typed::HostCall& call, component::api::typed::PassedStream<uint8_t> data) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> advise(
        typed::HostCall call, types::Filesize offset, types::Filesize length, types::Advice advice) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> syncData(
        typed::HostCall call) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<types::DescriptorFlags, ErrorCode>>>
    getFlags(typed::HostCall call) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<types::DescriptorType, ErrorCode>>>
    getType(typed::HostCall call) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> setSize(
        typed::HostCall call, types::Filesize size) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> setTimes(
        typed::HostCall call,
        types::NewTimestamp dataAccessTimestamp,
        types::NewTimestamp dataModificationTimestamp) override;
    [[nodiscard]] typed::HostResult<std::tuple<component::api::HostStream<types::DirectoryEntry>, FsFuture>>
    readDirectory(typed::HostCall& call) noexcept override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> sync(
        typed::HostCall call) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>>
    createDirectoryAt(typed::HostCall call, std::string path) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<types::DescriptorStat, ErrorCode>>> stat(
        typed::HostCall call) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<types::DescriptorStat, ErrorCode>>>
    statAt(typed::HostCall call, types::PathFlags pathFlags, std::string path) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> setTimesAt(
        typed::HostCall call,
        types::PathFlags pathFlags,
        std::string path,
        types::NewTimestamp dataAccessTimestamp,
        types::NewTimestamp dataModificationTimestamp) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> linkAt(
        typed::HostCall call,
        types::PathFlags oldPathFlags,
        std::string oldPath,
        typed::Borrow<types::IDescriptor> newDescriptor,
        std::string newPath) override;
    [[nodiscard]] core::async::Task<
        typed::HostResult<std::expected<typed::Own<types::IDescriptor>, ErrorCode>>>
    openAt(typed::HostCall call,
           types::PathFlags pathFlags,
           std::string path,
           types::OpenFlags openFlags,
           types::DescriptorFlags flags) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<std::string, ErrorCode>>> readlinkAt(
        typed::HostCall call, std::string path) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>>
    removeDirectoryAt(typed::HostCall call, std::string path) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> renameAt(
        typed::HostCall call,
        std::string oldPath,
        typed::Borrow<types::IDescriptor> newDescriptor,
        std::string newPath) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> symlinkAt(
        typed::HostCall call, std::string oldPath, std::string newPath) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> unlinkFileAt(
        typed::HostCall call, std::string path) override;
    [[nodiscard]] core::async::Task<typed::HostResult<bool>> isSameObject(
        typed::HostCall call, typed::Borrow<types::IDescriptor> other) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<types::MetadataHashValue, ErrorCode>>>
    metadataHash(typed::HostCall call) override;
    [[nodiscard]] core::async::Task<typed::HostResult<std::expected<types::MetadataHashValue, ErrorCode>>>
    metadataHashAt(typed::HostCall call, types::PathFlags pathFlags, std::string path) override;

  private:
    std::shared_ptr<core::fs::IDescriptor> _descriptor;
    DescriptorEnvironment _environment;
};

/// wasi:filesystem/preopens: one descriptor per opened grant, sharing the context's core-cpp descriptor,
/// named as the grant names it.
class HostPreopens final: public generated::filesystem::preopens::IHost
{
  public:
    /// @param environment What every descriptor shares.
    explicit HostPreopens(DescriptorEnvironment environment) noexcept: _environment { environment } {}

    [[nodiscard]] typed::HostResult<std::vector<std::tuple<typed::Own<types::IDescriptor>, std::string>>>
    getDirectories(typed::HostCall& call) noexcept override;

  private:
    DescriptorEnvironment _environment;
};

} // namespace isoline::wasi::filesystem
