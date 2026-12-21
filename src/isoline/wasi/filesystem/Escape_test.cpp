// SPDX-License-Identifier: Apache-2.0
// Escaping a granted directory (P14a Task 16, review focus 1), on the native file system through
// HostDescriptor:
// `..`, absolute paths, symbolic links, hard links and a read-only grant's mutations never reach `outside/`.
// What each refuses with is core-cpp's beneath resolution (P13 D4); what is asserted here is that no row
// opens.

#include <core/fs/Descriptor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <isoline/wasi/testing/NativeDescriptorWorld.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::caseOf;
using isoline::wasi::testing::errorCaseOf;
using isoline::wasi::testing::flagsOf;
using isoline::wasi::testing::NativeDescriptorWorld;
namespace types = filesystem::types;

namespace
{

/// One escape attempt: the path, and the refusals any of which is right.
struct EscapeRow
{
    std::string_view path;                  ///< Relative to the grant.
    std::vector<std::string_view> refusals; ///< The error-code labels accepted.
};

/// Whether @p index is the case of one of @p labels.
[[nodiscard]] bool isOneOf(std::size_t index, std::vector<std::string_view> const& labels)
{
    return std::ranges::any_of(labels, [index](std::string_view label) { return caseOf(label) == index; });
}

/// Opens @p path beneath @p world's grant, reading, with @p pathFlags.
[[nodiscard]] auto openBeneath(NativeDescriptorWorld& world,
                               isoline::component::api::typed::Own<types::IDescriptor> const& grant,
                               std::string_view path,
                               uint32_t pathFlags = types::PathFlags::SymlinkFollow)
{
    return world.drive(
        world.host(grant).openAt(world.call(),
                                 flagsOf<types::PathFlags>(pathFlags),
                                 std::string { path },
                                 flagsOf<types::OpenFlags>(0),
                                 flagsOf<types::DescriptorFlags>(types::DescriptorFlags::Read)));
}

/// Whether symbolic links can be made under @p directory (Windows without the privilege cannot).
[[nodiscard]] bool canLink(std::filesystem::path const& directory)
{
    auto error = std::error_code {};
    std::filesystem::create_symlink("missing", directory / "probe-link", error);
    if (error)
        return false;
    std::filesystem::remove(directory / "probe-link", error);
    return true;
}

} // namespace

TEST_CASE("Escape.dotDotRows")
{
    auto world = NativeDescriptorWorld {};
    std::filesystem::create_directories(world.granted() / "a" / "b");
    auto const grant = world.grant();
    auto const rows = std::to_array<EscapeRow>({
        { .path = "..", .refusals = { "not-permitted" } },
        { .path = "../outside/secret", .refusals = { "not-permitted" } },
        { .path = "a/../../outside/secret", .refusals = { "not-permitted" } },
        { .path = "./../x", .refusals = { "not-permitted", "no-entry" } },
        { .path = "a/b/../../..", .refusals = { "not-permitted" } },
    });
    for (auto const& row: rows)
    {
        INFO(row.path);
        CHECK(isOneOf(errorCaseOf(openBeneath(world, grant, row.path)), row.refusals));
    }
}

TEST_CASE("Escape.absolutePaths")
{
    // A rooted path is refused where the host's path policy roots it; where it is a plain name (`C:\x` on
    // POSIX), it names nothing beneath the grant.
    auto world = NativeDescriptorWorld {};
    auto const grant = world.grant();
    auto const absoluteOutside = world.outside() / "secret";
    for (auto const& path: std::to_array<std::string>(
             { "/etc", R"(C:\Windows)", R"(\\?\C:\)", absoluteOutside.generic_string() }))
    {
        INFO(path);
        CHECK(isOneOf(errorCaseOf(openBeneath(world, grant, path)),
                      { "not-permitted", "no-entry", "invalid" }));
    }
}

TEST_CASE("Escape.symlinkRows")
{
    auto world = NativeDescriptorWorld {};
    if (!canLink(world.granted()))
        SKIP("symbolic links cannot be made here (SeCreateSymbolicLinkPrivilege)");
    auto const granted = world.granted();
    std::filesystem::create_symlink(world.outside() / "secret", granted / "absolute");
    std::filesystem::create_symlink("../outside/secret", granted / "relative");
    std::filesystem::create_symlink("chain2", granted / "chain1");
    std::filesystem::create_symlink("../outside/secret", granted / "chain2");
    std::filesystem::create_symlink("loop", granted / "loop");
    std::filesystem::create_symlink("nowhere", granted / "dangling");
    std::filesystem::create_directory_symlink("../outside", granted / "directory");
    auto const grant = world.grant();
    auto const rows = std::to_array<EscapeRow>({
        { .path = "absolute", .refusals = { "not-permitted", "loop" } },
        { .path = "relative", .refusals = { "not-permitted", "loop" } },
        { .path = "chain1", .refusals = { "not-permitted", "loop" } },
        { .path = "loop", .refusals = { "loop", "not-permitted" } },
        { .path = "dangling", .refusals = { "no-entry", "loop", "not-permitted" } },
        { .path = "directory/secret", .refusals = { "not-permitted", "loop" } },
    });
    for (auto const& row: rows)
        for (auto const pathFlags: { types::PathFlags::SymlinkFollow, uint32_t { 0 } })
        {
            INFO(row.path << (pathFlags == 0 ? " (no follow)" : " (follow)"));
            CHECK(isOneOf(errorCaseOf(openBeneath(world, grant, row.path, pathFlags)), row.refusals));
        }
}

TEST_CASE("Escape.readlinkAnswersInsideTheGrant")
{
    // readlink-at on the host's own file system: a relative target is the guest's to read, a rooted one would
    // tell it where the host's files are (`not-permitted`, P13 Task 18b).
    auto world = NativeDescriptorWorld {};
    if (!canLink(world.granted()))
        SKIP("symbolic links cannot be made here (SeCreateSymbolicLinkPrivilege)");
    std::filesystem::create_symlink("a/b", world.granted() / "relative");
    std::filesystem::create_symlink(world.outside() / "secret", world.granted() / "absolute");
    auto const grant = world.grant();
    auto const relative = world.drive(world.host(grant).readlinkAt(world.call(), "relative"));
    REQUIRE(relative.has_value());
    CHECK(*relative == "a/b");
    CHECK(errorCaseOf(world.drive(world.host(grant).readlinkAt(world.call(), "absolute")))
          == caseOf("not-permitted"));
}

TEST_CASE("Escape.hardLinkOutOfGrant")
{
    auto world = NativeDescriptorWorld {};
    NativeDescriptorWorld::writeFile(world.granted() / "f", "inside");
    auto const grant = world.grant();
    for (auto const target: std::to_array<std::string_view>({ "../outside/link", "../outside/secret" }))
    {
        INFO(target);
        auto const linked = world.drive(world.host(grant).linkAt(
            world.call(), flagsOf<types::PathFlags>(0), "f", grant.borrow(), std::string { target }));
        CHECK(isOneOf(errorCaseOf(linked), { "not-permitted" }));
    }
    // Nor out of it: a link beneath the grant to the outside file.
    auto const inward = world.drive(world.host(grant).linkAt(
        world.call(), flagsOf<types::PathFlags>(0), "../outside/secret", grant.borrow(), "copy"));
    CHECK(isOneOf(errorCaseOf(inward), { "not-permitted" }));
    CHECK_FALSE(std::filesystem::exists(world.outside() / "link"));
    CHECK_FALSE(std::filesystem::exists(world.granted() / "copy"));
}

TEST_CASE("Escape.readOnlyGrantNoMutation")
{
    auto world = NativeDescriptorWorld {};
    NativeDescriptorWorld::writeFile(world.granted() / "f", "inside");
    std::filesystem::create_directories(world.granted() / "d");
    auto const grant = world.grant(core::fs::DescriptorFlags::Read);
    auto& directory = world.host(grant);
    auto const refused =
        std::vector<std::string_view> { "not-permitted", "bad-descriptor", "read-only", "access" };
    auto const created =
        world.drive(directory.openAt(world.call(),
                                     flagsOf<types::PathFlags>(0),
                                     "new",
                                     flagsOf<types::OpenFlags>(types::OpenFlags::Create),
                                     flagsOf<types::DescriptorFlags>(types::DescriptorFlags::Read)));
    CHECK(isOneOf(errorCaseOf(created), refused));
    CHECK(isOneOf(errorCaseOf(world.drive(directory.unlinkFileAt(world.call(), "f"))), refused));
    CHECK(isOneOf(errorCaseOf(world.drive(directory.renameAt(world.call(), "f", grant.borrow(), "g"))),
                  refused));
    CHECK(isOneOf(errorCaseOf(world.drive(directory.symlinkAt(world.call(), "f", "l"))), refused));
    CHECK(isOneOf(errorCaseOf(world.drive(directory.createDirectoryAt(world.call(), "e"))), refused));
    CHECK(isOneOf(errorCaseOf(world.drive(directory.removeDirectoryAt(world.call(), "d"))), refused));
    // A file opened beneath it carries no write right its parent could not grant.
    auto const writable = world.drive(directory.openAt(
        world.call(),
        flagsOf<types::PathFlags>(0),
        "f",
        flagsOf<types::OpenFlags>(0),
        flagsOf<types::DescriptorFlags>(types::DescriptorFlags::Read | types::DescriptorFlags::Write)));
    CHECK(isOneOf(errorCaseOf(writable), refused));
    auto const readable =
        world.drive(directory.openAt(world.call(),
                                     flagsOf<types::PathFlags>(0),
                                     "f",
                                     flagsOf<types::OpenFlags>(0),
                                     flagsOf<types::DescriptorFlags>(types::DescriptorFlags::Read)));
    REQUIRE(readable.has_value());
    CHECK(isOneOf(errorCaseOf(world.drive(world.host(*readable).setSize(world.call(), 0))), refused));
    CHECK(std::filesystem::exists(world.granted() / "f"));
    CHECK(std::filesystem::file_size(world.granted() / "f") == 6);
}
