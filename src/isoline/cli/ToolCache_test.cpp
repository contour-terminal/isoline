// SPDX-License-Identifier: Apache-2.0
#include <core/Utf8Path.hpp>
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>
#include <core/fs/FsError.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/cache/Cache.hpp>
#include <isoline/cache/Digest.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/UserDirectories.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>

using isoline::cli::openToolCache;
using isoline::cli::openToolKey;
using isoline::cli::ToolCacheError;
using isoline::cli::ToolCacheOptions;
using isoline::cli::toolCacheOptionsFrom;
using isoline::cli::UserDirectories;
using isoline::cli::VerbArguments;
using isoline::cli::VerbOption;
using isoline::cli::testing::ToolEnvironmentFixture;

namespace
{

/// @return The in-memory model's root as a host path prefix: empty on POSIX, `C:` on Windows.
[[nodiscard]] std::string modelRoot()
{
    return std::filesystem::path { "/" }.is_absolute() ? std::string {} : std::string { "C:" };
}

/// @return @p path relative to the model's root, as its setup and stats name it.
[[nodiscard]] std::string modelPath(std::string const& path)
{
    auto const root = modelRoot();
    return root.empty() ? path : root + "/" + path;
}

/// A user whose home holds nothing but itself: the key below `~/.config`, the cache below `~/.cache`.
[[nodiscard]] UserDirectories homeDirectories(ToolEnvironmentFixture& fixture)
{
    fixture.files.model().addDirectory(modelPath("home/user"));
    return UserDirectories { .keyBase = std::filesystem::path { modelRoot() + "/home/user/.config" },
                             .keyPath = { "isoline" },
                             .cacheBase = std::filesystem::path { modelRoot() + "/home/user/.cache" },
                             .cachePath = { "isoline" } };
}

/// @return What lies at @p path in the model: a regular file, a directory, or nothing.
[[nodiscard]] std::optional<core::fs::DescriptorType> typeAt(ToolEnvironmentFixture& fixture,
                                                             std::string const& path)
{
    auto root = fixture.files.root();
    auto stat = fixture.files.run(root->statAt(core::fs::SymlinkPolicy::NoFollow, modelPath(path)));
    if (!stat)
        return std::nullopt;
    return stat->type;
}

} // namespace

TEST_CASE("ToolCache.opensUnderUserDirectories")
{
    auto fixture = ToolEnvironmentFixture {};
    fixture.environment.directories = homeDirectories(fixture);
    auto opened = fixture.files.run(openToolCache(fixture.environment, ToolCacheOptions {}));
    REQUIRE(opened.has_value());
    REQUIRE(opened->storage != nullptr);
    REQUIRE(opened->cache != nullptr);
    CHECK(typeAt(fixture, "home/user/.config/isoline/cache.key") == core::fs::DescriptorType::RegularFile);
    CHECK(typeAt(fixture, "home/user/.cache/isoline/objects") == core::fs::DescriptorType::Directory);
    CHECK(typeAt(fixture, "home/user/.config/isoline/objects") == std::nullopt);

    // The key the cache seals with is the key directory's, loaded again on the next open.
    auto const key = fixture.files.run(openToolKey(fixture.environment));
    REQUIRE(key.has_value());
    CHECK(key->id() == opened->cache->key().id());
}

TEST_CASE("ToolCache.honoursCacheDirectory")
{
    auto fixture = ToolEnvironmentFixture {};
    fixture.environment.directories = homeDirectories(fixture);
    fixture.files.model().addDirectory(modelPath("srv"));
    SECTION("an absolute directory holds the entries; the key stays in the key directory")
    {
        auto opened = fixture.files.run(openToolCache(
            fixture.environment,
            ToolCacheOptions { .cacheDirectory = std::filesystem::path { modelRoot() + "/srv/cache/" } }));
        REQUIRE(opened.has_value());
        CHECK(typeAt(fixture, "srv/cache/objects") == core::fs::DescriptorType::Directory);
        CHECK(typeAt(fixture, "home/user/.config/isoline/cache.key")
              == core::fs::DescriptorType::RegularFile);
        CHECK(typeAt(fixture, "srv/cache/cache.key") == std::nullopt);
        CHECK(typeAt(fixture, "home/user/.cache") == std::nullopt);
    }
    SECTION("a relative directory is taken below the working directory")
    {
        fixture.environment.workingDirectory = std::filesystem::path { modelRoot() + "/srv" };
        auto opened = fixture.files.run(openToolCache(
            fixture.environment, ToolCacheOptions { .cacheDirectory = std::filesystem::path { "./c" } }));
        REQUIRE(opened.has_value());
        CHECK(typeAt(fixture, "srv/c/objects") == core::fs::DescriptorType::Directory);
        CHECK(typeAt(fixture, "home/user/.cache") == std::nullopt);
    }
    SECTION("`..` means the same in an absolute and in a relative directory")
    {
        fixture.environment.workingDirectory = std::filesystem::path { modelRoot() + "/srv" };
        for (auto const& spelled:
             { std::filesystem::path { modelRoot() + "/srv/../c" }, std::filesystem::path { "../c" } })
        {
            auto const opened = fixture.files.run(
                openToolCache(fixture.environment, ToolCacheOptions { .cacheDirectory = spelled }));
            INFO(spelled);
            REQUIRE(opened.has_value());
            CHECK(typeAt(fixture, "c/objects") == core::fs::DescriptorType::Directory);
            CHECK(typeAt(fixture, "srv/c") == std::nullopt);
        }
        for (auto const& refused:
             { std::filesystem::path { modelRoot() + "/srv/.." }, std::filesystem::path { ".." } })
        {
            auto const opened = fixture.files.run(
                openToolCache(fixture.environment, ToolCacheOptions { .cacheDirectory = refused }));
            INFO(refused);
            REQUIRE_FALSE(opened.has_value());
            CHECK(opened.error().error == ToolCacheError::StorageUnavailable);
        }
    }
    SECTION("with no working directory a relative directory is refused, an absolute one still opens")
    {
        fixture.environment.workingDirectory = std::nullopt;
        auto const relative = fixture.files.run(openToolCache(
            fixture.environment, ToolCacheOptions { .cacheDirectory = std::filesystem::path { "cache" } }));
        REQUIRE_FALSE(relative.has_value());
        CHECK(relative.error().error == ToolCacheError::StorageUnavailable);
        CHECK_THAT(relative.error().detail, Catch::Matchers::ContainsSubstring("working directory"));
        CHECK(typeAt(fixture, "cache") == std::nullopt);
        auto const absolute = fixture.files.run(openToolCache(
            fixture.environment,
            ToolCacheOptions { .cacheDirectory = std::filesystem::path { modelRoot() + "/srv/cache" } }));
        CHECK(absolute.has_value());
    }
    SECTION("a relative working directory resolves nothing to an absolute path, so is refused")
    {
        fixture.environment.workingDirectory = std::filesystem::path { "srv" };
        auto const opened = fixture.files.run(openToolCache(
            fixture.environment, ToolCacheOptions { .cacheDirectory = std::filesystem::path { "c" } }));
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().error == ToolCacheError::StorageUnavailable);
    }
    SECTION("a directory with no last name is refused before anything is opened")
    {
        for (auto const& refused: { std::filesystem::path { modelRoot() + "/" } })
        {
            auto const opened = fixture.files.run(
                openToolCache(fixture.environment, ToolCacheOptions { .cacheDirectory = refused }));
            REQUIRE_FALSE(opened.has_value());
            CHECK(opened.error().error == ToolCacheError::StorageUnavailable);
            CHECK_THAT(opened.error().detail, Catch::Matchers::ContainsSubstring(core::pathToUtf8(refused)));
        }
    }
}

TEST_CASE("ToolCache.reportsMissingDirectories")
{
    auto fixture = ToolEnvironmentFixture {};
    auto const key = fixture.files.run(openToolKey(fixture.environment));
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == ToolCacheError::NoUserDirectories);
    // Not even a `--cache-dir` opens a cache with no key directory to seal it with.
    auto const opened = fixture.files.run(
        openToolCache(fixture.environment,
                      ToolCacheOptions { .cacheDirectory = std::filesystem::path { modelRoot() + "/c" } }));
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().error == ToolCacheError::NoUserDirectories);
    CHECK(typeAt(fixture, "c") == std::nullopt);
}

TEST_CASE("ToolCache.reportsWhatCannotBeOpened")
{
    auto fixture = ToolEnvironmentFixture {};
    fixture.environment.directories = homeDirectories(fixture);
    SECTION("a key directory in the way of a file is KeyUnavailable, naming it")
    {
        fixture.files.model().addFile(modelPath("home/user/.config"), "not a directory");
        auto const opened = fixture.files.run(openToolCache(fixture.environment, ToolCacheOptions {}));
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().error == ToolCacheError::KeyUnavailable);
        CHECK_THAT(opened.error().detail, Catch::Matchers::ContainsSubstring(".config"));
        CHECK(typeAt(fixture, "home/user/.cache") == std::nullopt);
    }
    SECTION("a cache directory in the way of a file is StorageUnavailable, naming it")
    {
        fixture.files.model().addFile(modelPath("home/user/.cache"), "not a directory");
        auto const opened = fixture.files.run(openToolCache(fixture.environment, ToolCacheOptions {}));
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().error == ToolCacheError::StorageUnavailable);
        CHECK_THAT(opened.error().detail, Catch::Matchers::ContainsSubstring(".cache"));
    }
    SECTION("a cache directory below a file is StorageUnavailable")
    {
        fixture.files.model().addDirectory(modelPath("srv"));
        fixture.files.model().addFile(modelPath("srv/file"), "not a directory");
        auto const opened =
            fixture.files.run(openToolCache(fixture.environment,
                                            ToolCacheOptions { .cacheDirectory = std::filesystem::path {
                                                                   modelRoot() + "/srv/file/cache" } }));
        REQUIRE_FALSE(opened.has_value());
        CHECK(opened.error().error == ToolCacheError::StorageUnavailable);
    }
}

TEST_CASE("ToolCache.refusesWhatTheStorageRefuses")
{
    auto fixture = ToolEnvironmentFixture {};
    fixture.environment.directories = homeDirectories(fixture);
    // An existing cache directory others can read: openUserDirectory accepts it, the storage judges it.
    fixture.files.model().addDirectory(modelPath("home/user/.cache"));
    fixture.files.model().addDirectory(modelPath("home/user/.cache/isoline"));
    fixture.files.model().setAccessFacts(
        modelPath("home/user/.cache/isoline"),
        core::fs::AccessFacts { .owner = core::fs::AccessFacts::Owner::CurrentUser,
                                .posixMode = 0755,
                                .acl = core::fs::AccessFacts::AclState::Absent,
                                .entries = {} });
    auto const opened = fixture.files.run(openToolCache(fixture.environment, ToolCacheOptions {}));
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().error == ToolCacheError::StorageUnavailable);
    CHECK_THAT(opened.error().detail, Catch::Matchers::ContainsSubstring("readable or writable by others"));
}

TEST_CASE("ToolCache.refusesAKeyItCannotVouchFor")
{
    auto fixture = ToolEnvironmentFixture {};
    fixture.environment.directories = homeDirectories(fixture);
    fixture.files.model().addDirectory(modelPath("home/user/.config"));
    fixture.files.model().addDirectory(modelPath("home/user/.config/isoline"));
    fixture.files.makeOwnerOnly(modelPath("home/user/.config/isoline"), 0700);
    fixture.files.model().addFile(modelPath("home/user/.config/isoline/cache.key"), "too short a key");
    fixture.files.makeOwnerOnly(modelPath("home/user/.config/isoline/cache.key"), 0600);
    auto const key = fixture.files.run(openToolKey(fixture.environment));
    REQUIRE_FALSE(key.has_value());
    CHECK(key.error().error == ToolCacheError::KeyUnavailable);
    CHECK_THAT(key.error().detail, Catch::Matchers::ContainsSubstring("cache.key"));
    auto const opened = fixture.files.run(openToolCache(fixture.environment, ToolCacheOptions {}));
    REQUIRE_FALSE(opened.has_value());
    CHECK(opened.error().error == ToolCacheError::KeyUnavailable);
    CHECK(typeAt(fixture, "home/user/.cache") == std::nullopt);
}

TEST_CASE("ToolCache.usesTheConfiguredTotal")
{
    // One sealed object is past a one-byte total, so storing it evicts; under the default total it stays.
    auto const evictionsWith = [](std::optional<std::uint64_t> total) {
        auto fixture = ToolEnvironmentFixture {};
        fixture.environment.directories = homeDirectories(fixture);
        auto options = ToolCacheOptions {};
        if (total)
            options.maxTotalBytes = *total;
        auto opened = fixture.files.run(openToolCache(fixture.environment, options));
        REQUIRE(opened.has_value());
        auto componentHash = isoline::cache::Digest {};
        componentHash.fill(std::byte { 0xC0 });
        auto const object = opened->cache->seal(isoline::cache::ObjectContents {
            .source =
                isoline::cache::EmbeddedCoreModuleSource { .componentHash = componentHash, .ordinal = 1 },
            .identity = isoline::api::identityOf(isoline::api::IdentityInputs {
                .engine = isoline::api::ExecutionEngine::Compiled,
                .target = { .architecture = isoline::compiler::machine::Architecture::Arm64,
                            .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV } }),
            .moduleBytes = {},
            .payload = std::vector<std::byte>(64, std::byte { 0x5A }) });
        REQUIRE(fixture.files.run(opened->cache->store(object)).has_value());
        return opened->cache->statistics().evicted;
    };
    CHECK(evictionsWith(1) == 1);
    CHECK(evictionsWith(std::nullopt) == 0);
}

TEST_CASE("ToolCache.optionsFromRows")
{
    auto arguments = VerbArguments { .input = "a.wasm", .options = {}, .trailing = {} };
    auto const set = [&](VerbOption option, std::string value) {
        arguments.options[static_cast<std::size_t>(option)] = std::move(value);
    };
    SECTION("no option gives the defaults")
    {
        auto const options = toolCacheOptionsFrom(arguments);
        REQUIRE(options.has_value());
        REQUIRE(options->has_value());
        CHECK((*options)->cacheDirectory == std::nullopt);
        CHECK((*options)->maxTotalBytes == ToolCacheOptions {}.maxTotalBytes);
    }
    SECTION("--cache-dir and --cache-max-bytes are taken as given")
    {
        set(VerbOption::CacheDirectory, "/var/cache/isoline");
        set(VerbOption::CacheMaxBytes, "1048576");
        auto const options = toolCacheOptionsFrom(arguments);
        REQUIRE(options.has_value());
        REQUIRE(options->has_value());
        CHECK((*options)->cacheDirectory == std::filesystem::path { "/var/cache/isoline" });
        CHECK((*options)->maxTotalBytes == 1'048'576);
    }
    SECTION("--no-cache opens none, whatever else is given")
    {
        set(VerbOption::NoCache, "");
        set(VerbOption::CacheMaxBytes, "1");
        auto const options = toolCacheOptionsFrom(arguments);
        REQUIRE(options.has_value());
        CHECK_FALSE(options->has_value());
    }
    SECTION("a size that is no number of bytes is refused, naming the option")
    {
        for (auto const* refused: { "", "12k", "-1", "18446744073709551616", " 1" })
        {
            set(VerbOption::CacheMaxBytes, refused);
            auto const options = toolCacheOptionsFrom(arguments);
            REQUIRE_FALSE(options.has_value());
            CHECK_THAT(options.error(), Catch::Matchers::ContainsSubstring("--cache-max-bytes"));
        }
    }
    SECTION("a size of zero is refused, naming the option and --no-cache")
    {
        set(VerbOption::CacheMaxBytes, "0");
        auto const options = toolCacheOptionsFrom(arguments);
        REQUIRE_FALSE(options.has_value());
        CHECK_THAT(options.error(), Catch::Matchers::ContainsSubstring("--cache-max-bytes"));
        CHECK_THAT(options.error(), Catch::Matchers::ContainsSubstring("--no-cache"));
        set(VerbOption::CacheMaxBytes, "1");
        CHECK(toolCacheOptionsFrom(arguments).has_value());
    }
    SECTION("an empty cache directory is refused, naming the option")
    {
        set(VerbOption::CacheDirectory, "");
        auto const options = toolCacheOptionsFrom(arguments);
        REQUIRE_FALSE(options.has_value());
        CHECK_THAT(options.error(), Catch::Matchers::ContainsSubstring("--cache-dir"));
    }
}
