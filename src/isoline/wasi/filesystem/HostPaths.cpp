// SPDX-License-Identifier: Apache-2.0
// wasi:filesystem's path operations (P14a Task 15, D9): each is core-cpp's on the descriptor's own share, so
// every path resolves beneath it (P13 D4) and every right is its own (P13 D10). Nothing here reads a path
// itself but readlink-at's answer, which a rooted target makes `not-permitted` (P13 Task 18b).
#include <core/async/Cancellation.hpp>
#include <core/async/ResumeOn.hpp>
#include <core/fs/PathPolicy.hpp>

#include <algorithm>
#include <array>
#include <new>
#include <utility>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/StoreThread.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>

namespace isoline::wasi::filesystem
{

namespace
{
    /// WIT's path-flags as core-cpp's symlink policy.
    [[nodiscard]] core::fs::SymlinkPolicy policyOf(types::PathFlags flags) noexcept
    {
        return (flags.bits & types::PathFlags::SymlinkFollow) != 0 ? core::fs::SymlinkPolicy::Follow
                                                                   : core::fs::SymlinkPolicy::NoFollow;
    }

    /// One row of OpenFlagRows: an open flag in both spellings.
    struct OpenFlagRow
    {
        core::fs::OpenFlags core = core::fs::OpenFlags::None; ///< core-cpp's flag.
        uint32_t wit = 0;                                     ///< WIT's bit.
    };

    /// Every open flag WIT has.
    constexpr auto OpenFlagRows = std::to_array<OpenFlagRow>({
        { .core = core::fs::OpenFlags::Create, .wit = types::OpenFlags::Create },
        { .core = core::fs::OpenFlags::Directory, .wit = types::OpenFlags::Directory },
        { .core = core::fs::OpenFlags::Exclusive, .wit = types::OpenFlags::Exclusive },
        { .core = core::fs::OpenFlags::Truncate, .wit = types::OpenFlags::Truncate },
    });

    /// WIT's open-flags as core-cpp's.
    [[nodiscard]] core::fs::OpenFlags openFlagsOf(types::OpenFlags flags) noexcept
    {
        auto result = core::fs::OpenFlags::None;
        for (auto const& row: OpenFlagRows)
            if ((flags.bits & row.wit) != 0)
                result = result | row.core;
        return result;
    }

    /// The rights a child opened with WIT's descriptor-flags @p flags carries. `open-at` is POSIX's `openat`,
    /// whose access mode `O_RDONLY` is the zero one: a request naming neither `read` nor `write` reads, so a
    /// directory opened with no flags, or with `mutate-directory` alone, still resolves the paths beneath it.
    /// It widens nothing: `open-at` already needs its base's `read` (P13 D10), which is all a child's `read`
    /// needs.
    ///
    /// A file opened with `create` (@p openFlags) is opened for writing too, as Wasmtime opens it and the
    /// wasi-testsuite's `filesystem-flags-and-type` expects (the coordinator's ruling; the WIT is silent). It
    /// widens nothing either: `create` needs the base's `mutate-directory`, which is all a child's `write`
    /// needs. A `directory` open is left as asked, since a directory is never written.
    [[nodiscard]] core::fs::DescriptorFlags childRightsOf(types::OpenFlags openFlags,
                                                          types::DescriptorFlags flags) noexcept
    {
        auto rights = coreDescriptorFlagsOf(flags);
        if (!core::fs::hasFlag(rights, core::fs::DescriptorFlags::Read)
            && !core::fs::hasFlag(rights, core::fs::DescriptorFlags::Write))
            rights = rights | core::fs::DescriptorFlags::Read;
        if ((openFlags.bits & types::OpenFlags::Create) != 0
            && (openFlags.bits & types::OpenFlags::Directory) == 0)
            rights = rights | core::fs::DescriptorFlags::Write;
        return rights;
    }

    /// A result of nothing, or @p result's error.
    [[nodiscard]] typed::HostResult<std::expected<typed::Unit, ErrorCode>> unitOf(
        core::fs::FsResult<void> const& result)
    {
        if (!result)
            return std::expected<typed::Unit, ErrorCode> { std::unexpect, fsErrorOf(result.error()) };
        return std::expected<typed::Unit, ErrorCode> { typed::Unit {} };
    }

    /// The core-cpp descriptor @p handle names in the call's store: another HostDescriptor's share.
    /// @return It; or null when the handle names no descriptor of the store (the call fails NoObject).
    [[nodiscard]] std::shared_ptr<core::fs::IDescriptor> shareOf(
        typed::HostCall& call,
        generated::ResourceTypes const& resourceTypes,
        typed::Borrow<types::IDescriptor> const& handle)
    {
        auto* const object = call.object<types::IDescriptor>(resourceTypes.filesystemTypesDescriptor, handle);
        auto const* const descriptor = dynamic_cast<HostDescriptor const*>(object);
        return descriptor == nullptr ? nullptr : descriptor->share();
    }

    /// The most bytes of a path any system takes: Windows' 32,767 UTF-16 units, of at most three bytes of
    /// UTF-8 each. Linux and macOS take 4,096 and 1,024.
    constexpr auto MaxPathBytes = std::size_t { 32'767 } * 3;

    /// Whether @p path is one no system takes: refused before it waits for a thread of the blocking pool,
    /// which would keep it for nothing.
    [[nodiscard]] bool isTooLong(std::string const& path) noexcept
    {
        return path.size() > MaxPathBytes;
    }

    /// The result of a call whose path isTooLong().
    template <typename T>
    [[nodiscard]] std::expected<T, ErrorCode> nameTooLong()
    {
        return std::expected<T, ErrorCode> { std::unexpect, fsErrorOf(core::fs::FsErrorCode::NameTooLong) };
    }

    /// The failure of a call whose handle names no descriptor.
    [[nodiscard]] isoline::api::HostFailure noObject() noexcept
    {
        return typed::bindingFailure(typed::BindingFailureCode::NoObject);
    }
} // namespace

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::createDirectoryAt(
    typed::HostCall /*call*/, std::string path)
{
    auto const descriptor = _descriptor;
    if (isTooLong(path))
        co_return nameTooLong<typed::Unit>();
    co_return unitOf(
        co_await descriptor->createDirectoryAt(std::move(path), core::fs::CreationAccess::Default));
}

core::async::Task<typed::HostResult<std::expected<types::DescriptorStat, ErrorCode>>> HostDescriptor::statAt(
    typed::HostCall /*call*/, types::PathFlags pathFlags, std::string path)
{
    auto const descriptor = _descriptor;
    if (isTooLong(path))
        co_return nameTooLong<types::DescriptorStat>();
    auto const stat = co_await descriptor->statAt(policyOf(pathFlags), std::move(path));
    if (!stat)
        co_return std::expected<types::DescriptorStat, ErrorCode> { std::unexpect, fsErrorOf(stat.error()) };
    co_return std::expected<types::DescriptorStat, ErrorCode> { descriptorStatOf(*stat) };
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::setTimesAt(
    typed::HostCall /*call*/,
    types::PathFlags pathFlags,
    std::string path,
    types::NewTimestamp dataAccessTimestamp,
    types::NewTimestamp dataModificationTimestamp)
{
    auto const descriptor = _descriptor;
    if (isTooLong(path))
        co_return nameTooLong<typed::Unit>();
    co_return unitOf(co_await descriptor->setTimesAt(policyOf(pathFlags),
                                                     std::move(path),
                                                     newTimestampOf(dataAccessTimestamp),
                                                     newTimestampOf(dataModificationTimestamp)));
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::linkAt(
    typed::HostCall call,
    types::PathFlags oldPathFlags,
    std::string oldPath,
    typed::Borrow<types::IDescriptor> newDescriptor,
    std::string newPath)
{
    auto const descriptor = _descriptor;
    auto const target = shareOf(call, *_environment.types, newDescriptor);
    if (target == nullptr)
        co_return std::unexpected { noObject() };
    if (isTooLong(oldPath) || isTooLong(newPath))
        co_return nameTooLong<typed::Unit>();
    co_return unitOf(co_await descriptor->linkAt(
        policyOf(oldPathFlags), std::move(oldPath), target.get(), std::move(newPath)));
}

core::async::Task<typed::HostResult<std::expected<typed::Own<types::IDescriptor>, ErrorCode>>>
HostDescriptor::openAt(typed::HostCall call,
                       types::PathFlags pathFlags,
                       std::string path,
                       types::OpenFlags openFlags,
                       types::DescriptorFlags flags)
{
    using Result = std::expected<typed::Own<types::IDescriptor>, ErrorCode>;
    auto const descriptor = _descriptor;
    auto const environment = _environment;
    // The adoption after the open resumes on the loop's thread, which must be the store's (Task 17 ruling):
    // checked here, on the store's thread, before the first suspension.
    requireStoreOnLoopThread(*environment.loop);
    // The call's context is the store's, which stays where it is: kept for the adoption after the open.
    auto context = call.context();
    if (isTooLong(path))
        co_return nameTooLong<typed::Own<types::IDescriptor>>();
    auto opened = co_await descriptor->openAt(
        policyOf(pathFlags), std::move(path), openFlagsOf(openFlags), childRightsOf(openFlags, flags));
    if (!opened)
        co_return Result { std::unexpect, fsErrorOf(opened.error()) };
    // Ruling (Tasks 15, 17): the store runs on the event loop's thread, so the child is adopted there; a
    // store that let go of the call meanwhile requested its stop, and is not touched.
    co_await core::async::ResumeOn { *environment.loop };
    if ((co_await core::async::thisCoroStopToken()).stop_requested())
        throw core::async::OperationCancelled {};
    auto resumed = typed::HostCall { context };
    auto own = resumed.adopt<types::IDescriptor>(
        environment.types->filesystemTypesDescriptor,
        std::make_unique<HostDescriptor>(std::shared_ptr<core::fs::IDescriptor> { std::move(*opened) },
                                         environment));
    if (!own)
        co_return std::unexpected { own.error() };
    co_return Result { std::move(*own) };
}

std::string guestLinkTarget(std::string target, core::fs::PathPolicy const& policy)
{
    std::ranges::replace_if(target, [&](char const c) { return policy.targetSeparators.contains(c); }, '/');
    return target;
}

core::async::Task<typed::HostResult<std::expected<std::string, ErrorCode>>> HostDescriptor::readlinkAt(
    typed::HostCall /*call*/, std::string path)
{
    using Result = std::expected<std::string, ErrorCode>;
    auto const descriptor = _descriptor;
    auto const* const pathPolicy = _environment.pathPolicy;
    if (isTooLong(path))
        co_return nameTooLong<std::string>();
    auto target = co_await descriptor->readlinkAt(std::move(path));
    if (!target)
        co_return Result { std::unexpect, fsErrorOf(target.error()) };
    // A target that names a root is no walk's, and tells the guest where the host's files are (P13 Task 18b).
    if (core::fs::isRootedLinkTarget(*target, *pathPolicy))
        co_return Result { std::unexpect, fsErrorOf(core::fs::FsErrorCode::NotPermitted) };
    co_return Result { guestLinkTarget(std::move(*target), *pathPolicy) };
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::removeDirectoryAt(
    typed::HostCall /*call*/, std::string path)
{
    auto const descriptor = _descriptor;
    if (isTooLong(path))
        co_return nameTooLong<typed::Unit>();
    co_return unitOf(co_await descriptor->removeDirectoryAt(std::move(path)));
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::renameAt(
    typed::HostCall call,
    std::string oldPath,
    typed::Borrow<types::IDescriptor> newDescriptor,
    std::string newPath)
{
    auto const descriptor = _descriptor;
    auto const target = shareOf(call, *_environment.types, newDescriptor);
    if (target == nullptr)
        co_return std::unexpected { noObject() };
    if (isTooLong(oldPath) || isTooLong(newPath))
        co_return nameTooLong<typed::Unit>();
    co_return unitOf(co_await descriptor->renameAt(std::move(oldPath), target.get(), std::move(newPath)));
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::symlinkAt(
    typed::HostCall /*call*/, std::string oldPath, std::string newPath)
{
    auto const descriptor = _descriptor;
    if (isTooLong(oldPath) || isTooLong(newPath))
        co_return nameTooLong<typed::Unit>();
    co_return unitOf(co_await descriptor->symlinkAt(std::move(oldPath), std::move(newPath)));
}

core::async::Task<typed::HostResult<std::expected<typed::Unit, ErrorCode>>> HostDescriptor::unlinkFileAt(
    typed::HostCall /*call*/, std::string path)
{
    auto const descriptor = _descriptor;
    if (isTooLong(path))
        co_return nameTooLong<typed::Unit>();
    co_return unitOf(co_await descriptor->unlinkFileAt(std::move(path)));
}

core::async::Task<typed::HostResult<bool>> HostDescriptor::isSameObject(
    typed::HostCall call, typed::Borrow<types::IDescriptor> other)
{
    auto const descriptor = _descriptor;
    auto const target = shareOf(call, *_environment.types, other);
    if (target == nullptr)
        co_return std::unexpected { noObject() };
    // WIT answers a bare bool: an error is "not the same" (the P13 map).
    auto const same = co_await descriptor->isSameObject(target.get());
    co_return same.value_or(false);
}

core::async::Task<typed::HostResult<std::expected<types::MetadataHashValue, ErrorCode>>> HostDescriptor::
    metadataHashAt(typed::HostCall /*call*/, types::PathFlags pathFlags, std::string path)
{
    using Result = std::expected<types::MetadataHashValue, ErrorCode>;
    auto const descriptor = _descriptor;
    if (isTooLong(path))
        co_return nameTooLong<types::MetadataHashValue>();
    auto const hash = co_await descriptor->metadataHashAt(policyOf(pathFlags), std::move(path));
    if (!hash)
        co_return Result { std::unexpect, fsErrorOf(hash.error()) };
    co_return Result { types::MetadataHashValue { .lower = hash->lower, .upper = hash->upper } };
}

} // namespace isoline::wasi::filesystem
