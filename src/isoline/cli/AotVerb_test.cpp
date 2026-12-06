// SPDX-License-Identifier: Apache-2.0
#include <core/fs/AccessScope.hpp>
#include <core/fs/Descriptor.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <initializer_list>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineChoice.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/cli/ToolCache.hpp>
#include <isoline/cli/VerbArguments.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/cli/testing/MemoryFiles.hpp>
#include <isoline/cli/testing/ToolEnvironmentFixture.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::cli::ExitCode;
using isoline::cli::FeatureChoice;
using isoline::cli::VerbArguments;
using isoline::cli::VerbContext;
using isoline::cli::VerbOption;
using isoline::cli::testing::MemoryFiles;
using isoline::cli::testing::ToolEnvironmentFixture;
using isoline::text::TextLimits;

namespace
{

/// A module whose only function adds.
constexpr auto Adder = std::string_view {
    R"wat((module (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1)))))wat"
};

/// @return @p path as the in-memory model names it.
std::string modelPath(std::string const& path)
{
    return std::filesystem::path { "/" }.is_absolute() ? path : "C:/" + path;
}

/// An `aot` run's world: in-memory files, a user with a home, and what it printed.
struct Harness
{
    MemoryFiles files;
    std::ostringstream output;
    std::ostringstream diagnostics;
    ToolEnvironmentFixture tool;
    isoline::cache::ObjectLimits objects {}; ///< What the largest object `aot` seals is held to.
    TextLimits limits {};                    ///< The text and module limits of the run.

    /// @param cpu The CPU features the tool's probe reports; the host's by default.
    explicit Harness(
        isoline::compiler::machine::CpuFeatures cpu = isoline::execution::HostCpuFeatureProbe {}.features()):
        tool { cpu }
    {
        tool.files.model().addDirectory(modelPath("home/user"));
        auto const root = std::filesystem::path { "/" }.is_absolute() ? std::string {} : std::string { "C:" };
        tool.environment.directories =
            isoline::cli::UserDirectories { .keyBase = std::filesystem::path { root + "/home/user/.config" },
                                            .keyPath = { "isoline" },
                                            .cacheBase = std::filesystem::path { root + "/home/user/.cache" },
                                            .cachePath = { "isoline" } };
        files.files["add.wasm"] = *isoline::text::compileText(Adder, TextLimits {}, isoline::text::CoreForms);
    }

    /// Runs `isoline aot @p input -o app.isoline` with each of @p options given.
    [[nodiscard]] ExitCode aot(std::string_view input,
                               std::initializer_list<std::pair<VerbOption, std::string_view>> options = {})
    {
        auto arguments = VerbArguments { .input = std::string { input }, .options = {}, .trailing = {} };
        arguments.options[static_cast<std::size_t>(VerbOption::Output)] = "app.isoline";
        for (auto const& [option, value]: options)
            arguments.options[static_cast<std::size_t>(option)] = std::string { value };
        auto const context = VerbContext { .files = files,
                                           .output = output,
                                           .diagnostics = diagnostics,
                                           .environment = tool.environment,
                                           .features = FeatureChoice::All,
                                           .limits = limits,
                                           .objects = objects };
        return tool.files.run(isoline::cli::aotVerb(context, std::move(arguments)));
    }

    /// Whether @p path exists in the model.
    [[nodiscard]] bool exists(std::string const& path)
    {
        auto root = tool.files.root();
        return tool.files.run(root->statAt(core::fs::SymlinkPolicy::NoFollow, modelPath(path))).has_value();
    }

    /// The key the tool opens (or made).
    [[nodiscard]] isoline::cache::MacKey key()
    {
        auto opened = tool.files.run(isoline::cli::openToolKey(tool.environment));
        REQUIRE(opened.has_value());
        return std::move(*opened);
    }
};

/// A CPU of exactly SSE4.1 and POPCNT: the probe `aot` reads as native in these cases (x86-64 only).
isoline::compiler::machine::CpuFeatures fakeCpu()
{
    return isoline::compiler::machine::CpuFeatures {}
        .with(isoline::compiler::machine::CpuFeature::Sse41)
        .with(isoline::compiler::machine::CpuFeature::Popcnt);
}

/// Whether the fake CPU is one `aot` may record as native here: the host is x86-64 and has both features,
/// so the object it writes also loads.
bool fakeCpuFitsTheHost()
{
    return isoline::HostArchitecture == isoline::compiler::machine::Architecture::X64
           && isoline::execution::HostCpuFeatureProbe {}.features().containsAll(fakeCpu());
}

/// Whether an object's identity is expected to carry a guard layout.
enum class GuardLayout : uint8_t
{
    Absent,
    Recorded,
};

/// Builds the engine of @p choice, loads @p object through it and calls `add` with 2 and 3. Asserts nothing:
/// it runs on a worker thread.
/// @param choice The engine choice made from the object's identity.
/// @param object The verified object.
/// @return The call's result; std::nullopt where any step failed.
std::optional<isoline::api::Value> addOnEngine(isoline::api::EngineChoice const& choice,
                                               isoline::cache::VerifiedObject const& object)
{
    auto const engine = isoline::api::Engine { choice.config };
    auto const module = engine.loadPrecompiled(object, isoline::api::CallerModuleBytes {});
    if (!module || !engine.prepareThread())
        return std::nullopt;
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto options = isoline::api::StoreOptions {};
    options.stackFit = isoline::api::StackFit::FitToThisThread;
    auto const store = isoline::api::Store::create(engine, allocator, options);
    if (!store)
        return std::nullopt;
    auto const instance = (*store)->instantiate(*module, isoline::api::Imports {});
    if (!instance)
        return std::nullopt;
    auto const add = instance->function("add");
    if (!add)
        return std::nullopt;
    auto const arguments =
        std::array<isoline::api::Value, 2> { isoline::api::I32 { 2 }, isoline::api::I32 { 3 } };
    auto results = std::array<isoline::api::Value, 1> {};
    if (!instance->call(*add, arguments, results))
        return std::nullopt;
    return results[0];
}

/// Loads the object `aot` wrote through the engine `run` builds from its identity (the identity overload of
/// api::chooseEngine()), and calls its `add` with 2 and 3.
/// @param harness The run that wrote `app.isoline`.
/// @param guard Whether the identity is expected to carry a guard layout.
void loadsAndAdds(Harness& harness, GuardLayout guard)
{
    auto const verified = isoline::cache::verifyObject(
        harness.key(), harness.files.files.at("app.isoline"), isoline::cache::ObjectLimits {});
    REQUIRE(verified.has_value());
    auto const& identity = verified->view().identity;
    CHECK(identity.guardLayout.has_value() == (guard == GuardLayout::Recorded));
    auto const environment =
        isoline::api::EngineChoiceEnvironment { .cpuProbe = harness.tool.cpuProbe,
                                                .pageSizeProbe = harness.tool.pageSizeProbe,
                                                .faultHandlers = harness.tool.faultHandlers };
    auto const choice = isoline::api::chooseEngine(identity, isoline::api::LoadLimits {}, environment);
    REQUIRE(choice.has_value());
    CHECK(isoline::api::identityOf(choice->inputs) == identity);
    // The thread is sized for the engine's native stack (deterministic mode raises it to cover the store
    // limits) and the run's own frames; the asserts follow the join, off the worker.
    auto const stackBytes = static_cast<std::size_t>(choice->config.nativeStackBytes)
                            + isoline::api::DefaultReservedStackBytes + (std::size_t { 1 } << 20U);
    auto sum = std::optional<isoline::api::Value> {};
    auto const ran = isoline::runtime::testing::runOnSmallStack(
        stackBytes, [&] { sum = addOnEngine(*choice, *verified); });
    REQUIRE(ran.has_value());
    REQUIRE(sum.has_value());
    CHECK(*sum == isoline::api::Value { isoline::api::I32 { 5 } });
}

/// Whether this host's compiled engine runs here: `aot` needs it.
bool hostCompiles()
{
    return !isoline::api::bestExecutionEngine().compiledUnavailable.has_value();
}

} // namespace

TEST_CASE("Aot.writesAVerifiableObject")
{
    if (!hostCompiles())
        SKIP("no compiled engine on this host");
    auto harness = Harness {};
    REQUIRE(harness.aot("add.wasm", { { VerbOption::Engine, "compiled" } }) == ExitCode::Success);
    REQUIRE(harness.diagnostics.str().empty());
    auto const verified = isoline::cache::verifyObject(
        harness.key(), harness.files.files.at("app.isoline"), isoline::cache::ObjectLimits {});
    REQUIRE(verified.has_value());
    CHECK(std::ranges::equal(verified->view().moduleBytes, harness.files.files.at("add.wasm")));
    SECTION("the engine run builds from the identity loads it and adds 2 and 3")
    {
        loadsAndAdds(harness, GuardLayout::Absent);
    }
}

TEST_CASE("Aot.loadsThroughTheEngineItsIdentityNames")
{
    if (!hostCompiles())
        SKIP("no compiled engine on this host");
    auto harness = Harness {};
    SECTION("baseline CPU features, guard pages")
    {
        REQUIRE(
            harness.aot("add.wasm",
                        { { VerbOption::Bounds, "guard-pages" }, { VerbOption::CpuFeatures, "baseline" } })
            == ExitCode::Success);
        loadsAndAdds(harness, GuardLayout::Recorded);
    }
    SECTION("the fake native CPU")
    {
        if (!fakeCpuFitsTheHost())
            SKIP("the host is no x86-64 CPU with SSE4.1 and POPCNT");
        auto native = Harness { fakeCpu() };
        REQUIRE(native.aot("add.wasm") == ExitCode::Success);
        loadsAndAdds(native, GuardLayout::Absent);
    }
}

TEST_CASE("Aot.recordsTheChosenConfiguration")
{
    if (!hostCompiles())
        SKIP("no compiled engine on this host");
    auto harness = Harness {};
    auto const recorded = [&] {
        auto const verified = isoline::cache::verifyObject(
            harness.key(), harness.files.files.at("app.isoline"), isoline::cache::ObjectLimits {});
        REQUIRE(verified.has_value());
        return verified->view().identity;
    };
    SECTION("deterministic mode, baseline CPU features")
    {
        REQUIRE(
            harness.aot("add.wasm",
                        { { VerbOption::Mode, "deterministic" }, { VerbOption::CpuFeatures, "baseline" } })
            == ExitCode::Success);
        auto const identity = recorded();
        CHECK(identity.mode == isoline::api::ExecutionMode::Deterministic);
        CHECK(identity.target.features == isoline::compiler::machine::CpuFeatures {});
        CHECK_FALSE(identity.guardLayout.has_value());
    }
    SECTION("guard pages and deterministic mode together are both recorded, and the object runs")
    {
        REQUIRE(harness.aot("add.wasm",
                            { { VerbOption::Bounds, "guard-pages" },
                              { VerbOption::Mode, "deterministic" },
                              { VerbOption::CpuFeatures, "baseline" } })
                == ExitCode::Success);
        auto const identity = recorded();
        CHECK(identity.mode == isoline::api::ExecutionMode::Deterministic);
        REQUIRE(identity.guardLayout.has_value());
        CHECK(*identity.guardLayout
              == isoline::runtime::layoutOf(isoline::api::hostLayoutRow(),
                                            isoline::api::StoreLimits {}.maxMemoryBytes,
                                            harness.tool.pageSizeProbe.pageSize()));
        loadsAndAdds(harness, GuardLayout::Recorded);
    }
    SECTION("guard pages record the host row's layout")
    {
        REQUIRE(harness.aot("add.wasm", { { VerbOption::Bounds, "guard-pages" } }) == ExitCode::Success);
        auto const identity = recorded();
        REQUIRE(identity.guardLayout.has_value());
        CHECK(*identity.guardLayout
              == isoline::runtime::layoutOf(isoline::api::hostLayoutRow(),
                                            isoline::api::StoreLimits {}.maxMemoryBytes,
                                            harness.tool.pageSizeProbe.pageSize()));
        CHECK(harness.tool.interception.installs() == 1);
    }
    SECTION("native CPU features are the probe's")
    {
        auto fake = Harness { fakeCpu() };
        if (!fakeCpuFitsTheHost())
            SKIP("the host is no x86-64 CPU with SSE4.1 and POPCNT");
        REQUIRE(fake.aot("add.wasm") == ExitCode::Success);
        auto const verified = isoline::cache::verifyObject(
            fake.key(), fake.files.files.at("app.isoline"), isoline::cache::ObjectLimits {});
        REQUIRE(verified.has_value());
        CHECK(verified->view().identity.target.features == fakeCpu());
    }
}

TEST_CASE("Aot.refusesWhatItCannotCompile")
{
    auto harness = Harness {};
    SECTION("an interpreted engine has no objects; no key is created")
    {
        CHECK(harness.aot("add.wasm", { { VerbOption::Engine, "interpreter" } }) == ExitCode::ToolFailure);
        CHECK_THAT(harness.diagnostics.str(),
                   Catch::Matchers::ContainsSubstring("aot needs --engine compiled"));
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
        CHECK_FALSE(harness.exists("home/user/.config/isoline"));
    }
    if (!hostCompiles())
        return;
    SECTION("an object is already compiled")
    {
        REQUIRE(harness.aot("add.wasm") == ExitCode::Success);
        harness.files.files["again.isoline"] = harness.files.files.at("app.isoline");
        CHECK(harness.aot("again.isoline") == ExitCode::InputRefused);
        CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("already compiled"));
    }
    SECTION("a component")
    {
        harness.files.files["c.wasm"] = { std::byte { 0 },    std::byte { 0x61 }, std::byte { 0x73 },
                                          std::byte { 0x6d }, std::byte { 0x0d }, std::byte { 0 },
                                          std::byte { 1 },    std::byte { 0 } };
        CHECK(harness.aot("c.wasm") == ExitCode::InputRefused);
        CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("components"));
    }
    SECTION("an invalid module, before any key exists")
    {
        harness.files.files["bad.wasm"] = {
            std::byte { 0 }, std::byte { 0x61 }, std::byte { 0x73 }, std::byte { 0x6d }, std::byte { 1 },
            std::byte { 0 }, std::byte { 0 },    std::byte { 0 },    std::byte { 1 },    std::byte { 4 },
            std::byte { 1 }, std::byte { 0x60 }, std::byte { 0 },    std::byte { 0 },    std::byte { 3 },
            std::byte { 2 }, std::byte { 1 },    std::byte { 0 },    std::byte { 10 },   std::byte { 5 },
            std::byte { 1 }, std::byte { 3 },    std::byte { 0 },    std::byte { 0x6a }, std::byte { 0x0b }
        };
        CHECK(harness.aot("bad.wasm") == ExitCode::InputRefused);
        CHECK_THAT(harness.diagnostics.str(),
                   Catch::Matchers::StartsWith("bad.wasm: error:")
                       && Catch::Matchers::ContainsSubstring("function 0, instruction 0:"));
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
        CHECK_FALSE(harness.exists("home/user/.config/isoline"));
    }
}

TEST_CASE("Aot.keyCustody")
{
    if (!hostCompiles())
        SKIP("no compiled engine on this host");
    auto harness = Harness {};
    SECTION("the first run creates the key owner-only; a second makes the same bytes")
    {
        REQUIRE(harness.aot("add.wasm") == ExitCode::Success);
        auto const first = harness.files.files.at("app.isoline");
        REQUIRE(harness.exists("home/user/.config/isoline/cache.key"));
        auto root = harness.tool.files.root();
        auto const stat = harness.tool.files.run(root->statAt(
            core::fs::SymlinkPolicy::NoFollow, modelPath("home/user/.config/isoline/cache.key")));
        REQUIRE(stat.has_value());
        CHECK(stat->access == core::fs::AccessScope::OwnerOnly);
        REQUIRE(harness.aot("add.wasm") == ExitCode::Success);
        CHECK(harness.files.files.at("app.isoline") == first);
    }
    SECTION("an exposed key fails, naming it, and writes nothing")
    {
        REQUIRE(harness.aot("add.wasm") == ExitCode::Success);
        harness.files.files.erase("app.isoline");
        harness.tool.files.makeOwnerOnly(modelPath("home/user/.config/isoline/cache.key"), 0644);
        CHECK(harness.aot("add.wasm") == ExitCode::ToolFailure);
        CHECK_THAT(harness.diagnostics.str(),
                   Catch::Matchers::ContainsSubstring("cache.key")
                       && Catch::Matchers::ContainsSubstring("readable or writable by others"));
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
    }
    SECTION("no user directories: no key")
    {
        harness.tool.environment.directories = std::nullopt;
        CHECK(harness.aot("add.wasm") == ExitCode::ToolFailure);
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
    }
}

TEST_CASE("Aot.refusesAnObjectPastTheLimitWithoutSealingIt")
{
    if (!hostCompiles())
        SKIP("no compiled engine on this host");
    auto const size = [] {
        auto sized = Harness {};
        REQUIRE(sized.aot("add.wasm") == ExitCode::Success);
        return sized.files.files.at("app.isoline").size();
    }();
    auto harness = Harness {};
    SECTION("an object of exactly the limit is sealed")
    {
        harness.objects.maxObjectBytes = size;
        CHECK(harness.aot("add.wasm") == ExitCode::Success);
        CHECK(harness.files.files.at("app.isoline").size() == size);
    }
    SECTION("one byte more is refused as a value, before the key is opened or anything is written")
    {
        harness.objects.maxObjectBytes = size - 1;
        CHECK(harness.aot("add.wasm") == ExitCode::InputRefused);
        CHECK(isoline::cli::exitCodeOf(isoline::cli::Refusal::ObjectTooLarge) == ExitCode::InputRefused);
        CHECK_THAT(harness.diagnostics.str(),
                   Catch::Matchers::StartsWith("add.wasm: error: the module compiles to an object larger "
                                               "than "));
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
        CHECK_FALSE(harness.exists("home/user/.config/isoline"));
    }
}

TEST_CASE("Aot.readsTextAndRefusesWhatItCannotRead")
{
    if (!hostCompiles())
        SKIP("no compiled engine on this host");
    auto harness = Harness {};
    auto const bytesOf = [](std::string_view text) {
        auto const* const first = reinterpret_cast<std::byte const*>(text.data());
        return std::vector<std::byte>(first, first + text.size());
    };
    SECTION("a text module is compiled to an object")
    {
        harness.files.files["add.wat"] = bytesOf(Adder);
        CHECK(harness.aot("add.wat") == ExitCode::Success);
        CHECK(harness.files.files.contains("app.isoline"));
    }
    SECTION("a text module that does not compile is refused, writing nothing")
    {
        harness.files.files["bad.wat"] = bytesOf("(module (func");
        CHECK(harness.aot("bad.wat") != ExitCode::Success);
        CHECK_THAT(harness.diagnostics.str(),
                   Catch::Matchers::StartsWith("bad.wat:") && Catch::Matchers::ContainsSubstring(": error:"));
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
    }
    SECTION("a .wasm is read no further than the module limit")
    {
        // The text limit is far above the module limit: the binary is refused at its read, as `run` refuses
        // it.
        harness.limits = TextLimits { .maxSourceBytes = std::size_t { 1 } << 20, .maxModuleBytes = 16 };
        REQUIRE(harness.files.files.at("add.wasm").size() > 16);
        CHECK(harness.aot("add.wasm") == isoline::cli::exitCodeOf(isoline::cli::Refusal::InputTooLarge));
        CHECK(harness.diagnostics.str() == "add.wasm: error: larger than the limit of 16 bytes\n");
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
    }
    SECTION("an input that cannot be read is refused")
    {
        CHECK(harness.aot("missing.wasm") != ExitCode::Success);
        CHECK_THAT(harness.diagnostics.str(), Catch::Matchers::ContainsSubstring("missing.wasm"));
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
    }
    SECTION("an output that names the input is refused before anything is read")
    {
        CHECK(harness.aot("add.wasm", { { VerbOption::Output, "add.wasm" } })
              == isoline::cli::exitCodeOf(isoline::cli::Refusal::OutputIsInput));
        CHECK_FALSE(harness.exists("home/user/.config/isoline"));
    }
    SECTION("options that contradict each other are a command-line error, before the key")
    {
        CHECK(harness.aot("add.wasm",
                          { { VerbOption::Bounds, "guard-pages" }, { VerbOption::Engine, "interpreter" } })
              == isoline::cli::exitCodeOf(isoline::cli::Refusal::CommandLine));
        CHECK_FALSE(harness.exists("home/user/.config/isoline"));
    }
    SECTION("a binary under another name, read as possible text, is held to the engine's limit once read")
    {
        harness.limits = TextLimits { .maxSourceBytes = std::size_t { 1 } << 20, .maxModuleBytes = 16 };
        auto const bytes = harness.files.files.at("add.wasm");
        REQUIRE(bytes.size() > 16);
        harness.files.files["add.bin"] = bytes;
        CHECK(harness.aot("add.bin") == ExitCode::InputRefused);
        CHECK(harness.diagnostics.str()
              == std::format("add.bin: error: its module of {} bytes is larger than the limit of 16 bytes\n",
                             bytes.size()));
        CHECK_FALSE(harness.files.files.contains("app.isoline"));
        CHECK_FALSE(harness.exists("home/user/.config/isoline"));
    }
}
