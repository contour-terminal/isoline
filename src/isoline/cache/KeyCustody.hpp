// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Random.hpp>
#include <core/async/Task.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/platform/Clock.hpp>

#include <array>
#include <chrono>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cache/KeyError.hpp>
#include <isoline/cache/MacKey.hpp>

namespace isoline::cache
{

/// The name of the key file in the key directory: MacKey::Bytes raw bytes, nothing else (D6).
inline constexpr std::string_view KeyFileName = "cache.key";

/// What a temporary key file's name ends with. Its whole name is KeyFileName, a dot, 32 lowercase hex
/// digits and this suffix, so that a sweep removes nothing else.
inline constexpr std::string_view KeyTemporarySuffix = ".partial";

/// One access scope the key file or its directory is refused for, and the error it is refused with.
/// AccessScope::OwnerOnly is the only scope accepted, so it has no row.
struct KeyRefusalRow
{
    std::optional<core::fs::AccessScope> scope; ///< What the handle reported; nullopt where it cannot tell.
    KeyError error = KeyError::AccessUnknown;   ///< The refusal; KeyErrorTable holds its words.
};

/// Every scope a key is refused for (D6). A scope with no row is refused as KeyError::AccessUnknown too:
/// whatever is not known to be owner-only fails closed.
inline constexpr auto KeyRefusalRows = std::to_array<KeyRefusalRow>({
    { .scope = core::fs::AccessScope::Shared, .error = KeyError::Exposed },
    { .scope = core::fs::AccessScope::ForeignOwner, .error = KeyError::ForeignOwner },
    { .scope = std::nullopt, .error = KeyError::AccessUnknown },
});

/// Why loadOrCreateKey() gave no key, and about which file or directory.
struct KeyFailure
{
    KeyError error = KeyError::Unreadable;  ///< What is wrong.
    std::string path;                       ///< The file or directory, relative to the base, `/`-separated.
    std::optional<core::fs::FsError> cause; ///< The file system's error, where one refused a step.

    /// @return The path, the error's reason, and the cause where there is one, for a diagnostic.
    [[nodiscard]] std::string describe() const;
};

/// How loadOrCreateKey() treats what it finds. Fixed per call.
struct KeyCustodyConfig
{
    /// A temporary key file older than this is what a creator that died left behind, and is removed.
    std::chrono::seconds staleTemporaryAge { 3'600 };
};

/// @param name A component of a key directory.
/// @param policy The name rules of the file system it is created on (core::fs::nativePathPolicy()).
/// @return Whether @p name is a single name: not empty, not `.` or `..`, and holding no NUL, none of
///         @p policy's separators (`/`; `\\` too on Windows) and none of its forbidden characters.
[[nodiscard]] bool isSingleName(std::string_view name, core::fs::PathPolicy const& policy) noexcept;

/// Where a key directory lies: a directory opened by the operating system's own path resolution, and the
/// components below it that loadOrCreateKey() walks without following links.
struct KeyLocation
{
    std::unique_ptr<core::fs::IDescriptor> base; ///< The deepest directory of the user's path that exists.
    std::filesystem::path baseDirectory;         ///< Its host path, as it was opened: what a message shows.
    std::vector<std::string> keyDirectory; ///< The missing rest of that path, then Isoline's own components.
};

/// Opens the user's directory @p userDirectory (`~/.config`, `%LOCALAPPDATA%`) for the key directory
/// @p keyDirectory beneath it, through @p fileSystem's own path resolution: the links on that path are the
/// user's (a dotfile manager's `~/.config`, an absolute link included) and are followed. Where the
/// directory is missing (a fresh account), its deepest existing ancestor is opened instead and the missing
/// names are prepended to @p keyDirectory, so loadOrCreateKey() creates them owner-only. Only what lies
/// below the opened base is Isoline's, and walked without following links. The path is not folded: a `..`
/// or a link in the part that exists is resolved by the system, as it would be for the user; a missing
/// name that is no single name under the native path policy (a `\\` on Windows, a `..` beyond what
/// exists) is refused as KeyError::NotAName.
/// @p fileSystem is borrowed: it outlives the returned task.
/// @param fileSystem The file system to open it on.
/// @param userDirectory The user's directory, absolute (a relative one is the caller's to refuse, and a
///        contract violation here).
/// @param keyDirectory Isoline's own components below it, each a single name under the native path policy
///        under the native path policy (isSingleName(); anything else is a contract violation).
/// @return The location; or why not, naming the host path concerned: a directory that exists but cannot be
///         opened, something other than a directory in the way, or a missing name it cannot create.
[[nodiscard]] core::async::Task<std::expected<KeyLocation, KeyFailure>> openUserDirectory(
    core::fs::IDescriptorFileSystem& fileSystem,
    std::filesystem::path userDirectory,
    std::vector<std::string> keyDirectory);

/// Opens or creates (owner-only, parents included) the key directory @p keyDirectory beneath @p base
/// and the key file in it (D6).
///
/// Every open is SymlinkPolicy::NoFollow, and every decision is made on the open handle, never on a
/// name: a directory this call creates, and the key directory always, must be an owner-only directory;
/// the key file an owner-only regular file of exactly MacKey::Bytes bytes. A refused key is never
/// repaired. A missing key is created race-free: written to a temporary owner-only file, linked to
/// KeyFileName (which never replaces), then unlinked; where another creator won, its key is read.
/// Temporaries older than @p config's staleTemporaryAge are swept first.
/// @p base, @p random and @p clock are borrowed: each outlives the returned task.
/// @param base The directory the key directory lies beneath; it needs Read and MutateDirectory.
/// @param keyDirectory The key directory's components below @p base, outermost first, each a single name
///        under the native path policy (isSingleName(); anything else is a contract violation).
/// @param random What a new key and its temporary's name are drawn from.
/// @param clock What a temporary's times are set from, and its age measured against.
/// @param config What the call is configured with.
/// @return The key, or why there is none.
[[nodiscard]] core::async::Task<std::expected<MacKey, KeyFailure>> loadOrCreateKey(
    core::fs::IDescriptor& base,
    std::vector<std::string> keyDirectory,
    core::IRandom& random,
    core::platform::IWallClock const& clock,
    KeyCustodyConfig config);

} // namespace isoline::cache
