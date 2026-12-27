// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// `testing::FailingDescriptor` — an IDescriptor decorator that injects the faults the file-reading tests
/// need and no file system produces on demand: an access the handle cannot report, a write that fails
/// halfway, and a change of the tree at a chosen moment.

#include <core/SecretBytes.hpp>
#include <core/async/Task.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::testing
{

/// Makes stat() of the descriptor opened as @c path report @c access, whatever its handle says.
struct AccessRewrite
{
    std::string path;                            ///< Relative to the decorated root, `/`-separated.
    std::optional<core::fs::AccessScope> access; ///< What stat() reports instead.
};

/// Makes one write fail after it wrote half its bytes, as a full disk or a lost mount does.
struct WriteFailure
{
    /// How the write fails.
    enum class Kind : std::uint8_t
    {
        Error, ///< It writes half its bytes, then answers Io.
        Short, ///< It writes half its bytes and answers that it did, as a short write does.
    };

    std::size_t failingWrite = 1; ///< Which write fails, counting every write of the tree from 1.
    Kind kind = Kind::Error;      ///< How it fails.
};

/// The operations an OperationFailure can make fail.
enum class FailedOperation : std::uint8_t
{
    Stat,              ///< stat() of the descriptor opened as the path.
    OpenAt,            ///< openAt() of the path.
    CreateDirectoryAt, ///< createDirectoryAt() of the path.
    ReadDirectory,     ///< readDirectory() of the directory opened as the path.
    DirectoryNext,     ///< One next() of a stream of the directory opened as the path.
    Read,              ///< read() of the descriptor opened as the path.
    SetTimes,          ///< setTimes() of the descriptor opened as the path.
    Sync,              ///< sync() of the descriptor opened as the path.
    LinkAt,            ///< linkAt() to the path, the new name.
    StatAt,            ///< statAt() of the path.
    SetTimesAt,        ///< setTimesAt() of the path.
    RenameAt,          ///< renameAt() to the path, the new name.
    UnlinkFileAt,      ///< unlinkFileAt() of the path.
};

/// Makes the first call of @c operation on @c path answer @c code, without reaching the file system.
struct OperationFailure
{
    FailedOperation operation = FailedOperation::Stat; ///< The operation.
    std::string path;                                  ///< Relative to the decorated root, `/`-separated.
    core::fs::FsErrorCode code = core::fs::FsErrorCode::Io; ///< What it answers.
};

/// The moments DescriptorFaults::hook is called at.
enum class FaultMoment : std::uint8_t
{
    AfterOpen,  ///< An openAt succeeded; the path is what it opened.
    BeforeLink, ///< A linkAt is about to run; the path is the new name.
    BeforeRead, ///< A read is about to run; the path is the descriptor's.
    AfterWrite, ///< A write completed and succeeded; the path is the descriptor's.
};

/// What a tree of FailingDescriptor injects. Shared by every descriptor opened from the decorated root.
struct DescriptorFaults
{
    std::vector<AccessRewrite> accessRewrites; ///< The stats to rewrite.
    std::optional<WriteFailure> writeFailure;  ///< The write to fail, if any.
    std::vector<OperationFailure> failures;    ///< The calls to fail, each once; removed as they fire.
    /// Called at each FaultMoment with the path concerned, before the operation goes on: a test changes
    /// the tree there. Empty means nothing is called.
    std::function<core::async::Task<void>(FaultMoment, std::string const&)> hook;
    /// Sees the bytes each successful read returns, with the path read, where they lie in memory: a test
    /// watches what becomes of them. Empty means nothing is called.
    std::function<void(std::string const&, std::span<std::byte const>)> readObserver;
    std::size_t writes = 0; ///< How many writes the tree has seen.
    /// How many reads, from the next, answer no bytes and StreamEnd::More without reaching the file, as
    /// a file system with nothing to give yet may: each one spends one.
    std::size_t emptyReads = 0;
};

/// An IDescriptor that forwards every operation to another one, and injects @c DescriptorFaults.
///
/// Every descriptor opened through it is decorated too, sharing the same faults, and knows its path
/// from the decorated root. A FailingDescriptor passed as another call's directory is unwrapped, so
/// both sides stay descriptors of one file system.
class FailingDescriptor final: public core::fs::IDescriptor
{
  public:
    /// @param inner The descriptor every operation goes to.
    /// @param faults What to inject; shared with the descriptors opened from this one.
    /// @param path This descriptor's path from the decorated root; empty for the root.
    FailingDescriptor(std::unique_ptr<core::fs::IDescriptor> inner,
                      std::shared_ptr<DescriptorFaults> faults,
                      std::string path = {});

    [[nodiscard]] core::async::Task<core::fs::FsResult<core::fs::ReadChunk>> read(
        std::size_t maxBytes, std::uint64_t offset) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::size_t>> write(std::vector<std::byte> bytes,
                                                                           std::uint64_t offset) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::size_t>> append(
        std::vector<std::byte> bytes) override;
    /// Forwards to the inner descriptor: a secret write is neither counted nor failed, so the one copy of the
    /// bytes stays in the SecretBytes the inner write wipes.
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::size_t>> writeSecret(
        core::SecretBytes bytes, std::uint64_t offset) override;
    /// Forwards to the inner descriptor, as writeSecret() does.
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::size_t>> appendSecret(
        core::SecretBytes bytes) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> advise(std::uint64_t offset,
                                                                     std::uint64_t length,
                                                                     core::fs::Advice advice) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> syncData() override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> sync() override;
    [[nodiscard]] core::fs::DescriptorFlags flags() const noexcept override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<core::fs::DescriptorType>> type() override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> setSize(std::uint64_t size) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> setTimes(
        core::fs::NewTimestamp accessed, core::fs::NewTimestamp modified) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<core::fs::DescriptorStat>> stat() override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<core::fs::MetadataHash>> metadataHash() override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::unique_ptr<core::fs::IDirectoryStream>>>
    readDirectory() override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::unique_ptr<core::fs::IDescriptor>>> openAt(
        core::fs::SymlinkPolicy policy,
        std::string path,
        core::fs::OpenFlags open,
        core::fs::DescriptorFlags flags) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> createDirectoryAt(
        std::string path, core::fs::CreationAccess access) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<core::fs::DescriptorStat>> statAt(
        core::fs::SymlinkPolicy policy, std::string path) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> setTimesAt(
        core::fs::SymlinkPolicy policy,
        std::string path,
        core::fs::NewTimestamp accessed,
        core::fs::NewTimestamp modified) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> linkAt(core::fs::SymlinkPolicy policy,
                                                                     std::string oldPath,
                                                                     core::fs::IDescriptor* newDirectory,
                                                                     std::string newPath) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::string>> readlinkAt(std::string path) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> removeDirectoryAt(std::string path) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> renameAt(std::string oldPath,
                                                                       core::fs::IDescriptor* newDirectory,
                                                                       std::string newPath) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> symlinkAt(std::string target,
                                                                        std::string newPath) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<void>> unlinkFileAt(std::string path) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<core::fs::MetadataHash>> metadataHashAt(
        core::fs::SymlinkPolicy policy, std::string path) override;
    [[nodiscard]] core::async::Task<core::fs::FsResult<bool>> isSameObject(
        core::fs::IDescriptor* other) override;

    /// @return The descriptor every operation goes to.
    [[nodiscard]] core::fs::IDescriptor* inner() const noexcept;

  private:
    /// @param path A path relative to this descriptor.
    /// @return It relative to the decorated root.
    [[nodiscard]] std::string pathOf(std::string_view path) const;

    /// A write, counted, and failed where it is the one to fail.
    /// @param bytes What to write.
    /// @param offset Where; empty: at the end of the file.
    [[nodiscard]] core::async::Task<core::fs::FsResult<std::size_t>> written(
        std::vector<std::byte> bytes, std::optional<std::uint64_t> offset);

    std::unique_ptr<core::fs::IDescriptor> _inner; ///< Where every operation goes.
    std::shared_ptr<DescriptorFaults> _faults;     ///< What the tree injects.
    std::string _path;                             ///< This descriptor's path from the decorated root.
};

/// @param descriptor A descriptor, decorated or not.
/// @return The descriptor a FailingDescriptor forwards to, or @p descriptor itself.
[[nodiscard]] core::fs::IDescriptor* undecorated(core::fs::IDescriptor* descriptor) noexcept;

} // namespace isoline::testing
