// SPDX-License-Identifier: Apache-2.0
//
// A storage on a native Windows directory, where a rename onto a file another handle holds open depends on
// how that handle shares: it replaces the file where every handle shares its deletion, and is Contended
// where one does not.
#include <core/fs/Descriptor.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/cache/testing/PlatformFacts.hpp>
#include <isoline/cache/testing/StorageTestSupport.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

// Last: its min and max macros would break the templates of every header after it.
#include <windows.h>

using core::fs::DescriptorFlags;
using core::fs::OpenFlags;
using core::fs::SymlinkPolicy;
using isoline::cache::DirectoryCacheStorage;
using isoline::cache::StorageErrorCode;
using isoline::cache::toHex;
using isoline::cache::testing::contentsOf;
using isoline::cache::testing::CountingRandom;
using isoline::cache::testing::keyNumbered;
using isoline::testing::NativeFileSystemFixture;

TEST_CASE("DirectoryStorage.renameReplacesUnderAReader", "[.windows-native]")
{
    if (!isoline::cache::testing::renameReplacesAnOpenFile())
        SKIP("Wine refuses a rename onto a file another handle holds open, however it shares");
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    auto fixture = NativeFileSystemFixture {};
    auto base = fixture.open(directory.path());
    auto random = CountingRandom { 1 };
    auto const opened =
        fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
    REQUIRE(opened.has_value());
    REQUIRE(fixture.run((*opened)->write(keyNumbered(1), contentsOf(4'096, 0x0D))).has_value());

    auto readerFixture = NativeFileSystemFixture {};
    auto readerBase = readerFixture.open(directory.path());
    auto reader =
        readerFixture.run(readerBase->openAt(SymlinkPolicy::NoFollow,
                                             "isoline/objects/" + toHex(keyNumbered(1)) + ".isoline",
                                             OpenFlags::None,
                                             DescriptorFlags::Read));
    REQUIRE(reader.has_value());

    REQUIRE(fixture.run((*opened)->write(keyNumbered(1), contentsOf(4'096, 0x0E))).has_value());
    auto const old = readerFixture.run((*reader)->read(4'096, 0));
    REQUIRE(old.has_value());
    CHECK(old->bytes == contentsOf(4'096, 0x0D));
    auto const current = fixture.run((*opened)->read(keyNumbered(1), 1U << 20U));
    REQUIRE(current.has_value());
    REQUIRE(current->has_value());
    CHECK(**current == contentsOf(4'096, 0x0E));
}

TEST_CASE("DirectoryStorage.readerWithoutDeleteSharingContends")
{
    // A reader outside core-cpp (an antivirus scanner, a backup) opens the entry sharing reads only: the
    // entry can be neither replaced nor removed while it holds it. Both are Contended, never Io, and the
    // entry stays; once the reader lets go, the write goes through.
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    auto fixture = NativeFileSystemFixture {};
    auto base = fixture.open(directory.path());
    auto random = CountingRandom { 1 };
    auto const opened =
        fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
    REQUIRE(opened.has_value());
    REQUIRE(fixture.run((*opened)->write(keyNumbered(2), contentsOf(512, 0x21))).has_value());

    auto const entryPath = directory.path() / "isoline" / "objects" / (toHex(keyNumbered(2)) + ".isoline");
    auto* const reader = ::CreateFileW(entryPath.c_str(),
                                       GENERIC_READ,
                                       FILE_SHARE_READ,
                                       nullptr,
                                       OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL,
                                       nullptr);
    REQUIRE(reader != INVALID_HANDLE_VALUE);
    auto const written = fixture.run((*opened)->write(keyNumbered(2), contentsOf(512, 0x22)));
    auto const removed = fixture.run((*opened)->remove(keyNumbered(2)));
    auto const read = fixture.run((*opened)->read(keyNumbered(2), 1U << 20U));
    ::CloseHandle(reader);

    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().code == StorageErrorCode::Contended);
    REQUIRE_FALSE(removed.has_value());
    CHECK(removed.error().code == StorageErrorCode::Contended);
    REQUIRE(read.has_value());
    CHECK(*read == std::optional { contentsOf(512, 0x21) });
    CHECK(fixture.run((*opened)->write(keyNumbered(2), contentsOf(512, 0x23))).has_value());
}
