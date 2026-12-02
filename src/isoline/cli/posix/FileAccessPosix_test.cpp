// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>

#include <sys/stat.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <future>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include <isoline/cli/FileAccess.hpp>
#include <isoline/cli/Host.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using isoline::cli::FileErrorKind;
using isoline::cli::OutputDevice;
using isoline::cli::StandardStreams;
using isoline::cli::SystemFileAccess;
using isoline::testing::NativeFileSystemFixture;
using std::filesystem::perms;

TEST_CASE("SystemFileAccess.deviceWrittenInPlace")
{
    auto descriptors = NativeFileSystemFixture {};
    auto input = std::istringstream {};
    auto output = std::ostringstream {};
    auto const fileSystem = core::platform::NativeFileSystem {};
    auto files = SystemFileAccess {
        fileSystem,
        descriptors.fileSystem(),
        StandardStreams { .input = input, .output = output, .outputDevice = OutputDevice::Other },
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write
    };
    auto const bytes = std::vector<std::byte>(16, std::byte { 0x2a });
    SECTION("a device takes the bytes where it is")
    {
        REQUIRE(files.write("/dev/null", bytes).has_value());
        CHECK(std::filesystem::is_character_file("/dev/null"));
    }
    SECTION("a full device refuses them")
    {
        // /dev/full fails every write with ENOSPC, which the flush reports. Linux and FreeBSD have it;
        // macOS does not.
        if (!std::filesystem::exists("/dev/full"))
            SKIP("this host has no /dev/full");
        auto const written = files.write("/dev/full", bytes);
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error().kind == FileErrorKind::Unavailable);
        CHECK(std::filesystem::is_character_file("/dev/full"));
    }
}

TEST_CASE("SystemFileAccess.defaultNewFileMode")
{
    auto descriptors = NativeFileSystemFixture {};
    // The mode is 0666 less the umask, and reading it leaves the umask as it was.
    auto const previous = ::umask(027);
    auto const mode = isoline::cli::defaultNewFileMode();
    auto const after = ::umask(previous);
    CHECK(mode == static_cast<std::filesystem::perms>(0640));
    CHECK(after == 027);
}

TEST_CASE("SystemFileAccess.modes")
{
    auto descriptors = NativeFileSystemFixture {};
    // POSIX keeps a file's mode; Windows only a read-only attribute.
    auto input = std::istringstream {};
    auto output = std::ostringstream {};
    auto const fileSystem = core::platform::NativeFileSystem {};
    auto const newFileMode = perms::owner_read | perms::owner_write | perms::group_read;
    auto files = SystemFileAccess {
        fileSystem,
        descriptors.fileSystem(),
        StandardStreams { .input = input, .output = output, .outputDevice = OutputDevice::Other },
        newFileMode
    };
    auto const directory = std::filesystem::path { ISOLINE_CLI_SCRATCH_DIR } / "modes";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    auto const path = core::pathToUtf8(directory / "a.bin");
    auto const bytes = std::vector<std::byte>(4, std::byte { 0x2a });
    REQUIRE(files.write(path, bytes).has_value());
    CHECK((std::filesystem::status(directory / "a.bin").permissions() & perms::all) == newFileMode);
    // A replaced file keeps its mode.
    auto const mode = perms::owner_read | perms::owner_write | perms::others_read;
    std::filesystem::permissions(directory / "a.bin", mode);
    REQUIRE(files.write(path, bytes).has_value());
    CHECK((std::filesystem::status(directory / "a.bin").permissions() & perms::all) == mode);
}

TEST_CASE("SystemFileAccess.symlinkReplaced")
{
    auto descriptors = NativeFileSystemFixture {};
    // A link is replaced by a file of its target's mode; the target is left as it was.
    auto input = std::istringstream {};
    auto output = std::ostringstream {};
    auto const fileSystem = core::platform::NativeFileSystem {};
    auto files = SystemFileAccess {
        fileSystem,
        descriptors.fileSystem(),
        StandardStreams { .input = input, .output = output, .outputDevice = OutputDevice::Other },
        perms::owner_read | perms::owner_write
    };
    auto const directory = std::filesystem::path { ISOLINE_CLI_SCRATCH_DIR } / "symlink";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    auto const old = std::vector<std::byte>(3, std::byte { 'o' });
    REQUIRE(files.write(core::pathToUtf8(directory / "target"), old).has_value());
    auto const mode = perms::owner_read | perms::owner_write | perms::group_read | perms::others_read;
    std::filesystem::permissions(directory / "target", mode);
    std::filesystem::create_symlink("target", directory / "link");
    auto const bytes = std::vector<std::byte>(5, std::byte { 'n' });
    REQUIRE(files.write(core::pathToUtf8(directory / "link"), bytes).has_value());
    CHECK_FALSE(std::filesystem::is_symlink(directory / "link"));
    CHECK(descriptors.run(files.read(core::pathToUtf8(directory / "link"), 16)) == bytes);
    CHECK(descriptors.run(files.read(core::pathToUtf8(directory / "target"), 16)) == old);
    CHECK((std::filesystem::status(directory / "link").permissions() & perms::all) == mode);
}

TEST_CASE("FileAccess.fifoIsRefused")
{
    // A FIFO named as an input is refused on its handle, without waiting for a writer: bounded, so that a
    // read that did wait fails the case instead of holding the run.
    auto const directory = std::filesystem::path { ISOLINE_CLI_SCRATCH_DIR } / "fifo";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    auto const fifo = directory / "input.wasm";
    REQUIRE(::mkfifo(fifo.c_str(), 0600) == 0);
    auto outcome = std::async(std::launch::async, [path = core::pathToUtf8(fifo)] {
        auto descriptors = NativeFileSystemFixture {};
        auto input = std::istringstream {};
        auto output = std::ostringstream {};
        auto const fileSystem = core::platform::NativeFileSystem {};
        auto files = SystemFileAccess {
            fileSystem,
            descriptors.fileSystem(),
            StandardStreams { .input = input, .output = output, .outputDevice = OutputDevice::Other },
            perms::owner_read | perms::owner_write
        };
        auto const read = descriptors.run(files.read(path, 1024));
        return read ? std::nullopt : std::optional { read.error().kind };
    });
    if (outcome.wait_for(std::chrono::seconds { 5 }) != std::future_status::ready)
    {
        // Unblock the reader with a writer, so that the case ends; it fails all the same.
        auto const writer = ::open(fifo.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (writer >= 0)
            ::close(writer);
        FAIL("reading a FIFO waited for a writer");
    }
    CHECK(outcome.get() == std::optional { FileErrorKind::NotARegularFile });
}

TEST_CASE("FileAccess.symlinkIsFollowed")
{
    // The user named the path, so every link on it is followed, the file's own and an absolute one
    // included; the file it reaches is decided on its handle.
    auto descriptors = NativeFileSystemFixture {};
    auto input = std::istringstream {};
    auto output = std::ostringstream {};
    auto const fileSystem = core::platform::NativeFileSystem {};
    auto files = SystemFileAccess {
        fileSystem,
        descriptors.fileSystem(),
        StandardStreams { .input = input, .output = output, .outputDevice = OutputDevice::Other },
        perms::owner_read | perms::owner_write
    };
    auto const directory = std::filesystem::path { ISOLINE_CLI_SCRATCH_DIR } / "read-symlink";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory / "real");
    auto const content = std::vector<std::byte>(3, std::byte { 'a' });
    REQUIRE(files.write(core::pathToUtf8(directory / "real" / "a.wasm"), content).has_value());
    std::filesystem::create_symlink("real/a.wasm", directory / "link.wasm");
    std::filesystem::create_symlink(directory / "real" / "a.wasm", directory / "absolute.wasm");
    std::filesystem::create_directory_symlink("real", directory / "linked");
    std::filesystem::create_symlink("real", directory / "directory.wasm");
    for (auto const& path:
         { directory / "link.wasm", directory / "absolute.wasm", directory / "linked" / "a.wasm" })
    {
        INFO(path);
        CHECK(descriptors.run(files.read(core::pathToUtf8(path), 16)) == content);
    }
    // A link to a directory reaches a directory, which is no file to read.
    auto const linkedDirectory =
        descriptors.run(files.read(core::pathToUtf8(directory / "directory.wasm"), 16));
    REQUIRE_FALSE(linkedDirectory.has_value());
    CHECK(linkedDirectory.error().kind == FileErrorKind::NotARegularFile);
}

TEST_CASE("FileAccess.searchOnlyParent")
{
    // A home of mode 0711 lets others search it, not read it: a file beneath it is read all the same.
    // Mode 0100 makes the directory so for its owner too.
    auto descriptors = NativeFileSystemFixture {};
    auto input = std::istringstream {};
    auto output = std::ostringstream {};
    auto const fileSystem = core::platform::NativeFileSystem {};
    auto files = SystemFileAccess {
        fileSystem,
        descriptors.fileSystem(),
        StandardStreams { .input = input, .output = output, .outputDevice = OutputDevice::Other },
        perms::owner_read | perms::owner_write
    };
    auto const directory = std::filesystem::path { ISOLINE_CLI_SCRATCH_DIR } / "search-only";
    if (std::filesystem::exists(directory))
        std::filesystem::permissions(directory, perms::owner_all);
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    auto const content = std::vector<std::byte>(3, std::byte { 'a' });
    REQUIRE(files.write(core::pathToUtf8(directory / "a.wasm"), content).has_value());
    std::filesystem::permissions(directory, perms::owner_exec);
    auto const restore = core::Finally { [&] {
        auto error = std::error_code {};
        std::filesystem::permissions(directory, perms::owner_all, error);
    } };
    CHECK(descriptors.run(files.read(core::pathToUtf8(directory / "a.wasm"), 16)) == content);
}
