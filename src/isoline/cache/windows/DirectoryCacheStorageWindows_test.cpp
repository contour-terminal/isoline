// SPDX-License-Identifier: Apache-2.0
//
// A storage on a native Windows directory, where a rename over a file another handle holds open depends on
// how that handle shares. Wine maps renames to POSIX, so this proves something only on Windows itself.
#include <core/fs/Descriptor.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/cache/testing/StorageTestSupport.hpp>

// Last: its min and max macros would break the templates of every header after it.
#include <windows.h>

using core::fs::DescriptorFlags;
using core::fs::OpenFlags;
using core::fs::SymlinkPolicy;
using isoline::cache::DirectoryCacheStorage;
using isoline::cache::toHex;
using isoline::cache::testing::contentsOf;
using isoline::cache::testing::CountingRandom;
using isoline::cache::testing::keyNumbered;
using isoline::cache::testing::NativeFileSystemFixture;

namespace
{

/// @return Whether this process runs under Wine, whose ntdll exports wine_get_version.
[[nodiscard]] bool runsUnderWine()
{
    auto* const ntdll = ::GetModuleHandleW(L"ntdll.dll");
    return ntdll != nullptr && ::GetProcAddress(ntdll, "wine_get_version") != nullptr;
}

} // namespace

TEST_CASE("DirectoryStorage.renameReplacesUnderAReader", "[.windows-native]")
{
    if (runsUnderWine())
        SKIP("Wine renames as POSIX does, whatever a handle shares");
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
