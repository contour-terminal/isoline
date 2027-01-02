// SPDX-License-Identifier: Apache-2.0
// wasi:filesystem's path operations and directory streams (P14a Task 15), over the in-memory file system:
// every path resolves beneath its descriptor, and every refusal is a row.

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/PathPolicy.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/filesystem/ErrorMapping.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>
#include <isoline/wasi/testing/FilesystemGuest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::FilesystemGuest;
using isoline::wasi::testing::fsFutureError;
using isoline::wasi::testing::GuestRig;
using isoline::wasi::testing::WasiFixture;
namespace api = isoline::component::api;
namespace typed = isoline::component::api::typed;
namespace fs = core::fs;
namespace types = filesystem::types;

namespace
{

/// The case index of @p label.
[[nodiscard]] std::size_t caseOf(std::string_view label)
{
    return filesystem::caseIndexOf(label);
}

/// A test world: the in-memory file system, a store whose instance imports the descriptor type, and host
/// descriptors in it.
struct World
{
    World(): rig { fixture, FilesystemGuest }, context { rig.store() } {}

    /// A world whose store is of @p config.
    explicit World(api::ComponentConfig const& config):
        rig { fixture, FilesystemGuest, {}, WasiLimits {}, config }, context { rig.store() }
    {
    }

    /// Drives @p task, which may hop onto the event loop, to its end, and REQUIREs its host result.
    template <typename T>
    [[nodiscard]] T drive(core::async::Task<typed::HostResult<T>> task)
    {
        auto result = attempt(std::move(task));
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    /// Drives @p task, which may hop onto the event loop, to its end.
    template <typename T>
    [[nodiscard]] typed::HostResult<T> attempt(core::async::Task<typed::HostResult<T>> task)
    {
        task.handle().resume();
        for ([[maybe_unused]] auto const round: std::views::iota(0, 10'000))
        {
            if (task.done())
                break;
            auto moved = fixture.loop().drain();
            while (fixture.files().step())
                ++moved;
            if (moved == 0)
                break;
        }
        REQUIRE(task.done());
        return task.result();
    }

    /// The environment of descriptors over @p policy.
    [[nodiscard]] filesystem::DescriptorEnvironment environment(
        fs::PathPolicy const& policy = fs::posixPathPolicy())
    {
        auto made = filesystem::descriptorEnvironment(fixture.services(), limits, rig.host().resourceTypes());
        made.pathPolicy = &policy;
        return made;
    }

    /// An own of a host descriptor over @p descriptor, the store holding it.
    [[nodiscard]] typed::Own<types::IDescriptor> own(std::shared_ptr<fs::IDescriptor> descriptor,
                                                     fs::PathPolicy const& policy = fs::posixPathPolicy())
    {
        auto call = typed::HostCall { context };
        auto made = call.adopt<types::IDescriptor>(
            rig.host().resourceTypes().filesystemTypesDescriptor,
            std::make_unique<filesystem::HostDescriptor>(std::move(descriptor), environment(policy)));
        REQUIRE(made.has_value());
        return std::move(*made);
    }

    /// The host descriptor @p handle names.
    template <typename Handle>
    [[nodiscard]] filesystem::HostDescriptor& host(Handle const& handle)
    {
        auto call = typed::HostCall { context };
        auto* const object =
            call.object<types::IDescriptor>(rig.host().resourceTypes().filesystemTypesDescriptor, handle);
        auto* const descriptor = dynamic_cast<filesystem::HostDescriptor*>(object);
        REQUIRE(descriptor != nullptr);
        return *descriptor;
    }

    /// A call's HostCall.
    [[nodiscard]] typed::HostCall call() { return typed::HostCall { context }; }

    /// The root of the in-memory file system, read and mutate-directory.
    [[nodiscard]] std::shared_ptr<fs::IDescriptor> root() { return fixture.files().root(); }

    WasiFixture fixture {};
    WasiLimits limits {};
    GuestRig rig;
    api::HostComponentContext context;
};

/// The error case of @p result (REQUIREd: an error).
template <typename T>
[[nodiscard]] std::size_t errorCaseOf(std::expected<T, filesystem::ErrorCode> const& result)
{
    REQUIRE_FALSE(result.has_value());
    return result.error().index();
}

/// Flags of @p bits.
template <typename Flags>
[[nodiscard]] Flags flags(uint32_t bits)
{
    return Flags { .bits = bits };
}

} // namespace

TEST_CASE("Paths.openCreateReadBack")
{
    auto world = World {};
    auto root = world.own(world.root());
    auto& directory = world.host(root);
    auto created = world.drive(directory.openAt(
        world.call(),
        flags<types::PathFlags>(0),
        "f",
        flags<types::OpenFlags>(types::OpenFlags::Create | types::OpenFlags::Truncate),
        flags<types::DescriptorFlags>(types::DescriptorFlags::Read | types::DescriptorFlags::Write)));
    REQUIRE(created.has_value());
    auto const file = world.host(*created).share();
    REQUIRE(world.fixture.run(file->write({ std::byte { 'x' } }, 0)).has_value());
    auto reopened =
        world.drive(directory.openAt(world.call(),
                                     flags<types::PathFlags>(0),
                                     "f",
                                     flags<types::OpenFlags>(0),
                                     flags<types::DescriptorFlags>(types::DescriptorFlags::Read)));
    REQUIRE(reopened.has_value());
    auto const chunk = world.fixture.run(world.host(*reopened).share()->read(16, 0));
    REQUIRE(chunk.has_value());
    CHECK(chunk->bytes == std::vector<std::byte> { std::byte { 'x' } });
    // A child carries no right its parent could not grant (P13 D10), and nothing opens above the root.
    auto const writable =
        world.drive(directory.openAt(world.call(),
                                     flags<types::PathFlags>(0),
                                     "../f",
                                     flags<types::OpenFlags>(0),
                                     flags<types::DescriptorFlags>(types::DescriptorFlags::Read)));
    CHECK(errorCaseOf(writable) == caseOf("not-permitted"));
}

TEST_CASE("Paths.openWithoutAccessModeReads")
{
    // `open-at` is `openat`, whose zero access mode is `O_RDONLY` (the suite's `filesystem-flags-and-type`
    // and `filesystem-metadata-hash`): neither `read` nor `write` asked for is `read`; either asked for is
    // kept.
    auto world = World {};
    world.fixture.files().model().addFile("d/f", "abc");
    auto root = world.own(world.root());
    auto& directory = world.host(root);
    auto open = [&](std::string path, uint32_t open, uint32_t rights) {
        auto made = world.drive(directory.openAt(world.call(),
                                                 flags<types::PathFlags>(0),
                                                 std::move(path),
                                                 flags<types::OpenFlags>(open),
                                                 flags<types::DescriptorFlags>(rights)));
        REQUIRE(made.has_value());
        return std::move(*made);
    };
    auto flagsOf = [&](typed::Own<types::IDescriptor> const& descriptor) {
        auto const got = world.drive(world.host(descriptor).getFlags(world.call()));
        REQUIRE(got.has_value());
        return got->bits;
    };
    CHECK(flagsOf(open("d", 0, 0)) == types::DescriptorFlags::Read);
    CHECK(flagsOf(open("d/f", 0, 0)) == types::DescriptorFlags::Read);
    CHECK(flagsOf(open("d/f", 0, types::DescriptorFlags::Write)) == types::DescriptorFlags::Write);
    CHECK(flagsOf(open("d/f", 0, types::DescriptorFlags::FileIntegritySync))
          == (types::DescriptorFlags::Read | types::DescriptorFlags::FileIntegritySync));
    // A directory opened to mutate alone still opens what lies beneath it.
    auto mutating = open("d", types::OpenFlags::Directory, types::DescriptorFlags::MutateDirectory);
    CHECK(flagsOf(mutating) == (types::DescriptorFlags::Read | types::DescriptorFlags::MutateDirectory));
    auto const beneath =
        world.drive(world.host(mutating).openAt(world.call(),
                                                flags<types::PathFlags>(0),
                                                "f",
                                                flags<types::OpenFlags>(0),
                                                flags<types::DescriptorFlags>(types::DescriptorFlags::Read)));
    CHECK(beneath.has_value());
}

TEST_CASE("Paths.createImpliesWrite")
{
    // The coordinator's ruling (P14a, the suite's `filesystem-flags-and-type`): `open-at` with `create` opens
    // for writing too, as Wasmtime does. It widens no grant: `create` needs the base's `mutate-directory`,
    // which is all an explicit `write` needs.
    auto world = World {};
    world.fixture.files().model().addDirectory("ro");
    auto root = world.own(world.root());
    auto& directory = world.host(root);
    auto open = [&](filesystem::HostDescriptor& base, std::string path, uint32_t open, uint32_t rights) {
        return world.drive(base.openAt(world.call(),
                                       flags<types::PathFlags>(0),
                                       std::move(path),
                                       flags<types::OpenFlags>(open),
                                       flags<types::DescriptorFlags>(rights)));
    };
    auto flagsOf = [&](typed::Own<types::IDescriptor> const& descriptor) {
        auto const got = world.drive(world.host(descriptor).getFlags(world.call()));
        REQUIRE(got.has_value());
        return got->bits;
    };
    auto const readWrite = types::DescriptorFlags::Read | types::DescriptorFlags::Write;
    auto readCreated = open(directory, "a", types::OpenFlags::Create, types::DescriptorFlags::Read);
    REQUIRE(readCreated.has_value());
    CHECK(flagsOf(*readCreated) == readWrite);
    CHECK(world.fixture.run(world.host(*readCreated).share()->write({ std::byte { 'x' } }, 0)).has_value());
    auto bareCreated = open(directory, "b", types::OpenFlags::Create, 0);
    REQUIRE(bareCreated.has_value());
    CHECK(flagsOf(*bareCreated) == readWrite);
    auto writeCreated = open(directory, "c", types::OpenFlags::Create, types::DescriptorFlags::Write);
    REQUIRE(writeCreated.has_value());
    CHECK(flagsOf(*writeCreated) == types::DescriptorFlags::Write);
    // An existing file opened with `create` is written too; one opened without it is not.
    auto existing = open(directory, "a", types::OpenFlags::Create, types::DescriptorFlags::Read);
    REQUIRE(existing.has_value());
    CHECK(flagsOf(*existing) == readWrite);
    auto plain = open(directory, "a", 0, types::DescriptorFlags::Read);
    REQUIRE(plain.has_value());
    CHECK(flagsOf(*plain) == types::DescriptorFlags::Read);
    // A base without `mutate-directory` creates nothing, so `create` gains no `write` there.
    auto readOnly = open(directory, "ro", types::OpenFlags::Directory, types::DescriptorFlags::Read);
    REQUIRE(readOnly.has_value());
    auto const refused =
        open(world.host(*readOnly), "n", types::OpenFlags::Create, types::DescriptorFlags::Read);
    CHECK(errorCaseOf(refused) == caseOf("not-permitted"));
}

TEST_CASE("Paths.renameAndLinkAcrossDescriptors")
{
    auto world = World {};
    world.fixture.files().model().addFile("one/a", "A");
    world.fixture.files().model().addDirectory("two");
    auto root = world.own(world.root());
    auto& directory = world.host(root);
    auto opened = [&](std::string path) {
        auto made = world.drive(
            directory.openAt(world.call(),
                             flags<types::PathFlags>(0),
                             std::move(path),
                             flags<types::OpenFlags>(types::OpenFlags::Directory),
                             flags<types::DescriptorFlags>(types::DescriptorFlags::Read
                                                           | types::DescriptorFlags::MutateDirectory)));
        REQUIRE(made.has_value());
        return std::move(*made);
    };
    auto one = opened("one");
    auto two = opened("two");
    auto const renamed = world.drive(world.host(one).renameAt(world.call(), "a", two.borrow(), "b"));
    REQUIRE(renamed.has_value());
    auto const moved = world.drive(world.host(two).statAt(world.call(), flags<types::PathFlags>(0), "b"));
    REQUIRE(moved.has_value());
    CHECK(moved->size == 1);
    CHECK(errorCaseOf(world.drive(world.host(one).statAt(world.call(), flags<types::PathFlags>(0), "a")))
          == caseOf("no-entry"));
    // A hard link that follows a final symbolic link is refused (P13 D4).
    auto const followed = world.drive(world.host(two).linkAt(
        world.call(), flags<types::PathFlags>(types::PathFlags::SymlinkFollow), "b", one.borrow(), "c"));
    CHECK(errorCaseOf(followed) == caseOf("invalid"));
    auto const linked =
        world.drive(world.host(two).linkAt(world.call(), flags<types::PathFlags>(0), "b", one.borrow(), "c"));
    CHECK(linked.has_value());
}

TEST_CASE("Paths.symlinkAbsoluteRefused")
{
    auto world = World {};
    auto root = world.own(world.root());
    auto const made = world.drive(world.host(root).symlinkAt(world.call(), "/etc/passwd", "l"));
    CHECK(errorCaseOf(made) == caseOf("not-permitted"));
    auto const escaping =
        world.drive(world.host(root).statAt(world.call(), flags<types::PathFlags>(0), "../x"));
    CHECK(errorCaseOf(escaping) == caseOf("not-permitted"));
}

TEST_CASE("Paths.readlinkRootedIsNotPermitted")
{
    auto world = World {};
    auto& model = world.fixture.files().model();
    model.addSymlink("absolute", "/etc");
    model.addSymlink("drive", "C:x");
    model.addSymlink("rooted", "\\x");
    model.addSymlink("relative", "a/b");
    auto posix = world.own(world.root());
    auto windows = world.own(world.root(), fs::windowsPathPolicy());
    auto readlink = [&](typed::Own<types::IDescriptor> const& directory, std::string path) {
        return world.drive(world.host(directory).readlinkAt(world.call(), std::move(path)));
    };
    CHECK(errorCaseOf(readlink(posix, "absolute")) == caseOf("not-permitted"));
    CHECK(errorCaseOf(readlink(windows, "drive")) == caseOf("not-permitted"));
    CHECK(errorCaseOf(readlink(windows, "rooted")) == caseOf("not-permitted"));
    auto const relative = readlink(posix, "relative");
    REQUIRE(relative.has_value());
    CHECK(*relative == "a/b");
}

TEST_CASE("Paths.readlinkSpellsSlash")
{
    // WASI separates with `/` alone: a Windows target's `\` reads `/`, a POSIX one's is a name's byte.
    struct Row
    {
        std::string_view target;
        fs::PathPolicy const* policy;
        std::string_view read;
    };
    auto const rows = std::to_array<Row>({
        { .target = "a\\b", .policy = &fs::windowsPathPolicy(), .read = "a/b" },
        { .target = "..\\x/y", .policy = &fs::windowsPathPolicy(), .read = "../x/y" },
        { .target = "a/b", .policy = &fs::windowsPathPolicy(), .read = "a/b" },
        { .target = "a\\b", .policy = &fs::posixPathPolicy(), .read = "a\\b" },
        { .target = "", .policy = &fs::posixPathPolicy(), .read = "" },
    });
    for (auto const& row: rows)
    {
        INFO(row.target);
        CHECK(filesystem::guestLinkTarget(std::string { row.target }, *row.policy) == row.read);
    }

    // And readlink-at answers so, the climbing target included: the walk, not readlink, contains it.
    auto world = World {};
    auto& model = world.fixture.files().model();
    model.addSymlink("backslash", "a\\b");
    model.addSymlink("climbing", "..\\x");
    auto windows = world.own(world.root(), fs::windowsPathPolicy());
    auto posix = world.own(world.root());
    auto readlink = [&](typed::Own<types::IDescriptor> const& directory, std::string path) {
        return world.drive(world.host(directory).readlinkAt(world.call(), std::move(path)));
    };
    auto const backslash = readlink(windows, "backslash");
    REQUIRE(backslash.has_value());
    CHECK(*backslash == "a/b");
    auto const climbing = readlink(windows, "climbing");
    REQUIRE(climbing.has_value());
    CHECK(*climbing == "../x");
    auto const kept = readlink(posix, "backslash");
    REQUIRE(kept.has_value());
    CHECK(*kept == "a\\b");
}

TEST_CASE("Paths.isSameObject")
{
    auto world = World {};
    world.fixture.files().model().addFile("f", "1");
    world.fixture.files().model().addFile("g", "2");
    auto root = world.own(world.root());
    auto& directory = world.host(root);
    auto open = [&](std::string path) {
        auto made =
            world.drive(directory.openAt(world.call(),
                                         flags<types::PathFlags>(0),
                                         std::move(path),
                                         flags<types::OpenFlags>(0),
                                         flags<types::DescriptorFlags>(types::DescriptorFlags::Read)));
        REQUIRE(made.has_value());
        return std::move(*made);
    };
    auto first = open("f");
    auto second = open("f");
    auto other = open("g");
    CHECK(world.drive(world.host(first).isSameObject(world.call(), second.borrow())));
    CHECK_FALSE(world.drive(world.host(first).isSameObject(world.call(), other.borrow())));
    // A descriptor of another file system instance is never the same object (an FsError is `false`).
    auto foreign = isoline::testing::MemoryFileSystemFixture {};
    auto alien = world.own(std::shared_ptr<fs::IDescriptor> { foreign.root() });
    CHECK_FALSE(world.drive(world.host(first).isSameObject(world.call(), alien.borrow())));
}

TEST_CASE("Paths.mutationsAndStats")
{
    auto world = World {};
    auto root = world.own(world.root());
    auto& directory = world.host(root);
    REQUIRE(world.drive(directory.createDirectoryAt(world.call(), "d")).has_value());
    CHECK(errorCaseOf(world.drive(directory.createDirectoryAt(world.call(), "d"))) == caseOf("exist"));
    world.fixture.files().model().addFile("d/f", "abc");
    auto const stat = world.drive(directory.statAt(world.call(), flags<types::PathFlags>(0), "d/f"));
    REQUIRE(stat.has_value());
    CHECK(stat->size == 3);
    auto const hash = world.drive(directory.metadataHashAt(world.call(), flags<types::PathFlags>(0), "d/f"));
    REQUIRE(hash.has_value());
    auto const when = types::Instant { .seconds = 7, .nanoseconds = 0 };
    REQUIRE(world
                .drive(directory.setTimesAt(
                    world.call(),
                    flags<types::PathFlags>(0),
                    "d/f",
                    types::NewTimestamp { std::in_place_index<0> },
                    types::NewTimestamp { std::in_place_index<2>,
                                          typed::Case<"timestamp", types::Instant> { .value = when } }))
                .has_value());
    CHECK(errorCaseOf(world.drive(directory.removeDirectoryAt(world.call(), "d"))) == caseOf("not-empty"));
    REQUIRE(world.drive(directory.unlinkFileAt(world.call(), "d/f")).has_value());
    REQUIRE(world.drive(directory.removeDirectoryAt(world.call(), "d")).has_value());
    CHECK(errorCaseOf(world.drive(directory.statAt(world.call(), flags<types::PathFlags>(0), "d")))
          == caseOf("no-entry"));
}

// A path longer than any system takes is refused before it waits for a thread, by every function that takes
// one.
TEST_CASE("Paths.longerThanAnySystemTakesIsNameTooLong")
{
    constexpr auto LongestPath = std::size_t { 3 } * 32'767;
    auto world = World {};
    auto root = world.own(world.root());
    auto& directory = world.host(root);
    auto const path = std::string(LongestPath + 1, 'p');
    auto const none = flags<types::PathFlags>(0);
    auto const now = types::NewTimestamp { std::in_place_index<1> };
    auto const call = [&world] {
        return world.call();
    };
    auto const cases = std::to_array<std::pair<std::string_view, std::size_t>>({
        { "create-directory-at", errorCaseOf(world.drive(directory.createDirectoryAt(call(), path))) },
        { "stat-at", errorCaseOf(world.drive(directory.statAt(call(), none, path))) },
        { "set-times-at", errorCaseOf(world.drive(directory.setTimesAt(call(), none, path, now, now))) },
        { "link-at, old",
          errorCaseOf(world.drive(directory.linkAt(call(), none, path, root.borrow(), "n"))) },
        { "link-at, new",
          errorCaseOf(world.drive(directory.linkAt(call(), none, "o", root.borrow(), path))) },
        { "open-at",
          errorCaseOf(world.drive(directory.openAt(
              call(), none, path, flags<types::OpenFlags>(0), flags<types::DescriptorFlags>(0)))) },
        { "readlink-at", errorCaseOf(world.drive(directory.readlinkAt(call(), path))) },
        { "remove-directory-at", errorCaseOf(world.drive(directory.removeDirectoryAt(call(), path))) },
        { "rename-at, old", errorCaseOf(world.drive(directory.renameAt(call(), path, root.borrow(), "n"))) },
        { "rename-at, new", errorCaseOf(world.drive(directory.renameAt(call(), "o", root.borrow(), path))) },
        { "symlink-at, old", errorCaseOf(world.drive(directory.symlinkAt(call(), path, "n"))) },
        { "symlink-at, new", errorCaseOf(world.drive(directory.symlinkAt(call(), "o", path))) },
        { "unlink-file-at", errorCaseOf(world.drive(directory.unlinkFileAt(call(), path))) },
        { "metadata-hash-at", errorCaseOf(world.drive(directory.metadataHashAt(call(), none, path))) },
    });
    for (auto const& [name, error]: cases)
    {
        INFO(name);
        CHECK(error == caseOf("name-too-long"));
    }
    // One byte less is the system's to judge.
    CHECK(errorCaseOf(world.drive(directory.statAt(call(), none, path.substr(1)))) == caseOf("no-entry"));
}

TEST_CASE("Paths.foreignStoreDescriptorTraps")
{
    // A handle of another store names no object here: the binding fails the call NoObject before the host
    // runs.
    auto world = World {};
    auto other = World {};
    auto root = other.own(other.root());
    auto call = world.call();
    CHECK(call.object<types::IDescriptor>(world.rig.host().resourceTypes().filesystemTypesDescriptor, root)
          == nullptr);
}

namespace
{

/// A guest listing a directory of @p count files (named f0, f1, …) through a descriptor it holds.
struct Listing
{
    explicit Listing(std::size_t count, WasiLimits limits = {}):
        rig { fixture, FilesystemGuest, Grants {}, limits }
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, count))
            fixture.files().model().addFile(std::format("dir/f{}", index), "");
        auto root = fixture.files().root();
        auto directory = fixture.run(root->openAt(
            fs::SymlinkPolicy::NoFollow, "dir", fs::OpenFlags::Directory, fs::DescriptorFlags::Read));
        REQUIRE(directory.has_value());
        auto shared = std::shared_ptr<fs::IDescriptor> { std::move(*directory) };
        watch = shared;
        auto own = rig.store().newObject(
            rig.host().resourceTypes().filesystemTypesDescriptor,
            std::make_unique<filesystem::HostDescriptor>(
                std::move(shared),
                filesystem::descriptorEnvironment(fixture.services(), limits, rig.host().resourceTypes())));
        REQUIRE(own.has_value());
        auto const value = *own;
        REQUIRE(rig.callWith("hold", [value](auto& builder) { builder.resource(value); }).end
                == isoline::wasi::testing::CallEnd::Returned);
    }

    /// The value of @p name called with @p args (REQUIREd to return).
    [[nodiscard]] uint32_t call(std::string_view name, std::vector<uint32_t> const& args = {})
    {
        auto const called = rig.call(name, args);
        REQUIRE(called.end == isoline::wasi::testing::CallEnd::Returned);
        REQUIRE(called.value.has_value());
        return *called.value;
    }

    WasiFixture fixture {};
    GuestRig rig;
    std::weak_ptr<fs::IDescriptor> watch; ///< The directory's descriptor.
};

} // namespace

TEST_CASE("Directories.readsEveryEntryOnce")
{
    auto listing = Listing { 1'000 };
    std::ignore = listing.call("dir-open");
    CHECK(listing.call("dir-count", { 64 }) == 1'000);
    CHECK(listing.call("future") == 0);
}

TEST_CASE("Directories.clampsToLimit")
{
    // Deviation: 5 000 entries, not 100 000 (the reference interpreter under ASan), and the guest posts 1 300
    // (its buffer is one page), not 2^28 − 1.
    auto limits = WasiLimits {};
    limits.maxDirectoryEntriesPerRead = 100;
    auto listing = Listing { 5'000, limits };
    std::ignore = listing.call("dir-open");
    CHECK(listing.call("dir-count", { 1'300 }) == 5'000);
    CHECK(listing.call("dir-most") == 100);
}

TEST_CASE("Directories.descriptorDroppedWhileListing")
{
    auto listing = Listing { 50 };
    std::ignore = listing.call("dir-open");
    std::ignore = listing.call("drop-descriptor");
    CHECK(listing.call("dir-count", { 8 }) == 50);
    CHECK(listing.call("future") == 0);
    CHECK(listing.watch.expired());
}

TEST_CASE("Directories.guestDropsStream")
{
    // Ten per read: the listing is parked, not finished, when the guest drops it.
    auto limits = WasiLimits {};
    limits.maxDirectoryEntriesPerRead = 10;
    auto listing = Listing { 50, limits };
    std::ignore = listing.call("dir-open");
    CHECK((listing.call("dir-read", { 10 }) >> 4U) == 10);
    std::ignore = listing.call("drop-descriptor");
    CHECK_FALSE(listing.watch.expired());
    std::ignore = listing.call("dir-drop");
    // The listing's coroutine let go of the descriptor and the directory stream; the future resolved.
    CHECK(listing.watch.expired());
    CHECK(listing.call("future") == 0);
}

// Where the store's streams have no more room, a listing takes one entry at a time, and every one; where
// there is none for the listing, it fails.
TEST_CASE("Directories.heldToTheStreamBudget")
{
    auto listing = Listing { 50, WasiLimits { .maxStreamHostBytes = PumpHeldBytes } };
    std::ignore = listing.call("dir-open");
    CHECK(listing.call("dir-count", { 64 }) == 50);
    CHECK(listing.call("dir-most") == 1);
    CHECK(listing.call("future") == 0);
    CHECK(listing.rig.context().streamBytes()->held() == 0);

    auto refused = Listing { 50, WasiLimits { .maxStreamHostBytes = PumpHeldBytes - 1 } };
    std::ignore = refused.call("dir-open");
    CHECK(refused.call("dir-count", { 64 }) == 0);
    CHECK(refused.call("future")
          == fsFutureError(static_cast<uint32_t>(filesystem::caseIndexOf("insufficient-memory"))));
}

TEST_CASE("Directories.zeroLengthReadTakesNothing")
{
    auto limits = WasiLimits {};
    limits.maxDirectoryEntriesPerRead = 10;
    auto listing = Listing { 50, limits };
    std::ignore = listing.call("dir-open");
    CHECK((listing.call("dir-read", { 5 }) >> 4U) == 5);
    auto const empty = listing.call("dir-read", { 0 });
    CHECK((empty & 0xFU) == 0);
    CHECK((empty >> 4U) == 0);
    CHECK(listing.call("dir-count", { 8 }) == 45);
}

TEST_CASE("Paths.openPastTheHostOwnCapFailsTheCall")
{
    // The store has room for few host owns: an open-at whose child it cannot adopt fails the call, and the
    // child's file is closed again.
    auto config = api::ComponentConfig {};
    config.limits.maxHostOwns = 4;
    auto world = World { config };
    world.fixture.files().model().addFile("f", "abc");
    auto root = world.own(world.root());
    auto& host = world.host(root);
    auto opened = std::vector<typed::Own<types::IDescriptor>> {};
    for ([[maybe_unused]] auto const attempt: std::views::iota(0, 16))
    {
        auto result = world.attempt(host.openAt(world.call(),
                                                flags<types::PathFlags>(0),
                                                "f",
                                                flags<types::OpenFlags>(0),
                                                flags<types::DescriptorFlags>(types::DescriptorFlags::Read)));
        if (!result)
            break;
        REQUIRE(result->has_value());
        opened.push_back(std::move(**result));
    }
    CHECK_FALSE(opened.empty());
    CHECK(opened.size() < 16);
}
