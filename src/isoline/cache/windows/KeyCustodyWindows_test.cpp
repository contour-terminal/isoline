// SPDX-License-Identifier: Apache-2.0
//
// Key custody on Windows, where who may reach a file is its owner and DACL. Wine maps both to POSIX
// modes, so these cases prove something only on Windows itself: they are skipped under Wine. They are
// hidden ([.windows-native]): CTest's isoline_cache_windows_native runs them, under the windows-native
// label, on an elevated native runner.
#include <core/Utf8Path.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <expected>

#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

// Last: its min and max macros would break the templates of every header after it.
#include <windows.h>

using core::fs::DescriptorFlags;
using core::fs::OpenFlags;
using core::fs::SymlinkPolicy;
using isoline::cache::KeyCustodyConfig;
using isoline::cache::loadOrCreateKey;
using isoline::cache::testing::CountingRandom;
using isoline::testing::NativeFileSystemFixture;

namespace
{

/// @return Whether this process runs under Wine, whose ntdll exports wine_get_version.
[[nodiscard]] bool runsUnderWine()
{
    auto* const ntdll = ::GetModuleHandleW(L"ntdll.dll");
    return ntdll != nullptr && ::GetProcAddress(ntdll, "wine_get_version") != nullptr;
}

/// @return Whether this process's token is elevated (TokenElevation).
[[nodiscard]] bool runsElevated()
{
    auto* token = HANDLE {};
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) == 0)
        return false;
    auto elevation = TOKEN_ELEVATION {};
    auto returned = DWORD {};
    auto const queried =
        ::GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &returned);
    ::CloseHandle(token);
    return queried != 0 && elevation.TokenIsElevated != 0;
}

} // namespace

TEST_CASE("Key.elevatedCreationStaysUsable", "[.windows-native]")
{
    // On an elevated runner a file's default owner is BUILTIN\Administrators, which a later run without
    // elevation could not vouch for. An owner-only key is owned by the token's user, so a second load
    // (through a fresh descriptor) reads it back as owner-only and gets the same key.
    if (runsUnderWine())
        SKIP("Wine has no owners or DACLs of its own");
    // What this case is about is elevation: on a runner without it, it proves nothing, so it fails.
    REQUIRE(runsElevated());
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    auto random = CountingRandom { 1 };
    auto fixture = NativeFileSystemFixture {};
    auto base = fixture.open(directory.path());
    auto const created = fixture.run(
        loadOrCreateKey(*base, { "isoline", "key" }, random, fixture.clock(), KeyCustodyConfig {}));
    REQUIRE(created.has_value());

    auto reloadFixture = NativeFileSystemFixture {};
    auto reloadBase = reloadFixture.open(directory.path());
    auto const loaded = reloadFixture.run(loadOrCreateKey(
        *reloadBase, { "isoline", "key" }, random, reloadFixture.clock(), KeyCustodyConfig {}));
    REQUIRE(loaded.has_value());
    CHECK(loaded->id() == created->id());
    auto opened = reloadFixture.run(reloadBase->openAt(
        SymlinkPolicy::NoFollow, "isoline/key/cache.key", OpenFlags::None, DescriptorFlags::Read));
    REQUIRE(opened.has_value());
    auto const stat = reloadFixture.run((*opened)->stat());
    REQUIRE(stat.has_value());
    CHECK(stat->access == core::fs::AccessScope::OwnerOnly);
}

TEST_CASE("Key.nameWindowsCannotCreateIsRefused")
{
    // A missing directory of the user's path whose name Windows refuses (`|` is forbidden there) is a
    // clean refusal naming that path, never a precondition the process ends on.
    auto const directory = core::testing::ScopedTempDir { "isoline-key" };
    auto fixture = NativeFileSystemFixture {};
    auto const userDirectory = directory.path() / "a|b";
    auto const location =
        fixture.run(isoline::cache::openUserDirectory(fixture.fileSystem(), userDirectory, { "isoline" }));
    REQUIRE_FALSE(location.has_value());
    CHECK(location.error().error == isoline::cache::KeyError::NotAName);
    CHECK(location.error().path == core::pathToUtf8(userDirectory));
}
