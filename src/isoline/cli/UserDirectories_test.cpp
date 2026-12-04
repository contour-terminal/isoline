// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/testing/Environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <filesystem>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using core::testing::FakeEnvironment;
using isoline::cli::DarwinUserDirectories;
using isoline::cli::hostUserDirectories;
using isoline::cli::PosixUserDirectories;
using isoline::cli::UserDirectories;
using isoline::cli::userDirectories;
using isoline::cli::UserDirectoryTable;
using isoline::cli::WindowsUserDirectories;
using isoline::testing::NativeFileSystemFixture;

namespace
{

/// The directories @p table's rows give for @p variables, which must give some.
UserDirectories directoriesOf(UserDirectoryTable const& table,
                              std::map<std::string, std::string, std::less<>> variables)
{
    auto directories = userDirectories(FakeEnvironment { std::move(variables) }, table);
    REQUIRE(directories.has_value());
    return std::move(*directories);
}

/// Whether @p table's rows give no directories for @p variables.
bool refused(UserDirectoryTable const& table, std::map<std::string, std::string, std::less<>> variables)
{
    return !userDirectories(FakeEnvironment { std::move(variables) }, table).has_value();
}

/// @p names, as the vector a UserDirectories holds.
std::vector<std::string> components(std::initializer_list<std::string_view> names)
{
    return { names.begin(), names.end() };
}

} // namespace

TEST_CASE("UserDirectories.rowsPerOs")
{
    SECTION("Linux and the BSDs: the XDG variables, else their defaults below home")
    {
        auto const set = directoriesOf(
            PosixUserDirectories,
            { { "XDG_CONFIG_HOME", "/x/config" }, { "XDG_CACHE_HOME", "/x/cache" }, { "HOME", "/home/j" } });
        CHECK(set.keyBase == std::filesystem::path { "/x/config" });
        CHECK(set.keyPath == components({ "isoline" }));
        CHECK(set.cacheBase == std::filesystem::path { "/x/cache" });
        CHECK(set.cachePath == components({ "isoline" }));
        auto const home = directoriesOf(PosixUserDirectories, { { "HOME", "/home/j" } });
        CHECK(home.keyBase == std::filesystem::path { "/home/j" } / ".config");
        CHECK(home.keyPath == components({ "isoline" }));
        CHECK(home.cacheBase == std::filesystem::path { "/home/j" } / ".cache");
        // An empty variable is unset.
        auto const empty =
            directoriesOf(PosixUserDirectories, { { "XDG_CONFIG_HOME", "" }, { "HOME", "/home/j" } });
        CHECK(empty.keyBase == std::filesystem::path { "/home/j" } / ".config");
    }
    SECTION("macOS: ~/.config and ~/Library/Caches")
    {
        auto const home = directoriesOf(DarwinUserDirectories, { { "HOME", "/Users/j" } });
        CHECK(home.keyBase == std::filesystem::path { "/Users/j" } / ".config");
        CHECK(home.keyPath == components({ "isoline" }));
        CHECK(home.cacheBase == std::filesystem::path { "/Users/j" } / "Library" / "Caches");
        CHECK(home.cachePath == components({ "isoline" }));
    }
    SECTION("Windows: %LOCALAPPDATA%\\isoline\\key and \\cache, never %APPDATA%")
    {
        auto const local = directoriesOf(WindowsUserDirectories,
                                         { { "LOCALAPPDATA", R"(C:\Users\j\AppData\Local)" },
                                           { "APPDATA", R"(C:\Users\j\AppData\Roaming)" },
                                           { "XDG_CONFIG_HOME", R"(C:\xdg)" },
                                           { "USERPROFILE", R"(C:\Users\j)" } });
        CHECK(local.keyBase == std::filesystem::path { R"(C:\Users\j\AppData\Local)" });
        CHECK(local.keyPath == components({ "isoline", "key" }));
        CHECK(local.cacheBase == std::filesystem::path { R"(C:\Users\j\AppData\Local)" });
        CHECK(local.cachePath == components({ "isoline", "cache" }));
        auto const profile = directoriesOf(
            WindowsUserDirectories,
            { { "APPDATA", R"(C:\Users\j\AppData\Roaming)" }, { "USERPROFILE", R"(C:\Users\j)" } });
        CHECK(profile.keyBase == std::filesystem::path { R"(C:\Users\j)" } / "AppData" / "Local");
        CHECK(profile.cacheBase == profile.keyBase);
        CHECK(refused(WindowsUserDirectories, { { "APPDATA", R"(C:\Users\j\AppData\Roaming)" } }));
    }
}

TEST_CASE("UserDirectories.baseWithoutAVariableIsUnset")
{
    // Windows has no variable for ConfigHome: a row on it is passed over for the next, whatever is set.
    constexpr auto Rows = std::to_array<isoline::cli::UserDirectoryRow>({
        { .role = isoline::cli::DirectoryRole::Key,
          .base = isoline::cli::DirectoryBase::ConfigHome,
          .belowBase = {},
          .path = isoline::cli::IsolineKeyDirectory },
        { .role = isoline::cli::DirectoryRole::Key,
          .base = isoline::cli::DirectoryBase::CacheHome,
          .belowBase = {},
          .path = isoline::cli::IsolineKeyDirectory },
        { .role = isoline::cli::DirectoryRole::Cache,
          .base = isoline::cli::DirectoryBase::CacheHome,
          .belowBase = {},
          .path = isoline::cli::IsolineCacheDirectory },
    });
    auto const table = UserDirectoryTable { .bases = isoline::cli::WindowsDirectoryBases,
                                            .rows = Rows,
                                            .policy = &core::fs::windowsPathPolicy,
                                            .isAbsolute = &isoline::cli::isWindowsAbsolute };
    auto const directories =
        directoriesOf(table, { { "LOCALAPPDATA", R"(C:\Local)" }, { "", R"(C:\Empty)" } });
    CHECK(directories.keyBase == std::filesystem::path { R"(C:\Local)" });
}

TEST_CASE("UserDirectories.refusesRelativeVariables")
{
    // A relative variable is refused, not passed over for the next row: a key below the working directory
    // is worse than none.
    CHECK(refused(PosixUserDirectories, { { "XDG_CONFIG_HOME", "config" }, { "HOME", "/home/j" } }));
    CHECK(refused(PosixUserDirectories, { { "XDG_CACHE_HOME", "./cache" }, { "HOME", "/home/j" } }));
    CHECK(refused(PosixUserDirectories, { { "HOME", "home/j" } }));
    CHECK(refused(DarwinUserDirectories, { { "HOME", "~" } }));
    CHECK(refused(WindowsUserDirectories,
                  { { "LOCALAPPDATA", R"(AppData\Local)" }, { "USERPROFILE", R"(C:\Users\j)" } }));
    CHECK(refused(WindowsUserDirectories, { { "USERPROFILE", "j" } }));
    // Rooted on the current drive, or relative to a drive's working directory: not absolute.
    CHECK(refused(WindowsUserDirectories, { { "USERPROFILE", R"(\Users\j)" } }));
    CHECK(refused(WindowsUserDirectories, { { "USERPROFILE", "C:Users" } }));
    CHECK(refused(WindowsUserDirectories, { { "USERPROFILE", "/Users/j" } }));
    CHECK_FALSE(refused(WindowsUserDirectories, { { "USERPROFILE", R"(\\server\share\j)" } }));
    CHECK_FALSE(refused(WindowsUserDirectories, { { "USERPROFILE", R"(\\server\share)" } }));
    CHECK_FALSE(refused(WindowsUserDirectories, { { "USERPROFILE", R"(\\?\C:\Users\j)" } }));
    CHECK_FALSE(refused(WindowsUserDirectories, { { "USERPROFILE", R"(\\.\C:\Users\j)" } }));
    // A UNC prefix that names no share is no absolute path: std::filesystem would not call it one, and
    // key custody's precondition would end the process.
    for (auto const* path: { R"(\\)", R"(\\server)", R"(\\server\)", R"(\\\share)", R"(\\server\\share)" })
    {
        INFO(path);
        CHECK(refused(WindowsUserDirectories, { { "USERPROFILE", path } }));
    }
    CHECK_FALSE(refused(WindowsUserDirectories, { { "USERPROFILE", "C:/Users/j" } }));
    // Nothing to derive either directory from.
    CHECK(refused(PosixUserDirectories, {}));
    CHECK(refused(WindowsUserDirectories, {}));
    // One role alone is not enough: both must be found.
    CHECK(refused(PosixUserDirectories, { { "XDG_CONFIG_HOME", "/x/config" } }));
    CHECK(refused(PosixUserDirectories, { { "XDG_CACHE_HOME", "/x/cache" } }));
}

TEST_CASE("UserDirectories.componentsAreSingleNames")
{
    // What key custody walks below a base must be single names under the rules of the system it is for.
    for (auto const* const table: { &PosixUserDirectories, &DarwinUserDirectories, &WindowsUserDirectories })
        for (auto const& row: table->rows)
        {
            CHECK_FALSE(row.path.empty());
            for (auto const name: row.path)
                CHECK(isoline::cache::isSingleName(name, table->policy()));
            for (auto const name: row.belowBase)
                CHECK(isoline::cache::isSingleName(name, table->policy()));
        }
}

TEST_CASE("UserDirectories.feedKeyCustody")
{
    // The host's rows hand key custody a user's directory and Isoline's components: on a fresh account,
    // whose home holds none of them yet, it opens the home and creates the rest.
    auto const home =
        std::filesystem::absolute(std::filesystem::path { ISOLINE_CLI_SCRATCH_DIR } / "user-directories");
    std::filesystem::remove_all(home);
    std::filesystem::create_directories(home);
    auto const homeText = core::pathToUtf8(home);
    auto const directories =
        userDirectories(FakeEnvironment { { { "HOME", homeText }, { "USERPROFILE", homeText } } });
    REQUIRE(directories.has_value());
    CHECK(userDirectories(FakeEnvironment {}, hostUserDirectories()) == std::nullopt);
    auto fixture = NativeFileSystemFixture {};
    auto const location = fixture.run(
        isoline::cache::openUserDirectory(fixture.fileSystem(), directories->keyBase, directories->keyPath));
    REQUIRE(location.has_value());
    CHECK(location->baseDirectory == home);
    REQUIRE(location->keyDirectory.size() > directories->keyPath.size());
    CHECK(std::vector<std::string>(location->keyDirectory.end()
                                       - static_cast<std::ptrdiff_t>(directories->keyPath.size()),
                                   location->keyDirectory.end())
          == directories->keyPath);
}
