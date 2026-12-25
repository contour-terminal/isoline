// SPDX-License-Identifier: Apache-2.0
#include <core/Clock.hpp>
#include <core/Sha256.hpp>
#include <core/Utils.hpp>
#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_adapters.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <iterator>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "CallGuest.hpp"
#include "GuestRun.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/EngineUse.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/testing/EnvironmentNumber.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>

using isoline::Feature;
using isoline::FeatureSet;
using isoline::api::EngineConfig;
using isoline::api::testing::engineRows;
using isoline::benchmarks::BoundsChecks;
using isoline::benchmarks::BoundsTable;
using isoline::benchmarks::featuresOf;
using isoline::benchmarks::GuestRow;
using isoline::benchmarks::GuestRunError;
using isoline::benchmarks::GuestRunRequest;
using isoline::benchmarks::parseGuestLock;
using isoline::benchmarks::runGuest;
using isoline::benchmarks::RunOutcome;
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

/// Which of a split case's runs this ctest entry takes: every parts-th in the case's order from the part-th,
/// where CMake splits the case into entries (isolineBenchmarkSplitCases) and sets ISOLINE_TEST_PART of
/// ISOLINE_TEST_PARTS, as src/isoline's split cases do; every run when they are unset.
struct EntryPart
{
    std::size_t part = 0;  ///< The part.
    std::size_t parts = 1; ///< How many parts there are.

    /// Whether this entry takes the case's @p index-th run.
    [[nodiscard]] bool takes(std::size_t index) const noexcept { return index % parts == part; }
};

/// This ctest entry's EntryPart.
[[nodiscard]] EntryPart partOfThisEntry()
{
    auto const part = EntryPart {
        .part = static_cast<std::size_t>(
            isoline::execution::testing::numberFromEnvironment("ISOLINE_TEST_PART", 0)),
        .parts = static_cast<std::size_t>(
            isoline::execution::testing::numberFromEnvironment("ISOLINE_TEST_PARTS", 1)),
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

/// The contents of the file at @p path; empty when it cannot be read.
std::string readText(std::filesystem::path const& path)
{
    return core::platform::NativeFileSystem::instance().readFile(path).value_or(std::string {});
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

/// The features @p guest was built with, as Isoline names them.
FeatureSet guestFeatures(GuestRow const& guest)
{
    auto const features = featuresOf(guest);
    REQUIRE(features.has_value());
    return *features;
}

/// Whether @p row's engine runs @p guest: every feature it was built with is one the engine may be
/// constructed with (EngineRow::widest), so that the compiled engine runs a P5b guest from the gate that
/// flips its feature on (compiler::compiledFeatures()).
bool runs(isoline::api::testing::EngineRow const& row, GuestRow const& guest)
{
    return row.widest.includes(guestFeatures(guest));
}

/// An engine configuration of @p row's engine and dispatch, with the row's features, and the host CPU's
/// features for the compiled engine, which the embedder names.
EngineConfig configOf(isoline::api::testing::EngineRow const& row)
{
    auto config = EngineConfig {};
    config.engine = row.engine;
    config.dispatch = row.dispatch;
    config.features = row.features;
    config.cpuFeatures = isoline::execution::HostCpuFeatureProbe {}.features();
    return config;
}

/// configOf(@p row) with every feature @p guest was built with that the row's engine may be constructed with:
/// a P5b guest's beyond WebAssembly 3.0 (wide arithmetic) included.
EngineConfig configOf(isoline::api::testing::EngineRow const& row, GuestRow const& guest)
{
    auto config = configOf(row);
    for (auto const& feature: isoline::FeatureTable)
    {
        if (guestFeatures(guest).has(feature.feature) && row.widest.has(feature.feature))
            config.features = config.features.with(feature.feature);
    }
    return config;
}

/// Whether @p row's engine refuses @p bytes for a feature it does not have: a decode or validation error (a
/// feature the engine is not constructed with does not decode), or a compile refused for a feature the
/// compiler defers. Any other refusal is not one.
[[nodiscard]] bool refusesForAFeatureItLacks(isoline::api::testing::EngineRow const& row,
                                             GuestRow const& guest,
                                             std::span<std::byte const> bytes)
{
    auto const engine = isoline::api::Engine { configOf(row, guest) };
    auto const loaded = engine.load(bytes);
    if (loaded)
        return false;
    if (std::holds_alternative<isoline::api::DecodeError>(loaded.error())
        || std::holds_alternative<isoline::api::ValidationError>(loaded.error()))
        return true;
    auto const* const refused = std::get_if<isoline::api::CompileRefused>(&loaded.error());
    return refused != nullptr
           && refused->error.code == isoline::compiler::CompileErrorCode::UnsupportedFeature;
}

/// The iterations the checksum case runs every guest at: run(0), its setup alone, and
/// run(ChecksumIterations).
constexpr auto ChecksumIterationCounts = std::to_array<uint32_t>({ 0, ChecksumIterations });

/// A GC kernel of P20's D14 (benchmarks/sources/gc/), frozen at Task 18, and what Wasmtime 50.0.3, the pinned
/// performance reference (D13), returns for it: run(0) and run(ChecksumIterations), as `wasmtime run --invoke
/// run` printed them (as signed i64s; here their bits).
struct GcKernelRow
{
    std::string_view file;                                            ///< The guest in benchmarks/guests.
    std::array<uint64_t, ChecksumIterationCounts.size()> wasmtime {}; ///< Per ChecksumIterationCounts.
};

/// The ten blocking GC kernels (D14). A kernel changes only by a new row with a new name (D13).
constexpr auto GcKernels = std::to_array<GcKernelRow>({
    { .file = "gc-array-copy.wasm", .wasmtime = { 12903724756326739551U, 4967179923762986992U } },
    { .file = "gc-array-sum.wasm", .wasmtime = { 14695981039346656037U, 6659101909757381981U } },
    { .file = "gc-binary-trees.wasm", .wasmtime = { 12654396200978728558U, 15402763718151989754U } },
    { .file = "gc-casts.wasm", .wasmtime = { 14695981039346656037U, 4880938208851782440U } },
    { .file = "gc-i31.wasm", .wasmtime = { 14695981039346656037U, 9210437662116428330U } },
    { .file = "gc-large-retained-heap.wasm", .wasmtime = { 14619807321266365599U, 7539488905345863669U } },
    { .file = "gc-linked-list.wasm", .wasmtime = { 15875914679910047306U, 8023106873060229907U } },
    { .file = "gc-packed-strings.wasm", .wasmtime = { 13155196829089072663U, 12954943195555292899U } },
    { .file = "gc-struct-fields.wasm", .wasmtime = { 14695981039346656037U, 496805280936124714U } },
    { .file = "gc-vtable-dispatch.wasm", .wasmtime = { 14695981039346656037U, 12730577280667998534U } },
});

/// The engine rows (api::testing::EngineRowTable) that run GC bodies: the reference interpreter (P20 Task
/// 12), the fast interpreter on every dispatch (Task 17) and the compiled engine (P20b Task 26). Every other
/// row refuses a GC kernel, which BenchmarkGuests.gcChecksumsMatchWasmtime checks, so that a row that gains
/// GC fails it until it is added here.
constexpr auto GcEngineNames = std::to_array<std::string_view>(
    { "reference", "interpreter-switch", "interpreter-threaded", "interpreter-tailcall", "compiled" });

/// Whether @p guest is one of GcKernels, whose checksums BenchmarkGuests.gcChecksumsMatchWasmtime checks.
bool isGcKernel(GuestRow const& guest)
{
    return std::ranges::find(GcKernels, std::string_view { guest.file }, &GcKernelRow::file)
           != GcKernels.end();
}

/// One run of the checksum case: a guest at an iteration count, on every engine of the build.
struct ChecksumRun
{
    GuestRow guest;          ///< The guest.
    uint32_t iterations = 0; ///< run()'s argument.
};

/// The checksum case's runs this ctest entry takes: every parts-th guest (EntryPart) but the QuickJS ones,
/// which are the [javascript] case's, and the GC kernels, which are
/// BenchmarkGuests.gcChecksumsMatchWasmtime's, at every one of ChecksumIterationCounts. A guest is the unit
/// the case is split by, as each run takes the reference through it before the other engines: splitting by
/// engine would run the reference, the slowest of them, in every part.
[[nodiscard]] std::vector<ChecksumRun> checksumRunsOfThisEntry()
{
    auto const part = partOfThisEntry();
    auto runs = std::vector<ChecksumRun> {};
    auto guests = committedGuests() | std::views::filter([](GuestRow const& guest) {
                      return !isJavaScriptGuest(guest) && !isGcKernel(guest);
                  });
    for (auto const [index, guest]: core::views::enumerate(guests))
    {
        if (!part.takes(static_cast<std::size_t>(index)))
            continue;
        for (auto const iterations: ChecksumIterationCounts)
            runs.push_back(ChecksumRun { .guest = guest, .iterations = iterations });
    }
    REQUIRE_FALSE(runs.empty());
    return runs;
}

/// A guest of P5b's performance cells (docs/design/p5b-compiler-language-completion.md D20, D28, D29), and
/// the directory of benchmarks/sources its kernel is frozen in.
struct P5bGuestRow
{
    std::string_view file;      ///< The guest's file in benchmarks/guests.
    std::string_view directory; ///< Its kernel's directory under benchmarks/sources.
};

/// Every P5b guest: the .wat kernels of D20 and D28/D29, the C++ exnref guest, and Sightglass's SIMD guests.
constexpr auto P5bGuests = std::to_array<P5bGuestRow>({
    { .file = "simd-matmul-f32.wasm", .directory = "simd" },
    { .file = "simd-mandelbrot.wasm", .directory = "simd" },
    { .file = "simd-memchr.wasm", .directory = "simd" },
    { .file = "simd-fir.wasm", .directory = "simd" },
    { .file = "simd-transpose-shuffle.wasm", .directory = "simd" },
    { .file = "simd-relaxed-madd.wasm", .directory = "simd" },
    { .file = "simd-relaxed-dot.wasm", .directory = "simd" },
    { .file = "simd-i64-arith.wasm", .directory = "simd" },
    { .file = "simd-popcount.wasm", .directory = "simd" },
    { .file = "simd-convert-unsigned.wasm", .directory = "simd" },
    { .file = "simd-i8-shift.wasm", .directory = "simd" },
    { .file = "eh-deep-throw.wasm", .directory = "exceptions" },
    { .file = "eh-no-throw.wasm", .directory = "exceptions" },
    { .file = "eh-cxx-expressions.wasm", .directory = "exceptions" },
    { .file = "tailcall-threaded-interpreter.wasm", .directory = "tailcall" },
    { .file = "tailcall-mutual.wasm", .directory = "tailcall" },
    { .file = "callref-dispatch.wasm", .directory = "references" },
    { .file = "wide-bignum-mul.wasm", .directory = "wide" },
    { .file = "sightglass-blake3-simd.wasm", .directory = "sightglass" },
    { .file = "sightglass-intgemm-simd.wasm", .directory = "sightglass" },
});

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
    REQUIRE(guests.size() == 58);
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

TEST_CASE("BenchmarkGuests.kernelsAreFrozen", "[benchmark]")
{
    // Every guest built from a kernel names it, and the kernel is still the one the lock pins (P5b D20:
    // tuning never edits a frozen kernel); every kernel of P5b's directories is a guest's; and every P5b
    // guest is committed, from a kernel in its directory.
    auto const& guests = committedGuests();
    auto frozen = std::size_t { 0 };
    for (auto const& guest: guests)
    {
        CAPTURE(guest.file);
        if (guest.source.empty())
            continue;
        ++frozen;
        auto const kernel = readText(benchmarksDirectory() / guest.source);
        REQUIRE_FALSE(kernel.empty());
        CHECK(core::toLowerHexString(core::Sha256::hash(std::string_view { kernel })) == guest.sourceSha256);
    }
    CHECK(frozen == guests.size() - JavaScriptChecksumRows.size());
    for (auto const& p5b: P5bGuests)
    {
        CAPTURE(p5b.file);
        auto const guest = std::ranges::find(guests, p5b.file, &GuestRow::file);
        REQUIRE(guest != guests.end());
        CHECK(std::filesystem::path { guest->source }.parent_path()
              == std::filesystem::path { "sources" } / p5b.directory);
        for (auto const& entry:
             std::filesystem::directory_iterator { benchmarksDirectory() / "sources" / p5b.directory })
        {
            // A kernel is a file; a directory beside it holds what builds it (Sightglass's patches).
            if (!entry.is_regular_file())
                continue;
            auto const kernel =
                (std::filesystem::path { "sources" } / p5b.directory / entry.path().filename())
                    .generic_string();
            CAPTURE(kernel);
            CHECK(std::ranges::find(guests, kernel, &GuestRow::source) != guests.end());
        }
    }
}

TEST_CASE("BenchmarkGuests.gcKernelSourcesFrozen", "[benchmark]")
{
    // P20 D13: the GC kernels are frozen at Task 18, before any tuning. Each of D14's ten is a committed
    // guest built from its .wat in sources/gc, whose SHA-256 is still the one the lock pins; every .wat there
    // is one.
    auto const& guests = committedGuests();
    REQUIRE(GcKernels.size() == 10);
    for (auto const& kernel: GcKernels)
    {
        CAPTURE(kernel.file);
        auto const guest = std::ranges::find(guests, kernel.file, &GuestRow::file);
        REQUIRE(guest != guests.end());
        auto const wat = std::filesystem::path { kernel.file }.stem().string() + ".wat";
        CHECK(guest->source == (std::filesystem::path { "sources" } / "gc" / wat).generic_string());
        auto const source = readText(benchmarksDirectory() / guest->source);
        REQUIRE_FALSE(source.empty());
        CHECK(core::toLowerHexString(core::Sha256::hash(std::string_view { source })) == guest->sourceSha256);
    }
    for (auto const& entry: std::filesystem::directory_iterator { benchmarksDirectory() / "sources" / "gc" })
    {
        if (entry.path().extension() != ".wat")
            continue;
        auto const file = entry.path().stem().string() + ".wasm";
        CAPTURE(file);
        CHECK(std::ranges::find(GcKernels, std::string_view { file }, &GcKernelRow::file) != GcKernels.end());
    }
}

TEST_CASE("BenchmarkGuests.gcChecksumsMatchWasmtime", "[benchmark]")
{
    // P20 D13/D14: every GC kernel's run(0) and run(3) return Wasmtime's checksum on every engine of the
    // build that runs GC (GcEngineNames); every other engine refuses the kernel, so that one that gains GC is
    // added.
    auto const kernel = GENERATE(from_range(GcKernels));
    CAPTURE(kernel.file);
    auto const guest = std::ranges::find(committedGuests(), kernel.file, &GuestRow::file);
    REQUIRE(guest != committedGuests().end());
    auto const bytes = guestBytes(*guest);
    auto const clock = core::SteadyClock {};
    auto checked = std::size_t { 0 };
    for (auto const& row: engineRows())
    {
        CAPTURE(row);
        if (std::ranges::find(GcEngineNames, row.name) == GcEngineNames.end())
        {
            CHECK_FALSE(isoline::api::Engine { configOf(row, *guest) }.load(bytes).has_value());
            continue;
        }
        ++checked;
        for (auto const [index, iterations]: core::views::enumerate(ChecksumIterationCounts))
        {
            CAPTURE(iterations);
            auto const request = GuestRunRequest { .module = bytes, .iterations = iterations };
            auto const outcome = runGuest(configOf(row, *guest), request, clock);
            if (!outcome)
                FAIL_CHECK(std::string { nameOf(outcome.error().error) } + ": " + outcome.error().detail);
            REQUIRE(outcome.has_value());
            CHECK(outcome->checksum == kernel.wasmtime.at(static_cast<std::size_t>(index)));
        }
    }
    CHECK(checked > 0);
}

TEST_CASE("BenchmarkGuests.checksumsAgreeAcrossEngines", "[benchmark]")
{
    // Every guest's run(0) (its setup alone) and run(3) return the same checksum on every engine of the build
    // as on the reference, the compiled one included where the build has a backend for the host; an engine
    // whose features leave out one the guest uses (runs()) refuses it for that feature instead: the compiled
    // engine on micro-simd and the P5b guests, until P5b's gates flip their features. The QuickJS guests are
    // the [javascript] case's. CMake splits the runs into entries (checksumRunsOfThisEntry()).
    auto const run = GENERATE(from_range(checksumRunsOfThisEntry()));
    auto const& [guest, iterations] = run;
    CAPTURE(guest.file, iterations);
    auto const bytes = guestBytes(guest);
    auto const clock = core::SteadyClock {};
    auto const request = GuestRunRequest { .module = bytes, .iterations = iterations };
    REQUIRE(runs(engineRows().front(), guest));
    auto const reference = runGuest(configOf(engineRows().front(), guest), request, clock);
    REQUIRE(reference.has_value());
    for (auto const& row: engineRows() | std::views::drop(1))
    {
        CAPTURE(row);
        if (!runs(row, guest))
        {
            CHECK(refusesForAFeatureItLacks(row, guest, bytes));
            continue;
        }
        auto const outcome = runGuest(configOf(row, guest), request, clock);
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
    auto const part = partOfThisEntry();
    for (auto const [engineIndex, row]: core::views::enumerate(fastEngines))
    {
        if (!part.takes((guestIndex * fastEngines.size()) + static_cast<std::size_t>(engineIndex)))
            continue;
        CAPTURE(row);
        auto const outcome = runGuest(configOf(row, *guest), request, clock);
        REQUIRE(outcome.has_value());
        CHECK(outcome->checksum == javaScript.checksum);
    }
}

TEST_CASE("BenchmarkGuests.validateUnderContoursWamrFeatures", "[benchmark]")
{
    // Every guest built within the features Contour's WAMR is built with loads under them, so that WAMR can
    // run it; every other one does not, which shows the set leaves its features out. Those are micro-simd,
    // the P5b guests and the GC kernels.
    auto config = EngineConfig {};
    config.features = contourWamrFeatures();
    REQUIRE(config.features.checkPrerequisites().has_value());
    auto const engine = isoline::api::Engine { config };
    auto beyond = std::size_t { 0 };
    for (auto const& guest: committedGuests())
    {
        CAPTURE(guest.file);
        auto const loaded = engine.load(guestBytes(guest));
        if (config.features.includes(guestFeatures(guest)))
            CHECK(loaded.has_value());
        else
        {
            ++beyond;
            CHECK_FALSE(loaded.has_value());
        }
    }
    CHECK(beyond == 1 + P5bGuests.size() + GcKernels.size());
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
    auto const row = *compiledGuard;
    auto const guest = GENERATE_COPY(
        filter([row](GuestRow const& guest) { return !isJavaScriptGuest(guest) && runs(row, guest); },
               from_range(committedGuests())));
    CAPTURE(guest.file);
    auto const bytes = guestBytes(guest);
    auto const clock = core::SteadyClock {};
    auto const request = GuestRunRequest { .module = bytes, .iterations = ChecksumIterations };
    auto const pageSize = isoline::platform::SystemVirtualMemory {}.pageSize();
    auto const explicitly = runGuest(configOf(row, guest), request, clock);
    REQUIRE(explicitly.has_value());
    for (auto const& bounds: BoundsTable)
    {
        if (bounds.checks != BoundsChecks::GuardPages)
            continue;
        CAPTURE(bounds.name);
        auto const config =
            withBounds(configOf(row, guest), bounds, isoline::api::testing::sharedFaultHandler(), pageSize);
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

TEST_CASE("GuestRun.runsDebugCodeUnderADebugger", "[benchmark]")
{
    // What isoline-benchmark --debug runs: a guest lowered to debug code, in a store with a debugger
    // attached, returns what production code returns, under every interpreter dispatch of the build. The
    // checksums alone would also agree for production code, or without a debugger.
    auto const guest =
        std::ranges::find(committedGuests(), std::string { "shootout-ratelimit.wasm" }, &GuestRow::file);
    REQUIRE(guest != committedGuests().end());
    auto const bytes = guestBytes(*guest);
    /// What a run's store holds.
    struct Seen
    {
        bool hasDebugger = false;   ///< The store has a debugger.
        bool runsDebugCode = false; ///< The guest's code has debug stops.
        bool stopsAreWired = false; ///< Its stops read the debugger's state.
        bool hasBreakpoint = false; ///< A breakpoint is set in the module beside the guest.

        [[nodiscard]] bool operator==(Seen const&) const = default;
    };
    auto seen = Seen {};
    auto const request =
        GuestRunRequest { .module = bytes,
                          .iterations = ChecksumIterations,
                          .onInstantiated = [&seen](isoline::api::Store& store) {
                              auto& inner = isoline::api::testing::runtimeOf(store);
                              auto const& instance = inner.moduleInstance(0);
                              seen = Seen { .hasDebugger = inner.debugHook() != nullptr,
                                            .runsDebugCode = instance.code != nullptr
                                                             && !instance.code->debugStops().empty(),
                                            .stopsAreWired = instance.debug != nullptr,
                                            .hasBreakpoint =
                                                inner.moduleInstanceCount() == 2
                                                && *inner.moduleInstance(1).debug->breakpoints != 0 };
                          } };
    auto const clock = core::SteadyClock {};
    auto checked = std::size_t { 0 };
    for (auto const& row: engineRows())
    {
        auto config = configOf(row, *guest);
        if (!isoline::api::engines::admitsDebugCode(config.engine, isoline::api::DebugCode::Emitted))
            continue;
        ++checked;
        CAPTURE(row);
        auto const production = runGuest(config, request, clock);
        CHECK(seen == Seen {});
        config.debugCode = isoline::api::DebugCode::Emitted;
        auto const debug = runGuest(config, request, clock);
        CHECK(seen.hasDebugger);
        CHECK(seen.runsDebugCode);
        CHECK(seen.stopsAreWired);
        CHECK(seen.hasBreakpoint);
        REQUIRE(production.has_value());
        REQUIRE(debug.has_value());
        CHECK(debug->checksum == production->checksum);
    }
    CHECK(checked > 0);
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

TEST_CASE("GuestLock.parsesHashFeatureAndSourceRows", "[benchmark]")
{
    auto const hash = std::string(64, 'a');
    auto const kernel = std::string(64, 'b');
    auto const parsed =
        parseGuestLock("# a comment\n"
                       "b.wasm = "
                       + hash
                       + "\n"
                         "b.wasm.features = mvp,bulk-memory\n"
                         "s.wasm = "
                       + hash + "  # trailing comment\n" + "s.wasm.features = mvp,simd,tail-call\n"
                       + "s.wasm.source = sources/simd/s.wat\n" + "s.wasm.source-sha256 = " + kernel + "\n");
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->size() == 2);
    CHECK((*parsed)[0].file == "b.wasm");
    CHECK((*parsed)[0].sha256 == hash);
    CHECK((*parsed)[0].source.empty());
    auto const plain = featuresOf((*parsed)[0]);
    REQUIRE(plain.has_value());
    CHECK(*plain == FeatureSet::none().with(Feature::BulkMemory));
    CHECK((*parsed)[1].file == "s.wasm");
    CHECK((*parsed)[1].source == "sources/simd/s.wat");
    CHECK((*parsed)[1].sourceSha256 == kernel);
    auto const p5b = featuresOf((*parsed)[1]);
    REQUIRE(p5b.has_value());
    CHECK(*p5b == FeatureSet::none().with(Feature::Simd).with(Feature::TailCall));
}

TEST_CASE("GuestLock.featuresOfRefusesAnUnknownName", "[benchmark]")
{
    auto const unknown = featuresOf(GuestRow { .file = "g.wasm", .features = "mvp,stack-switching" });
    REQUIRE_FALSE(unknown.has_value());
    CHECK(unknown.error().contains("'stack-switching'"));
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
        { .text = "b.wasm = " + hash + "\nb.wasm.features = mvp\nb.wasm.source = sources/b.c\n", .line = 1 },
        { .text = "b.wasm = " + hash + "\nb.wasm.features = mvp\nb.wasm.source-sha256 = 12\n", .line = 3 },
        { .text = "b.wasm = " + hash + "\nb.wasm.features = mvp\nc.wasm.features = mvp\n", .line = 3 },
    }));
    CAPTURE(testCase.text);
    auto const parsed = parseGuestLock(testCase.text);
    REQUIRE_FALSE(parsed.has_value());
    CHECK(parsed.error().line == testCase.line);
}

TEST_CASE("GuestRun.benchmarkFeaturesHoldEveryGuests", "[benchmark]")
{
    // isoline-benchmark's engines are constructed with every feature a committed guest is built with, so that
    // its interpreters run every guest the reference runs.
    for (auto const& guest: committedGuests())
    {
        CAPTURE(guest.file);
        CHECK(isoline::benchmarks::BenchmarkFeatures.includes(guestFeatures(guest)));
    }
}

TEST_CASE("BenchmarkGuests.guestCallsModuleCallsItsImportOncePerStep", "[benchmark]")
{
    // The guest-to-host benchmark's guest (docs/design/typed-host-functions.md): run(n) calls its import n
    // times, each given the last result plus one, so that an identity import makes run(n) return n.
    auto const row = GENERATE(from_range(engineRows()));
    auto const engine = isoline::api::Engine { configOf(row) };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto const module = engine.load(std::as_bytes(std::span { isoline::benchmarks::GuestCallsModule }));
    REQUIRE(module.has_value());
    auto calls = uint32_t { 0 };
    auto imports = isoline::api::Imports {};
    imports.define(
        std::string { isoline::benchmarks::GuestCallsImportModule },
        std::string { isoline::benchmarks::GuestCallsImportName },
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        isoline::api::makeHostFunction([&](isoline::api::HostContext& /*context*/,
                                           std::span<isoline::api::Value const> arguments,
                                           std::span<isoline::api::Value> results) noexcept
                                           -> std::expected<void, isoline::runtime::Abrupt> {
            ++calls;
            results[0] = arguments[0];
            return {};
        }));
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const run = instance->typed<uint32_t(uint32_t)>(isoline::benchmarks::GuestCallsExport);
    REQUIRE(run.has_value());
    CHECK(run->call(store, 1'000) == 1'000U);
    CHECK(calls == 1'000);
    CHECK(run->call(store, 0) == 0U);
    CHECK(calls == 1'000);
}

TEST_CASE("BenchmarkGuests.guestCallTimingWarmsUpBeforeEitherTimedRun", "[benchmark]")
{
    // A first run's one-time costs (the first call, cold caches, page faults) land in an untimed warm-up,
    // never in the short run that timeGuestCalls() subtracts: else they would bias the call low.
    auto runs = std::vector<uint32_t> {};
    auto const measured = isoline::benchmarks::timeGuestCalls(1'000, [&](uint32_t count) {
        runs.push_back(count);
        return count;
    });
    CHECK(runs == std::vector<uint32_t> { 100, 100, 1'000 });
    CHECK(measured.checksum == 1'000U);
}

TEST_CASE("BenchmarkGuests.nestedCallsModuleValidates", "[benchmark]")
{
    // The nested-call benchmark's guest (#416, milestone 2): its import, NestedHops, calls down back, at
    // depth 1 and at the deep kinds' depth, so that run(n) returns its hop count, n × depth: 1'000 calls of
    // run's make 1'000 hops at depth 1 and 32'000 at depth 32, each one call of the import.
    auto const depth = GENERATE(uint32_t { 1 }, isoline::benchmarks::NestedCallsDeepDepth);
    CAPTURE(depth);
    auto const engine =
        isoline::api::Engine { EngineConfig { .engine = isoline::api::ExecutionEngine::Reference } };
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = isoline::api::Store { engine, *allocator };
    auto const module = engine.load(std::as_bytes(std::span { isoline::benchmarks::NestedCallsModule }));
    REQUIRE(module.has_value());
    auto hops = isoline::benchmarks::NestedHops { depth };
    auto calls = uint32_t { 0 };
    auto down = std::optional<isoline::api::Function> {};
    auto imports = isoline::api::Imports {};
    imports.define(
        std::string { isoline::benchmarks::NestedCallsImportModule },
        std::string { isoline::benchmarks::NestedCallsImportName },
        isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } },
        isoline::api::makeHostFunction([&](isoline::api::HostContext& context,
                                           std::span<isoline::api::Value const> arguments,
                                           std::span<isoline::api::Value> results) noexcept
                                           -> std::expected<void, isoline::runtime::Abrupt> {
            ++calls;
            auto failure = std::optional<isoline::runtime::Abrupt> {};
            auto const value = hops(std::get<isoline::api::I32>(arguments[0]).bits, [&](uint32_t k) {
                auto const argument = std::array { isoline::api::Value { isoline::api::I32 { k } } };
                auto result = std::array { isoline::api::Value { isoline::api::I32 {} } };
                if (auto invoked = context.invoke(down->address(), argument, result); !invoked)
                    failure = invoked.error();
                return std::get<isoline::api::I32>(result[0]).bits;
            });
            if (failure)
                return std::unexpected { *failure };
            results[0] = isoline::api::I32 { value };
            return {};
        }));
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    down = instance->function(isoline::benchmarks::NestedCallsDownExport);
    REQUIRE(down.has_value());
    auto const run = instance->typed<uint32_t(uint32_t)>(isoline::benchmarks::NestedCallsRunExport);
    REQUIRE(run.has_value());
    CHECK(run->call(store, 1'000) == 1'000 * depth);
    CHECK(calls == 1'000 * depth);
    CHECK(run->call(store, 0) == 0U);
    CHECK(calls == 1'000 * depth);
    CHECK(isoline::benchmarks::isNestedHopCount(3'000'000, depth));
    CHECK_FALSE(isoline::benchmarks::isNestedHopCount((1'000 * depth) + depth, depth));
}
