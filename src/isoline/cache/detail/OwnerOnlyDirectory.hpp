// SPDX-License-Identifier: Apache-2.0
#pragma once

/// @file
/// The one walk to a directory of the user's own: every component opened without following a link,
/// created owner-only where it is missing, and decided on its open handle. Key custody and the cache
/// directory both walk this way; each maps the neutral DirectoryRefusal to its own errors through a row
/// table.

#include <core/async/Task.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>

namespace isoline::cache::detail
{

/// Why a directory of the walk is refused.
enum class DirectoryRefusal : std::uint8_t
{
    Exposed,       ///< Someone other than its owner may reach it.
    ForeignOwner,  ///< Another user owns it, and so may change who reaches it.
    AccessUnknown, ///< Its handle cannot say who may reach it: fail closed.
    NotADirectory, ///< Something else holds its name: a link, a file.
    Unopenable,    ///< It exists, or may, but could not be opened.
    Uncreatable,   ///< It is missing and could not be created.
    Unstatable,    ///< Its handle could not be asked who may reach it.
};

/// The last DirectoryRefusal enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastDirectoryRefusal = DirectoryRefusal::Unstatable;

/// Whether @p rows, a subsystem's mapping of the walk's refusals to its own errors, has one row per
/// DirectoryRefusal at the index of its enumerator, so that it is looked up by index and a missing row is a
/// build error (each mapping static_asserts it).
/// @param rows The mapping; each row's `refusal` names its enumerator.
/// @return Whether it is complete and in order.
template <typename Rows>
[[nodiscard]] consteval bool coversEveryRefusal(Rows const& rows) noexcept
{
    return std::size(rows) == static_cast<std::size_t>(std::to_underlying(LastDirectoryRefusal)) + 1
           && std::ranges::all_of(
               std::views::iota(std::size_t { 0 }, std::size(rows)), [&rows](std::size_t index) {
                   return static_cast<std::size_t>(std::to_underlying(rows[index].refusal)) == index;
               });
}

/// A refused directory, and why.
struct DirectoryFailure
{
    DirectoryRefusal refusal = DirectoryRefusal::Unopenable; ///< Why.
    std::string path;                                        ///< Its path below the base, `/`-separated.
    std::optional<core::fs::FsError> cause;                  ///< The file system's error, where one refused.
};

/// Which directories of a walk are decided on.
enum class Judgement : std::uint8_t
{
    CreatedOnly, ///< Only one the walk creates: an existing parent is the user's, not Isoline's.
    Always,      ///< Whether it existed or not: Isoline's own.
};

/// One scope an object is refused for. OwnerOnly is the only scope accepted, so it has no row.
struct AccessRefusal
{
    std::optional<core::fs::AccessScope> scope; ///< What the handle reported; nullopt where it cannot tell.
    DirectoryRefusal refusal;                   ///< The refusal.
};

/// Every scope a directory of the user's own, or a file in it, is refused for.
inline constexpr auto AccessRefusals = std::to_array<AccessRefusal>({
    { .scope = core::fs::AccessScope::Shared, .refusal = DirectoryRefusal::Exposed },
    { .scope = core::fs::AccessScope::ForeignOwner, .refusal = DirectoryRefusal::ForeignOwner },
    { .scope = std::nullopt, .refusal = DirectoryRefusal::AccessUnknown },
});

/// The one access decision of the cache's own files and directories.
/// @param access What a handle reported.
/// @return Nothing for OwnerOnly, else the refusal; a scope with no row fails closed as AccessUnknown.
[[nodiscard]] constexpr std::optional<DirectoryRefusal> accessRefusalOf(
    std::optional<core::fs::AccessScope> access) noexcept
{
    if (access == core::fs::AccessScope::OwnerOnly)
        return std::nullopt;
    auto const row = std::ranges::find(AccessRefusals, access, &AccessRefusal::scope);
    return row == AccessRefusals.end() ? DirectoryRefusal::AccessUnknown : row->refusal;
}

/// @param code What an open of a directory answered.
/// @return NotADirectory for a link or a file in its place, else Unopenable.
[[nodiscard]] DirectoryRefusal openRefusalOf(core::fs::FsErrorCode code) noexcept;

/// Decides on the open @p handle that it is a directory its owner alone may reach.
/// @p handle is borrowed: it outlives the returned task.
/// @param handle An open directory.
/// @param path Its path below the base, for the failure.
/// @return Nothing, or why it is refused.
[[nodiscard]] core::async::Task<std::expected<void, DirectoryFailure>> checkOwnerOnly(
    core::fs::IDescriptor* handle, std::string path);

/// Opens the directory @p name beneath @p parent with SymlinkPolicy::NoFollow and Read|MutateDirectory,
/// creating it owner-only where it is missing, and decides on its handle as @p judgement says (a created
/// one always). A concurrent creator that made it first leaves it one this call did not create.
/// @p parent is borrowed: it outlives the returned task.
/// @param parent The directory it lies in.
/// @param name A single name.
/// @param path Its path below the base, for the failure.
/// @param judgement Whether an existing one is decided on too.
/// @return The open directory, or why it is refused.
[[nodiscard]] core::async::Task<std::expected<std::unique_ptr<core::fs::IDescriptor>, DirectoryFailure>>
openOwnerOnlyDirectory(core::fs::IDescriptor* parent,
                       std::string name,
                       std::string path,
                       Judgement judgement);

/// A directory a walk ended at.
struct WalkedDirectory
{
    std::unique_ptr<core::fs::IDescriptor> owned; ///< Its descriptor, where it is not the base.
    core::fs::IDescriptor* handle = nullptr;      ///< Its descriptor: owned's, or the base's.
    std::string path;                             ///< Its path below the base; empty for the base.
};

/// Walks @p components beneath @p base with openOwnerOnlyDirectory(): each one it creates is decided on,
/// the last one always; an empty @p components decides on @p base itself.
/// @p base is borrowed: it outlives the returned task and the result.
/// @param base Where the walk starts.
/// @param components Single names, outermost first.
/// @return The last directory, or why one on the way is refused.
[[nodiscard]] core::async::Task<std::expected<WalkedDirectory, DirectoryFailure>> walkOwnerOnlyDirectories(
    core::fs::IDescriptor* base, std::vector<std::string> components);

} // namespace isoline::cache::detail
