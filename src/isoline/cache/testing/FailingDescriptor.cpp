// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/testing/FailingDescriptor.hpp>

#include <algorithm>
#include <iterator>
#include <string_view>
#include <utility>

namespace isoline::cache::testing
{

using core::async::Task;
using core::fs::DescriptorStat;
using core::fs::FsResult;
using core::fs::IDescriptor;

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
    return _inner->read(maxBytes, offset);
}

Task<FsResult<std::size_t>> FailingDescriptor::write(std::vector<std::byte> bytes, std::uint64_t offset)
{
    ++_faults->writes;
    if (!_faults->writeFailure || _faults->writeFailure->failingWrite != _faults->writes)
        co_return co_await _inner->write(std::move(bytes), offset);
    bytes.resize(bytes.size() / 2);
    auto const written = co_await _inner->write(std::move(bytes), offset);
    if (!written)
        co_return written;
    co_return std::unexpected { core::fs::FsError { .code = core::fs::FsErrorCode::Io,
                                                    .systemCode = 0,
                                                    .context =
                                                        "FailingDescriptor: the injected write failure" } };
}

Task<FsResult<std::size_t>> FailingDescriptor::append(std::vector<std::byte> bytes)
{
    return _inner->append(std::move(bytes));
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
    return _inner->setTimes(accessed, modified);
}

Task<FsResult<DescriptorStat>> FailingDescriptor::stat()
{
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
    return _inner->readDirectory();
}

Task<FsResult<std::unique_ptr<IDescriptor>>> FailingDescriptor::openAt(core::fs::SymlinkPolicy policy,
                                                                       std::string path,
                                                                       core::fs::OpenFlags open,
                                                                       core::fs::DescriptorFlags flags)
{
    auto const childPath = pathOf(path);
    auto opened = co_await _inner->openAt(policy, std::move(path), open, flags);
    if (!opened)
        co_return std::unexpected { std::move(opened).error() };
    if (_faults->hook)
        co_await _faults->hook(FaultMoment::AfterOpen, childPath);
    co_return std::make_unique<FailingDescriptor>(std::move(*opened), _faults, childPath);
}

Task<FsResult<void>> FailingDescriptor::createDirectoryAt(std::string path, core::fs::CreationAccess access)
{
    return _inner->createDirectoryAt(std::move(path), access);
}

Task<FsResult<DescriptorStat>> FailingDescriptor::statAt(core::fs::SymlinkPolicy policy, std::string path)
{
    return _inner->statAt(policy, std::move(path));
}

Task<FsResult<void>> FailingDescriptor::setTimesAt(core::fs::SymlinkPolicy policy,
                                                   std::string path,
                                                   core::fs::NewTimestamp accessed,
                                                   core::fs::NewTimestamp modified)
{
    return _inner->setTimesAt(policy, std::move(path), accessed, modified);
}

Task<FsResult<void>> FailingDescriptor::linkAt(core::fs::SymlinkPolicy policy,
                                               std::string oldPath,
                                               IDescriptor* newDirectory,
                                               std::string newPath)
{
    if (_faults->hook)
    {
        auto* const decorated = dynamic_cast<FailingDescriptor*>(newDirectory);
        auto const linkPath = decorated ? decorated->pathOf(newPath) : newPath;
        co_await _faults->hook(FaultMoment::BeforeLink, linkPath);
    }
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
    return _inner->renameAt(std::move(oldPath), undecorated(newDirectory), std::move(newPath));
}

Task<FsResult<void>> FailingDescriptor::symlinkAt(std::string target, std::string newPath)
{
    return _inner->symlinkAt(std::move(target), std::move(newPath));
}

Task<FsResult<void>> FailingDescriptor::unlinkFileAt(std::string path)
{
    return _inner->unlinkFileAt(std::move(path));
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

} // namespace isoline::cache::testing
