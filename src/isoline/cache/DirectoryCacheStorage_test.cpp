// SPDX-License-Identifier: Apache-2.0
//
// What only a storage on a directory keeps: an owner-only layout it decides on its handles, atomic
// publication through temporaries, nothing followed inside it, and failures as values. Over the in-memory
// file system unless a case says native.
#include <core/Assert.hpp>
#include <core/Random.hpp>
#include <core/async/DetachedTask.hpp>
#include <core/async/IExecutor.hpp>
#include <core/async/ResumeOn.hpp>
#include <core/async/ThreadPoolExecutor.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>
#include <core/fs/NativeFileSystem.hpp>
#include <core/fs/testing/InMemoryDescriptorFileSystem.hpp>
#include <core/platform/Clock.hpp>
#include <core/testing/ScopedTempDir.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/CacheStorage.hpp>
#include <isoline/cache/DirectoryCacheStorage.hpp>
#include <isoline/cache/detail/Hex.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/cache/testing/FailingDescriptor.hpp>
#include <isoline/cache/testing/PlatformFacts.hpp>
#include <isoline/cache/testing/StorageTestSupport.hpp>

using core::fs::AccessFacts;
using core::fs::AccessScope;
using core::fs::DescriptorFlags;
using core::fs::FsErrorCode;
using core::fs::IDescriptor;
using core::fs::OpenFlags;
using core::fs::SymlinkPolicy;
using isoline::cache::CacheKey;
using isoline::cache::DirectoryCacheStorage;
using isoline::cache::StorageError;
using isoline::cache::StorageErrorCode;
using isoline::cache::toHex;
using isoline::cache::testing::AccessRewrite;
using isoline::cache::testing::contentsOf;
using isoline::cache::testing::CountingRandom;
using isoline::cache::testing::DescriptorFaults;
using isoline::cache::testing::FailedOperation;
using isoline::cache::testing::FailingDescriptor;
using isoline::cache::testing::fileTimeAt;
using isoline::cache::testing::keyNumbered;
using isoline::cache::testing::MemoryFileSystemFixture;
using isoline::cache::testing::NativeFileSystemFixture;
using isoline::cache::testing::OperationFailure;
using isoline::cache::testing::StorageFixture;
using isoline::cache::testing::WriteFailure;

namespace
{

using OpenResult = std::expected<std::unique_ptr<DirectoryCacheStorage>, StorageError>;

constexpr auto Unlimited = std::uint64_t { 1 } << 32U;
constexpr auto CacheDirectory = std::string_view { "user/isoline" };
constexpr auto ObjectsDirectory = std::string_view { "user/isoline/objects" };
constexpr auto TemporariesDirectory = std::string_view { "user/isoline/tmp" };

[[nodiscard]] std::string entryPathOf(CacheKey const& key)
{
    return std::string { ObjectsDirectory } + "/" + toHex(key) + ".isoline";
}

/// @return The name of the temporary a CountingRandom seeded with @p seed draws first.
[[nodiscard]] std::string firstTemporaryName(std::uint8_t seed)
{
    auto random = std::array<std::byte, 16> {};
    for (auto const [index, byte]: std::views::zip(std::views::iota(0U), random))
        byte = static_cast<std::byte>(seed + index);
    auto name = std::string {};
    isoline::cache::detail::appendLowerHex(name, random);
    return name + ".partial";
}

[[nodiscard]] AccessFacts factsOf(AccessFacts::Owner owner, std::uint32_t mode)
{
    return AccessFacts {
        .owner = owner, .posixMode = mode, .acl = AccessFacts::AclState::Absent, .entries = {}
    };
}

/// Makes the cache directory and its two directories exist, owner-only, in the model.
void addOwnerOnlyLayout(MemoryFileSystemFixture& fixture)
{
    for (auto const path:
         { std::string_view { "user" }, CacheDirectory, ObjectsDirectory, TemporariesDirectory })
    {
        fixture.model().addDirectory(path);
        fixture.makeOwnerOnly(path, 0700);
    }
}

/// Opens a storage over @p base as StorageFixture's is opened.
[[nodiscard]] OpenResult openOn(MemoryFileSystemFixture& fixture,
                                IDescriptor& base,
                                CountingRandom& random,
                                core::platform::IWallClock const& clock)
{
    return fixture.run(DirectoryCacheStorage::open(base, StorageFixture::cachePath(), random, clock));
}

/// @return The names in the directory @p path of @p fixture's model, sorted.
[[nodiscard]] core::async::Task<std::vector<std::string>> listNames(IDescriptor* root, std::string path)
{
    auto names = std::vector<std::string> {};
    auto directory = co_await root->openAt(
        SymlinkPolicy::NoFollow, std::move(path), OpenFlags::Directory, DescriptorFlags::Read);
    if (!directory)
        co_return names;
    auto stream = co_await (*directory)->readDirectory();
    if (!stream)
        co_return names;
    while (true)
    {
        auto next = co_await (*stream)->next();
        if (!next || !*next)
            break;
        names.push_back((*next)->name);
    }
    std::ranges::sort(names);
    co_return names;
}

/// @return What the handle of @p path reports about who may reach it.
[[nodiscard]] core::async::Task<std::optional<AccessScope>> accessOf(IDescriptor* root, std::string path)
{
    auto opened = co_await root->openAt(
        SymlinkPolicy::NoFollow, std::move(path), OpenFlags::Directory, DescriptorFlags::Read);
    if (!opened)
        co_return std::nullopt;
    auto const stat = co_await (*opened)->stat();
    if (!stat)
        co_return std::nullopt;
    co_return stat->access;
}

/// Renames @p from over @p to in the objects/ directory of @p model.
[[nodiscard]] core::async::Task<void> renameInObjects(core::fs::testing::InMemoryDescriptorFileSystem* model,
                                                      std::string from,
                                                      std::string to)
{
    auto directory = co_await model->openPreopen(std::filesystem::path { "/" } / ObjectsDirectory,
                                                 DescriptorFlags::Read | DescriptorFlags::MutateDirectory);
    REQUIRE(directory.has_value());
    auto const renamed = co_await (*directory)->renameAt(std::move(from), directory->get(), std::move(to));
    REQUIRE(renamed.has_value());
}

/// Opens a storage at @p path, expecting the precondition that refuses it to end the process.
void openExpectingThePrecondition(std::vector<std::string> path)
{
    core::setFailHandler([](std::string_view text, std::string_view message, std::string_view, int) {
        std::cout << message << ' ' << text << '\n' << std::flush;
        std::_Exit(EXIT_SUCCESS);
    });
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened =
        fixture.run(DirectoryCacheStorage::open(*root, std::move(path), random, fixture.clock()));
    FAIL("the open went on past its precondition, " << (opened ? "with a storage" : "refused"));
}

/// @return Whether @p error is the refused rename onto an entry another handle holds open, which a system
///         that cannot replace an open file answers (renameReplacesAnOpenFile()): a store failure, never a
///         torn entry, and so tolerated there by the native racing cases.
[[nodiscard]] bool isRefusedReplacement(StorageError const& error)
{
    return !isoline::cache::testing::renameReplacesAnOpenFile() && error.code == StorageErrorCode::Contended;
}

/// Reads the entry @p key of @p storage, and appends what it read to @p seen.
[[nodiscard]] core::async::Task<void> readInto(isoline::cache::ICacheStorage* storage,
                                               CacheKey key,
                                               std::vector<std::optional<std::vector<std::byte>>>* seen)
{
    auto read = co_await storage->read(key, Unlimited);
    REQUIRE(read.has_value());
    seen->push_back(std::move(*read));
}

/// An IRandom whose every fill begins with a 64-bit counter, so that its names never repeat (CountingRandom's
/// byte counter repeats one every 16 temporaries). Not thread-safe, on purpose: a storage that draws from it
/// without serializing is a data race TSan reports.
class SequenceRandom final: public core::IRandom
{
  public:
    void fill(std::span<std::byte> out) override
    {
        std::ranges::fill(out, std::byte { 0 });
        auto value = ++_draws;
        for (auto& byte: out | std::views::take(sizeof(value)))
        {
            byte = static_cast<std::byte>(value & 0xFFU);
            value >>= 8U;
        }
    }

    /// @return How many fills were asked for.
    [[nodiscard]] std::uint64_t draws() const noexcept { return _draws; }

  private:
    std::uint64_t _draws = 0; ///< How many fills were asked for, and the next one's value less one.
};

/// Writes the entry @p key of @p storage, counting a failure in @p failures and its end in @p finished.
/// Detached: it runs on whichever thread resumes it, and frees itself.
core::async::DetachedTask writeAndCount(core::async::IExecutor* pool,
                                        isoline::cache::ICacheStorage* storage,
                                        CacheKey key,
                                        std::atomic<int>* failures,
                                        std::atomic<int>* finished)
{
    // Onto a pool thread first: the write draws its temporary's name before it first suspends, so started
    // here every draw would be this thread's.
    co_await core::async::ResumeOn { *pool };
    auto const written =
        co_await storage->write(key, contentsOf(4'096, std::to_integer<std::uint8_t>(key.value[0])));
    if (!written)
        failures->fetch_add(1);
    finished->fetch_add(1);
}

/// Awaits @p task, which resumes on a pool of threads, from this thread: detached, with its result handed
/// over through a promise.
template <typename T>
core::async::DetachedTask completeInto(core::async::Task<T> task, std::shared_ptr<std::promise<T>> result)
{
    result->set_value(co_await std::move(task));
}

/// @return @p task's result, once a pool of threads completed it.
template <typename T>
[[nodiscard]] T awaitOnPool(core::async::Task<T> task)
{
    // Shared with the frame: set_value() may still touch the promise as this thread wakes.
    auto result = std::make_shared<std::promise<T>>();
    auto future = result->get_future();
    completeInto(std::move(task), result);
    if (future.wait_for(std::chrono::seconds { 60 }) != std::future_status::ready)
        throw std::runtime_error { "awaitOnPool: the task did not complete within 60 s" };
    return future.get();
}

/// Appends @p bytes to the file @p path beneath @p root.
[[nodiscard]] core::async::Task<void> appendTo(IDescriptor* root,
                                               std::string path,
                                               std::vector<std::byte> bytes)
{
    auto file = co_await root->openAt(SymlinkPolicy::NoFollow,
                                      std::move(path),
                                      OpenFlags::None,
                                      DescriptorFlags::Read | DescriptorFlags::Write);
    REQUIRE(file.has_value());
    auto const appended = co_await (*file)->append(std::move(bytes));
    REQUIRE(appended.has_value());
}

} // namespace

TEST_CASE("DirectoryStorage.refusesAnEmptyPath", "[.precondition]")
{
    openExpectingThePrecondition({});
}

TEST_CASE("DirectoryStorage.refusesADotDotComponent", "[.precondition]")
{
    openExpectingThePrecondition({ "isoline", ".." });
}

TEST_CASE("DirectoryStorage.createsOwnerOnlyLayout")
{
    SECTION("in memory, every missing parent created")
    {
        auto fixture = MemoryFileSystemFixture {};
        auto root = fixture.root();
        auto random = CountingRandom { 1 };
        auto const opened = openOn(fixture, *root, random, fixture.clock());
        REQUIRE(opened.has_value());
        for (auto const path:
             { std::string_view { "user" }, CacheDirectory, ObjectsDirectory, TemporariesDirectory })
        {
            CAPTURE(path);
            CHECK(fixture.run(accessOf(root.get(), std::string { path })) == AccessScope::OwnerOnly);
        }
    }
    SECTION("native")
    {
        auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
        auto fixture = NativeFileSystemFixture {};
        auto base = fixture.open(directory.path());
        auto random = CountingRandom { 1 };
        auto const opened =
            fixture.run(DirectoryCacheStorage::open(*base, { "user", "isoline" }, random, fixture.clock()));
        REQUIRE(opened.has_value());
        for (auto const path:
             { std::string_view { "user" }, CacheDirectory, ObjectsDirectory, TemporariesDirectory })
        {
            CAPTURE(path);
            CHECK(fixture.run(accessOf(base.get(), std::string { path })) == AccessScope::OwnerOnly);
        }
        auto const written = fixture.run((*opened)->write(keyNumbered(1), contentsOf(10, 1)));
        REQUIRE(written.has_value());
        auto const read = fixture.run((*opened)->read(keyNumbered(1), Unlimited));
        REQUIRE(read.has_value());
        REQUIRE(read->has_value());
        CHECK(**read == contentsOf(10, 1));
    }
}

TEST_CASE("DirectoryStorage.reopensWhatItMade")
{
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    {
        auto const first = openOn(fixture, *root, random, fixture.clock());
        REQUIRE(first.has_value());
        REQUIRE(fixture.run((*first)->write(keyNumbered(4), contentsOf(3, 4))).has_value());
    }
    auto const second = openOn(fixture, *root, random, fixture.clock());
    REQUIRE(second.has_value());
    auto const read = fixture.run((*second)->read(keyNumbered(4), Unlimited));
    REQUIRE(read.has_value());
    CHECK(read->has_value());
}

TEST_CASE("DirectoryStorage.existingParentsAreNotJudged")
{
    // `~/.cache` is the user's, 0755 as distributions make it; only what the cache owns is decided on.
    auto fixture = MemoryFileSystemFixture {};
    fixture.model().addDirectory("user");
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    CHECK(openOn(fixture, *root, random, fixture.clock()).has_value());
}

TEST_CASE("DirectoryStorage.refusesAnExposedOrForeignDirectory")
{
    struct Row
    {
        AccessFacts facts;
        StorageErrorCode error;
        std::string_view reason;
    };
    auto const row = GENERATE(Row { factsOf(AccessFacts::Owner::CurrentUser, 0755),
                                    StorageErrorCode::Exposed,
                                    "readable or writable by others" },
                              Row { factsOf(AccessFacts::Owner::Other, 0700),
                                    StorageErrorCode::ForeignOwner,
                                    "owned by another user" });
    auto const path = GENERATE(CacheDirectory, ObjectsDirectory, TemporariesDirectory);
    CAPTURE(path, row.reason);
    auto fixture = MemoryFileSystemFixture {};
    addOwnerOnlyLayout(fixture);
    fixture.model().setAccessFacts(path, row.facts);
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().code == row.error);
    CHECK(opened.error().path == path);
    CHECK_THAT(opened.error().describe(), Catch::Matchers::ContainsSubstring(std::string { row.reason }));
}

TEST_CASE("DirectoryStorage.refusesUnknownAccess")
{
    // A directory whose access the handle cannot report fails closed: whether the cache made it (the
    // parent), or it is the cache's own.
    auto const path = GENERATE(std::string_view { "user" }, CacheDirectory, ObjectsDirectory);
    CAPTURE(path);
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    faults->accessRewrites.push_back(AccessRewrite { .path = std::string { path }, .access = std::nullopt });
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().code == StorageErrorCode::AccessUnknown);
    CHECK(opened.error().path == path);
}

TEST_CASE("DirectoryStorage.refusesWhatIsNoDirectory")
{
    auto fixture = MemoryFileSystemFixture {};
    auto expectedPath = std::string {};
    SECTION("a link in place of a parent below the base")
    {
        fixture.model().addDirectory("elsewhere");
        fixture.model().addSymlink("user", "elsewhere");
        expectedPath = "user";
    }
    SECTION("a link in place of the cache directory")
    {
        fixture.model().addDirectory("user");
        fixture.model().addDirectory("elsewhere");
        fixture.makeOwnerOnly("elsewhere", 0700);
        fixture.model().addSymlink(CacheDirectory, "../elsewhere");
        expectedPath = CacheDirectory;
    }
    SECTION("a link in place of objects/")
    {
        fixture.model().addDirectory(CacheDirectory);
        fixture.makeOwnerOnly(CacheDirectory, 0700);
        fixture.model().addDirectory("elsewhere");
        fixture.makeOwnerOnly("elsewhere", 0700);
        fixture.model().addSymlink(ObjectsDirectory, "../../elsewhere");
        expectedPath = ObjectsDirectory;
    }
    SECTION("a file in place of tmp/")
    {
        fixture.model().addDirectory("user");
        fixture.model().addFile(TemporariesDirectory, "");
        fixture.makeOwnerOnly(CacheDirectory, 0700);
        expectedPath = TemporariesDirectory;
    }
    CAPTURE(expectedPath);
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().code == StorageErrorCode::NotADirectory);
    CHECK(opened.error().path == expectedPath);
}

TEST_CASE("DirectoryStorage.unavailableWhereADirectoryCannotBeHad")
{
    auto fixture = MemoryFileSystemFixture {};
    auto random = CountingRandom { 1 };
    SECTION("a base it may not create in")
    {
        auto root = fixture.root(DescriptorFlags::Read);
        auto const opened = openOn(fixture, *root, random, fixture.clock());
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().code == StorageErrorCode::Unavailable);
        CHECK(opened.error().path == "user");
        REQUIRE(opened.error().cause.has_value());
        CHECK(opened.error().cause->code == FsErrorCode::NotPermitted);
    }
    SECTION("a creation the file system refuses")
    {
        auto faults = std::make_shared<DescriptorFaults>();
        faults->failures.push_back(OperationFailure { .operation = FailedOperation::CreateDirectoryAt,
                                                      .path = "user",
                                                      .code = FsErrorCode::InsufficientSpace });
        auto root = FailingDescriptor { fixture.root(), faults };
        auto const opened = openOn(fixture, root, random, fixture.clock());
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().code == StorageErrorCode::Unavailable);
        CHECK(opened.error().path == "user");
        REQUIRE(opened.error().cause.has_value());
        CHECK(opened.error().cause->code == FsErrorCode::InsufficientSpace);
    }
    SECTION("an open the file system refuses")
    {
        auto faults = std::make_shared<DescriptorFaults>();
        faults->failures.push_back(OperationFailure { .operation = FailedOperation::OpenAt,
                                                      .path = std::string { TemporariesDirectory },
                                                      .code = FsErrorCode::Access });
        auto root = FailingDescriptor { fixture.root(), faults };
        auto const opened = openOn(fixture, root, random, fixture.clock());
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().code == StorageErrorCode::Unavailable);
        CHECK(opened.error().path == TemporariesDirectory);
        REQUIRE(opened.error().cause.has_value());
        CHECK(opened.error().cause->code == FsErrorCode::Access);
    }
    SECTION("a handle that cannot be stated")
    {
        auto faults = std::make_shared<DescriptorFaults>();
        faults->failures.push_back(OperationFailure { .operation = FailedOperation::Stat,
                                                      .path = std::string { CacheDirectory },
                                                      .code = FsErrorCode::Io });
        auto root = FailingDescriptor { fixture.root(), faults };
        auto const opened = openOn(fixture, root, random, fixture.clock());
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().code == StorageErrorCode::Unavailable);
        CHECK(opened.error().path == CacheDirectory);
    }
}

TEST_CASE("DirectoryStorage.writeFailureLeavesNoEntry")
{
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    auto& storage = **opened;
    auto const key = keyNumbered(9);

    SECTION("nothing stored before")
    {
        faults->writeFailure = WriteFailure { .failingWrite = 1, .kind = WriteFailure::Kind::Error };
        auto const written = fixture.run(storage.write(key, contentsOf(64U << 10U, 0x77)));
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error().code == StorageErrorCode::Io);
        CHECK(fixture.run(listNames(&root, std::string { ObjectsDirectory })).empty());
        auto const read = fixture.run(storage.read(key, Unlimited));
        REQUIRE(read.has_value());
        CHECK_FALSE(read->has_value());
    }
    SECTION("the old entry stays")
    {
        REQUIRE(fixture.run(storage.write(key, contentsOf(100, 0x01))).has_value());
        faults->writeFailure =
            WriteFailure { .failingWrite = faults->writes + 1, .kind = WriteFailure::Kind::Error };
        REQUIRE_FALSE(fixture.run(storage.write(key, contentsOf(64U << 10U, 0x02))).has_value());
        auto const read = fixture.run(storage.read(key, Unlimited));
        REQUIRE(read.has_value());
        REQUIRE(read->has_value());
        CHECK(**read == contentsOf(100, 0x01));
    }
    SECTION("a failing sync or time")
    {
        auto const operation = GENERATE(FailedOperation::Sync, FailedOperation::SetTimes);
        CAPTURE(operation);
        faults->failures.push_back(
            OperationFailure { .operation = operation,
                               .path = std::string { TemporariesDirectory } + "/" + firstTemporaryName(1),
                               .code = FsErrorCode::Io });
        auto const written = fixture.run(storage.write(key, contentsOf(10, 0x03)));
        REQUIRE_FALSE(written.has_value());
        CHECK(written.error().code == StorageErrorCode::Io);
        CHECK(written.error().path == std::string { TemporariesDirectory } + "/" + firstTemporaryName(1));
        CHECK(fixture.run(listNames(&root, std::string { ObjectsDirectory })).empty());
    }
    // Whatever failed, the temporary is gone.
    CHECK(fixture.run(listNames(&root, std::string { TemporariesDirectory })).empty());
}

TEST_CASE("DirectoryStorage.shortWritesAreResumed")
{
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    faults->writeFailure = WriteFailure { .failingWrite = 1, .kind = WriteFailure::Kind::Short };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    auto contents = contentsOf(3U << 20U, 0);
    for (auto const [index, byte]: std::views::zip(std::views::iota(0U), contents))
        byte = static_cast<std::byte>(index % 251U);
    REQUIRE(fixture.run((*opened)->write(keyNumbered(2), contents)).has_value());
    auto const read = fixture.run((*opened)->read(keyNumbered(2), Unlimited));
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK(**read == contents);
    CHECK(faults->writes > 3);
}

TEST_CASE("DirectoryStorage.writeThatMakesNoProgressFails")
{
    // A write that answers it wrote nothing would be retried forever: it is a failure instead.
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    faults->writeFailure = WriteFailure { .failingWrite = 1, .kind = WriteFailure::Kind::Short };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    auto const written = fixture.run((*opened)->write(keyNumbered(2), contentsOf(1, 2)));
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().code == StorageErrorCode::Io);
    REQUIRE(written.error().cause.has_value());
    CHECK(written.error().cause->context == "write made no progress");
    CHECK(fixture.run(listNames(&root, std::string { TemporariesDirectory })).empty());
}

TEST_CASE("DirectoryStorage.temporaryThatCannotBeCreatedFails")
{
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    auto const temporary = std::string { TemporariesDirectory } + "/" + firstTemporaryName(1);
    faults->failures.push_back(OperationFailure {
        .operation = FailedOperation::OpenAt, .path = temporary, .code = FsErrorCode::Quota });
    auto const written = fixture.run((*opened)->write(keyNumbered(2), contentsOf(4, 2)));
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().code == StorageErrorCode::Io);
    CHECK(written.error().path == temporary);
}

TEST_CASE("DirectoryStorage.temporaryNamesRunOut")
{
    // Every name drawn is taken: after a bounded number of draws the write fails rather than spinning.
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE(opened.has_value());
    for (auto const draw: std::views::iota(0U, 4U))
        fixture.model().addFile(std::string { TemporariesDirectory } + "/"
                                    + firstTemporaryName(static_cast<std::uint8_t>(1 + (16 * draw))),
                                "taken");
    auto const written = fixture.run((*opened)->write(keyNumbered(3), contentsOf(4, 3)));
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().code == StorageErrorCode::Io);
    REQUIRE(written.error().cause.has_value());
    CHECK(written.error().cause->code == FsErrorCode::Exist);
    CHECK(random.fills() == 4);
    CHECK(fixture.run(listNames(root.get(), std::string { ObjectsDirectory })).empty());
}

TEST_CASE("DirectoryStorage.readAllocatesTheEntryOnce")
{
    // The warm start reads a tens-of-MiB entry: its buffer is sized from the stat, so the read is one
    // allocation, not a regrowth and copy per 1 MiB chunk.
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE(opened.has_value());
    auto const size = (std::size_t { 3 } << 20U) + 17;
    REQUIRE(fixture.run((*opened)->write(keyNumbered(7), contentsOf(size, 7))).has_value());
    auto read = fixture.run((*opened)->read(keyNumbered(7), size));
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK((*read)->size() == size);
    CHECK((*read)->capacity() == size);
}

TEST_CASE("DirectoryStorage.entryThatGrowsPastTheCapIsRefused")
{
    // The size is decided on the handle, then the read is still held to the cap: an entry that grew
    // between the two (a writer that does not rename) is refused, not read past the cap.
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    REQUIRE(fixture.run((*opened)->write(keyNumbered(4), contentsOf(10, 4))).has_value());
    auto const entry = entryPathOf(keyNumbered(4));
    auto grown = false;
    faults->hook = [&](isoline::cache::testing::FaultMoment moment, std::string const& path) {
        if (moment != isoline::cache::testing::FaultMoment::BeforeRead || path != entry || grown)
            return isoline::cache::testing::completedTask();
        grown = true;
        return appendTo(root.inner(), entry, contentsOf(100, 5));
    };
    auto const read = fixture.run((*opened)->read(keyNumbered(4), 20));
    CHECK(grown);
    REQUIRE_FALSE(read.has_value());
    CHECK(read.error().code == StorageErrorCode::TooLarge);
}

TEST_CASE("DirectoryStorage.temporaryNameCollisionDrawsAgain")
{
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE(opened.has_value());
    auto const taken = std::string { TemporariesDirectory } + "/" + firstTemporaryName(1);
    fixture.model().addFile(taken, "another writer's");
    REQUIRE(fixture.run((*opened)->write(keyNumbered(3), contentsOf(5, 3))).has_value());
    CHECK(random.fills() == 2);
    CHECK(fixture.run(listNames(root.get(), std::string { TemporariesDirectory }))
          == std::vector<std::string> { firstTemporaryName(1) });
}

TEST_CASE("DirectoryStorage.staleTemporariesRemoved")
{
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE(opened.has_value());

    auto const stale = firstTemporaryName(0x10);
    auto const fresh = firstTemporaryName(0x20);
    auto const directoryNamedLikeOne = firstTemporaryName(0x30);
    auto const in = [](std::string const& name) {
        return std::string { TemporariesDirectory } + "/" + name;
    };
    fixture.model().addFile(in(stale), "died at t=0");
    fixture.model().addFile(in("notes.partial"), "not a temporary's name");
    fixture.model().addDirectory(in(directoryNamedLikeOne));
    fixture.clock().setNow(std::chrono::system_clock::time_point { std::chrono::seconds { 3'601 } });
    fixture.model().addFile(in(fresh), "being written");

    auto const removed = fixture.run((*opened)->removeTemporariesOlderThan(fileTimeAt(3'601)));
    REQUIRE(removed.has_value());
    CHECK(*removed == 1);
    auto expected = std::vector<std::string> { fresh, directoryNamedLikeOne, "notes.partial" };
    std::ranges::sort(expected);
    CHECK(fixture.run(listNames(root.get(), std::string { TemporariesDirectory })) == expected);
}

TEST_CASE("DirectoryStorage.staysBeneathItsRoot")
{
    // A link in an entry's place is never followed, wherever it points: its target's bytes are never read.
    auto const target = GENERATE(
        std::string { "../../../outside" }, std::string { "/outside" }, std::string { "../tmp/inside" });
    CAPTURE(target);
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE(opened.has_value());
    fixture.model().addFile("outside", "the target's bytes");
    fixture.model().addFile(std::string { TemporariesDirectory } + "/inside", "the target's bytes");
    fixture.model().addSymlink(entryPathOf(keyNumbered(5)), target);

    auto const read = fixture.run((*opened)->read(keyNumbered(5), Unlimited));
    REQUIRE(read.has_value());
    CHECK_FALSE(read->has_value());
    auto const scan = fixture.run((*opened)->scan(4));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 0);
    CHECK(scan->foreignNames == 1);
}

TEST_CASE("DirectoryStorage.decidedOnTheHandle")
{
    // A small entry is opened; between the open and the decision a larger file is renamed over its name.
    // What is decided on is what was opened, whose bytes are read: the small entry, within the cap.
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    REQUIRE(fixture.run((*opened)->write(keyNumbered(7), contentsOf(16, 0x07))).has_value());
    fixture.model().addFile(std::string { ObjectsDirectory } + "/larger", std::string(4'096, 'L'));
    auto const entry = entryPathOf(keyNumbered(7));
    auto swapped = false;
    faults->hook = [&](isoline::cache::testing::FaultMoment moment, std::string const& path) {
        if (moment != isoline::cache::testing::FaultMoment::AfterOpen || path != entry || swapped)
            return isoline::cache::testing::completedTask();
        swapped = true;
        return renameInObjects(&fixture.model(), "larger", toHex(keyNumbered(7)) + ".isoline");
    };
    auto const read = fixture.run((*opened)->read(keyNumbered(7), 1'024));
    CHECK(swapped);
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK(**read == contentsOf(16, 0x07));
}

TEST_CASE("DirectoryStorage.directoryInAnEntrysPlaceIsAMiss")
{
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE(opened.has_value());
    fixture.model().addDirectory(entryPathOf(keyNumbered(6)));
    auto const read = fixture.run((*opened)->read(keyNumbered(6), Unlimited));
    REQUIRE(read.has_value());
    CHECK_FALSE(read->has_value());
    auto const scan = fixture.run((*opened)->scan(4));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 0);
    CHECK(scan->foreignNames == 1);
}

TEST_CASE("DirectoryStorage.scanIgnoresForeignNames")
{
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, *root, random, fixture.clock());
    REQUIRE(opened.has_value());
    REQUIRE(fixture.run((*opened)->write(keyNumbered(1), contentsOf(7, 1))).has_value());
    auto const in = [](std::string const& name) {
        return std::string { ObjectsDirectory } + "/" + name;
    };
    fixture.model().addFile(in("README"), "a user's note");
    fixture.model().addFile(in(std::string(64, 'A') + ".isoline"), "upper case");
    fixture.model().addFile(in(std::string(63, 'a') + ".isoline"), "one digit short");

    auto const scan = fixture.run((*opened)->scan(10));
    REQUIRE(scan.has_value());
    CHECK(scan->foreignNames == 3);
    CHECK(scan->entryCount == 1);
    CHECK(scan->totalBytes == 7);
    REQUIRE(scan->oldest.size() == 1);
    CHECK(scan->oldest.front().key == keyNumbered(1));
}

TEST_CASE("DirectoryStorage.failuresAreValues")
{
    struct Row
    {
        std::string_view name;
        FailedOperation operation;
        std::string path;
    };
    auto const entry = entryPathOf(keyNumbered(8));
    auto const row = GENERATE_COPY(
        Row { "write: rename", FailedOperation::RenameAt, entry },
        Row { "touch: times", FailedOperation::SetTimesAt, entry },
        Row { "remove: unlink", FailedOperation::UnlinkFileAt, entry },
        Row { "scan: stat", FailedOperation::StatAt, entry },
        Row { "read: open", FailedOperation::OpenAt, entry },
        Row { "read: stat", FailedOperation::Stat, entry },
        Row { "read: read", FailedOperation::Read, entry },
        Row { "scan: list", FailedOperation::ReadDirectory, std::string { ObjectsDirectory } },
        Row { "scan: next", FailedOperation::DirectoryNext, std::string { ObjectsDirectory } },
        Row { "sweep: list", FailedOperation::ReadDirectory, std::string { TemporariesDirectory } },
        Row { "sweep: next", FailedOperation::DirectoryNext, std::string { TemporariesDirectory } });
    CAPTURE(row.name);
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    REQUIRE(fixture.run((*opened)->write(keyNumbered(8), contentsOf(7, 1))).has_value());
    fixture.model().addFile(std::string { TemporariesDirectory } + "/" + firstTemporaryName(0x40), "");
    faults->failures.push_back(
        OperationFailure { .operation = row.operation, .path = row.path, .code = FsErrorCode::Io });

    auto error = std::optional<StorageError> {};
    if (row.name.starts_with("write"))
    {
        auto written = fixture.run((*opened)->write(keyNumbered(8), contentsOf(7, 2)));
        REQUIRE_FALSE(written.has_value());
        error = std::move(written).error();
    }
    else if (row.name.starts_with("touch"))
    {
        auto touched = fixture.run((*opened)->touch(keyNumbered(8)));
        REQUIRE_FALSE(touched.has_value());
        error = std::move(touched).error();
    }
    else if (row.name.starts_with("remove"))
    {
        auto removed = fixture.run((*opened)->remove(keyNumbered(8)));
        REQUIRE_FALSE(removed.has_value());
        error = std::move(removed).error();
    }
    else if (row.name.starts_with("read"))
    {
        auto read = fixture.run((*opened)->read(keyNumbered(8), Unlimited));
        REQUIRE_FALSE(read.has_value());
        error = std::move(read).error();
    }
    else if (row.name.starts_with("scan"))
    {
        auto scan = fixture.run((*opened)->scan(1));
        REQUIRE_FALSE(scan.has_value());
        error = std::move(scan).error();
    }
    else
    {
        auto removed = fixture.run((*opened)->removeTemporariesOlderThan(fileTimeAt(1'000)));
        REQUIRE_FALSE(removed.has_value());
        error = std::move(removed).error();
    }
    CHECK(error->code == StorageErrorCode::Io);
    CHECK(error->path.starts_with(row.path.substr(0, row.path.rfind('/'))));
    REQUIRE(error->cause.has_value());
    CHECK(error->cause->code == FsErrorCode::Io);
    CHECK_THAT(error->describe(), Catch::Matchers::ContainsSubstring("cannot be read or written (io"));
}

TEST_CASE("DirectoryStorage.listingsSkipWhatTheyCannotUse")
{
    // An unrepresentable name is foreign to a scan and skipped by a sweep; an entry removed between its
    // listing and its stat is not counted; a temporary that will not open is left for a later sweep.
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    REQUIRE(fixture.run((*opened)->write(keyNumbered(1), contentsOf(3, 1))).has_value());
    REQUIRE(fixture.run((*opened)->write(keyNumbered(2), contentsOf(5, 2))).has_value());
    auto const unopenable = std::string { TemporariesDirectory } + "/" + firstTemporaryName(0x50);
    fixture.model().addFile(unopenable, "");
    fixture.clock().setNow(std::chrono::system_clock::time_point { std::chrono::seconds { 10 } });
    faults->failures = {
        OperationFailure { .operation = FailedOperation::DirectoryNext,
                           .path = std::string { ObjectsDirectory },
                           .code = FsErrorCode::IllegalByteSequence },
        OperationFailure { .operation = FailedOperation::StatAt,
                           .path = entryPathOf(keyNumbered(2)),
                           .code = FsErrorCode::NoEntry },
        OperationFailure { .operation = FailedOperation::DirectoryNext,
                           .path = std::string { TemporariesDirectory },
                           .code = FsErrorCode::IllegalByteSequence },
        OperationFailure {
            .operation = FailedOperation::OpenAt, .path = unopenable, .code = FsErrorCode::Access },
    };
    auto const scan = fixture.run((*opened)->scan(4));
    REQUIRE(scan.has_value());
    CHECK(scan->foreignNames == 1);
    // The injected unrepresentable name hides no entry; one listed entry was removed before its stat.
    CHECK(scan->entryCount == 1);
    CHECK(scan->totalBytes == 3);
    auto const removed = fixture.run((*opened)->removeTemporariesOlderThan(fileTimeAt(1'000)));
    REQUIRE(removed.has_value());
    CHECK(*removed == 0);
    CHECK(fixture.run(listNames(&root, std::string { TemporariesDirectory }))
          == std::vector<std::string> { firstTemporaryName(0x50) });
}

TEST_CASE("DirectoryStorage.describeNamesWhatAndWhy")
{
    CHECK(StorageError { .code = StorageErrorCode::TooLarge, .path = {}, .cause = {} }.describe()
          == "cache storage: is larger than allowed");
    CHECK(StorageError { .code = StorageErrorCode::Unavailable,
                         .path = "user/isoline",
                         .cause = core::fs::FsError { .code = FsErrorCode::Access, .context = "openat" } }
              .describe()
          == "user/isoline: cannot be opened or created (access, openat)");
}

TEST_CASE("DirectoryStorage.readerNeverSeesAPartialEntry")
{
    // A reader reads the entry after each chunk the writer wrote: before the rename it sees the old entry
    // whole, after it the new one whole, never the chunks written so far.
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    auto* const storage = opened->get();
    auto const old = contentsOf(1U << 20U, 0x0A);
    auto const replacement = contentsOf(3U << 20U, 0x0B);
    REQUIRE(fixture.run(storage->write(keyNumbered(6), old)).has_value());

    auto seen = std::vector<std::optional<std::vector<std::byte>>> {};
    faults->hook = [&](isoline::cache::testing::FaultMoment moment, std::string const& path) {
        if (moment != isoline::cache::testing::FaultMoment::AfterWrite)
            return isoline::cache::testing::completedTask();
        CAPTURE(path);
        return readInto(storage, keyNumbered(6), &seen);
    };
    REQUIRE(fixture.run(storage->write(keyNumbered(6), replacement)).has_value());
    faults->hook = {};
    REQUIRE(seen.size() == 3);
    for (auto const& read: seen)
        CHECK(read == std::optional { old });
    auto const after = fixture.run(storage->read(keyNumbered(6), Unlimited));
    REQUIRE(after.has_value());
    CHECK(*after == std::optional { replacement });
}

TEST_CASE("DirectoryStorage.refusedReplacementLeavesTheEntry")
{
    // A refused replacement or removal: neither happens, and the present entry stays as it was. Where the
    // refusal means another program holds the entry open, both say so as Contended; else they are Io. Access
    // is a sharing violation on Windows, and a real denial of permission on POSIX.
    struct Row
    {
        FsErrorCode code;
        StorageErrorCode expected;
    };
    auto const row =
        GENERATE(Row { FsErrorCode::Busy, StorageErrorCode::Contended },
                 Row { FsErrorCode::Access,
                       isoline::cache::testing::accessRefusalIsContention() ? StorageErrorCode::Contended
                                                                            : StorageErrorCode::Io },
                 Row { FsErrorCode::NotPermitted, StorageErrorCode::Io });
    auto const code = row.code;
    CAPTURE(code);
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const opened = openOn(fixture, root, random, fixture.clock());
    REQUIRE(opened.has_value());
    auto const key = keyNumbered(9);
    REQUIRE(fixture.run((*opened)->write(key, contentsOf(8, 1))).has_value());
    faults->failures = {
        OperationFailure { .operation = FailedOperation::RenameAt, .path = entryPathOf(key), .code = code },
        OperationFailure {
            .operation = FailedOperation::UnlinkFileAt, .path = entryPathOf(key), .code = code },
    };

    auto const written = fixture.run((*opened)->write(key, contentsOf(8, 2)));
    REQUIRE_FALSE(written.has_value());
    CHECK(written.error().code == row.expected);
    CHECK(written.error().path == entryPathOf(key));
    if (row.expected == StorageErrorCode::Contended)
        CHECK_THAT(written.error().describe(),
                   Catch::Matchers::ContainsSubstring("is held open by another program"));
    CHECK(fixture.run(listNames(&root, std::string { TemporariesDirectory })).empty());

    auto const removed = fixture.run((*opened)->remove(key));
    REQUIRE_FALSE(removed.has_value());
    CHECK(removed.error().code == row.expected);

    auto const read = fixture.run((*opened)->read(key, Unlimited));
    REQUIRE(read.has_value());
    CHECK(*read == std::optional { contentsOf(8, 1) });
}

TEST_CASE("DirectoryStorage.readerNeverSeesAPartialEntryNatively", "[threading]")
{
    // Two storages of one native directory, each on a thread of its own: one rewrites a 4 MiB entry, the
    // other reads it meanwhile. Every read is one whole generation, never a mix or a prefix.
    constexpr auto EntryBytes = std::size_t { 4 } << 20U;
    constexpr auto Rewrites = 200;
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    auto const key = keyNumbered(0x42);
    {
        auto fixture = NativeFileSystemFixture {};
        auto base = fixture.open(directory.path());
        auto random = CountingRandom { 1 };
        auto const opened =
            fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
        REQUIRE(opened.has_value());
        REQUIRE(fixture.run((*opened)->write(key, contentsOf(EntryBytes, 0))).has_value());
    }

    auto writerDone = std::atomic<bool> { false };
    auto firstFailure =
        std::string {}; // Written by the writer before it sets writerDone, read after the join.
    auto writeFailures = std::atomic<int> { 0 };
    auto writer = std::thread { [&] {
        auto fixture = NativeFileSystemFixture {};
        auto base = fixture.open(directory.path());
        auto random = CountingRandom { 0x80 };
        auto opened = fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
        if (opened)
        {
            for (auto const generation: std::views::iota(1, Rewrites + 1))
            {
                auto const written = fixture.run(
                    (*opened)->write(key, contentsOf(EntryBytes, static_cast<std::uint8_t>(generation))));
                if (!written && !isRefusedReplacement(written.error()) && writeFailures.fetch_add(1) == 0)
                    firstFailure = written.error().describe();
            }
        }
        else
        {
            writeFailures.fetch_add(1);
        }
        writerDone.store(true);
    } };

    auto reads = 0;
    auto tornReads = 0;
    auto misses = 0;
    {
        auto fixture = NativeFileSystemFixture {};
        auto base = fixture.open(directory.path());
        auto random = CountingRandom { 0x40 };
        auto const opened =
            fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 60 };
        while (opened && !writerDone.load() && std::chrono::steady_clock::now() < deadline)
        {
            auto const read = fixture.run((*opened)->read(key, Unlimited));
            ++reads;
            if (!read || !read->has_value())
            {
                ++misses;
                continue;
            }
            auto const& bytes = **read;
            if (bytes.size() != EntryBytes
                || std::ranges::any_of(bytes, [&](std::byte b) { return b != bytes.front(); }))
                ++tornReads;
        }
    }
    writer.join();
    CAPTURE(firstFailure);
    CHECK(writeFailures.load() == 0);
    CHECK(misses == 0);
    CHECK(tornReads == 0);
    CHECK(reads > 0);
}

TEST_CASE("DirectoryStorage.oneStorageServesManyThreads", "[threading]")
{
    // One storage, its native file system resuming on a pool of threads: writes of distinct entries run at
    // once, each drawing its temporary's name from the one random source (which the storage serializes, as
    // SequenceRandom is not thread-safe) and calling the held descriptors concurrently.
    constexpr auto Writes = 32;
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    auto home = core::async::ThreadPoolExecutor { 4 };
    auto blocking = core::async::ThreadPoolExecutor { 4 };
    auto const clock = core::platform::SystemWallClock {};
    auto fileSystem = core::fs::makeNativeDescriptorFileSystem(home, blocking, clock, core::systemRandom());
    REQUIRE(fileSystem.has_value());
    auto random = SequenceRandom {};
    auto failures = std::atomic<int> { 0 };
    auto finished = std::atomic<int> { 0 };
    {
        auto base = awaitOnPool(
            (*fileSystem)
                ->openPreopen(directory.path(), DescriptorFlags::Read | DescriptorFlags::MutateDirectory));
        REQUIRE(base.has_value());
        auto opened = awaitOnPool(DirectoryCacheStorage::open(**base, { "isoline" }, random, clock));
        REQUIRE(opened.has_value());
        for (auto const index: std::views::iota(0, Writes))
            writeAndCount(
                &home, opened->get(), keyNumbered(static_cast<std::uint8_t>(index)), &failures, &finished);
        auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds { 60 };
        while (finished.load() < Writes && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds { 1 });
        REQUIRE(finished.load() == Writes);
        CHECK(failures.load() == 0);
        auto const scan = awaitOnPool((*opened)->scan(Writes));
        REQUIRE(scan.has_value());
        CHECK(scan->entryCount == Writes);
        CHECK(random.draws() == Writes);
    }
    CHECK(std::filesystem::is_empty(directory.path() / "isoline" / "tmp"));
}

TEST_CASE("DirectoryStorage.concurrentWritersAgree", "[threading]")
{
    // Two storages of one native directory write one entry at once, as two processes compiling one module
    // do: no lock, the last rename wins, the entry is one of the two whole, and no temporary is left.
    static constexpr auto EntryBytes = std::size_t { 256 } << 10U;
    static constexpr auto Rounds = 50;
    auto const directory = core::testing::ScopedTempDir { "isoline-storage" };
    auto const key = keyNumbered(0x24);
    auto failures = std::atomic<int> { 0 };
    auto const writeAll = [&](std::uint8_t fill, std::uint8_t seed) {
        auto fixture = NativeFileSystemFixture {};
        auto base = fixture.open(directory.path());
        auto random = CountingRandom { seed };
        auto opened = fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
        if (!opened)
        {
            failures.fetch_add(1);
            return;
        }
        for ([[maybe_unused]] auto const round: std::views::iota(0, Rounds))
        {
            auto const written = fixture.run((*opened)->write(key, contentsOf(EntryBytes, fill)));
            if (!written && !isRefusedReplacement(written.error()))
                failures.fetch_add(1);
        }
    };
    {
        auto first = std::thread { writeAll, std::uint8_t { 0xA1 }, std::uint8_t { 0x07 } };
        auto second = std::thread { writeAll, std::uint8_t { 0xB2 }, std::uint8_t { 0x87 } };
        first.join();
        second.join();
    }
    CHECK(failures.load() == 0);

    auto fixture = NativeFileSystemFixture {};
    auto base = fixture.open(directory.path());
    auto random = CountingRandom { 1 };
    auto const opened =
        fixture.run(DirectoryCacheStorage::open(*base, { "isoline" }, random, fixture.clock()));
    REQUIRE(opened.has_value());
    auto const read = fixture.run((*opened)->read(key, Unlimited));
    REQUIRE(read.has_value());
    REQUIRE(read->has_value());
    CHECK(((**read == contentsOf(EntryBytes, 0xA1)) || (**read == contentsOf(EntryBytes, 0xB2))));
    auto const scan = fixture.run((*opened)->scan(4));
    REQUIRE(scan.has_value());
    CHECK(scan->entryCount == 1);
    CHECK(fixture.run(listNames(base.get(), "isoline/tmp")).empty());
}
