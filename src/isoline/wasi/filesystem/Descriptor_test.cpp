// SPDX-License-Identifier: Apache-2.0
// wasi:filesystem's descriptor I/O and metadata, and its preopens (P14a Task 14), over the in-memory file
// system.

#include <core/async/Task.hpp>
#include <core/fs/Descriptor.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/Bindings.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/Pump.hpp>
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

// A file is read to its end, chunk by chunk, also where its last chunk is a full one; only the last chunk
// ends the stream.
TEST_CASE("Descriptor.fileSourceReadsToTheEnd")
{
    struct Row
    {
        std::string_view text;
        std::vector<std::string_view> chunks; ///< What reads of four bytes give; the last ends the stream.
    };
    for (auto const& row: { Row { .text = "", .chunks = { "" } },
                            Row { .text = "0123", .chunks = { "0123" } },
                            Row { .text = "0123456789", .chunks = { "0123", "4567", "89" } },
                            Row { .text = "0123456789ab", .chunks = { "0123", "4567", "89ab" } } })
    {
        INFO(std::format("the file: '{}'", row.text));
        auto fixture = WasiFixture {};
        fixture.files().model().addFile("f", row.text);
        auto root = fixture.files().root();
        auto file = fixture.run(
            root->openAt(fs::SymlinkPolicy::NoFollow, "f", fs::OpenFlags::None, fs::DescriptorFlags::Read));
        REQUIRE(file.has_value());
        auto source = filesystem::FileSource { std::shared_ptr<fs::IDescriptor> { std::move(*file) }, 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, row.chunks.size()))
        {
            auto const chunk = fixture.run(source.read(4));
            REQUIRE(chunk.has_value());
            CHECK(std::ranges::equal(chunk->bytes, std::as_bytes(std::span { row.chunks[index] })));
            CHECK((chunk->end == ChunkEnd::Reached) == (index + 1 == row.chunks.size()));
        }
    }
}

TEST_CASE("Descriptor.streamsPastTheBudgetFail")
{
    auto fixture = WasiFixture {};
    auto const limits = WasiLimits { .maxStreamHostBytes = PumpHeldBytes - 1 };
    auto rig = GuestRig { fixture, FilesystemGuest, {}, limits };
    auto root = fixture.files().root();
    auto file = fixture.run(root->openAt(fs::SymlinkPolicy::NoFollow,
                                         "f",
                                         fs::OpenFlags::Create,
                                         fs::DescriptorFlags::Read | fs::DescriptorFlags::Write));
    REQUIRE(file.has_value());
    auto own = rig.store().newObject(
        rig.host().resourceTypes().filesystemTypesDescriptor,
        std::make_unique<filesystem::HostDescriptor>(
            std::shared_ptr<fs::IDescriptor> { std::move(*file) },
            filesystem::descriptorEnvironment(fixture.services(), limits, rig.host().resourceTypes())));
    REQUIRE(own.has_value());
    REQUIRE(rig.callWith("hold", [value = *own](auto& builder) { builder.resource(value); }).end
            == CallEnd::Returned);
    auto const failure = fsFutureError(static_cast<uint32_t>(filesystem::caseIndexOf("insufficient-memory")));
    runWith64(rig, "read-open", 0);
    CHECK(statusOf(valueOf(rig.call("read", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(rig.call("future")) == failure);
    runWith64(rig, "write-open", 0);
    CHECK(statusOf(valueOf(rig.call("write", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(rig.call("future")) == failure);
    run(rig, "append-open");
    CHECK(valueOf(rig.call("future")) == failure);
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

namespace
{

/// The case index of `io`.
constexpr auto IoCase = filesystem::caseIndexOf("io");

/// What a BrokenDescriptor's read-directory does.
enum class BrokenListing : uint8_t
{
    Refused,     ///< It fails.
    FailsOnNext, ///< It opens a stream whose first next() fails.
};

/// A directory stream whose every next() fails with `io`.
class BrokenDirectoryStream final: public fs::IDirectoryStream
{
  public:
    [[nodiscard]] core::async::Task<fs::FsResult<std::optional<fs::DirectoryEntry>>> next() override
    {
        co_return std::unexpected { fs::FsError {} };
    }
};

/// A descriptor whose every operation fails with `io` (a lost mount's), but read-directory as @p listing
/// says: the faults no in-memory file gives.
class BrokenDescriptor final: public fs::IDescriptor
{
  public:
    explicit BrokenDescriptor(BrokenListing listing) noexcept: _listing { listing } {}

    template <typename T>
    using Answer = core::async::Task<fs::FsResult<T>>;

    [[nodiscard]] Answer<fs::ReadChunk> read(std::size_t /*maxBytes*/, uint64_t /*offset*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<std::size_t> write(std::vector<std::byte> /*bytes*/, uint64_t /*offset*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<std::size_t> append(std::vector<std::byte> /*bytes*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<std::size_t> writeSecret(core::SecretBytes /*bytes*/, uint64_t /*offset*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<std::size_t> appendSecret(core::SecretBytes /*bytes*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> advise(uint64_t /*offset*/,
                                      uint64_t /*length*/,
                                      fs::Advice /*advice*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> syncData() override { co_return std::unexpected { fs::FsError {} }; }
    [[nodiscard]] Answer<void> sync() override { co_return std::unexpected { fs::FsError {} }; }
    [[nodiscard]] fs::DescriptorFlags flags() const noexcept override
    {
        return fs::DescriptorFlags::Read | fs::DescriptorFlags::Write;
    }
    [[nodiscard]] Answer<fs::DescriptorType> type() override { co_return std::unexpected { fs::FsError {} }; }
    [[nodiscard]] Answer<void> setSize(uint64_t /*size*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> setTimes(fs::NewTimestamp /*accessed*/, fs::NewTimestamp /*modified*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<fs::DescriptorStat> stat() override { co_return std::unexpected { fs::FsError {} }; }
    [[nodiscard]] Answer<fs::MetadataHash> metadataHash() override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<std::unique_ptr<fs::IDirectoryStream>> readDirectory() override
    {
        if (_listing == BrokenListing::Refused)
            co_return std::unexpected { fs::FsError {} };
        co_return std::make_unique<BrokenDirectoryStream>();
    }
    [[nodiscard]] Answer<std::unique_ptr<fs::IDescriptor>> openAt(fs::SymlinkPolicy /*policy*/,
                                                                  std::string /*path*/,
                                                                  fs::OpenFlags /*open*/,
                                                                  fs::DescriptorFlags /*flags*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> createDirectoryAt(std::string /*path*/, fs::CreationAccess /*access*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<fs::DescriptorStat> statAt(fs::SymlinkPolicy /*policy*/,
                                                    std::string /*path*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> setTimesAt(fs::SymlinkPolicy /*policy*/,
                                          std::string /*path*/,
                                          fs::NewTimestamp /*accessed*/,
                                          fs::NewTimestamp /*modified*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> linkAt(fs::SymlinkPolicy /*policy*/,
                                      std::string /*oldPath*/,
                                      IDescriptor* /*newDirectory*/,
                                      std::string /*newPath*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<std::string> readlinkAt(std::string /*path*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> removeDirectoryAt(std::string /*path*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> renameAt(std::string /*oldPath*/,
                                        IDescriptor* /*newDirectory*/,
                                        std::string /*newPath*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> symlinkAt(std::string /*target*/, std::string /*newPath*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<void> unlinkFileAt(std::string /*path*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<fs::MetadataHash> metadataHashAt(fs::SymlinkPolicy /*policy*/,
                                                          std::string /*path*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }
    [[nodiscard]] Answer<bool> isSameObject(IDescriptor* /*other*/) override
    {
        co_return std::unexpected { fs::FsError {} };
    }

  private:
    BrokenListing _listing;
};

/// The case index of the error-code @p result failed with (REQUIREd to have failed).
template <typename T>
[[nodiscard]] std::size_t errorCaseOf(std::expected<T, filesystem::ErrorCode> const& result)
{
    REQUIRE_FALSE(result.has_value());
    return result.error().index();
}

/// A call of a host descriptor whose answer is an error-code or a value: the error's case index.
using DescriptorCall = std::size_t (*)(World& world,
                                       filesystem::HostDescriptor& descriptor,
                                       typed::HostCall call);

/// One host descriptor call a broken descriptor fails.
struct FailedCallRow
{
    std::string_view name; ///< The WIT method.
    DescriptorCall call;   ///< It, made.
};

/// A timestamp of `now`.
[[nodiscard]] filesystem::types::NewTimestamp now()
{
    return filesystem::types::NewTimestamp { std::in_place_index<1> };
}

/// Every descriptor method that answers an error-code of its own descriptor's, but advise and set-size, which
/// Descriptor.adviseOnDirectoryIsBadDescriptor and Descriptor.setSizeReadOnlyIsBadDescriptor cover.
constexpr auto FailedCallRows = std::to_array<FailedCallRow>({
    { .name = "sync-data",
      .call = [](World& world,
                 filesystem::HostDescriptor& descriptor,
                 typed::HostCall call) { return errorCaseOf(world.await(descriptor.syncData(call))); } },
    { .name = "sync",
      .call = [](World& world,
                 filesystem::HostDescriptor& descriptor,
                 typed::HostCall call) { return errorCaseOf(world.await(descriptor.sync(call))); } },
    { .name = "get-type",
      .call = [](World& world,
                 filesystem::HostDescriptor& descriptor,
                 typed::HostCall call) { return errorCaseOf(world.await(descriptor.getType(call))); } },
    { .name = "stat",
      .call = [](World& world,
                 filesystem::HostDescriptor& descriptor,
                 typed::HostCall call) { return errorCaseOf(world.await(descriptor.stat(call))); } },
    { .name = "metadata-hash",
      .call = [](World& world,
                 filesystem::HostDescriptor& descriptor,
                 typed::HostCall call) { return errorCaseOf(world.await(descriptor.metadataHash(call))); } },
    { .name = "set-times",
      .call =
          [](World& world, filesystem::HostDescriptor& descriptor, typed::HostCall call) {
              return errorCaseOf(world.await(descriptor.setTimes(call, now(), now())));
          } },
    { .name = "metadata-hash-at",
      .call =
          [](World& world, filesystem::HostDescriptor& descriptor, typed::HostCall call) {
              return errorCaseOf(world.await(
                  descriptor.metadataHashAt(call, filesystem::types::PathFlags {}, std::string { "f" })));
          } },
});

} // namespace

TEST_CASE("Descriptor.failuresAreTheirErrorCodes")
{
    auto world = World {};
    auto context = api::HostComponentContext { world.rig.store() };
    auto broken = world.hostDescriptor(std::make_shared<BrokenDescriptor>(BrokenListing::Refused));
    for (auto const& row: FailedCallRows)
    {
        INFO(row.name);
        CHECK(row.call(world, *broken, typed::HostCall { context }) == IoCase);
    }
}

TEST_CASE("Descriptor.metadataHashOfAFile")
{
    auto world = World {};
    world.makeFile("f", "abc");
    auto context = api::HostComponentContext { world.rig.store() };
    auto file = world.hostDescriptor(world.open("f", fs::DescriptorFlags::Read));
    auto const hash = world.await(file->metadataHash(typed::HostCall { context }));
    REQUIRE(hash.has_value());
    auto const again = world.await(file->metadataHash(typed::HostCall { context }));
    REQUIRE(again.has_value());
    CHECK(hash->lower == again->lower);
    CHECK(hash->upper == again->upper);
}

TEST_CASE("Descriptor.readFailureEndsTheStream")
{
    auto world = World {};
    world.give(std::make_shared<BrokenDescriptor>(BrokenListing::Refused));
    runWith64(world.rig, "read-open", 0);
    CHECK(statusOf(valueOf(world.rig.call("read", { 10 }))) == CopyStatus::Dropped);
    CHECK(valueOf(world.rig.call("future")) == fsFutureError(IoCase));
}

TEST_CASE("Directories.listingFailureEndsTheStream")
{
    // The directory's stream refused, or failing at its first entry: the guest's stream ends, the future
    // answers the error.
    for (auto const listing: { BrokenListing::Refused, BrokenListing::FailsOnNext })
    {
        auto world = World {};
        world.give(std::make_shared<BrokenDescriptor>(listing));
        run(world.rig, "dir-open");
        CHECK(statusOf(valueOf(world.rig.call("dir-read", { 4 }))) == CopyStatus::Dropped);
        CHECK(valueOf(world.rig.call("future")) == fsFutureError(IoCase));
    }
}

TEST_CASE("Paths.handleOfNoDescriptorFailsTheCall")
{
    // A borrow naming no live descriptor of the store: the host fails the call NoObject.
    auto world = World {};
    world.makeFile("f", "abc");
    auto context = api::HostComponentContext { world.rig.store() };
    auto root = world.hostDescriptor(world.fixture.files().root());
    auto const nothing = typed::detail::HandleAccess::borrow<filesystem::types::IDescriptor>(
        isoline::component::canonical::ResourceValue {
            .type = {}, .rep = 777, .ownership = isoline::component::canonical::Ownership::Borrow });
    CHECK_FALSE(world.fixture
                    .run(root->linkAt(
                        typed::HostCall { context }, filesystem::types::PathFlags {}, "f", nothing, "g"))
                    .has_value());
    CHECK_FALSE(
        world.fixture.run(root->renameAt(typed::HostCall { context }, "f", nothing, "g")).has_value());
    CHECK_FALSE(world.fixture.run(root->isSameObject(typed::HostCall { context }, nothing)).has_value());
    CHECK(world.contents("f") == "abc");
}

TEST_CASE("FsErrorRows.unknownCodeIsIo")
{
    CHECK(filesystem::rowsNameCases());
    CHECK(filesystem::fsErrorOf(static_cast<fs::FsErrorCode>(0xFF)).index() == IoCase);
}

TEST_CASE("Descriptor.sourceForgetsWhatItUnreads")
{
    // The file keeps what a stream did not take: a new stream reads it at its own offset.
    auto source = filesystem::FileSource { std::make_shared<BrokenDescriptor>(BrokenListing::Refused), 0 };
    source.unread({ std::byte { 1 } });
    auto world = World {};
    CHECK_FALSE(world.fixture.run(source.read(1)).has_value());
}

TEST_CASE("Descriptor.refusedEndsFailTheCall")
{
    // A store with no room for the stream (no host own at all) or for its future (one): read-via-stream and
    // read-directory fail the call HostEndRefused.
    for (auto const owns: { 0U, 1U })
    {
        INFO(owns);
        auto fixture = WasiFixture {};
        auto config = api::ComponentConfig {};
        config.limits.maxHostOwns = owns;
        auto rig = GuestRig { fixture, FilesystemGuest, {}, WasiLimits {}, config };
        auto context = api::HostComponentContext { rig.store() };
        auto call = typed::HostCall { context };
        auto descriptor = filesystem::HostDescriptor {
            fixture.files().root(),
            filesystem::descriptorEnvironment(fixture.services(), WasiLimits {}, rig.host().resourceTypes())
        };
        auto const read = descriptor.readViaStream(call, 0);
        REQUIRE_FALSE(read.has_value());
        CHECK(read.error().code == static_cast<uint32_t>(WasiHostFailure::HostEndRefused));
        auto const listed = descriptor.readDirectory(call);
        REQUIRE_FALSE(listed.has_value());
        CHECK(listed.error().code == static_cast<uint32_t>(WasiHostFailure::HostEndRefused));
    }
}
