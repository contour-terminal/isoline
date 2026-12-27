// SPDX-License-Identifier: Apache-2.0
#include <isoline/testing/FailingDescriptor.hpp>

#include <algorithm>
#include <iterator>
#include <string_view>
#include <utility>

namespace isoline::testing
{

using core::async::Task;
using core::fs::DescriptorStat;
using core::fs::FsResult;
using core::fs::IDescriptor;

namespace
{
    /// @return The error an OperationFailure of @p faults injects for @p operation on @p path, which
    ///         is then spent, or nullopt.
    [[nodiscard]] std::optional<core::fs::FsError> spend(DescriptorFaults& faults,
                                                         FailedOperation operation,
                                                         std::string const& path)
    {
        auto const failure = std::ranges::find_if(faults.failures, [&](OperationFailure const& candidate) {
            return candidate.operation == operation && candidate.path == path;
        });
        if (failure == faults.failures.end())
            return std::nullopt;
        auto error = core::fs::FsError { .code = failure->code,
                                         .systemCode = 0,
                                         .context = "FailingDescriptor: an injected failure" };
        faults.failures.erase(failure);
        return error;
    }

    /// A directory stream whose next() can be made to fail, once per OperationFailure.
    class FailingDirectoryStream final: public core::fs::IDirectoryStream
    {
      public:
        FailingDirectoryStream(std::unique_ptr<core::fs::IDirectoryStream> inner,
                               std::shared_ptr<DescriptorFaults> faults,
                               std::string path):
            _inner { std::move(inner) }, _faults { std::move(faults) }, _path { std::move(path) }
        {
        }

        [[nodiscard]] Task<FsResult<std::optional<core::fs::DirectoryEntry>>> next() override
        {
            if (auto error = spend(*_faults, FailedOperation::DirectoryNext, _path))
                return failedNext(std::move(*error));
            return _inner->next();
        }

      private:
        [[nodiscard]] static Task<FsResult<std::optional<core::fs::DirectoryEntry>>> failedNext(
            core::fs::FsError error)
        {
            co_return std::unexpected { std::move(error) };
        }

        std::unique_ptr<core::fs::IDirectoryStream> _inner; ///< Where every call goes.
        std::shared_ptr<DescriptorFaults> _faults;          ///< What the tree injects.
        std::string _path;                                  ///< The directory's path from the decorated root.
    };

    template <typename T>
    [[nodiscard]] Task<FsResult<T>> failed(core::fs::FsError error)
    {
        co_return std::unexpected { std::move(error) };
    }
} // namespace

FailingDescriptor::FailingDescriptor(std::unique_ptr<IDescriptor> inner,
                                     std::shared_ptr<DescriptorFaults> faults,
                                     std::string path):
    _inner { std::move(inner) }, _faults { std::move(faults) }, _path { std::move(path) }
{
}

std::string FailingDescriptor::pathOf(std::string_view path) const
{
    if (_path.empty())
        return std::string { path };
    return _path + "/" + std::string { path };
}

IDescriptor* undecorated(IDescriptor* descriptor) noexcept
{
    if (auto* decorated = dynamic_cast<FailingDescriptor*>(descriptor))
        return decorated->inner();
    return descriptor;
}

IDescriptor* FailingDescriptor::inner() const noexcept
{
    return _inner.get();
}

Task<FsResult<core::fs::ReadChunk>> FailingDescriptor::read(std::size_t maxBytes, std::uint64_t offset)
{
    if (_faults->hook)
        co_await _faults->hook(FaultMoment::BeforeRead, _path);
    if (auto error = spend(*_faults, FailedOperation::Read, _path))
        co_return std::unexpected { std::move(*error) };
    if (_faults->emptyReads > 0)
    {
        --_faults->emptyReads;
        co_return core::fs::ReadChunk { .bytes = {}, .end = core::fs::StreamEnd::More };
    }
    auto chunk = co_await _inner->read(maxBytes, offset);
    if (chunk && _faults->readObserver)
        _faults->readObserver(_path, chunk->bytes);
    co_return chunk;
}

Task<FsResult<std::size_t>> FailingDescriptor::write(std::vector<std::byte> bytes, std::uint64_t offset)
{
    return written(std::move(bytes), offset);
}

Task<FsResult<std::size_t>> FailingDescriptor::append(std::vector<std::byte> bytes)
{
    return written(std::move(bytes), std::nullopt);
}

Task<FsResult<std::size_t>> FailingDescriptor::written(std::vector<std::byte> bytes,
                                                       std::optional<std::uint64_t> offset)
{
    auto const forward = [this, offset](std::vector<std::byte> some) {
        return offset ? _inner->write(std::move(some), *offset) : _inner->append(std::move(some));
    };
    ++_faults->writes;
    if (!_faults->writeFailure || _faults->writeFailure->failingWrite != _faults->writes)
    {
        auto done = co_await forward(std::move(bytes));
        if (done && _faults->hook)
            co_await _faults->hook(FaultMoment::AfterWrite, _path);
        co_return done;
    }
    bytes.resize(bytes.size() / 2);
    auto const done = co_await forward(std::move(bytes));
    if (!done || _faults->writeFailure->kind == WriteFailure::Kind::Short)
        co_return done;
    co_return std::unexpected { core::fs::FsError { .code = core::fs::FsErrorCode::Io,
                                                    .systemCode = 0,
                                                    .context =
                                                        "FailingDescriptor: the injected write failure" } };
}

Task<FsResult<std::size_t>> FailingDescriptor::writeSecret(core::SecretBytes bytes, std::uint64_t offset)
{
    return _inner->writeSecret(std::move(bytes), offset);
}

Task<FsResult<std::size_t>> FailingDescriptor::appendSecret(core::SecretBytes bytes)
{
    return _inner->appendSecret(std::move(bytes));
}

Task<FsResult<void>> FailingDescriptor::advise(std::uint64_t offset,
                                               std::uint64_t length,
                                               core::fs::Advice advice)
{
    return _inner->advise(offset, length, advice);
}

Task<FsResult<void>> FailingDescriptor::syncData()
{
    return _inner->syncData();
}

Task<FsResult<void>> FailingDescriptor::sync()
{
    if (auto error = spend(*_faults, FailedOperation::Sync, _path))
        return failed<void>(std::move(*error));
    return _inner->sync();
}

core::fs::DescriptorFlags FailingDescriptor::flags() const noexcept
{
    return _inner->flags();
}

Task<FsResult<core::fs::DescriptorType>> FailingDescriptor::type()
{
    return _inner->type();
}

Task<FsResult<void>> FailingDescriptor::setSize(std::uint64_t size)
{
    return _inner->setSize(size);
}

Task<FsResult<void>> FailingDescriptor::setTimes(core::fs::NewTimestamp accessed,
                                                 core::fs::NewTimestamp modified)
{
    if (auto error = spend(*_faults, FailedOperation::SetTimes, _path))
        return failed<void>(std::move(*error));
    return _inner->setTimes(accessed, modified);
}

Task<FsResult<DescriptorStat>> FailingDescriptor::stat()
{
    if (auto error = spend(*_faults, FailedOperation::Stat, _path))
        co_return std::unexpected { std::move(*error) };
    auto stat = co_await _inner->stat();
    if (!stat)
        co_return stat;
    auto const rewrite = std::ranges::find(_faults->accessRewrites, _path, &AccessRewrite::path);
    if (rewrite != std::ranges::end(_faults->accessRewrites))
        stat->access = rewrite->access;
    co_return stat;
}

Task<FsResult<core::fs::MetadataHash>> FailingDescriptor::metadataHash()
{
    return _inner->metadataHash();
}

Task<FsResult<std::unique_ptr<core::fs::IDirectoryStream>>> FailingDescriptor::readDirectory()
{
    if (auto error = spend(*_faults, FailedOperation::ReadDirectory, _path))
        co_return std::unexpected { std::move(*error) };
    auto stream = co_await _inner->readDirectory();
    if (!stream)
        co_return std::unexpected { std::move(stream).error() };
    co_return std::make_unique<FailingDirectoryStream>(std::move(*stream), _faults, _path);
}

Task<FsResult<std::unique_ptr<IDescriptor>>> FailingDescriptor::openAt(core::fs::SymlinkPolicy policy,
                                                                       std::string path,
                                                                       core::fs::OpenFlags open,
                                                                       core::fs::DescriptorFlags flags)
{
    auto const childPath = pathOf(path);
    if (auto error = spend(*_faults, FailedOperation::OpenAt, childPath))
        co_return std::unexpected { std::move(*error) };
    auto opened = co_await _inner->openAt(policy, std::move(path), open, flags);
    if (!opened)
        co_return std::unexpected { std::move(opened).error() };
    if (_faults->hook)
        co_await _faults->hook(FaultMoment::AfterOpen, childPath);
    co_return std::make_unique<FailingDescriptor>(std::move(*opened), _faults, childPath);
}

Task<FsResult<void>> FailingDescriptor::createDirectoryAt(std::string path, core::fs::CreationAccess access)
{
    if (auto error = spend(*_faults, FailedOperation::CreateDirectoryAt, pathOf(path)))
        return failed<void>(std::move(*error));
    return _inner->createDirectoryAt(std::move(path), access);
}

Task<FsResult<DescriptorStat>> FailingDescriptor::statAt(core::fs::SymlinkPolicy policy, std::string path)
{
    if (auto error = spend(*_faults, FailedOperation::StatAt, pathOf(path)))
        co_return std::unexpected { std::move(*error) };
    co_return co_await _inner->statAt(policy, std::move(path));
}

Task<FsResult<void>> FailingDescriptor::setTimesAt(core::fs::SymlinkPolicy policy,
                                                   std::string path,
                                                   core::fs::NewTimestamp accessed,
                                                   core::fs::NewTimestamp modified)
{
    if (auto error = spend(*_faults, FailedOperation::SetTimesAt, pathOf(path)))
        co_return std::unexpected { std::move(*error) };
    co_return co_await _inner->setTimesAt(policy, std::move(path), accessed, modified);
}

Task<FsResult<void>> FailingDescriptor::linkAt(core::fs::SymlinkPolicy policy,
                                               std::string oldPath,
                                               IDescriptor* newDirectory,
                                               std::string newPath)
{
    auto* const decorated = dynamic_cast<FailingDescriptor*>(newDirectory);
    auto const linkPath = decorated ? decorated->pathOf(newPath) : newPath;
    if (_faults->hook)
        co_await _faults->hook(FaultMoment::BeforeLink, linkPath);
    if (auto error = spend(*_faults, FailedOperation::LinkAt, linkPath))
        co_return std::unexpected { std::move(*error) };
    co_return co_await _inner->linkAt(
        policy, std::move(oldPath), undecorated(newDirectory), std::move(newPath));
}

Task<FsResult<std::string>> FailingDescriptor::readlinkAt(std::string path)
{
    return _inner->readlinkAt(std::move(path));
}

Task<FsResult<void>> FailingDescriptor::removeDirectoryAt(std::string path)
{
    return _inner->removeDirectoryAt(std::move(path));
}

Task<FsResult<void>> FailingDescriptor::renameAt(std::string oldPath,
                                                 IDescriptor* newDirectory,
                                                 std::string newPath)
{
    auto* const decorated = dynamic_cast<FailingDescriptor*>(newDirectory);
    auto const renamedPath = decorated ? decorated->pathOf(newPath) : newPath;
    if (auto error = spend(*_faults, FailedOperation::RenameAt, renamedPath))
        co_return std::unexpected { std::move(*error) };
    co_return co_await _inner->renameAt(std::move(oldPath), undecorated(newDirectory), std::move(newPath));
}

Task<FsResult<void>> FailingDescriptor::symlinkAt(std::string target, std::string newPath)
{
    return _inner->symlinkAt(std::move(target), std::move(newPath));
}

Task<FsResult<void>> FailingDescriptor::unlinkFileAt(std::string path)
{
    if (auto error = spend(*_faults, FailedOperation::UnlinkFileAt, pathOf(path)))
        co_return std::unexpected { std::move(*error) };
    co_return co_await _inner->unlinkFileAt(std::move(path));
}

Task<FsResult<core::fs::MetadataHash>> FailingDescriptor::metadataHashAt(core::fs::SymlinkPolicy policy,
                                                                         std::string path)
{
    return _inner->metadataHashAt(policy, std::move(path));
}

Task<FsResult<bool>> FailingDescriptor::isSameObject(IDescriptor* other)
{
    return _inner->isSameObject(undecorated(other));
}

} // namespace isoline::testing
