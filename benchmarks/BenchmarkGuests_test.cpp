// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>
#include <core/Sha256.hpp>
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_adapters.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "GuestRun.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

using isoline::Feature;
using isoline::FeatureSet;
using isoline::api::EngineConfig;
using isoline::api::testing::engineRows;
using isoline::benchmarks::BoundsChecks;
using isoline::benchmarks::BoundsTable;
using isoline::benchmarks::GuestRow;
using isoline::benchmarks::GuestRunError;
using isoline::benchmarks::GuestRunRequest;
using isoline::benchmarks::parseGuestLock;
using isoline::benchmarks::runGuest;
using isoline::benchmarks::RunOutcome;
using isoline::benchmarks::usesSimd;
using isoline::benchmarks::withBounds;

namespace
{

/// The committed benchmarks directory.
std::filesystem::path benchmarksDirectory()
{
    return std::filesystem::path { ISOLINE_SOURCE_DIR } / "benchmarks";
}

/// The iterations every guest runs in the checksum case: few, so that it stays a unit test under a sanitizer,
/// and more than one, so that a guest whose state carries from one iteration to the next is compared too.
constexpr auto ChecksumIterations = uint32_t { 3 };

/// How the JavaScript case runs a QuickJS guest (js-*): one Octane iteration takes the reference interpreter
/// minutes under a sanitizer, so the guests run on the fast engines alone, at one iteration. The conformance
/// suite runs the same scripts (tests/guests/quickjs/, docs/javascript-guests.md).
struct JavaScriptChecksumRow
{
    std::string_view file;   ///< The guest's file in benchmarks/guests.
    uint32_t iterations = 1; ///< run()'s argument.
    /// What run(iterations) returns: the FNV-1a hash of the lines the script prints, which the conformance
    /// guest's expected output for the same script holds (tests/guests/quickjs/expected/<script>.txt).
    uint64_t checksum = 0;
    std::string_view expectedOutput; ///< That file's name.
};

/// The QuickJS guests, which the [benchmark] checksum case leaves to the [javascript] one.
constexpr auto JavaScriptChecksumRows = std::to_array<JavaScriptChecksumRow>({
    { .file = "js-splay.wasm", .checksum = 4154668637633565461U, .expectedOutput = "09-splay.txt" },
    { .file = "js-richards.wasm", .checksum = 4884131829979322604U, .expectedOutput = "10-richards.txt" },
    { .file = "js-json.wasm", .checksum = 6685542900222376855U, .expectedOutput = "11-json-roundtrip.txt" },
});

/// Which of the [javascript] case's runs, a guest on a fast engine each, this ctest entry takes: every
/// parts-th in guest-major order from the part-th, where CMake splits the case into entries
/// (isolineJavaScriptParts) and sets ISOLINE_JAVASCRIPT_PART of ISOLINE_JAVASCRIPT_PARTS; every run when they
/// are unset.
struct JavaScriptPart
{
    std::size_t part = 0;  ///< The part.
    std::size_t parts = 1; ///< How many parts there are.
};

/// This ctest entry's JavaScriptPart.
[[nodiscard]] JavaScriptPart javaScriptPartOfThisEntry()
{
    auto const part = JavaScriptPart {
        .part = static_cast<std::size_t>(
            isoline::execution::testing::numberFromEnvironment("ISOLINE_JAVASCRIPT_PART", 0)),
        .parts = static_cast<std::size_t>(
            isoline::execution::testing::numberFromEnvironment("ISOLINE_JAVASCRIPT_PARTS", 1)),
    };
    REQUIRE(part.part < part.parts);
    return part;
}

/// The hash a QuickJS guest folds its printed lines into (tests/guests/quickjs/src/runtime.c): 64-bit FNV-1a
/// over @p text, as a non-negative i64.
/// @param text The lines, each ending in a newline.
/// @return The hash.
uint64_t outputHash(std::string_view text)
{
    auto hash = uint64_t { 0xcbf29ce484222325U };
    for (auto const c: text)
        hash = (hash ^ static_cast<uint8_t>(c)) * uint64_t { 0x100000001b3U };
    return hash & uint64_t { 0x7fffffffffffffffU };
}

/// Whether @p guest is one of JavaScriptChecksumRows.
bool isJavaScriptGuest(GuestRow const& guest)
{
    return std::ranges::find(
               JavaScriptChecksumRows, std::string_view { guest.file }, &JavaScriptChecksumRow::file)
           != JavaScriptChecksumRows.end();
}

/// A feature of Contour's extension engines (src/vtextension/wasm/EngineFeatures.hpp, at the Contour commit
/// benchmarks/wamr/patches.lock names) that is On there, and the Isoline feature that is it.
struct ContourFeatureRow
{
    std::string_view contourName; ///< The row's name in EngineFeatures.
    Feature feature;              ///< Isoline's.
};

/// Every feature EngineFeatures has On and Isoline switches; every other row there is Off, and Isoline's
/// features beyond these are off in ContourWamrFeatures. Mutable globals, also On there, are part of the MVP
/// in Isoline, which has no switch for them. WAMR is held to the same table by Contour's build options
/// (benchmarks/wamr/ContourOptions.cmake).
constexpr auto ContourOnFeatures = std::to_array<ContourFeatureRow>({
    { .contourName = "bulk-memory", .feature = Feature::BulkMemory },
    { .contourName = "sign-extension", .feature = Feature::SignExtension },
    { .contourName = "saturating-float-to-int", .feature = Feature::NonTrappingFloatToInt },
    { .contourName = "multi-value", .feature = Feature::MultiValue },
    { .contourName = "reference-types", .feature = Feature::ReferenceTypes },
    { .contourName = "extended-const", .feature = Feature::ExtendedConst },
});

/// The features of Contour's WAMR build: ContourOnFeatures on, everything else off.
FeatureSet contourWamrFeatures()
{
    auto features = FeatureSet::none();
    for (auto const& row: ContourOnFeatures)
        features = features.with(row.feature);
    return features;
}

/// The contents of the file at @p path; empty when it cannot be read. Read at its size in one read: slurped
/// through an istreambuf_iterator instead, GCC 14's release build reports a null dereference in streambuf.
std::string readText(std::filesystem::path const& path)
{
    auto file = std::ifstream { path, std::ios::binary | std::ios::ate };
    auto const size = file ? static_cast<std::streamoff>(file.tellg()) : std::streamoff { -1 };
    if (size <= 0)
        return {};
    auto text = std::string(static_cast<std::size_t>(size), '\0');
    if (!file.seekg(0).read(text.data(), size))
        return {};
    return text;
}

/// The bytes of the guest @p row.
std::vector<std::byte> guestBytes(GuestRow const& row)
{
    auto const text = readText(benchmarksDirectory() / "guests" / row.file);
    auto bytes = std::vector<std::byte> {};
    bytes.reserve(text.size());
    for (auto const c: text)
        bytes.push_back(static_cast<std::byte>(c));
    return bytes;
}

/// The guests benchmarks/guests.lock pins.
std::vector<GuestRow> const& committedGuests()
{
    static auto const guests = [] {
        auto const parsed = parseGuestLock(readText(benchmarksDirectory() / "guests.lock"));
        REQUIRE(parsed.has_value());
        return *parsed;
    }();
    return guests;
}

/// An engine configuration of @p row's engine and dispatch, with every feature the guests may use, and the
/// host CPU's features for the compiled engine, which the embedder names.
EngineConfig configOf(isoline::api::testing::EngineRow const& row)
{
    auto config = EngineConfig {};
    config.engine = row.engine;
    config.dispatch = row.dispatch;
    config.features = row.features;
    config.cpuFeatures = isoline::execution::HostCpuFeatureProbe {}.features();
    return config;
}

/// Whether @p row's engine refuses @p bytes for a feature it does not have: the compiled engine on the SIMD
/// guest, whose features (compiler::compiledFeatures()) leave SIMD out until P5b, so that its instructions do
/// not decode; or a compile refused for a feature the compiler defers. The reference loads the same bytes
/// under every feature, so a decode or validation error here is the feature set's. Any other refusal is not
/// one, and the checksum case still fails on it.
[[nodiscard]] bool refusesForAFeatureItLacks(isoline::api::testing::EngineRow const& row,
                                             std::span<std::byte const> bytes)
{
    auto const engine = isoline::api::Engine { configOf(row) };
    auto const loaded = engine.load(bytes);
    if (loaded)
        return false;
    if (std::holds_alternative<isoline::api::DecodeError>(loaded.error())
        || std::holds_alternative<isoline::api::ValidationError>(loaded.error()))
        return !row.features.includes(isoline::FeatureSet::all());
    auto const* const refused = std::get_if<isoline::api::CompileRefused>(&loaded.error());
    return refused != nullptr
           && refused->error.code == isoline::compiler::CompileErrorCode::UnsupportedFeature;
}

/// A clock that moves one millisecond on at every reading, so that each phase runGuest() times between two
/// readings takes exactly that.
class SteppingClock final: public core::IClock
{
  public:
    [[nodiscard]] core::SteadyTimePoint now() const noexcept override
    {
        _now += std::chrono::milliseconds { 1 };
        return _now;
    }

  private:
    mutable core::SteadyTimePoint _now {}; ///< The last reading.
};

/// The run(i32) -> i64 type every guest's export has.
isoline::binary::FuncType runType()
{
    return isoline::binary::FuncType { .params = { isoline::binary::I32 },
                                       .results = { isoline::binary::I64 } };
}

/// One instruction in its raw encoding: the opcode, then its one-byte immediate where it has one.
isoline::binary::testing::Bytes instruction(uint8_t opcode, std::optional<uint8_t> immediate = std::nullopt)
{
    auto bytes = isoline::binary::testing::Bytes { opcode };
    if (immediate)
        bytes.push_back(*immediate);
    return bytes;
}

/// The opcodes the tests' modules use beyond binary::testing's.
constexpr auto I64ExtendI32U = uint8_t { 0xAD };
constexpr auto I64Add = uint8_t { 0x7C };
constexpr auto GlobalGet = uint8_t { 0x23 };
constexpr auto GlobalSet = uint8_t { 0x24 };

/// A module whose run(i32) -> i64 returns its argument plus one, as an i64.
std::vector<std::byte> incrementModule()
{
    using namespace isoline::binary::testing;
    auto builder = ModuleBuilder {};
    builder.type(runType())
        .function(0, {}, code({ localGet(0), instruction(I64ExtendI32U), i64Const(1), instruction(I64Add) }))
        .exportFunction("run", 0);
    return builder.build();
}

} // namespace

TEST_CASE("BenchmarkGuests.lockPinsEveryCommittedGuest", "[benchmark]")
{
    // Every guest of the lock is committed with the bytes it pins, and every committed guest is in the lock.
    auto const& guests = committedGuests();
    REQUIRE(guests.size() == 28);
    for (auto const& guest: guests)
    {
        CAPTURE(guest.file);
        auto const bytes = guestBytes(guest);
        REQUIRE_FALSE(bytes.empty());
        CHECK(core::toLowerHexString(core::Sha256::hash(bytes)) == guest.sha256);
    }
    auto committed = std::size_t { 0 };
    for (auto const& entry: std::filesystem::directory_iterator { benchmarksDirectory() / "guests" })
    {
        if (entry.path().extension() != ".wasm")
            continue;
        ++committed;
        auto const name = entry.path().filename().string();
        CAPTURE(name);
        CHECK(std::ranges::find(guests, name, &GuestRow::file) != guests.end());
    }
    CHECK(committed == guests.size());
}

TEST_CASE("BenchmarkGuests.checksumsAgreeAcrossEngines", "[benchmark]")
{
    // Every guest's run(3) returns the same checksum on every engine of the build as on the reference, the
    // compiled one included where the build has a backend for the host, but on an engine whose compiler
    // defers a feature the guest uses (refusesForAFeatureItLacks()): only the SIMD guest, whose SIMD the
    // compiled engine defers to P5b, so that the compiled row runs every other guest rather than passing over
    // it. The QuickJS guests are the [javascript] case's.
    auto const guest = GENERATE(
        filter([](GuestRow const& row) { return !isJavaScriptGuest(row); }, from_range(committedGuests())));
    CAPTURE(guest.file);
    auto const bytes = guestBytes(guest);
    auto const clock = core::SteadyClock {};
    auto const request = GuestRunRequest { .module = bytes, .iterations = ChecksumIterations };
    auto const reference = runGuest(configOf(engineRows().front()), request, clock);
    REQUIRE(reference.has_value());
    for (auto const& row: engineRows() | std::views::drop(1))
    {
        CAPTURE(row);
        if (refusesForAFeatureItLacks(row, bytes))
        {
            CHECK(usesSimd(guest));
            continue;
        }
        auto const outcome = runGuest(configOf(row), request, clock);
        if (!outcome)
            FAIL_CHECK(std::string { nameOf(outcome.error().error) } + ": " + outcome.error().detail);
        REQUIRE(outcome.has_value());
        CHECK(outcome->checksum == reference->checksum);
    }
}

TEST_CASE("BenchmarkGuests.javaScriptChecksumsAreExpected", "[javascript]")
{
    // Every QuickJS guest's run(1) returns its row's checksum on every fast engine of the build, each engine
    // held to the row rather than to another engine, so a build with one fast engine checks it too; and the
    // row's checksum is the hash of the conformance suite's expected output of the same script.
    auto const javaScript = GENERATE(from_range(JavaScriptChecksumRows));
    CAPTURE(javaScript.file);
    CHECK(outputHash(readText(std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "guests" / "quickjs"
                              / "expected" / javaScript.expectedOutput))
          == javaScript.checksum);
    auto const guest = std::ranges::find(committedGuests(), javaScript.file, &GuestRow::file);
    REQUIRE(guest != committedGuests().end());
    auto const bytes = guestBytes(*guest);
    auto const clock = core::SteadyClock {};
    auto const request = GuestRunRequest { .module = bytes, .iterations = javaScript.iterations };
    auto fastEngines = std::vector<isoline::api::testing::EngineRow> {};
    std::ranges::copy_if(engineRows(), std::back_inserter(fastEngines), [](auto const& row) {
        return row.cost == isoline::api::testing::EngineCost::Fast;
    });
    REQUIRE_FALSE(fastEngines.empty());
    auto const guestIndex = static_cast<std::size_t>(
        std::ranges::find(JavaScriptChecksumRows, javaScript.file, &JavaScriptChecksumRow::file)
        - JavaScriptChecksumRows.begin());
    auto const part = javaScriptPartOfThisEntry();
    for (auto const [engineIndex, row]: core::views::enumerate(fastEngines))
    {
        if (((guestIndex * fastEngines.size()) + static_cast<std::size_t>(engineIndex)) % part.parts
            != part.part)
            continue;
        CAPTURE(row);
        auto const outcome = runGuest(configOf(row), request, clock);
        REQUIRE(outcome.has_value());
        CHECK(outcome->checksum == javaScript.checksum);
    }
}

TEST_CASE("BenchmarkGuests.validateUnderContoursWamrFeatures", "[benchmark]")
{
    // Every guest but the SIMD one loads under the features Contour's WAMR is built with, so that WAMR can
    // run it; the SIMD one does not, which shows the set leaves SIMD out.
    auto config = EngineConfig {};
    config.features = contourWamrFeatures();
    REQUIRE(config.features.checkPrerequisites().has_value());
    auto const engine = isoline::api::Engine { config };
    auto simdGuests = std::size_t { 0 };
    for (auto const& guest: committedGuests())
    {
        CAPTURE(guest.file);
        auto const loaded = engine.load(guestBytes(guest));
        if (usesSimd(guest))
        {
            ++simdGuests;
            CHECK_FALSE(loaded.has_value());
        }
        else
            CHECK(loaded.has_value());
    }
    CHECK(simdGuests == 1);
}

TEST_CASE("BenchmarkGuests.checksumsAgreeUnderGuardPages", "[benchmark]")
{
    // Every guest the compiled engine compiles returns the same checksum under each guard-page row of
    // BoundsTable as with explicit checks: the rows isoline-benchmark --bounds runs, on memories from the
    // engine's own allocator, on a thread it prepared. Not where the build runs no guard pages
    // (ThreadSanitizer) or has no compiled engine for the host.
    auto const compiledGuard =
        std::ranges::find_if(isoline::api::testing::engineRowsWithGuardPages(),
                             [](auto const& row) { return row.guardPages.has_value(); });
    if (compiledGuard == isoline::api::testing::engineRowsWithGuardPages().end())
        SKIP("this build runs no guard pages, or has no compiled engine for the host");
    auto const guest =
        GENERATE(filter([](GuestRow const& row) { return !isJavaScriptGuest(row) && !usesSimd(row); },
                        from_range(committedGuests())));
    CAPTURE(guest.file);
    auto const bytes = guestBytes(guest);
    auto const clock = core::SteadyClock {};
    auto const request = GuestRunRequest { .module = bytes, .iterations = ChecksumIterations };
    auto const pageSize = isoline::platform::SystemVirtualMemory {}.pageSize();
    auto const explicitly = runGuest(configOf(*compiledGuard), request, clock);
    REQUIRE(explicitly.has_value());
    for (auto const& bounds: BoundsTable)
    {
        if (bounds.checks != BoundsChecks::GuardPages)
            continue;
        CAPTURE(bounds.name);
        auto const config = withBounds(
            configOf(*compiledGuard), bounds, isoline::api::testing::sharedFaultHandler(), pageSize);
        auto const outcome = runGuest(config, request, clock);
        if (!outcome)
            FAIL_CHECK(std::string { nameOf(outcome.error().error) } + ": " + outcome.error().detail);
        REQUIRE(outcome.has_value());
        CHECK(outcome->checksum == explicitly->checksum);
    }
}

TEST_CASE("GuestRun.boundsRowsConfigureTheEngine", "[benchmark]")
{
    // --bounds explicit leaves the engine as it is; each guard row lays memories out as its published layout
    // under its memory cap, which the stores are held to, and hands the fault handler on.
    constexpr auto PageSize = uint64_t { 4096 };
    auto const handler = std::shared_ptr<isoline::execution::FaultHandler> {};
    REQUIRE(isoline::benchmarks::boundsNamed("explicit") == BoundsTable.data());
    CHECK(isoline::benchmarks::boundsNamed("guard") == nullptr);
    auto const explicitly = withBounds(EngineConfig {}, BoundsTable[0], handler, PageSize);
    CHECK_FALSE(explicitly.guardPages.has_value());
    CHECK(explicitly.store.maxMemoryBytes == isoline::runtime::StoreLimits {}.maxMemoryBytes);
    auto const* const parity = isoline::benchmarks::boundsNamed("guard-parity");
    REQUIRE(parity != nullptr);
    auto const parityConfig = withBounds(EngineConfig {}, *parity, handler, PageSize);
    REQUIRE(parityConfig.guardPages.has_value());
    CHECK(parityConfig.guardPages->layout
          == isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                              .guardBytes = uint64_t { 32 } << 20 });
    auto const* const capped = isoline::benchmarks::boundsNamed("guard-capped");
    REQUIRE(capped != nullptr);
    auto const cappedConfig = withBounds(EngineConfig {}, *capped, handler, PageSize);
    REQUIRE(cappedConfig.guardPages.has_value());
    CHECK(cappedConfig.guardPages->layout
          == isoline::runtime::MemoryLayout { .reservationBytes = isoline::benchmarks::CappedMemoryBytes,
                                              .guardBytes = uint64_t { 32 } << 20 });
    CHECK(cappedConfig.store.maxMemoryBytes == isoline::benchmarks::CappedMemoryBytes);
}

TEST_CASE("GuestRun.firstFaultModuleTrapsOutOfBounds", "[benchmark]")
{
    // The first-fault row's module traps out of bounds on every engine, which a run asked for that trap
    // reports as its outcome; a run asked for a checksum reports it as the call's failure. Under guard pages
    // the access faults (the index in bounds, the offset past the end), and the fault becomes the same trap.
    auto const clock = core::ManualClock {};
    auto const pageSize = isoline::platform::SystemVirtualMemory {}.pageSize();
    auto configs = std::vector<EngineConfig> {};
    for (auto const& row: isoline::api::testing::engineRowsWithGuardPages())
    {
        if (!row.guardPages)
        {
            configs.push_back(configOf(row));
            continue;
        }
        for (auto const& bounds: BoundsTable | std::views::drop(1))
            configs.push_back(
                withBounds(configOf(row), bounds, isoline::api::testing::sharedFaultHandler(), pageSize));
    }
    for (auto const& config: configs)
    {
        auto const engine = isoline::api::executionEngineName(config.engine);
        CAPTURE(engine, config.guardPages.has_value());
        auto const trapped = runGuest(config,
                                      GuestRunRequest { .module = isoline::benchmarks::outOfBoundsModule(),
                                                        .outcome = RunOutcome::TrapsOutOfBounds },
                                      clock);
        if (!trapped)
            FAIL_CHECK(std::string { nameOf(trapped.error().error) } + ": " + trapped.error().detail);
        CHECK(trapped.has_value());
        auto const failed =
            runGuest(config, GuestRunRequest { .module = isoline::benchmarks::outOfBoundsModule() }, clock);
        REQUIRE_FALSE(failed.has_value());
        CHECK(failed.error().error == GuestRunError::CallFailed);
        CHECK(failed.error().detail == "trap: out of bounds memory access");
    }
    // A module that returns fails a run asked for the trap.
    auto const returned =
        runGuest(EngineConfig {},
                 GuestRunRequest { .module = incrementModule(), .outcome = RunOutcome::TrapsOutOfBounds },
                 clock);
    REQUIRE_FALSE(returned.has_value());
    CHECK(returned.error().detail == "run() returned where it should have trapped");
}

TEST_CASE("GuestRun.configuresAnEngineAsItsEmbedderWould", "[benchmark]")
{
    // The compiled engine is given the subset it compiles and the CPU features named, whatever they are (here
    // a set no CPU need have, so that the case shows they are passed rather than probed); the interpreters
    // take their configuration as it is, with no CPU features.
    using isoline::compiler::machine::CpuFeature;
    using isoline::compiler::machine::CpuFeatures;
    auto const named = CpuFeatures {}.with(CpuFeature::Popcnt).with(CpuFeature::Bmi1);
    auto compiled = EngineConfig {};
    compiled.engine = isoline::api::ExecutionEngine::Compiled;
    auto const configured = isoline::benchmarks::configuredForEngine(compiled, named);
    CHECK(configured.cpuFeatures == named);
    CHECK(configured.features == isoline::api::compiledFeatures());
    for (auto const engine:
         { isoline::api::ExecutionEngine::Interpreter, isoline::api::ExecutionEngine::Reference })
    {
        auto interpreter = EngineConfig {};
        interpreter.engine = engine;
        auto const asItIs = isoline::benchmarks::configuredForEngine(interpreter, named);
        CHECK_FALSE(asItIs.cpuFeatures.has_value());
        CHECK(asItIs.features == FeatureSet::wasm3());
    }
}

TEST_CASE("GuestRun.timesItsPhasesByTheInjectedClock", "[benchmark]")
{
    auto const module = incrementModule();
    auto const clock = SteppingClock {};
    auto const outcome =
        runGuest(EngineConfig {}, GuestRunRequest { .module = module, .iterations = 41 }, clock);
    REQUIRE(outcome.has_value());
    CHECK(outcome->checksum == 42);
    CHECK(outcome->load == std::chrono::milliseconds { 1 });
    CHECK(outcome->invoke == std::chrono::milliseconds { 1 });
}

TEST_CASE("GuestRun.callsRunAsOftenAsAsked", "[benchmark]")
{
    // A guest that counts its calls in a global: run() returns the count, so the last result is the number of
    // invocations.
    using namespace isoline::binary::testing;
    auto builder = ModuleBuilder {};
    auto const counter = isoline::binary::GlobalType { .type = isoline::binary::I64,
                                                       .mutability = isoline::binary::Mutability::Var };
    builder.type(runType())
        .global(counter, i64Const(0))
        .function(0,
                  {},
                  code({ instruction(GlobalGet, 0),
                         i64Const(1),
                         instruction(I64Add),
                         instruction(GlobalSet, 0),
                         instruction(GlobalGet, 0) }))
        .exportFunction("run", 0);
    auto const module = builder.build();
    auto const clock = core::ManualClock {};
    auto const outcome = runGuest(
        EngineConfig {}, GuestRunRequest { .module = module, .iterations = 0, .invocations = 7 }, clock);
    REQUIRE(outcome.has_value());
    CHECK(outcome->checksum == 7);
}

TEST_CASE("GuestRun.namesTheStepThatFailed", "[benchmark]")
{
    auto const clock = core::ManualClock {};
    SECTION("a module the engine refuses")
    {
        auto const garbage = std::to_array<std::byte>({ std::byte { 0 }, std::byte { 1 } });
        auto const outcome = runGuest(EngineConfig {}, GuestRunRequest { .module = garbage }, clock);
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().error == GuestRunError::LoadFailed);
        CHECK(outcome.error().detail == "the module is malformed");
    }
    SECTION("a module without run")
    {
        auto const module = isoline::binary::testing::ModuleBuilder {}.build();
        auto const outcome = runGuest(EngineConfig {}, GuestRunRequest { .module = module }, clock);
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().error == GuestRunError::NoRunExport);
    }
    SECTION("a run that traps")
    {
        using namespace isoline::binary::testing;
        auto builder = ModuleBuilder {};
        builder.type(runType()).function(0, {}, unreachable()).exportFunction("run", 0);
        auto const module = builder.build();
        auto const outcome = runGuest(EngineConfig {}, GuestRunRequest { .module = module }, clock);
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().error == GuestRunError::CallFailed);
        CHECK(outcome.error().detail == "trap: unreachable");
    }
    SECTION("a run of another signature")
    {
        using namespace isoline::binary::testing;
        auto builder = ModuleBuilder {};
        builder.type(isoline::binary::FuncType {}).function(0, {}, {}).exportFunction("run", 0);
        auto const module = builder.build();
        auto const outcome = runGuest(EngineConfig {}, GuestRunRequest { .module = module }, clock);
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().error == GuestRunError::CallFailed);
        CHECK(outcome.error().detail == "argument mismatch");
    }
}

TEST_CASE("GuestLock.parsesHashAndFeatureRows", "[benchmark]")
{
    auto const hash = std::string(64, 'a');
    auto const parsed = parseGuestLock("# a comment\n"
                                       "b.wasm = "
                                       + hash
                                       + "\n"
                                         "b.wasm.features = mvp,bulk-memory\n"
                                         "s.wasm = "
                                       + hash + "  # trailing comment\n" + "s.wasm.features = mvp,simd\n");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->size() == 2);
    CHECK((*parsed)[0].file == "b.wasm");
    CHECK((*parsed)[0].sha256 == hash);
    CHECK_FALSE(usesSimd((*parsed)[0]));
    CHECK((*parsed)[1].file == "s.wasm");
    CHECK(usesSimd((*parsed)[1]));
}

TEST_CASE("GuestLock.refusesWhatIsNoRow", "[benchmark]")
{
    auto const hash = std::string(64, 'a');
    struct Case
    {
        std::string text;
        std::size_t line;
    };
    auto const testCase = GENERATE_COPY(values<Case>({
        { .text = "no equals sign\n", .line = 1 },
        { .text = "\nb.wasm = 1234\n", .line = 2 },
        { .text = "b.wasm = " + std::string(64, 'A') + "\n", .line = 1 },
        { .text = "b.txt = " + hash + "\n", .line = 1 },
        { .text = "b.wasm = " + hash + "\n", .line = 1 },
    }));
    CAPTURE(testCase.text);
    auto const parsed = parseGuestLock(testCase.text);
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().line == testCase.line);
}
