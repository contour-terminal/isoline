// SPDX-License-Identifier: Apache-2.0
// wasi:filesystem's descriptor I/O and metadata, and its preopens (P14a Task 14), over the in-memory file
// system.

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/filesystem/ErrorMapping.hpp>
#include <isoline/wasi/filesystem/HostDescriptor.hpp>
#include <isoline/wasi/testing/CliGuest.hpp>
#include <isoline/wasi/testing/FilesystemGuest.hpp>
#include <isoline/wasi/testing/WasiFixture.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using namespace isoline::wasi;
using isoline::wasi::testing::CallEnd;
using isoline::wasi::testing::CopyStatus;
using isoline::wasi::testing::countOf;
using isoline::wasi::testing::FilesystemGuest;
using isoline::wasi::testing::fsFutureError;
using isoline::wasi::testing::GuestRig;
using isoline::wasi::testing::statusOf;
using isoline::wasi::testing::WasiFixture;
namespace api = isoline::component::api;
namespace typed = isoline::component::api::typed;
namespace fs = core::fs;

namespace
{

/// The case index of `not-permitted`.
constexpr auto NotPermittedCase = filesystem::caseIndexOf("not-permitted");

/// The case index of `invalid`: a constant, as NotPermittedCase is, whose narrowing to the guest's u32 MSVC
/// sees fits (C4267 otherwise).
constexpr auto InvalidCase = filesystem::caseIndexOf("invalid");

/// The case index of `bad-descriptor`.
constexpr auto BadDescriptorCase = filesystem::caseIndexOf("bad-descriptor");

/// The value of a call that returned one (REQUIREd).
[[nodiscard]] uint32_t valueOf(isoline::wasi::testing::DrivenCall const& call)
{
    REQUIRE(call.end == CallEnd::Returned);
    REQUIRE(call.value.has_value());
    return *call.value;
}

/// Calls @p name, which returns nothing (REQUIREd).
void run(GuestRig& rig, std::string_view name, std::vector<uint32_t> const& args = {})
{
    REQUIRE(rig.call(name, args).end == CallEnd::Returned);
}

/// Calls @p name with the u64 @p value (REQUIREd to return).
void runWith64(GuestRig& rig, std::string_view name, uint64_t value)
{
    REQUIRE(rig.callWith(name, [value](auto& builder) { builder.scalar(value); }).end == CallEnd::Returned);
}

/// A test world: the fixture, a guest of FilesystemGuest, and the in-memory file system's root.
struct World
{
    World(): rig { fixture, FilesystemGuest } {}

    /// Writes @p text to the file @p path of the root.
    void makeFile(std::string const& path, std::string_view text)
    {
        auto root = fixture.files().root();
        auto file = fixture.run(root->openAt(fs::SymlinkPolicy::NoFollow,
                                             path,
                                             fs::OpenFlags::Create | fs::OpenFlags::Truncate,
                                             fs::DescriptorFlags::Read | fs::DescriptorFlags::Write));
        REQUIRE(file.has_value());
        auto bytes = std::vector<std::byte> {};
        for (auto const character: text)
            bytes.push_back(static_cast<std::byte>(character));
        auto const written = fixture.run((*file)->write(std::move(bytes), 0));
        REQUIRE(written.has_value());
    }

    /// The file @p path of the root, opened with @p flags.
    [[nodiscard]] std::shared_ptr<fs::IDescriptor> open(std::string const& path, fs::DescriptorFlags flags)
    {
        auto root = fixture.files().root();
        auto file = fixture.run(root->openAt(fs::SymlinkPolicy::NoFollow, path, fs::OpenFlags::None, flags));
        REQUIRE(file.has_value());
        return std::shared_ptr<fs::IDescriptor> { std::move(*file) };
    }

    /// What the file @p path holds.
    [[nodiscard]] std::string contents(std::string const& path)
    {
        auto file = open(path, fs::DescriptorFlags::Read);
        auto chunk = fixture.run(file->read(1 << 16, 0));
        REQUIRE(chunk.has_value());
        auto text = std::string {};
        for (auto const byte: chunk->bytes)
            text.push_back(static_cast<char>(byte));
        return text;
    }

    /// A host descriptor over @p descriptor.
    [[nodiscard]] std::unique_ptr<filesystem::HostDescriptor> hostDescriptor(
        std::shared_ptr<fs::IDescriptor> descriptor)
    {
        return std::make_unique<filesystem::HostDescriptor>(
            std::move(descriptor),
            filesystem::descriptorEnvironment(fixture.services(), WasiLimits {}, rig.host().resourceTypes()));
    }

    /// Hands the guest a descriptor over @p descriptor (its `hold`).
    void give(std::shared_ptr<fs::IDescriptor> descriptor)
    {
        auto own = rig.store().newObject(rig.host().resourceTypes().filesystemTypesDescriptor,
                                         hostDescriptor(std::move(descriptor)));
        REQUIRE(own.has_value());
        auto const value = *own;
        REQUIRE(rig.callWith("hold", [value](auto& builder) { builder.resource(value); }).end
                == CallEnd::Returned);
    }

    /// The bytes the guest holds at 0 .. @p count.
    [[nodiscard]] std::string bytesAt(uint32_t count)
    {
        auto text = std::string {};
        for (auto const at: std::views::iota(uint32_t { 0 }, count))
            text.push_back(static_cast<char>(valueOf(rig.call("byte", { at }))));
        return text;
    }

    /// Writes @p text through the guest's open output stream, one write.
    [[nodiscard]] uint32_t write(std::string_view text)
    {
        for (auto const [index, character]: std::views::zip(std::views::iota(uint32_t { 1024 }), text))
            run(rig, "poke", { index, static_cast<uint32_t>(static_cast<unsigned char>(character)) });
        return valueOf(rig.call("write", { static_cast<uint32_t>(text.size()) }));
    }

    /// Runs @p task, a host call's, to its end.
    template <typename T>
    [[nodiscard]] T await(core::async::Task<typed::HostResult<T>> task)
    {
        auto result = fixture.run(std::move(task));
        REQUIRE(result.has_value());
        return std::move(*result);
    }

    WasiFixture fixture {};
    GuestRig rig;
};

} // namespace

TEST_CASE("Descriptor.readViaStreamFromOffset")
{
    auto world = World {};
    world.makeFile("f", "0123456789");
    world.give(world.open("f", fs::DescriptorFlags::Read));
    runWith64(world.rig, "read-open", 3);
    auto const payload = valueOf(world.rig.call("read", { 100 }));
    REQUIRE(countOf(payload) == 7);
    CHECK(world.bytesAt(7) == "3456789");
    CHECK(statusOf(valueOf(world.rig.call("read", { 100 }))) == CopyStatus::Dropped);
    CHECK(valueOf(world.rig.call("future")) == 0);
}

TEST_CASE("Descriptor.neverReadIsBounded")
{
    // Deviation: the in-memory model allocates a file's size, so the file is 1 MiB, not a 10 GiB sparse one.
    // A stream the guest never reads reads nothing ahead; dropped, it lets go of the file.
    auto world = World {};
    world.makeFile("big", std::string(std::size_t { 1 } << 20U, 'x'));
    auto file = world.open("big", fs::DescriptorFlags::Read);
    auto const watch = std::weak_ptr<fs::IDescriptor> { file };
    world.give(std::move(file));
    runWith64(world.rig, "read-open", 0);
    run(world.rig, "drop-descriptor");
    // The stream's pump holds the one share left, and has read nothing (it reads on demand only).
    CHECK(watch.use_count() == 1);
    run(world.rig, "drop-stream");
    CHECK(watch.expired());
}

TEST_CASE("Pump.descriptorDroppedWhileReading")
{
    auto world = World {};
    world.makeFile("f", "abcdef");
    auto file = world.open("f", fs::DescriptorFlags::Read);
    auto const watch = std::weak_ptr<fs::IDescriptor> { file };
    world.give(std::move(file));
    runWith64(world.rig, "read-open", 0);
    run(world.rig, "drop-descriptor");
    REQUIRE(countOf(valueOf(world.rig.call("read", { 3 }))) == 3);
    REQUIRE(countOf(valueOf(world.rig.call("read", { 10 }))) == 3);
    CHECK(world.bytesAt(3) == "def");
    CHECK(statusOf(valueOf(world.rig.call("read", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(world.rig.call("future")) == 0);
    // The pump ended: the file closed with its last share.
    CHECK(watch.expired());
}

TEST_CASE("Descriptor.writeThenAppend")
{
    auto world = World {};
    world.makeFile("f", "");
    world.give(world.open("f", fs::DescriptorFlags::Read | fs::DescriptorFlags::Write));
    runWith64(world.rig, "write-open", 0);
    CHECK(countOf(world.write("ab")) == 2);
    run(world.rig, "close");
    CHECK(valueOf(world.rig.call("future")) == 0);
    run(world.rig, "append-open");
    CHECK(countOf(world.write("cd")) == 2);
    run(world.rig, "close");
    CHECK(valueOf(world.rig.call("future")) == 0);
    CHECK(world.contents("f") == "abcd");
}

TEST_CASE("Descriptor.readOnlyRefusesWrite")
{
    auto world = World {};
    world.makeFile("f", "keep");
    world.give(world.open("f", fs::DescriptorFlags::Read));
    runWith64(world.rig, "write-open", 0);
    CHECK(statusOf(world.write("x")) == CopyStatus::Dropped);
    CHECK(valueOf(world.rig.call("future")) == fsFutureError(NotPermittedCase));
    CHECK(world.contents("f") == "keep");
}

TEST_CASE("Descriptor.readPastLargestOffsetIsInvalid")
{
    // read-via-stream is `pread`: an offset no signed 64-bit file offset holds is `invalid`, not an empty
    // file (the suite's `filesystem-io`). The largest one that is held reads nothing and ends well.
    auto world = World {};
    world.makeFile("f", "abc");
    world.give(world.open("f", fs::DescriptorFlags::Read));
    // The largest held offset first: the guest's `future` reads its answer into memory the second one reuses.
    runWith64(world.rig, "read-open", INT64_MAX);
    CHECK(statusOf(valueOf(world.rig.call("read", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(world.rig.call("future")) == 0);
    runWith64(world.rig, "read-open", UINT64_MAX);
    CHECK(statusOf(valueOf(world.rig.call("read", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(world.rig.call("future")) == fsFutureError(InvalidCase));
}

TEST_CASE("Descriptor.adviseOnDirectoryIsBadDescriptor")
{
    // advise is advice on a file's data (the suite's `filesystem-advise`); a file takes it.
    auto world = World {};
    world.makeFile("f", "abc");
    auto context = api::HostComponentContext { world.rig.store() };
    auto directory = world.hostDescriptor(world.fixture.files().root());
    auto const refused =
        world.await(directory->advise(typed::HostCall { context }, 0, 0, filesystem::types::Advice::Normal));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().index() == BadDescriptorCase);
    auto file = world.hostDescriptor(world.open("f", fs::DescriptorFlags::Read));
    CHECK(world.await(file->advise(typed::HostCall { context }, 0, 10, filesystem::types::Advice::Sequential))
              .has_value());
}

TEST_CASE("Descriptor.setSizeReadOnlyIsBadDescriptor")
{
    // set-size is `ftruncate`: a descriptor not open for writing is `EBADF`, not `EPERM` (the suite's
    // `filesystem-set-size`), and the file keeps its size. A writable one resizes.
    auto world = World {};
    world.makeFile("f", "abc");
    auto context = api::HostComponentContext { world.rig.store() };
    auto readOnly = world.hostDescriptor(world.open("f", fs::DescriptorFlags::Read));
    auto const refused = world.await(readOnly->setSize(typed::HostCall { context }, 100));
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().index() == BadDescriptorCase);
    CHECK(world.contents("f") == "abc");
    auto writable = world.hostDescriptor(world.open("f", fs::DescriptorFlags::Write));
    REQUIRE(world.await(writable->setSize(typed::HostCall { context }, 1)).has_value());
    CHECK(world.contents("f") == "a");
}

TEST_CASE("Descriptor.statAndTimes")
{
    auto world = World {};
    world.makeFile("f", "abc");
    auto descriptor =
        world.hostDescriptor(world.open("f", fs::DescriptorFlags::Read | fs::DescriptorFlags::Write));
    auto context = api::HostComponentContext { world.rig.store() };
    auto const before = world.await(descriptor->stat(typed::HostCall { context }));
    REQUIRE(before.has_value());
    auto const when = filesystem::types::Instant { .seconds = 1'000'000, .nanoseconds = 5 };
    auto const set = world.await(
        descriptor->setTimes(typed::HostCall { context },
                             filesystem::types::NewTimestamp { std::in_place_index<0> },
                             filesystem::types::NewTimestamp {
                                 std::in_place_index<2>,
                                 typed::Case<"timestamp", filesystem::types::Instant> { .value = when } }));
    REQUIRE(set.has_value());
    auto const after = world.await(descriptor->stat(typed::HostCall { context }));
    REQUIRE(after.has_value());
    CHECK(after->size == 3);
    CHECK(after->type.index() == 5);
    REQUIRE(after->dataModificationTimestamp.has_value());
    CHECK(after->dataModificationTimestamp->seconds == 1'000'000);
    CHECK(after->dataModificationTimestamp->nanoseconds == 5);
    REQUIRE(before->dataAccessTimestamp.has_value());
    REQUIRE(after->dataAccessTimestamp.has_value());
    CHECK(after->dataAccessTimestamp->seconds == before->dataAccessTimestamp->seconds);
    CHECK(after->dataAccessTimestamp->nanoseconds == before->dataAccessTimestamp->nanoseconds);
}

TEST_CASE("Descriptor.flagsAndType")
{
    auto world = World {};
    auto descriptor = world.hostDescriptor(world.fixture.files().root());
    auto context = api::HostComponentContext { world.rig.store() };
    auto const type = world.await(descriptor->getType(typed::HostCall { context }));
    REQUIRE(type.has_value());
    CHECK(type->index() == 2); // `directory`
    auto const flags = world.await(descriptor->getFlags(typed::HostCall { context }));
    REQUIRE(flags.has_value());
    CHECK(
        flags->bits
        == (filesystem::types::DescriptorFlags::Read | filesystem::types::DescriptorFlags::MutateDirectory));
}

TEST_CASE("Preopens.guestNames")
{
    auto fixture = WasiFixture {};
    {
        auto root = fixture.files().root();
        REQUIRE(fixture.run(root->createDirectoryAt("a", fs::CreationAccess::Default)).has_value());
        REQUIRE(fixture.run(root->createDirectoryAt("b", fs::CreationAccess::Default)).has_value());
    }
    auto grants = Grants {};
    grants.directories = {
        DirectoryGrant { .hostDirectory = "/a", .guestPath = "data", .access = DirectoryAccess::ReadOnly },
        DirectoryGrant { .hostDirectory = "/b", .guestPath = ".", .access = DirectoryAccess::ReadWrite },
    };
    auto rig = GuestRig { fixture, FilesystemGuest, grants };
    auto context = api::HostComponentContext { rig.store() };
    auto call = typed::HostCall { context };
    auto preopens = filesystem::HostPreopens { filesystem::descriptorEnvironment(
        fixture.services(), WasiLimits {}, rig.host().resourceTypes()) };
    auto directories = preopens.getDirectories(call);
    REQUIRE(directories.has_value());
    REQUIRE(directories->size() == 2);
    CHECK(std::get<1>((*directories)[0]) == "data");
    CHECK(std::get<1>((*directories)[1]) == ".");
    auto const* first = call.object<filesystem::types::IDescriptor>(
        rig.host().resourceTypes().filesystemTypesDescriptor, std::get<0>((*directories)[0]));
    auto const* host = dynamic_cast<filesystem::HostDescriptor const*>(first);
    REQUIRE(host != nullptr);
    CHECK(host->share() == rig.context().preopens()[0].descriptor);
}

TEST_CASE("FsErrorRows.complete")
{
    auto reached = std::set<std::size_t> {};
    for (auto const& [index, row]: ::core::views::enumerate(filesystem::FsErrorRows))
    {
        CHECK(static_cast<std::size_t>(row.from) == index);
        reached.insert(filesystem::fsErrorOf(row.from).index());
    }
    // Every case is some row's but `other`'s, which WouldBlock reaches with its detail.
    auto const other = filesystem::caseIndexOf("other");
    CHECK(reached.size() == std::variant_size_v<filesystem::ErrorCode>);
    auto const wouldBlock = filesystem::fsErrorOf(fs::FsErrorCode::WouldBlock);
    REQUIRE(wouldBlock.index() == other);
    CHECK(std::get<36>(wouldBlock).value == std::optional<std::string> { "would-block" });
    CHECK(filesystem::fsErrorOf(fs::FsErrorCode::NotPermitted).index() == NotPermittedCase);
}
