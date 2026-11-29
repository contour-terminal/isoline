// SPDX-License-Identifier: Apache-2.0
#include <isoline/cache/detail/OwnerOnlyDirectory.hpp>

#include <algorithm>
#include <array>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <isoline/cache/detail/PathNames.hpp>

namespace isoline::cache::detail
{

namespace
{
    using core::async::Task;
    using core::fs::DescriptorFlags;
    using core::fs::FsErrorCode;
    using core::fs::IDescriptor;
    using core::fs::OpenFlags;
    using core::fs::SymlinkPolicy;

    /// What every directory of a walk is opened with: it is created in, or what lies in it is.
    constexpr auto DirectoryRights = DescriptorFlags::Read | DescriptorFlags::MutateDirectory;

    /// A directory open that failed with @c code is refused with @c refusal; any other as Unopenable.
    struct OpenRefusal
    {
        FsErrorCode code;         ///< What the open answered.
        DirectoryRefusal refusal; ///< The refusal.
    };

    /// A link or a file in a directory's place is no directory.
    constexpr auto OpenRefusals = std::to_array<OpenRefusal>({
        { .code = FsErrorCode::NotDirectory, .refusal = DirectoryRefusal::NotADirectory },
        { .code = FsErrorCode::Loop, .refusal = DirectoryRefusal::NotADirectory },
    });

    [[nodiscard]] std::unexpected<DirectoryFailure> refuse(
        DirectoryRefusal refusal, std::string path, std::optional<core::fs::FsError> cause = std::nullopt)
    {
        return std::unexpected { DirectoryFailure {
            .refusal = refusal, .path = std::move(path), .cause = std::move(cause) } };
    }
} // namespace

DirectoryRefusal openRefusalOf(FsErrorCode code) noexcept
{
    auto const row = std::ranges::find(OpenRefusals, code, &OpenRefusal::code);
    return row == OpenRefusals.end() ? DirectoryRefusal::Unopenable : row->refusal;
}

Task<std::expected<void, DirectoryFailure>> checkOwnerOnly(IDescriptor* handle, std::string path)
{
    auto const stat = co_await handle->stat();
    if (!stat)
        co_return refuse(DirectoryRefusal::Unstatable, std::move(path), stat.error());
    // A directory the walk opened is one (OpenFlags::Directory with NoFollow opens nothing else); a base
    // the caller opened may not be.
    if (stat->type != core::fs::DescriptorType::Directory)
        co_return refuse(DirectoryRefusal::NotADirectory, std::move(path));
    if (auto const refusal = accessRefusalOf(stat->access))
        co_return refuse(*refusal, std::move(path));
    co_return std::expected<void, DirectoryFailure> {};
}

Task<std::expected<std::unique_ptr<IDescriptor>, DirectoryFailure>> openOwnerOnlyDirectory(
    IDescriptor* parent, std::string name, std::string path, Judgement judgement)
{
    auto opened =
        co_await parent->openAt(SymlinkPolicy::NoFollow, name, OpenFlags::Directory, DirectoryRights);
    auto created = false;
    if (!opened && opened.error().code == FsErrorCode::NoEntry)
    {
        auto const made = co_await parent->createDirectoryAt(name, core::fs::CreationAccess::OwnerOnly);
        // Exist: a concurrent creator made it first, so it is opened as one this call did not make.
        if (!made && made.error().code != FsErrorCode::Exist)
            co_return refuse(DirectoryRefusal::Uncreatable, std::move(path), made.error());
        created = made.has_value();
        opened =
            co_await parent->openAt(SymlinkPolicy::NoFollow, name, OpenFlags::Directory, DirectoryRights);
    }
    if (!opened)
    {
        co_return refuse(openRefusalOf(opened.error().code), std::move(path), opened.error());
    }
    if (created || judgement == Judgement::Always)
    {
        if (auto checked = co_await checkOwnerOnly(opened->get(), path); !checked)
            co_return std::unexpected { std::move(checked).error() };
    }
    co_return std::move(*opened);
}

Task<std::expected<WalkedDirectory, DirectoryFailure>> walkOwnerOnlyDirectories(
    IDescriptor* base, std::vector<std::string> components)
{
    auto directory = WalkedDirectory { .owned = nullptr, .handle = base, .path = {} };
    for (auto const& component: components)
    {
        auto path = joined(directory.path, component);
        auto const judgement = &component == &components.back() ? Judgement::Always : Judgement::CreatedOnly;
        auto opened = co_await openOwnerOnlyDirectory(directory.handle, component, path, judgement);
        if (!opened)
            co_return std::unexpected { std::move(opened).error() };
        directory.owned = std::move(*opened);
        directory.handle = directory.owned.get();
        directory.path = std::move(path);
    }
    if (components.empty())
    {
        if (auto checked = co_await checkOwnerOnly(base, directory.path); !checked)
            co_return std::unexpected { std::move(checked).error() };
    }
    co_return directory;
}

} // namespace isoline::cache::detail
