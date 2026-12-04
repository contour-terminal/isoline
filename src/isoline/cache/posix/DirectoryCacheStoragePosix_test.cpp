// SPDX-License-Identifier: Apache-2.0
//
// A storage on a native POSIX directory: the modes it creates and refuses, a FIFO and a link planted where
// an entry belongs, and the user's links above the cache directory.
#include <core/fs/FsError.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <sys/stat.h>

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/cache/testing/StorageTestSupport.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using isoline::cache::DirectoryCacheStorage;
using isoline::cache::StorageError;
using isoline::cache::StorageErrorCode;
using isoline::cache::toHex;
using isoline::cache::testing::contentsOf;
using isoline::cache::testing::CountingRandom;
using isoline::cache::testing::keyNumbered;
using isoline::testing::NativeFileSystemFixture;

namespace
{

constexpr auto Unlimited = std::uint64_t { 1 } << 32U;

/// A storage of `isoline` beneath a native directory, with the fixture its operations run on.
struct NativeStorage
{
    NativeFileSystemFixture fixture;
    CountingRandom random { 1 };
    std::unique_ptr<core::fs::IDescriptor> base;
    std::expected<std::unique_ptr<DirectoryCacheStorage>, StorageError> storage;

    explicit NativeStorage(std::filesystem::path const& directory):
        base { fixture.open(directory) },
        storage { fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock())) }
    {
    }
};

/// @return The POSIX mode bits of @p path, not following a link.
[[nodiscard]] unsigned modeOf(std::filesystem::path const& path)
{
    struct stat facts {};
    if (::lstat(path.c_str(), &facts) != 0)
        return 0;
    return facts.st_mode & 07777U;
}

[[nodiscard]] std::filesystem::path entryPathOf(std::filesystem::path const& directory, std::uint8_t number)
{
    return directory / "isoline" / "objects" / (toHex(keyNumbered(number)) + ".isoline");
}

} // namespace

TEST_CASE("DirectoryStorage.createsMode0700Directories")
{
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    auto native = NativeStorage { directory.path() };
    REQUIRE(native.storage.has_value());
    CHECK(modeOf(directory.path() / "isoline") == 0700U);
    CHECK(modeOf(directory.path() / "isoline" / "objects") == 0700U);
    CHECK(modeOf(directory.path() / "isoline" / "tmp") == 0700U);
    REQUIRE(native.fixture.run((*native.storage)->write(keyNumbered(1), contentsOf(4, 1))).has_value());
    CHECK(modeOf(entryPathOf(directory.path(), 1)) == 0600U);
}

TEST_CASE("DirectoryStorage.refusesAnExposedNativeDirectory")
{
    if (::geteuid() == 0)
        SKIP("root reaches every directory whatever its mode");
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    {
        auto native = NativeStorage { directory.path() };
        REQUIRE(native.storage.has_value());
    }
    REQUIRE(::chmod((directory.path() / "isoline" / "objects").c_str(), 0755) == 0);
    auto native = NativeStorage { directory.path() };
    REQUIRE_FALSE(native.storage.has_value());
    CHECK(native.storage.error().code == StorageErrorCode::Exposed);
    CHECK(native.storage.error().path == "isoline/objects");
    CHECK(modeOf(directory.path() / "isoline" / "objects") == 0755U);
}

TEST_CASE("DirectoryStorage.fifoEntryIsAMiss")
{
    // A FIFO where an entry belongs, its other end held open, so that a read of it would wait for data that
    // never comes. The handle's type makes it a miss first, well within the deadline.
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    {
        auto native = NativeStorage { directory.path() };
        REQUIRE(native.storage.has_value());
    }
    auto const fifoPath = entryPathOf(directory.path(), 3);
    REQUIRE(::mkfifo(fifoPath.c_str(), 0600) == 0);
    // O_RDWR holds both ends without waiting for a peer.
    auto const writer = ::open(fifoPath.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
    REQUIRE(writer >= 0);

    auto reading = std::async(std::launch::async, [&] {
        auto native = NativeStorage { directory.path() };
        if (!native.storage)
            return std::expected<std::optional<std::vector<std::byte>>, StorageError> {
                std::unexpect, native.storage.error()
            };
        return native.fixture.run((*native.storage)->read(keyNumbered(3), Unlimited));
    });
    auto const status = reading.wait_for(std::chrono::seconds { 5 });
    if (status != std::future_status::ready)
    {
        // Unblock a read that waits, so that the task ends and the case can fail rather than hang.
        auto const filler = std::vector<char>(64, 'f');
        [[maybe_unused]] auto const written = ::write(writer, filler.data(), filler.size());
        ::close(writer);
    }
    auto const read = reading.get();
    if (status == std::future_status::ready)
        ::close(writer);
    REQUIRE(status == std::future_status::ready);
    REQUIRE(read.has_value());
    CHECK_FALSE(read->has_value());
}

TEST_CASE("DirectoryStorage.nativeLinkInAnEntrysPlaceIsAMiss")
{
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    auto native = NativeStorage { directory.path() };
    REQUIRE(native.storage.has_value());
    auto const outside = directory.path() / "outside";
    std::ofstream { outside } << "the target's bytes";
    std::filesystem::create_symlink(outside, entryPathOf(directory.path(), 4));

    auto const read = native.fixture.run((*native.storage)->read(keyNumbered(4), Unlimited));
    REQUIRE(read.has_value());
    CHECK_FALSE(read->has_value());
}

TEST_CASE("DirectoryStorage.linksAboveTheBaseAreFollowed")
{
    // The base is opened by the system's own resolution, so a link on the way to it (a dotfile manager's
    // `~/.cache`) is the user's to make; the cache directory beneath it is still walked without links.
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    std::filesystem::create_directory(directory.path() / "real");
    std::filesystem::create_directory_symlink(directory.path() / "real", directory.path() / "alias");
    auto native = NativeStorage { directory.path() / "alias" };
    REQUIRE(native.storage.has_value());
    REQUIRE(native.fixture.run((*native.storage)->write(keyNumbered(5), contentsOf(6, 5))).has_value());
    CHECK(std::filesystem::is_regular_file(entryPathOf(directory.path() / "real", 5)));

    std::filesystem::create_directory_symlink(directory.path() / "real" / "isoline",
                                              directory.path() / "real" / "linked");
    auto linkedFixture = NativeFileSystemFixture {};
    auto linkedBase = linkedFixture.open(directory.path() / "real");
    auto random = CountingRandom { 2 };
    auto const linked = linkedFixture.run(
        DirectoryCacheStorage::open(*linkedBase, { "linked" }, random, linkedFixture.clock()));
    REQUIRE_FALSE(linked.has_value());
    CHECK(linked.error().code == StorageErrorCode::NotADirectory);
    CHECK(linked.error().path == "linked");
}

TEST_CASE("DirectoryStorage.permissionDenialIsNoContention")
{
    // EACCES on POSIX is a directory the user may not write, never another program holding the entry: a
    // replacement and a removal refused for it are Io, and the entry stays.
    if (::geteuid() == 0)
        SKIP("root writes every directory whatever its mode");
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    auto native = NativeStorage { directory.path() };
    REQUIRE(native.storage.has_value());
    REQUIRE(native.fixture.run((*native.storage)->write(keyNumbered(7), contentsOf(4, 7))).has_value());
    auto const objects = directory.path() / "isoline" / "objects";
    REQUIRE(::chmod(objects.c_str(), 0500) == 0);
    auto const written = native.fixture.run((*native.storage)->write(keyNumbered(7), contentsOf(4, 8)));
    auto const removed = native.fixture.run((*native.storage)->remove(keyNumbered(7)));
    REQUIRE(::chmod(objects.c_str(), 0700) == 0);

    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().code == StorageErrorCode::Io);
    REQUIRE(written.error().cause.has_value());
    CHECK(written.error().cause->code == core::fs::FsErrorCode::Access);
    REQUIRE_FALSE(removed.has_value());
    CHECK(removed.error().code == StorageErrorCode::Io);
    auto const read = native.fixture.run((*native.storage)->read(keyNumbered(7), Unlimited));
    REQUIRE(read.has_value());
    CHECK(*read == std::optional { contentsOf(4, 7) });
    CHECK(std::filesystem::is_empty(directory.path() / "isoline" / "tmp"));
}
