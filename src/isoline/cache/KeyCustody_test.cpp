// SPDX-License-Identifier: Apache-2.0
//
// Key custody over the in-memory model, where a case can make any owner, mode or access the handle
// reports, and change the tree at the moment between two steps.
#include <core/Assert.hpp>
#include <core/Utf8Path.hpp>
#include <core/async/Task.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>
#include <core/fs/PathPolicy.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/cache/KeyCustody.hpp>
#include <isoline/cache/MacKey.hpp>
#include <isoline/cache/testing/CacheTestSupport.hpp>
#include <isoline/testing/FailingDescriptor.hpp>
#include <isoline/testing/FileSystemFixtures.hpp>

using core::async::Task;
using core::fs::AccessScope;
using core::fs::DescriptorFlags;
using core::fs::FsErrorCode;
using core::fs::IDescriptor;
using core::fs::OpenFlags;
using core::fs::SymlinkPolicy;
using isoline::cache::KeyCustodyConfig;
using isoline::cache::KeyError;
using isoline::cache::loadOrCreateKey;
using isoline::cache::MacKey;
using isoline::cache::testing::CountingRandom;
using isoline::testing::AccessRewrite;
using isoline::testing::completedTask;
using isoline::testing::DescriptorFaults;
using isoline::testing::FailedOperation;
using isoline::testing::FailingDescriptor;
using isoline::testing::FaultMoment;
using isoline::testing::MemoryFileSystemFixture;
using isoline::testing::OperationFailure;
using isoline::testing::WriteFailure;

namespace
{

/// The key directory every case uses but the one about missing parents: one component, so that
/// "the last one" is the only one.
[[nodiscard]] std::vector<std::string> keyDirectory()
{
    return { "isoline" };
}

/// 32 bytes of @p value, as the model's setup helpers take them.
[[nodiscard]] std::string keyText(char value, std::size_t size = MacKey::Bytes)
{
    auto text = std::string(size, value);
    return text;
}

[[nodiscard]] std::span<std::byte const> bytesOf(std::string const& text)
{
    return std::as_bytes(std::span { text.data(), text.size() });
}

/// The key directory, owner-only, as a previous load would have left it.
void addKeyDirectory(MemoryFileSystemFixture& fixture)
{
    fixture.model().addDirectory("isoline");
    fixture.makeOwnerOnly("isoline", 0700);
}

/// A key file holding @p content, owner-only.
void addKeyFile(MemoryFileSystemFixture& fixture, std::string const& content)
{
    fixture.model().addFile("isoline/cache.key", content);
    fixture.makeOwnerOnly("isoline/cache.key", 0600);
}

/// Reads what @p path holds, through the model.
[[nodiscard]] std::optional<std::string> contentOf(MemoryFileSystemFixture& fixture, std::string path)
{
    auto root = fixture.root();
    auto opened = fixture.run(
        root->openAt(SymlinkPolicy::NoFollow, std::move(path), OpenFlags::None, DescriptorFlags::Read));
    if (!opened)
        return std::nullopt;
    auto chunk = fixture.run((*opened)->read(4'096, 0));
    if (!chunk)
        return std::nullopt;
    auto text = std::string {};
    std::ranges::transform(
        chunk->bytes, std::back_inserter(text), [](std::byte byte) { return static_cast<char>(byte); });
    return text;
}

/// @return What a stat of @p path's open handle reports.
[[nodiscard]] core::fs::FsResult<core::fs::DescriptorStat> handleStatOf(MemoryFileSystemFixture& fixture,
                                                                        std::string path)
{
    auto root = fixture.root();
    auto opened = fixture.run(
        root->openAt(SymlinkPolicy::NoFollow, std::move(path), OpenFlags::None, DescriptorFlags::Read));
    if (!opened)
        return std::unexpected { opened.error() };
    return fixture.run((*opened)->stat());
}

/// @return The names in @p path.
[[nodiscard]] std::vector<std::string> namesIn(MemoryFileSystemFixture& fixture, std::string path)
{
    auto root = fixture.root();
    auto opened = fixture.run(
        root->openAt(SymlinkPolicy::NoFollow, std::move(path), OpenFlags::Directory, DescriptorFlags::Read));
    REQUIRE(opened.has_value());
    auto stream = fixture.run((*opened)->readDirectory());
    REQUIRE(stream.has_value());
    auto names = std::vector<std::string> {};
    while (true)
    {
        auto entry = fixture.run((*stream)->next());
        REQUIRE(entry.has_value());
        if (!*entry)
            break;
        names.push_back((*entry)->name);
    }
    std::ranges::sort(names);
    return names;
}

[[nodiscard]] bool hasTemporary(std::vector<std::string> const& names)
{
    return std::ranges::any_of(names, [](std::string const& name) { return name.ends_with(".partial"); });
}

/// Loads the key beneath @p base with keyDirectory() and the default configuration.
[[nodiscard]] std::expected<MacKey, isoline::cache::KeyFailure> load(
    MemoryFileSystemFixture& fixture,
    IDescriptor& base,
    core::IRandom& random,
    std::vector<std::string> keyDirectory = ::keyDirectory())
{
    return fixture.run(
        loadOrCreateKey(base, std::move(keyDirectory), random, fixture.clock(), KeyCustodyConfig {}));
}

/// Renames isoline/good over isoline/cache.key, through a descriptor of its own.
[[nodiscard]] Task<void> renameGoodOverTheKey(core::fs::testing::InMemoryDescriptorFileSystem* model)
{
    auto directory = co_await model->openPreopen(std::filesystem::path { "/isoline" },
                                                 DescriptorFlags::Read | DescriptorFlags::MutateDirectory);
    REQUIRE(directory.has_value());
    auto const renamed = co_await (*directory)->renameAt("good", directory->get(), "cache.key");
    REQUIRE(renamed.has_value());
}

} // namespace

TEST_CASE("Key.createdOnFirstUseOwnerOnly")
{
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random);
    REQUIRE(key.has_value());

    auto const fileStat = handleStatOf(fixture, "isoline/cache.key");
    REQUIRE(fileStat.has_value());
    CHECK(fileStat->type == core::fs::DescriptorType::RegularFile);
    CHECK(fileStat->size == MacKey::Bytes);
    CHECK(fileStat->access == AccessScope::OwnerOnly);
    auto const directoryStat = handleStatOf(fixture, "isoline");
    REQUIRE(directoryStat.has_value());
    CHECK(directoryStat->access == AccessScope::OwnerOnly);

    // The key returned is the key on disk, and no temporary is left beside it.
    auto const content = contentOf(fixture, "isoline/cache.key");
    REQUIRE(content.has_value());
    auto const onDisk = MacKey::fromBytes(bytesOf(*content));
    REQUIRE(onDisk.has_value());
    CHECK(onDisk->id() == key->id());
    CHECK(namesIn(fixture, "isoline") == std::vector<std::string> { "cache.key" });
}

TEST_CASE("Key.createsMissingParents")
{
    // A fresh account: no ~/.config. The row for $XDG_CONFIG_HOME unset is Home + .config/isoline, and
    // Windows' is CacheHome + isoline/key; both shapes are a chain of directories that may all be missing.
    auto const directories =
        std::vector<std::vector<std::string>> { { ".config", "isoline" }, { "isoline", "key" } };
    for (auto const& keyDirectory: directories)
    {
        auto fixture = MemoryFileSystemFixture {};
        auto root = fixture.root();
        auto random = CountingRandom { 1 };
        auto const key = load(fixture, *root, random, keyDirectory);
        REQUIRE(key.has_value());
        auto path = std::string {};
        for (auto const& component: keyDirectory)
        {
            path += path.empty() ? component : "/" + component;
            auto const stat = handleStatOf(fixture, path);
            REQUIRE(stat.has_value());
            CHECK(stat->type == core::fs::DescriptorType::Directory);
            CHECK(stat->access == AccessScope::OwnerOnly);
        }
        CHECK(handleStatOf(fixture, path + "/cache.key").has_value());
    }
}

TEST_CASE("Key.existingParentsAreNotJudged")
{
    // ~/.config is the user's, made with the umask (0755): only the directories this call makes, and the
    // key directory itself, are held to owner-only.
    auto fixture = MemoryFileSystemFixture {};
    fixture.model().addDirectory(".config");
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random, { ".config", "isoline" });
    CHECK(key.has_value());
}

TEST_CASE("Key.refusesAParentItMadeButCannotVouchFor")
{
    // A directory this call made is held to owner-only like the key directory: one the file system then
    // reports as shared is refused, by its own path.
    auto fixture = MemoryFileSystemFixture {};
    auto faults = std::make_shared<DescriptorFaults>();
    faults->accessRewrites.push_back(AccessRewrite { .path = ".config", .access = AccessScope::Shared });
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random, { ".config", "isoline" });
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Exposed);
    CHECK(key.error().path == ".config");
}

TEST_CASE("Key.stableAcrossLoads")
{
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const first = load(fixture, *root, random);
    REQUIRE(first.has_value());
    auto const drawn = random.fills();
    CHECK(drawn > 0);
    auto const second = load(fixture, *root, random);
    REQUIRE(second.has_value());
    CHECK(second->id() == first->id());
    CHECK(random.fills() == drawn);
}

TEST_CASE("Key.refusesAForeignOwner")
{
    auto const foreign = core::fs::AccessFacts { .owner = core::fs::AccessFacts::Owner::Other,
                                                 .posixMode = 0600,
                                                 .acl = core::fs::AccessFacts::AclState::Absent,
                                                 .entries = {} };
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    addKeyFile(fixture, keyText('k'));
    SECTION("the key file, as after `sudo isoline aot`")
    {
        fixture.model().setAccessFacts("isoline/cache.key", foreign);
        auto root = fixture.root();
        auto random = CountingRandom { 1 };
        auto const key = load(fixture, *root, random);
        REQUIRE_FALSE(key.has_value());
        CHECK(key.error().error == KeyError::ForeignOwner);
        CHECK(key.error().path == "isoline/cache.key");
        CHECK_THAT(key.error().describe(), Catch::Matchers::ContainsSubstring("owned by another user"));
        CHECK(random.fills() == 0);
    }
    SECTION("the key directory")
    {
        fixture.model().setAccessFacts("isoline", foreign);
        auto root = fixture.root();
        auto random = CountingRandom { 1 };
        auto const key = load(fixture, *root, random);
        REQUIRE_FALSE(key.has_value());
        CHECK(key.error().error == KeyError::ForeignOwner);
        CHECK(key.error().path == "isoline");
    }
}

TEST_CASE("Key.refusesUnknownAccess")
{
    // The handle cannot say who may reach it (an unreadable ACL, an NFS mount): fail closed, never use it.
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    addKeyFile(fixture, keyText('k'));
    auto const rewritten = GENERATE(std::string { "isoline/cache.key" }, std::string { "isoline" });
    auto faults = std::make_shared<DescriptorFaults>();
    faults->accessRewrites.push_back(AccessRewrite { .path = rewritten, .access = std::nullopt });
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::AccessUnknown);
    CHECK(key.error().path == rewritten);
    CHECK_THAT(key.error().describe(),
               Catch::Matchers::ContainsSubstring("the file system cannot report who may access it"));
}

TEST_CASE("Key.refusesAKeyItCannotVouchFor")
{
    // A key just created on a file system that cannot report its access is not published either.
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    auto faults = std::make_shared<DescriptorFaults>();
    faults->hook = [rewrites = &faults->accessRewrites](FaultMoment moment, std::string const& path) {
        // Every temporary the call opens reports no access.
        if (moment == FaultMoment::AfterOpen && path.ends_with(".partial"))
            rewrites->push_back(AccessRewrite { .path = path, .access = std::nullopt });
        return completedTask();
    };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::AccessUnknown);
    CHECK(namesIn(fixture, "isoline").empty());
}

TEST_CASE("Key.refusesAWrongSizedKey")
{
    for (auto const size: { std::size_t { 0 }, std::size_t { 31 }, std::size_t { 33 } })
    {
        auto fixture = MemoryFileSystemFixture {};
        addKeyDirectory(fixture);
        addKeyFile(fixture, keyText('k', size));
        auto root = fixture.root();
        auto random = CountingRandom { 1 };
        auto const key = load(fixture, *root, random);
        REQUIRE_FALSE(key.has_value());
        CHECK(key.error().error == KeyError::WrongSize);
        // Never overwritten: a refused key is never repaired.
        CHECK(contentOf(fixture, "isoline/cache.key") == keyText('k', size));
        CHECK(random.fills() == 0);
    }
}

TEST_CASE("Key.symlinkKeyIsRefused")
{
    // cache.key names a valid, owner-only key elsewhere: refused, and its bytes are never used.
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    fixture.model().addFile("elsewhere/good.key", keyText('g'));
    fixture.makeOwnerOnly("elsewhere/good.key", 0600);
    fixture.model().addSymlink("isoline/cache.key", "../elsewhere/good.key");
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::NotARegularFile);
    CHECK(key.error().path == "isoline/cache.key");
    CHECK(random.fills() == 0);
}

TEST_CASE("Key.symlinkDirectoryIsRefused")
{
    auto fixture = MemoryFileSystemFixture {};
    fixture.model().addDirectory("elsewhere");
    fixture.makeOwnerOnly("elsewhere", 0700);
    fixture.model().addSymlink("isoline", "elsewhere");
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::NotADirectory);
    CHECK(key.error().path == "isoline");
}

TEST_CASE("Key.directoryKeyIsRefused")
{
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    fixture.model().addDirectory("isoline/cache.key");
    fixture.makeOwnerOnly("isoline/cache.key", 0700);
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::NotARegularFile);
}

TEST_CASE("Key.decidedOnTheHandle")
{
    // An exposed key is opened; between the open and the decision a good key is renamed over its name.
    // The decision is about what was opened, whose bytes would be read, so it is still refused.
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    fixture.model().addFile("isoline/cache.key", keyText('x'));
    fixture.model().addFile("isoline/good", keyText('g'));
    fixture.makeOwnerOnly("isoline/good", 0600);
    auto faults = std::make_shared<DescriptorFaults>();
    auto swapped = false;
    faults->hook = [&fixture, &swapped](FaultMoment moment, std::string const& path) {
        if (moment != FaultMoment::AfterOpen || path != "isoline/cache.key" || swapped)
            return completedTask();
        swapped = true;
        return renameGoodOverTheKey(&fixture.model());
    };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random);
    CHECK(swapped);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Exposed);
}

TEST_CASE("Key.losingCreatorReadsTheWinner")
{
    // Another creator links its key in just before this one does: this one's link fails, and the key
    // returned is the winner's, read back through the same checks.
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    auto const winner = keyText('w');
    auto faults = std::make_shared<DescriptorFaults>();
    faults->hook = [&fixture, &winner](FaultMoment moment, std::string const& path) {
        if (moment == FaultMoment::BeforeLink && path == "isoline/cache.key")
        {
            fixture.model().addFile("isoline/cache.key", winner);
            fixture.makeOwnerOnly("isoline/cache.key", 0600);
        }
        return completedTask();
    };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random);
    REQUIRE(key.has_value());
    auto const expected = MacKey::fromBytes(bytesOf(winner));
    REQUIRE(expected.has_value());
    CHECK(key->id() == expected->id());
    CHECK(contentOf(fixture, "isoline/cache.key") == winner);
    CHECK_FALSE(hasTemporary(namesIn(fixture, "isoline")));
}

TEST_CASE("Key.staleTemporariesSwept")
{
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    auto const stale = std::string { "cache.key.0123456789abcdef0123456789abcdef.partial" };
    auto const fresh = std::string { "cache.key.fedcba9876543210fedcba9876543210.partial" };
    // Names a sweep must leave alone, however old: not exactly 32 lowercase hex digits between the two.
    auto const foreign = std::vector<std::string> { "cache.key.0123456789ABCDEF0123456789ABCDEF.partial",
                                                    "cache.key.0123.partial",
                                                    "notes.partial",
                                                    "cache.kez.0123456789abcdef0123456789abcdef.partial" };
    fixture.model().addFile("isoline/" + stale, "x");
    for (auto const& name: foreign)
        fixture.model().addFile("isoline/" + name, "x");
    fixture.clock().advance(std::chrono::seconds { 3'601 });
    fixture.model().addFile("isoline/" + fresh, "x");

    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random);
    REQUIRE(key.has_value());
    auto expected = foreign;
    expected.emplace_back("cache.key");
    expected.push_back(fresh);
    std::ranges::sort(expected);
    CHECK(namesIn(fixture, "isoline") == expected);
}

TEST_CASE("Key.unwritableParentFails")
{
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root(DescriptorFlags::Read);
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random, { ".config", "isoline" });
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Unwritable);
    CHECK(key.error().path == ".config");
    REQUIRE(key.error().cause.has_value());
    CHECK(key.error().cause->code == FsErrorCode::NotPermitted);
}

TEST_CASE("Key.unwritableBaseOfTheKeyItself")
{
    // No key directory below a base opened without MutateDirectory: what it cannot create is the key file.
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root(DescriptorFlags::Read);
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random, {});
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Unwritable);
    CHECK(key.error().path == "cache.key");
}

TEST_CASE("Key.failedWriteLeavesNoKey")
{
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    auto faults = std::make_shared<DescriptorFaults>();
    faults->writeFailure = WriteFailure { .failingWrite = 1 };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Unwritable);
    REQUIRE(key.error().cause.has_value());
    CHECK(key.error().cause->code == FsErrorCode::Io);
    // Neither a key nor the half-written temporary is left.
    CHECK(namesIn(fixture, "isoline").empty());
}

TEST_CASE("Key.refusalsAreRows")
{
    // OwnerOnly is the one scope accepted, so it has no row; every other scope, and nullopt, has one.
    auto const scopes = std::vector<std::optional<AccessScope>> { AccessScope::Shared,
                                                                  AccessScope::ForeignOwner,
                                                                  std::nullopt };
    for (auto const& scope: scopes)
        CHECK(std::ranges::count(isoline::cache::KeyRefusalRows, scope, &isoline::cache::KeyRefusalRow::scope)
              == 1);
    CHECK(std::ranges::count(isoline::cache::KeyRefusalRows,
                             std::optional { AccessScope::OwnerOnly },
                             &isoline::cache::KeyRefusalRow::scope)
          == 0);
}

TEST_CASE("Key.failureDescribesPathReasonAndCause")
{
    auto const failure = isoline::cache::KeyFailure {
        .error = KeyError::Unwritable,
        .path = ".config",
        .cause =
            core::fs::FsError { .code = FsErrorCode::NotPermitted, .systemCode = 0, .context = "mkdirat" },
    };
    CHECK(failure.describe() == ".config: cannot be created (not permitted (mkdirat))");
    auto const plain =
        isoline::cache::KeyFailure { .error = KeyError::Exposed, .path = "isoline", .cause = std::nullopt };
    CHECK(plain.describe() == "isoline: readable or writable by others");
}

namespace
{

/// The temporary the first creation under CountingRandom { 1 } writes: its name is the first 16 bytes drawn.
constexpr auto FirstTemporary =
    std::string_view { "isoline/cache.key.0102030405060708090a0b0c0d0e0f10.partial" };

/// A stale temporary a case plants, older than any sweep's cutoff once the clock has moved.
constexpr auto StaleTemporary =
    std::string_view { "isoline/cache.key.ffffffffffffffffffffffffffffffff.partial" };

/// What a failure case finds before the load.
enum class KeySetup : std::uint8_t
{
    Nothing,        ///< An empty base.
    KeyDirectory,   ///< The owner-only key directory, empty.
    KeyFile,        ///< The key directory and a valid key in it.
    StaleTemporary, ///< The key directory and a stale temporary in it.
};

/// One file system failure and what the load makes of it.
struct FailureRow
{
    std::string_view name;            ///< What the row is about.
    KeySetup setup;                   ///< What exists before.
    FailedOperation operation;        ///< The operation that fails.
    std::string_view path;            ///< Where.
    FsErrorCode code;                 ///< With what.
    std::optional<KeyError> error;    ///< The refusal; nullopt where the load still succeeds.
    std::string_view failurePath;     ///< The path the refusal names.
    std::optional<FsErrorCode> cause; ///< The cause the refusal carries.
};

constexpr auto FailureRows = std::to_array<FailureRow>({
    { "the key directory's stat",
      KeySetup::KeyDirectory,
      FailedOperation::Stat,
      "isoline",
      FsErrorCode::Io,
      KeyError::Unreadable,
      "isoline",
      FsErrorCode::Io },
    { "creating a parent",
      KeySetup::Nothing,
      FailedOperation::CreateDirectoryAt,
      "isoline",
      FsErrorCode::InsufficientSpace,
      KeyError::Unwritable,
      "isoline",
      FsErrorCode::InsufficientSpace },
    { "opening the key directory",
      KeySetup::KeyDirectory,
      FailedOperation::OpenAt,
      "isoline",
      FsErrorCode::Access,
      KeyError::Unreadable,
      "isoline",
      FsErrorCode::Access },
    { "listing for the sweep",
      KeySetup::StaleTemporary,
      FailedOperation::ReadDirectory,
      "isoline",
      FsErrorCode::Io,
      std::nullopt,
      {},
      std::nullopt },
    { "a name the sweep cannot represent",
      KeySetup::StaleTemporary,
      FailedOperation::DirectoryNext,
      "isoline",
      FsErrorCode::IllegalByteSequence,
      std::nullopt,
      {},
      std::nullopt },
    { "an entry the sweep cannot read",
      KeySetup::StaleTemporary,
      FailedOperation::DirectoryNext,
      "isoline",
      FsErrorCode::Io,
      std::nullopt,
      {},
      std::nullopt },
    { "opening a stale temporary",
      KeySetup::StaleTemporary,
      FailedOperation::OpenAt,
      StaleTemporary,
      FsErrorCode::Access,
      std::nullopt,
      {},
      std::nullopt },
    { "the key's stat",
      KeySetup::KeyFile,
      FailedOperation::Stat,
      "isoline/cache.key",
      FsErrorCode::Io,
      KeyError::Unreadable,
      "isoline/cache.key",
      FsErrorCode::Io },
    { "reading the key",
      KeySetup::KeyFile,
      FailedOperation::Read,
      "isoline/cache.key",
      FsErrorCode::Io,
      KeyError::Unreadable,
      "isoline/cache.key",
      FsErrorCode::Io },
    { "creating the temporary",
      KeySetup::KeyDirectory,
      FailedOperation::OpenAt,
      FirstTemporary,
      FsErrorCode::Quota,
      KeyError::Unwritable,
      FirstTemporary,
      FsErrorCode::Quota },
    { "timing the temporary",
      KeySetup::KeyDirectory,
      FailedOperation::SetTimes,
      FirstTemporary,
      FsErrorCode::Io,
      KeyError::Unwritable,
      FirstTemporary,
      FsErrorCode::Io },
    { "syncing the temporary",
      KeySetup::KeyDirectory,
      FailedOperation::Sync,
      FirstTemporary,
      FsErrorCode::Io,
      KeyError::Unwritable,
      FirstTemporary,
      FsErrorCode::Io },
    { "linking the key",
      KeySetup::KeyDirectory,
      FailedOperation::LinkAt,
      "isoline/cache.key",
      FsErrorCode::Unsupported,
      KeyError::Unwritable,
      "isoline/cache.key",
      FsErrorCode::Unsupported },
    { "a winner gone before it is read",
      KeySetup::KeyDirectory,
      FailedOperation::LinkAt,
      "isoline/cache.key",
      FsErrorCode::Exist,
      KeyError::Unreadable,
      "isoline/cache.key",
      FsErrorCode::NoEntry },
});

void prepare(MemoryFileSystemFixture& fixture, KeySetup setup)
{
    if (setup == KeySetup::Nothing)
        return;
    addKeyDirectory(fixture);
    if (setup == KeySetup::KeyFile)
        addKeyFile(fixture, keyText('k'));
    if (setup == KeySetup::StaleTemporary)
    {
        fixture.model().addFile(StaleTemporary, "x");
        fixture.clock().advance(std::chrono::hours { 2 });
    }
}

} // namespace

TEST_CASE("Key.fileSystemFailuresAreRefusals")
{
    for (auto const& row: FailureRows)
    {
        CAPTURE(row.name);
        auto fixture = MemoryFileSystemFixture {};
        prepare(fixture, row.setup);
        auto faults = std::make_shared<DescriptorFaults>();
        faults->failures.push_back(OperationFailure {
            .operation = row.operation, .path = std::string { row.path }, .code = row.code });
        auto root = FailingDescriptor { fixture.root(), faults };
        auto random = CountingRandom { 1 };
        auto const key = load(fixture, root, random);
        CHECK(faults->failures.empty());
        if (!row.error)
        {
            CHECK(key.has_value());
            continue;
        }
        REQUIRE_FALSE(key.has_value());
        CHECK(key.error().error == *row.error);
        CHECK(key.error().path == row.failurePath);
        REQUIRE(key.error().cause.has_value());
        CHECK(key.error().cause->code == *row.cause);
        // A failed creation leaves neither a key nor its temporary.
        if (row.setup == KeySetup::KeyDirectory)
            CHECK_FALSE(hasTemporary(namesIn(fixture, "isoline")));
    }
}

TEST_CASE("Key.shortWriteLeavesNoKey")
{
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    auto faults = std::make_shared<DescriptorFaults>();
    faults->writeFailure = WriteFailure { .failingWrite = 1, .kind = WriteFailure::Kind::Short };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::Unwritable);
    CHECK(key.error().path == FirstTemporary);
    CHECK(namesIn(fixture, "isoline").empty());
}

TEST_CASE("Key.refusedWinnerIsRefused")
{
    // The winner of a race left a key this call would refuse: it is refused, not replaced.
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    auto faults = std::make_shared<DescriptorFaults>();
    faults->hook = [&fixture](FaultMoment moment, std::string const& path) {
        if (moment == FaultMoment::BeforeLink && path == "isoline/cache.key")
            addKeyFile(fixture, keyText('w', MacKey::Bytes - 1));
        return completedTask();
    };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::WrongSize);
    CHECK(contentOf(fixture, "isoline/cache.key") == keyText('w', MacKey::Bytes - 1));
}

namespace
{

/// Truncates isoline/cache.key to nothing, through a descriptor of its own.
[[nodiscard]] Task<void> truncateTheKey(core::fs::testing::InMemoryDescriptorFileSystem* model)
{
    auto directory = co_await model->openPreopen(std::filesystem::path { "/isoline" },
                                                 DescriptorFlags::Read | DescriptorFlags::MutateDirectory);
    REQUIRE(directory.has_value());
    auto file = co_await (*directory)
                    ->openAt(SymlinkPolicy::NoFollow,
                             "cache.key",
                             OpenFlags::None,
                             DescriptorFlags::Read | DescriptorFlags::Write);
    REQUIRE(file.has_value());
    auto const truncated = co_await (*file)->setSize(0);
    REQUIRE(truncated.has_value());
}

} // namespace

TEST_CASE("Key.keyThatShrinksIsRefused")
{
    // Truncated between the stat of its handle and the read: what is read decides, not what was stat'ed.
    auto fixture = MemoryFileSystemFixture {};
    addKeyDirectory(fixture);
    addKeyFile(fixture, keyText('k'));
    auto faults = std::make_shared<DescriptorFaults>();
    auto truncated = false;
    faults->hook = [&fixture, &truncated](FaultMoment moment, std::string const& path) {
        if (moment != FaultMoment::BeforeRead || path != "isoline/cache.key" || truncated)
            return completedTask();
        truncated = true;
        return truncateTheKey(&fixture.model());
    };
    auto root = FailingDescriptor { fixture.root(), faults };
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, root, random);
    CHECK(truncated);
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == KeyError::WrongSize);
}

TEST_CASE("Key.inTheBaseItself")
{
    // No key directory below the base: the base is the key directory, and is held to owner-only.
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    SECTION("an owner-only base")
    {
        fixture.makeOwnerOnly("", 0700);
        auto const key = load(fixture, *root, random, {});
        REQUIRE(key.has_value());
        CHECK(handleStatOf(fixture, "cache.key").has_value());
    }
    SECTION("a shared base")
    {
        fixture.model().setAccessFacts(
            "",
            core::fs::AccessFacts { .owner = core::fs::AccessFacts::Owner::CurrentUser,
                                    .posixMode = 0755,
                                    .acl = core::fs::AccessFacts::AclState::Absent,
                                    .entries = {} });
        auto const key = load(fixture, *root, random, {});
        REQUIRE_FALSE(key.has_value());
        CHECK(key.error().error == KeyError::Exposed);
        CHECK(key.error().path.empty());
    }
}

TEST_CASE("Key.componentsAreSingleNames")
{
    struct NameRow
    {
        std::string_view name; ///< The component.
        bool onPosix;          ///< Whether it is one name under POSIX's rules.
        bool onWindows;        ///< Whether it is one name under Windows' rules.
    };
    auto const rows = std::to_array<NameRow>({
        { "isoline", true, true },
        { "key", true, true },
        { ".config", true, true },
        { "...", true, true },
        { "", false, false },
        { ".", false, false },
        { "..", false, false },
        { "a/b", false, false },
        { "/", false, false },
        { std::string_view { "a\0b", 3 }, false, false },
        // A backslash is an ordinary character of a POSIX name, and a separator on Windows.
        { "a\\b", true, false },
        { "a:b", true, false },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        CHECK(isoline::cache::isSingleName(row.name, core::fs::posixPathPolicy()) == row.onPosix);
        CHECK(isoline::cache::isSingleName(row.name, core::fs::windowsPathPolicy()) == row.onWindows);
    }
}

namespace
{

/// Loads a key below @p keyDirectory, which is no single name: the precondition's report ends the process
/// with success, so that CTest, which runs each hidden case alone, can tell it from a crash and from a load
/// that went on (src/isoline/cache/CMakeLists.txt).
void loadExpectingThePrecondition(std::vector<std::string> keyDirectory)
{
    core::setFailHandler([](std::string_view text, std::string_view message, std::string_view, int) {
        std::cout << message << ' ' << text << '\n' << std::flush;
        std::_Exit(EXIT_SUCCESS);
    });
    auto fixture = MemoryFileSystemFixture {};
    auto root = fixture.root();
    auto random = CountingRandom { 1 };
    auto const key = load(fixture, *root, random, std::move(keyDirectory));
    FAIL("the load went on past its precondition, " << (key ? "with a key" : "refused"));
}

} // namespace

TEST_CASE("Key.refusesASlashInAComponent", "[.precondition]")
{
    loadExpectingThePrecondition({ "isoline/key" });
}

TEST_CASE("Key.refusesADotComponent", "[.precondition]")
{
    loadExpectingThePrecondition({ "." });
}

TEST_CASE("Key.refusesADotDotComponent", "[.precondition]")
{
    loadExpectingThePrecondition({ "isoline", ".." });
}

namespace
{

/// The root of the in-memory model as a host path: `/` on POSIX, where it is absolute; on Windows, where
/// only a path with a drive is, the model's directory `C:`.
[[nodiscard]] std::string modelRoot()
{
    return std::filesystem::path { "/" }.is_absolute() ? std::string {} : std::string { "C:" };
}

} // namespace

TEST_CASE("Key.userDirectoryOpensItsDeepestExistingParent")
{
    auto fixture = MemoryFileSystemFixture {};
    auto const root = modelRoot();
    auto const prefix = root.empty() ? std::string {} : root + "/";
    fixture.model().addDirectory(prefix + "home/user");
    auto random = CountingRandom { 1 };
    SECTION("an existing user directory is the base")
    {
        fixture.model().addDirectory(prefix + "home/user/.config");
        auto location = fixture.run(isoline::cache::openUserDirectory(
            fixture.model(), std::filesystem::path { root + "/home/user/.config" }, { "isoline" }));
        REQUIRE(location.has_value());
        CHECK(location->keyDirectory == std::vector<std::string> { "isoline" });
        CHECK(location->baseDirectory.generic_string() == root + "/home/user/.config");
        auto const key = load(fixture, *location->base, random, location->keyDirectory);
        REQUIRE(key.has_value());
        CHECK(handleStatOf(fixture, prefix + "home/user/.config/isoline/cache.key").has_value());
    }
    SECTION("a fresh account: the missing names are created below the deepest that exists")
    {
        auto location = fixture.run(
            isoline::cache::openUserDirectory(fixture.model(),
                                              std::filesystem::path { root + "/home/user/.local/share/" },
                                              { "isoline", "key" }));
        REQUIRE(location.has_value());
        CHECK(location->keyDirectory == std::vector<std::string> { ".local", "share", "isoline", "key" });
        CHECK(location->baseDirectory.generic_string() == root + "/home/user");
        auto const key = load(fixture, *location->base, random, location->keyDirectory);
        REQUIRE(key.has_value());
        auto const stat = handleStatOf(fixture, prefix + "home/user/.local");
        REQUIRE(stat.has_value());
        CHECK(stat->access == AccessScope::OwnerOnly);
    }
    SECTION("the root itself, a separator alone, is the base")
    {
        auto location = fixture.run(isoline::cache::openUserDirectory(
            fixture.model(), std::filesystem::path { root + "/" }, { "isoline" }));
        REQUIRE(location.has_value());
        CHECK(location->keyDirectory == std::vector<std::string> { "isoline" });
        CHECK(location->baseDirectory.generic_string() == root + "/");
    }
    SECTION("a missing `..` is no name to create, and says so")
    {
        auto const location = fixture.run(isoline::cache::openUserDirectory(
            fixture.model(), std::filesystem::path { root + "/home/user/gone/.." }, { "isoline" }));
        REQUIRE_FALSE(location.has_value());
        CHECK(location.error().error == KeyError::NotAName);
        CHECK(std::filesystem::path { location.error().path }.generic_string()
              == root + "/home/user/gone/..");
    }
    SECTION("something other than a directory in the way says so, by its path")
    {
        fixture.model().addFile(prefix + "home/user/.config", "not a directory");
        auto const location = fixture.run(isoline::cache::openUserDirectory(
            fixture.model(), std::filesystem::path { root + "/home/user/.config" }, { "isoline" }));
        REQUIRE_FALSE(location.has_value());
        CHECK(location.error().error == KeyError::NotADirectory);
        CHECK(std::filesystem::path { location.error().path }.generic_string()
              == root + "/home/user/.config");
        CHECK_THAT(location.error().describe(), Catch::Matchers::ContainsSubstring("is not a directory"));
    }
}

TEST_CASE("Key.relativeUserDirectoryIsRefusedNotAborted")
{
    // isoline#193: a user directory that is not absolute -- relative, or only rooted, as a POSIX path is on
    // Windows -- comes from the environment, so it is refused with a typed error, never a precondition abort.
    auto fixture = MemoryFileSystemFixture {};
    for (auto const* relative: { "config", "./config", "config/isoline" })
    {
        INFO(relative);
        auto const location = fixture.run(isoline::cache::openUserDirectory(
            fixture.model(), std::filesystem::path { relative }, { "isoline" }));
        REQUIRE_FALSE(location.has_value());
        CHECK(location.error().error == KeyError::NotAbsolute);
        CHECK(location.error().path == relative);
        CHECK(location.error().describe().contains("is not an absolute path"));
    }
}
