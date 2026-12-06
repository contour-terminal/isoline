// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Environment.hpp>
#include <core/fs/PathPolicy.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/meta/EnumRows.hpp>

// Where the tool keeps the per-user key and cache (D6, D12): rows per operating system, every table in
// this header so that each operating system's rows are tested on every host, and one CMake-selected
// source (UserDirectoryRows{Posix,Darwin,Windows}.cpp) naming the host's.
namespace isoline::cli
{

/// What a user directory is for.
enum class DirectoryRole : uint8_t
{
    Key,   ///< The directory of the per-user MAC key, `cache.key` (D6).
    Cache, ///< The cache's directory (D12).
};

/// The last DirectoryRole enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastDirectoryRole = DirectoryRole::Cache;

/// What a user directory lies beneath.
enum class DirectoryBase : uint8_t
{
    ConfigHome, ///< The user's configuration directory, as a variable names it (`$XDG_CONFIG_HOME`).
    CacheHome,  ///< The user's cache directory, as a variable names it (`$XDG_CACHE_HOME`, `%LOCALAPPDATA%`).
    Home,       ///< The user's home directory (`$HOME`, `%USERPROFILE%`), for when the other variables are
                ///< unset.
};

/// The last DirectoryBase enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastDirectoryBase = DirectoryBase::Home;

/// One row of a DirectoryBases table: the environment variable a base is read from.
struct DirectoryBaseRow
{
    DirectoryBase base;        ///< The base, at its enumerator's index.
    std::string_view variable; ///< The variable; empty where the operating system has none for it.
};

/// One place a role's directory may lie. A role's rows are in order of preference: its first row whose
/// base is set is the one.
struct UserDirectoryRow
{
    DirectoryRole role; ///< What the directory is for.
    DirectoryBase base; ///< What it lies beneath.
    std::span<std::string_view const>
        belowBase;                          ///< The user's own directories between the base and
                                            ///< Isoline's (`.config`), followed as the host resolves them.
    std::span<std::string_view const> path; ///< Isoline's own components (`isoline`, `key`), each a
                                            ///< single name, walked without following links.
};

/// One operating system's user directories.
struct UserDirectoryTable
{
    std::span<DirectoryBaseRow const> bases; ///< Each base's variable, indexed by DirectoryBase.
    std::span<UserDirectoryRow const> rows;  ///< The places, by role, in order of preference.
    core::fs::PathPolicy const& (
        *policy)() noexcept; ///< Its path rules: what a component may be; read by the
                             ///< table checks, which judge each system's rows by its own rules.
    bool (*isAbsolute)(std::string_view path) noexcept; ///< Whether a variable's path is absolute there.
};

/// Whether @p path is absolute on POSIX: it starts with `/`.
/// @param path A variable's value.
/// @return Whether it is.
[[nodiscard]] constexpr bool isPosixAbsolute(std::string_view path) noexcept
{
    return path.starts_with('/');
}

/// Whether @p path is absolute on Windows, as std::filesystem::path::is_absolute() judges it there: a
/// drive and a separator (`C:\`, `C:/`), a UNC path naming a server and a share (`\\server\share`), or
/// a Win32 namespace path (`\\?\C:\`, `\\.\pipe`). A path rooted on the current drive (`\Users`),
/// relative to a drive's working directory (`C:Users`), or a UNC prefix without a share (`\\server`,
/// `\\server\`) is not.
/// @param path A variable's value.
/// @return Whether it is.
[[nodiscard]] constexpr bool isWindowsAbsolute(std::string_view path) noexcept
{
    auto const isSeparator = [](char c) {
        return c == '\\' || c == '/';
    };
    auto const isLetter = [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    };
    if (path.size() >= 3 && isLetter(path[0]) && path[1] == ':' && isSeparator(path[2]))
        return true;
    if (path.starts_with(R"(\\?\)") || path.starts_with(R"(\\.\)"))
        return true;
    if (path.size() < 2 || !isSeparator(path[0]) || !isSeparator(path[1]))
        return false;
    // `\\server\share`: a server name, a separator, then a share name.
    auto const server = path.substr(2);
    auto const serverLength = server.find_first_of("\\/");
    if (serverLength == 0 || serverLength == std::string_view::npos)
        return false;
    auto const share = server.substr(serverLength + 1);
    return !share.empty() && !isSeparator(share.front());
}

/// Isoline's own directory.
inline constexpr auto IsolineDirectory = std::to_array<std::string_view>({ "isoline" });
/// Isoline's key directory on Windows.
inline constexpr auto IsolineKeyDirectory = std::to_array<std::string_view>({ "isoline", "key" });
/// Isoline's cache directory on Windows.
inline constexpr auto IsolineCacheDirectory = std::to_array<std::string_view>({ "isoline", "cache" });
/// The XDG configuration directory below home.
inline constexpr auto ConfigBelowHome = std::to_array<std::string_view>({ ".config" });
/// The XDG cache directory below home.
inline constexpr auto XdgCacheBelowHome = std::to_array<std::string_view>({ ".cache" });
/// macOS's cache directory below home.
inline constexpr auto DarwinCacheBelowHome = std::to_array<std::string_view>({ "Library", "Caches" });
/// Windows' local application data below home.
inline constexpr auto WindowsLocalBelowHome = std::to_array<std::string_view>({ "AppData", "Local" });

/// The XDG variables of Linux, the BSDs and macOS (macOS honours them as core::platform::cacheHome does).
inline constexpr auto XdgDirectoryBases = std::to_array<DirectoryBaseRow>({
    { .base = DirectoryBase::ConfigHome, .variable = "XDG_CONFIG_HOME" },
    { .base = DirectoryBase::CacheHome, .variable = "XDG_CACHE_HOME" },
    { .base = DirectoryBase::Home, .variable = "HOME" },
});

/// Windows' variables. It has no configuration directory of its own for Isoline: the roaming
/// `%APPDATA%` would carry the key to other machines, so the key lies beside the cache (D6).
inline constexpr auto WindowsDirectoryBases = std::to_array<DirectoryBaseRow>({
    { .base = DirectoryBase::ConfigHome, .variable = {} },
    { .base = DirectoryBase::CacheHome, .variable = "LOCALAPPDATA" },
    { .base = DirectoryBase::Home, .variable = "USERPROFILE" },
});

/// Linux and the BSDs: `<configHome>/isoline` and `<cacheHome>/isoline`, the XDG defaults below home.
inline constexpr auto PosixUserDirectoryRows = std::to_array<UserDirectoryRow>({
    { .role = DirectoryRole::Key,
      .base = DirectoryBase::ConfigHome,
      .belowBase = {},
      .path = IsolineDirectory },
    { .role = DirectoryRole::Key,
      .base = DirectoryBase::Home,
      .belowBase = ConfigBelowHome,
      .path = IsolineDirectory },
    { .role = DirectoryRole::Cache,
      .base = DirectoryBase::CacheHome,
      .belowBase = {},
      .path = IsolineDirectory },
    { .role = DirectoryRole::Cache,
      .base = DirectoryBase::Home,
      .belowBase = XdgCacheBelowHome,
      .path = IsolineDirectory },
});

/// macOS: the key as on Linux; the cache in `~/Library/Caches/isoline`.
inline constexpr auto DarwinUserDirectoryRows = std::to_array<UserDirectoryRow>({
    { .role = DirectoryRole::Key,
      .base = DirectoryBase::ConfigHome,
      .belowBase = {},
      .path = IsolineDirectory },
    { .role = DirectoryRole::Key,
      .base = DirectoryBase::Home,
      .belowBase = ConfigBelowHome,
      .path = IsolineDirectory },
    { .role = DirectoryRole::Cache,
      .base = DirectoryBase::CacheHome,
      .belowBase = {},
      .path = IsolineDirectory },
    { .role = DirectoryRole::Cache,
      .base = DirectoryBase::Home,
      .belowBase = DarwinCacheBelowHome,
      .path = IsolineDirectory },
});

/// Windows: `%LOCALAPPDATA%\isoline\key` and `%LOCALAPPDATA%\isoline\cache`, siblings, never one inside
/// the other, and never the roaming `%APPDATA%` (D6, D12).
inline constexpr auto WindowsUserDirectoryRows = std::to_array<UserDirectoryRow>({
    { .role = DirectoryRole::Key,
      .base = DirectoryBase::CacheHome,
      .belowBase = {},
      .path = IsolineKeyDirectory },
    { .role = DirectoryRole::Key,
      .base = DirectoryBase::Home,
      .belowBase = WindowsLocalBelowHome,
      .path = IsolineKeyDirectory },
    { .role = DirectoryRole::Cache,
      .base = DirectoryBase::CacheHome,
      .belowBase = {},
      .path = IsolineCacheDirectory },
    { .role = DirectoryRole::Cache,
      .base = DirectoryBase::Home,
      .belowBase = WindowsLocalBelowHome,
      .path = IsolineCacheDirectory },
});

static_assert(meta::firstMisplacedRow<LastDirectoryBase>(XdgDirectoryBases, &DirectoryBaseRow::base)
                  == meta::NoMisplacedRow,
              "XdgDirectoryBases must hold one row per DirectoryBase, at the index of its enumerator");
static_assert(meta::firstMisplacedRow<LastDirectoryBase>(WindowsDirectoryBases, &DirectoryBaseRow::base)
                  == meta::NoMisplacedRow,
              "WindowsDirectoryBases must hold one row per DirectoryBase, at the index of its enumerator");

/// Linux's and the BSDs' table.
inline constexpr auto PosixUserDirectories = UserDirectoryTable { .bases = XdgDirectoryBases,
                                                                  .rows = PosixUserDirectoryRows,
                                                                  .policy = &core::fs::posixPathPolicy,
                                                                  .isAbsolute = &isPosixAbsolute };
/// macOS's table.
inline constexpr auto DarwinUserDirectories = UserDirectoryTable { .bases = XdgDirectoryBases,
                                                                   .rows = DarwinUserDirectoryRows,
                                                                   .policy = &core::fs::posixPathPolicy,
                                                                   .isAbsolute = &isPosixAbsolute };
/// Windows' table.
inline constexpr auto WindowsUserDirectories = UserDirectoryTable { .bases = WindowsDirectoryBases,
                                                                    .rows = WindowsUserDirectoryRows,
                                                                    .policy = &core::fs::windowsPathPolicy,
                                                                    .isAbsolute = &isWindowsAbsolute };

/// The host's table, chosen by CMake (UserDirectoryRows{Posix,Darwin,Windows}.cpp).
/// @return It.
[[nodiscard]] UserDirectoryTable const& hostUserDirectories() noexcept;

/// Where the key and the cache lie: each a base, the user's directory, which is opened as the host
/// resolves it, and Isoline's components below it (cache::openUserDirectory()'s two arguments).
struct UserDirectories
{
    std::filesystem::path keyBase;      ///< The key directory's base, with the user's directories below it.
    std::vector<std::string> keyPath;   ///< Isoline's components of the key directory.
    std::filesystem::path cacheBase;    ///< The cache directory's base, likewise.
    std::vector<std::string> cachePath; ///< Isoline's components of the cache directory.
};

/// Where the key and the cache lie, by @p table's rows.
///
/// A base whose variable is unset or empty is skipped, for the role's next row. One set to a path that is
/// not rooted under the table's path rules, or not UTF-8 where the host refuses that, is refused rather
/// than skipped: a relative `$XDG_CONFIG_HOME` would put the key below the working directory, and a
/// user who set one expects it honoured, not passed over.
/// @param environment The environment the variables are read from.
/// @param table The operating system's rows.
/// @return Both directories; nothing where a role has no row whose base is set, or a base is refused.
[[nodiscard]] std::optional<UserDirectories> userDirectories(core::Environment const& environment,
                                                             UserDirectoryTable const& table);

/// Where the key and the cache lie on this host.
/// @param environment The environment the variables are read from.
/// @return userDirectories(@p environment, hostUserDirectories()).
[[nodiscard]] std::optional<UserDirectories> userDirectories(core::Environment const& environment);

} // namespace isoline::cli
