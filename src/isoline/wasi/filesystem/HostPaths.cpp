// SPDX-License-Identifier: Apache-2.0
// wasi:filesystem's path operations and directory streams (P14a Task 15): not yet; each answers
// `unsupported`.
#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>

namespace isoline::wasi::filesystem
{

namespace
{
    /// `unsupported`, as a result of @p T.
    template <typename T>
    [[nodiscard]] typed::HostResult<std::expected<T, ErrorCode>> unsupported()
    {
        return std::expected<T, ErrorCode> { std::unexpect, fsErrorOf(core::fs::FsErrorCode::Unsupported) };
    }
} // namespace

typed::HostResult<std::tuple<component::api::HostStream<types::DirectoryEntry>, FsFuture>> HostDescriptor::
    readDirectory(typed::HostCall& /*call*/) noexcept
{
    return std::unexpected { hostFailure(WasiHostFailure::HostEndRefused) };
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::createDirectoryAt(
    typed::HostCall /*call*/, std::string /*path*/)
{
    co_return unsupported<typed::Unit>();
}

core::async::Task<typed::HostResult<std::expected<types::DescriptorStat, ErrorCode>>> HostDescriptor::statAt(
    typed::HostCall /*call*/, types::PathFlags /*pathFlags*/, std::string /*path*/)
{
    co_return unsupported<types::DescriptorStat>();
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::setTimesAt(
    typed::HostCall /*call*/,
    types::PathFlags /*pathFlags*/,
    std::string /*path*/,
    types::NewTimestamp /*dataAccessTimestamp*/,
    types::NewTimestamp /*dataModificationTimestamp*/)
{
    co_return unsupported<typed::Unit>();
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::linkAt(
    typed::HostCall /*call*/,
    types::PathFlags /*oldPathFlags*/,
    std::string /*oldPath*/,
    typed::Borrow<types::IDescriptor> /*newDescriptor*/,
    std::string /*newPath*/)
{
    co_return unsupported<typed::Unit>();
}

core::async::Task<typed::HostResult<std::expected<typed::Own<types::IDescriptor>, ErrorCode>>>
HostDescriptor::openAt(typed::HostCall /*call*/,
                       types::PathFlags /*pathFlags*/,
                       std::string /*path*/,
                       types::OpenFlags /*openFlags*/,
                       types::DescriptorFlags /*flags*/)
{
    co_return unsupported<typed::Own<types::IDescriptor>>();
}

core::async::Task<typed::HostResult<std::expected<std::string, ErrorCode>>> HostDescriptor::readlinkAt(
    typed::HostCall /*call*/, std::string /*path*/)
{
    co_return unsupported<std::string>();
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::removeDirectoryAt(
    typed::HostCall /*call*/, std::string /*path*/)
{
    co_return unsupported<typed::Unit>();
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::renameAt(
    typed::HostCall /*call*/,
    std::string /*oldPath*/,
    typed::Borrow<types::IDescriptor> /*newDescriptor*/,
    std::string /*newPath*/)
{
    co_return unsupported<typed::Unit>();
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::symlinkAt(
    typed::HostCall /*call*/, std::string /*oldPath*/, std::string /*newPath*/)
{
    co_return unsupported<typed::Unit>();
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::unlinkFileAt(
    typed::HostCall /*call*/, std::string /*path*/)
{
    co_return unsupported<typed::Unit>();
}

core::async::Task<typed::HostResult<bool>> HostDescriptor::isSameObject(
    typed::HostCall /*call*/, typed::Borrow<types::IDescriptor> /*other*/)
{
    co_return false;
}

core::async::Task<typed::HostResult<std::expected<types::MetadataHashValue, ErrorCode>>> HostDescriptor::
    metadataHashAt(typed::HostCall /*call*/, types::PathFlags /*pathFlags*/, std::string /*path*/)
{
    co_return unsupported<types::MetadataHashValue>();
}

} // namespace isoline::wasi::filesystem
