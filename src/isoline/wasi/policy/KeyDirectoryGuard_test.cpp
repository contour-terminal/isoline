// SPDX-License-Identifier: Apache-2.0
// The key-directory guard (P14a Task 16, D9): a grant that is, contains or lies beneath the key directory is
// refused on its opened handle, through a symbolic link on either path too, and the guard fails closed.

#include <core/async/testing/ManualExecutor.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/PathPolicy.hpp>
#include <core/fs/testing/InMemoryDescriptorFileSystem.hpp>
#include <core/platform/Clock.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <ranges>
#include <string>
#include <system_error>
#include <utility>

#include <isoline/testing/FileSystemFixtures.hpp>
#include <isoline/wasi/Grants.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/WasiServices.hpp>
#include <isoline/wasi/policy/KeyDirectoryGuard.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>

using namespace isoline::wasi;
using isoline::testing::MemoryFileSystemFixture;
using isoline::testing::NativeFileSystemFixture;
using isoline::wasi::policy::KeyDirectoryGuard;
namespace fs = core::fs;

namespace
{

/// @p path of @p files' model, opened as a preopen with @p flags.
[[nodiscard]] std::unique_ptr<fs::IDescriptor> openIn(MemoryFileSystemFixture& files,
                                                      std::string const& path,
                                                      fs::DescriptorFlags flags = fs::DescriptorFlags::Read)
{
    auto opened = files.run(files.model().openPreopen(std::filesystem::path { path }, flags));
    REQUIRE(opened.has_value());
    return std::move(*opened);
}

/// The refusal of @p verdict (REQUIREd: a refusal).
[[nodiscard]] GrantRefusal refusalOf(std::expected<void, GrantRefusal> const& verdict)
{
    REQUIRE_FALSE(verdict.has_value());
    return verdict.error();
}

/// Whether symbolic links can be made under @p directory (Windows without the privilege cannot).
[[nodiscard]] bool canLink(std::filesystem::path const& directory)
{
    auto error = std::error_code {};
    std::filesystem::create_directory_symlink(directory / "missing", directory / "probe-link", error);
    if (error)
        return false;
    std::filesystem::remove(directory / "probe-link", error);
    return true;
}

/// Whether the root an absolute path opens is the one `..` ends at from @p directory. It is, but under
/// qemu-user with a prefix (`-L`, QEMU_LD_PREFIX, as the qemu lanes set): `/` then opens the prefix, and `..`
/// still ends at the machine's own root.
[[nodiscard]] bool rootIsTheParentsRoot(std::filesystem::path const& directory)
{
    auto up = std::filesystem::canonical(directory);
    auto const root = up.root_path();
    auto const parents = std::ranges::distance(up.relative_path());
    for ([[maybe_unused]] auto const step: std::views::iota(std::ptrdiff_t { 0 }, parents))
        up /= "..";
    return std::filesystem::equivalent(root, up);
}

/// @p fixture's services with @p fileSystem in place of the in-memory one.
[[nodiscard]] WasiServices servicesOver(testing::WasiFixture& fixture, fs::IDescriptorFileSystem& fileSystem)
{
    auto const base = fixture.services();
    return WasiServices { .loop = base.loop,
                          .blocking = base.blocking,
                          .fileSystem = fileSystem,
                          .pathPolicy = base.pathPolicy,
                          .random = base.random,
                          .insecureRandom = base.insecureRandom,
                          .wallClock = base.wallClock,
                          .standardInput = base.standardInput,
                          .standardOutput = base.standardOutput,
                          .standardError = base.standardError,
                          .resolver = base.resolver,
                          .sockets = base.sockets,
                          .terminals = base.terminals,
                          .recorder = base.recorder };
}

/// A guard that, once its inner guard decided, runs @p after: a swap between the check and the open.
class AfterCheckGuard final: public IPreopenGuard
{
  public:
    AfterCheckGuard(IPreopenGuard const& inner, std::function<void()> after):
        _inner { &inner }, _after { std::move(after) }
    {
    }

    [[nodiscard]] core::async::Task<std::expected<void, GrantRefusal>> check(
        fs::IDescriptor const* opened) const override
    {
        auto verdict = co_await _inner->check(opened);
        _after();
        co_return verdict;
    }

  private:
    IPreopenGuard const* _inner;
    std::function<void()> _after;
};

} // namespace

TEST_CASE("KeyDirectoryGuard.rows")
{
    auto files = MemoryFileSystemFixture {};
    files.model().addDirectory("home/config/isoline/sub");
    files.model().addDirectory("home/other");
    auto const key = openIn(files, "/home/config/isoline");
    auto const guard = KeyDirectoryGuard { files.model(), *key };
    auto const verdict = [&](std::string const& path) {
        auto const opened = openIn(files, path);
        return files.run(guard.check(opened.get()));
    };
    CHECK(refusalOf(verdict("/home/config/isoline")) == GrantRefusal::IsKeyDirectory);
    CHECK(refusalOf(verdict("/home/config")) == GrantRefusal::ContainsKeyDirectory);
    CHECK(refusalOf(verdict("/")) == GrantRefusal::ContainsKeyDirectory);
    CHECK(refusalOf(verdict("/home/config/isoline/sub")) == GrantRefusal::InsideKeyDirectory);
    CHECK(verdict("/home/other").has_value());
    CHECK(refusalOf(files.run(guard.check(nullptr))) == GrantRefusal::IdentityUnavailable);
}

TEST_CASE("KeyDirectoryGuard.failsClosed")
{
    // A file system that cannot tell identities (FAT) answers Unsupported: refused.
    auto home = core::async::testing::ManualExecutor {};
    auto blocking = core::async::testing::ManualExecutor {};
    auto clock = core::platform::ManualWallClock {};
    auto blind = fs::testing::InMemoryDescriptorFileSystem { home,  blocking,
                                                             clock, fs::posixPathPolicy(),
                                                             64,    fs::testing::IdentityModel::Unavailable };
    blind.addDirectory("key");
    blind.addDirectory("other");
    auto const open = [&](std::string path) {
        auto opened = isoline::testing::driveToCompletion(
            blind.openPreopen(std::filesystem::path { std::move(path) }, fs::DescriptorFlags::Read),
            home,
            blocking);
        REQUIRE(opened.has_value());
        return std::move(*opened);
    };
    auto const key = open("/key");
    auto const other = open("/other");
    auto const guard = KeyDirectoryGuard { blind, *key };
    CHECK(refusalOf(isoline::testing::driveToCompletion(guard.check(other.get()), home, blocking))
          == GrantRefusal::IdentityUnavailable);

    // A grant of another file system instance is CrossDevice to relation(): refused.
    auto files = MemoryFileSystemFixture {};
    auto foreign = MemoryFileSystemFixture {};
    files.model().addDirectory("key");
    foreign.model().addDirectory("elsewhere");
    auto const ownKey = openIn(files, "/key");
    auto const foreignGrant = openIn(foreign, "/elsewhere");
    auto const sameInstance = KeyDirectoryGuard { files.model(), *ownKey };
    CHECK(refusalOf(files.run(sameInstance.check(foreignGrant.get()))) == GrantRefusal::IdentityUnavailable);
}

TEST_CASE("KeyDirectoryGuard.readOnlyGrantGuarded")
{
    auto fixture = testing::WasiFixture {};
    auto& model = fixture.files().model();
    model.addDirectory("home/config/isoline/sub");
    model.addDirectory("home/other");
    auto const key = openIn(fixture.files(), "/home/config/isoline");
    auto const guard = KeyDirectoryGuard { model, *key };
    auto const create = [&](std::string const& host, DirectoryAccess access) {
        auto grants = Grants {};
        grants.directories.push_back(DirectoryGrant {
            .hostDirectory = std::filesystem::path { host }, .guestPath = "/g", .access = access });
        return fixture.run(WasiContext::create(fixture.services(), std::move(grants), WasiLimits {}, &guard));
    };
    // `--read-only-dir` is guarded as `--dir` is.
    auto const readOnly = create("/home/config", DirectoryAccess::ReadOnly);
    REQUIRE_FALSE(readOnly.has_value());
    CHECK(readOnly.error().failure == WasiSetupFailure::GrantRefused);
    CHECK(readOnly.error().subject == "/home/config");
    CHECK(readOnly.error().refusal == GrantRefusal::ContainsKeyDirectory);
    auto const inside = create("/home/config/isoline/sub", DirectoryAccess::ReadWrite);
    REQUIRE_FALSE(inside.has_value());
    CHECK(inside.error().refusal == GrantRefusal::InsideKeyDirectory);
    auto const kept = create("/home/other", DirectoryAccess::ReadOnly);
    REQUIRE(kept.has_value());
    CHECK((*kept)->preopens().size() == 1);
}

TEST_CASE("KeyDirectoryGuard.symlinkedKeyPathComponent")
{
    // ~/.config is a link to /data/dotfiles/.config, and the key lies at ~/.config/isoline: a grant of
    // /data/dotfiles holds the key though no path text says so (review C1).
    auto const temporary = core::testing::ScopedTempDir { "isoline-key-guard" };
    auto const& root = temporary.path();
    if (!canLink(root))
        SKIP("symbolic links cannot be made here (SeCreateSymbolicLinkPrivilege)");
    std::filesystem::create_directories(root / "data" / "dotfiles" / "config" / "isoline");
    std::filesystem::create_directories(root / "home");
    std::filesystem::create_directory_symlink(root / "data" / "dotfiles" / "config",
                                              root / "home" / "config");
    auto native = NativeFileSystemFixture {};
    auto const key = native.open(root / "home" / "config" / "isoline");
    auto const guard = KeyDirectoryGuard { native.fileSystem(), *key };
    auto const dotfiles = native.open(root / "data" / "dotfiles");
    CHECK(refusalOf(native.run(guard.check(dotfiles.get()))) == GrantRefusal::ContainsKeyDirectory);
    auto const realKey = native.open(root / "data" / "dotfiles" / "config" / "isoline");
    CHECK(refusalOf(native.run(guard.check(realKey.get()))) == GrantRefusal::IsKeyDirectory);
}

TEST_CASE("KeyDirectoryGuard.symlinkedGrant")
{
    auto const temporary = core::testing::ScopedTempDir { "isoline-key-guard" };
    auto const& root = temporary.path();
    if (!canLink(root))
        SKIP("symbolic links cannot be made here (SeCreateSymbolicLinkPrivilege)");
    std::filesystem::create_directories(root / "config" / "isoline");
    std::filesystem::create_directory_symlink(root / "config", root / "grant");
    auto native = NativeFileSystemFixture {};
    auto const key = native.open(root / "config" / "isoline");
    auto const guard = KeyDirectoryGuard { native.fileSystem(), *key };
    auto const grant = native.open(root / "grant");
    CHECK(refusalOf(native.run(guard.check(grant.get()))) == GrantRefusal::ContainsKeyDirectory);
}

TEST_CASE("KeyDirectoryGuard.swapBetweenCheckAndOpen")
{
    // The grant's path names an unrelated directory when it is opened and checked, and the key directory
    // right after: the guest's preopen is the object checked, never what the path names later. The key
    // directory itself moves, not its parent: Windows renames an open directory, but no directory with an
    // open one beneath it, and the guard holds the key's handle.
    auto const temporary = core::testing::ScopedTempDir { "isoline-key-guard" };
    auto const& root = temporary.path();
    std::filesystem::create_directories(root / "parent" / "isoline");
    std::filesystem::create_directories(root / "grant");
    auto native = NativeFileSystemFixture {};
    auto fixture = testing::WasiFixture {};
    auto const key = native.open(root / "parent" / "isoline");
    auto const guard = KeyDirectoryGuard { native.fileSystem(), *key };
    auto const swapping =
        AfterCheckGuard { guard, [&root] {
                             std::filesystem::rename(root / "grant", root / "grant.old");
                             std::filesystem::rename(root / "parent" / "isoline", root / "grant");
                         } };
    auto grants = Grants {};
    grants.directories.push_back(DirectoryGrant {
        .hostDirectory = root / "grant", .guestPath = "/g", .access = DirectoryAccess::ReadWrite });
    auto context = native.run(WasiContext::create(
        servicesOver(fixture, native.fileSystem()), std::move(grants), WasiLimits {}, &swapping));
    // An unrelated directory is told by the mount table too, whose paths are read from `/`: where that is
    // another root than the grant's, the guard cannot tell, and refuses.
    if (!rootIsTheParentsRoot(root))
    {
        REQUIRE_FALSE(context.has_value());
        CHECK(context.error().refusal == GrantRefusal::IdentityUnavailable);
        SKIP("the emulator opens its prefix for /, so no grant can be told unrelated to the key directory");
    }
    REQUIRE(context.has_value());
    REQUIRE((*context)->preopens().size() == 1);
    auto const& kept = (*context)->preopens().front().descriptor;
    auto const checked = native.open(root / "grant.old");
    auto const keyNow = native.open(root / "grant");
    auto const isChecked = native.run(kept->isSameObject(checked.get()));
    REQUIRE(isChecked.has_value());
    CHECK(*isChecked);
    auto const isKey = native.run(kept->isSameObject(keyNow.get()));
    REQUIRE(isKey.has_value());
    CHECK_FALSE(*isKey);
}

TEST_CASE("KeyDirectoryGuard.unlistedRelationFailsClosed")
{
    // A relation a later core-cpp adds, which no row lists yet: refused, as an unknown identity is.
    for (auto const& row: policy::RelationRefusalRows)
        CHECK(policy::verdictOf(row.relation).has_value() == !row.refusal.has_value());
    auto const unlisted = policy::verdictOf(static_cast<fs::Relation>(0xFF));
    REQUIRE_FALSE(unlisted.has_value());
    CHECK(unlisted.error() == GrantRefusal::IdentityUnavailable);
}
