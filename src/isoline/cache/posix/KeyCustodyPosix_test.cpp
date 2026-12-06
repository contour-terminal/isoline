// SPDX-License-Identifier: Apache-2.0
//
// Key custody on a POSIX file system: the mode bits, and a FIFO planted where the key belongs.
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <sys/stat.h>

#include <chrono>
#include <expected>
#include <filesystem>
#include <fstream>
#include <future>
#include <string>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using isoline::cache::KeyCustodyConfig;
using isoline::cache::KeyError;
using isoline::cache::KeyFailure;
using isoline::cache::loadOrCreateKey;
using isoline::cache::MacKey;
using isoline::cache::testing::CountingRandom;
using isoline::testing::NativeFileSystemFixture;

namespace
{

/// Loads the key in @p directory's "isoline".
[[nodiscard]] std::expected<MacKey, KeyFailure> loadIn(std::filesystem::path const& directory,
                                                       std::uint8_t seed = 1)
{
    auto fixture = NativeFileSystemFixture {};
    auto base = fixture.open(directory);
    auto random = CountingRandom { seed };
    return fixture.run(loadOrCreateKey(*base, { "isoline" }, random, fixture.clock(), KeyCustodyConfig {}));
}

/// The bytes of the file @p path, read by its size: slurped through an istreambuf_iterator instead, GCC 14's
/// release build reports a potential null dereference of the stream buffer.
[[nodiscard]] std::string contentOf(std::filesystem::path const& path)
{
    auto stream = std::ifstream { path, std::ios::binary };
    REQUIRE(stream.is_open());
    auto content = std::string(std::filesystem::file_size(path), '\0');
    stream.read(content.data(), static_cast<std::streamsize>(content.size()));
    REQUIRE(std::cmp_equal(stream.gcount(), content.size()));
    return content;
}

[[nodiscard]] ::mode_t modeOf(std::filesystem::path const& path)
{
    struct ::stat status {};
    REQUIRE(::lstat(path.c_str(), &status) == 0);
    return status.st_mode & 07777;
}

} // namespace

TEST_CASE("Key.nativeModesAreOwnerOnly")
{
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    REQUIRE(loadIn(directory.path()).has_value());
    CHECK(modeOf(directory.path() / "isoline") == 0700);
    CHECK(modeOf(directory.path() / "isoline" / "cache.key") == 0600);
}

TEST_CASE("Key.refusesAnExposedKey")
{
    if (::geteuid() == 0)
        SKIP("root reaches every file whatever its mode");
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    REQUIRE(loadIn(directory.path()).has_value());
    auto const keyPath = directory.path() / "isoline" / "cache.key";
    auto const before = contentOf(keyPath);
    REQUIRE(::chmod(keyPath.c_str(), 0644) == 0);
    auto const key = loadIn(directory.path(), 77);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Exposed);
    CHECK(key.error().path == "isoline/cache.key");
    CHECK_THAT(key.error().describe(), Catch::Matchers::ContainsSubstring("readable or writable by others"));
    // Never repaired: neither its bytes nor its mode.
    CHECK(contentOf(keyPath) == before);
    CHECK(modeOf(keyPath) == 0644);
}

TEST_CASE("Key.refusesAnExposedDirectory")
{
    if (::geteuid() == 0)
        SKIP("root reaches every file whatever its mode");
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    REQUIRE(loadIn(directory.path()).has_value());
    REQUIRE(::chmod((directory.path() / "isoline").c_str(), 0755) == 0);
    auto const key = loadIn(directory.path(), 77);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Exposed);
    CHECK(key.error().path == "isoline");
    CHECK(modeOf(directory.path() / "isoline") == 0755);
}

TEST_CASE("Key.fifoKeyIsRefused")
{
    // A FIFO where the key belongs, its other end held open, so that a read of it would wait for data
    // that never comes. The handle's type refuses it first, well within the deadline.
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    std::filesystem::create_directory(directory.path() / "isoline");
    REQUIRE(::chmod((directory.path() / "isoline").c_str(), 0700) == 0);
    auto const fifoPath = directory.path() / "isoline" / "cache.key";
    REQUIRE(::mkfifo(fifoPath.c_str(), 0600) == 0);
    // O_RDWR holds both ends without waiting for a peer.
    auto const writer = ::open(fifoPath.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    REQUIRE(writer >= 0);

    auto loading = std::async(std::launch::async, [&] { return loadIn(directory.path()); });
    auto const status = loading.wait_for(std::chrono::seconds { 5 });
    if (status != std::future_status::ready)
    {
        // Unblock a read that waits, so that the task ends and the case can fail rather than hang.
        auto const filler = std::vector<char>(MacKey::Bytes, 'f');
        auto const written = ::write(writer, filler.data(), filler.size());
        CHECK(std::cmp_equal(written, filler.size()));
    }
    auto const key = loading.get();
    ::close(writer);
    REQUIRE(status == std::future_status::ready);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::NotARegularFile);
    CHECK(key.error().path == "isoline/cache.key");
}

namespace
{

/// Opens the user directory @p userDirectory and loads the key in @p keyDirectory below it.
[[nodiscard]] std::expected<MacKey, KeyFailure> loadBelowUserDirectory(
    std::filesystem::path const& userDirectory, std::vector<std::string> keyDirectory)
{
    auto fixture = NativeFileSystemFixture {};
    auto location = fixture.run(
        isoline::cache::openUserDirectory(fixture.fileSystem(), userDirectory, std::move(keyDirectory)));
    if (!location)
        return std::unexpected { std::move(location).error() };
    auto random = CountingRandom { 1 };
    return fixture.run(loadOrCreateKey(
        *location->base, location->keyDirectory, random, fixture.clock(), KeyCustodyConfig {}));
}

} // namespace

TEST_CASE("Key.followsTheUsersOwnLinks")
{
    // A dotfile manager's ~/.config: a link with an absolute target. It is the user's, so it is followed;
    // the key directory below it is Isoline's, and is created there.
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    auto const home = directory.path() / "home";
    auto const dotfiles = directory.path() / "dotfiles" / "config";
    std::filesystem::create_directories(home);
    std::filesystem::create_directories(dotfiles);
    std::filesystem::create_directory_symlink(dotfiles, home / ".config");
    REQUIRE(std::filesystem::path { std::filesystem::read_symlink(home / ".config") }.is_absolute());
    auto const key = loadBelowUserDirectory(home / ".config", { "isoline" });
    REQUIRE(key.has_value());
    CHECK(std::filesystem::is_regular_file(dotfiles / "isoline" / "cache.key"));
    CHECK(modeOf(dotfiles / "isoline") == 0700);
}

TEST_CASE("Key.refusesALinkAtItsOwnDirectory")
{
    // isoline/ itself is Isoline's: a link there is refused, wherever it points.
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    auto const config = directory.path() / "config";
    auto const elsewhere = directory.path() / "elsewhere";
    std::filesystem::create_directories(config);
    std::filesystem::create_directories(elsewhere / "key");
    REQUIRE(::chmod(elsewhere.c_str(), 0700) == 0);
    REQUIRE(::chmod((elsewhere / "key").c_str(), 0700) == 0);
    SECTION("at isoline")
    {
        std::filesystem::create_directory_symlink(elsewhere, config / "isoline");
        auto const key = loadBelowUserDirectory(config, { "isoline", "key" });
        REQUIRE_FALSE(key.has_value());
        CHECK(key.error().error == KeyError::NotADirectory);
        CHECK(key.error().path == "isoline");
    }
    SECTION("at key")
    {
        std::filesystem::create_directories(config / "isoline");
        REQUIRE(::chmod((config / "isoline").c_str(), 0700) == 0);
        std::filesystem::create_directory_symlink(elsewhere / "key", config / "isoline" / "key");
        auto const key = loadBelowUserDirectory(config, { "isoline", "key" });
        REQUIRE_FALSE(key.has_value());
        CHECK(key.error().error == KeyError::NotADirectory);
        CHECK(key.error().path == "isoline/key");
    }
    CHECK_FALSE(std::filesystem::exists(elsewhere / "key" / "cache.key"));
}

TEST_CASE("Key.unwritableParentSaysSo")
{
    if (::geteuid() == 0)
        SKIP("root writes every directory whatever its mode");
    // A fresh account whose home cannot be written: ~/.config is missing, and its creation is what fails.
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    auto const home = directory.path() / "home";
    std::filesystem::create_directories(home);
    REQUIRE(::chmod(home.c_str(), 0500) == 0);
    auto const key = loadBelowUserDirectory(home / ".config", { "isoline" });
    REQUIRE(::chmod(home.c_str(), 0700) == 0);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Unwritable);
    CHECK(key.error().path == ".config");
    REQUIRE(key.error().cause.has_value());
    CHECK(key.error().cause->code == core::fs::FsErrorCode::Access);
    CHECK_THAT(key.error().describe(), Catch::Matchers::ContainsSubstring(".config: cannot be created"));
}

TEST_CASE("Key.backslashIsAPosixNamesOwn")
{
    // XDG_CONFIG_HOME=/home/u/a\b: on POSIX a backslash is a character of the name, which is missing here
    // and so created, never a precondition the process ends on.
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    auto const userDirectory = directory.path() / "a\\b";
    auto const key = loadBelowUserDirectory(userDirectory, { "isoline" });
    REQUIRE(key.has_value());
    CHECK(std::filesystem::is_regular_file(userDirectory / "isoline" / "cache.key"));
    CHECK(modeOf(userDirectory) == 0700);
}
