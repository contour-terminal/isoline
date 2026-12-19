// SPDX-License-Identifier: Apache-2.0
//
// The extension benchmark's runs (plan P11 Task 23): every call path drives the C guest alike, so that what
// measure.py counts is the same work done three ways; and the transcribed codec keeps Contour's checks.

#include <core/platform/NativeFileSystem.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ExtensionBenchmark.hpp"
#include "HandWrittenCodec.hpp"
#include <isoline/component/api/testing/StatuslineWorld.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::benchmarks::component::Address;
using isoline::benchmarks::component::CallPath;
using isoline::benchmarks::component::CallPaths;
using isoline::benchmarks::component::checksumOf;
using isoline::benchmarks::component::Codec;
using isoline::benchmarks::component::CodecError;
using isoline::benchmarks::component::Engines;
using isoline::benchmarks::component::ExtensionRunError;
using isoline::benchmarks::component::ExtensionRunRequest;
using isoline::benchmarks::component::ExtensionRunResult;
using isoline::benchmarks::component::FlatReader;
using isoline::benchmarks::component::FlatValues;
using isoline::benchmarks::component::IGuestMemory;
using isoline::benchmarks::component::isValidUtf8;
using isoline::benchmarks::component::loadByteString;
using isoline::benchmarks::component::Phase;
using isoline::benchmarks::component::Phases;
using isoline::benchmarks::component::Result;
using isoline::benchmarks::component::rowNamed;
using isoline::benchmarks::component::runExtension;
using isoline::benchmarks::component::UpdateTitle;

namespace testing = isoline::component::api::testing;

namespace
{

/// The bytes of tests/component/@p file (REQUIREd to be read).
[[nodiscard]] std::vector<std::byte> componentBytes(std::string_view file = "extension/guest.wasm")
{
    auto const path = std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests" / "component" / file;
    auto const text = core::platform::NativeFileSystem::instance().readFile(path);
    REQUIRE(text.has_value());
    auto const view = std::as_bytes(std::span { *text });
    auto bytes = std::vector<std::byte> { view.begin(), view.end() };
    REQUIRE_FALSE(bytes.empty());
    return bytes;
}

/// The result of a run that must succeed (REQUIREd, its failure reported).
[[nodiscard]] ExtensionRunResult resultOf(ExtensionRunRequest const& request)
{
    auto result = runExtension(request);
    if (!result)
        FAIL(result.error().detail);
    return std::move(*result);
}

/// `[title]`: what the guest renders for a title shorter than the surface.
[[nodiscard]] std::vector<uint8_t> bracketed(std::string_view title)
{
    auto const text = std::format("[{}]", title);
    return { text.begin(), text.end() };
}

/// A guest memory of @p size zeroed bytes, as Contour's FakeGuestMemory: allocations bump from the middle,
/// the lift budget is set.
class FakeGuestMemory final: public IGuestMemory
{
  public:
    explicit FakeGuestMemory(uint32_t size, uint64_t liftBudget = 1 << 16):
        bytes(std::size_t { size }, std::byte { 0 }), _next { size / 2 }, _liftBudget { liftBudget }
    {
    }

    [[nodiscard]] Result<void> read(Address address, std::span<std::byte> into) override
    {
        ++reads;
        // An if, not transform() on the temporary: GCC 16 -O3 reads its in-place closure as uninitialized.
        auto const range = writable(address, static_cast<uint32_t>(into.size()));
        if (!range)
            return std::unexpected(range.error());
        std::ranges::copy(*range, into.begin());
        return {};
    }

    [[nodiscard]] Result<std::span<std::byte>> writable(Address address, uint32_t size) override
    {
        if (uint64_t { address } + size > bytes.size())
            return std::unexpected(CodecError::Trapped);
        return std::span { bytes }.subspan(address, size);
    }

    [[nodiscard]] Result<Address> allocate(uint32_t size, uint32_t alignment) override
    {
        auto const address = ((_next + alignment - 1) & ~(alignment - 1));
        _next = address + size;
        return writable(address, size).transform([&](std::span<std::byte>) { return address; });
    }

    [[nodiscard]] Result<void> chargeLift(uint64_t charged) override
    {
        if (charged > _liftBudget)
            return std::unexpected(CodecError::Trapped);
        _liftBudget -= charged;
        return {};
    }

    /// Writes @p text at @p address and its (pointer, length) pair at @p pair.
    void putString(Address pair, Address address, std::string_view text)
    {
        std::memcpy(bytes.data() + address, text.data(), text.size());
        putPair(pair, address, static_cast<uint32_t>(text.size()));
    }

    /// Writes the (pointer, length) pair @p pointer, @p length at @p pair.
    void putPair(Address pair, uint32_t pointer, uint32_t length)
    {
        for (auto const index: std::views::iota(0U, 4U))
        {
            bytes[pair + index] = static_cast<std::byte>((pointer >> (8 * index)) & 0xFFU);
            bytes[pair + 4 + index] = static_cast<std::byte>((length >> (8 * index)) & 0xFFU);
        }
    }

    std::vector<std::byte> bytes; ///< The memory.
    uint32_t reads = 0;           ///< The read() calls made.

  private:
    uint32_t _next; ///< Where the next allocation goes: past the bytes the tests write, in the first half.
    uint64_t _liftBudget;
};

/// A component of one core module that the hand-written host can drive, whose `cabi_realloc` misbehaves as
/// @p mode says (0: an aligned bump; 1: one byte past it for an alignment above one; 2: it first calls
/// host.log) from the start when @p initialMode is set, else once `load` sets it, just before `load` calls
/// host.state.
[[nodiscard]] std::vector<std::byte> misbehavingGuest(uint32_t initialMode, uint32_t loadMode)
{
    auto const text = std::format(R"((component
  (core module
    (import "isoline-test:extension/host@0.1.0" "log" (func $log (param i32 i32 i32)))
    (import "isoline-test:extension/host@0.1.0" "state" (func $state (param i32)))
    (memory (export "memory") 1)
    (global $next (mut i32) (i32.const 4096))
    (global $mode (mut i32) (i32.const {}))
    (func (export "cabi_realloc") (param i32 i32 i32 i32) (result i32) (local $block i32)
      (if (i32.eq (global.get $mode) (i32.const 2)) (then (call $log (i32.const 0) (i32.const 0) (i32.const 0))))
      (local.set $block (i32.and (i32.add (global.get $next) (i32.sub (local.get 2) (i32.const 1)))
                                 (i32.sub (i32.const 0) (local.get 2))))
      (global.set $next (i32.add (local.get $block) (local.get 3)))
      (if (result i32) (i32.and (i32.eq (global.get $mode) (i32.const 1)) (i32.gt_u (local.get 2) (i32.const 1)))
        (then (i32.add (local.get $block) (i32.const 1)))
        (else (local.get $block))))
    (func (export "load") (param i32 i32) (result i32)
      (global.set $mode (i32.const {}))
      (call $state (i32.const 64))
      (i32.const 3))
    (func (export "update") (param i32 i32 i32 i32 i32) (result i32) (i32.const 0))
    (func (export "render") (param i32 i32) (result i32) (i32.const 0))))
)",
                                  initialMode,
                                  loadMode);
    auto bytes =
        isoline::text::compileText(text, isoline::text::TextLimits {}, isoline::component::text::Forms);
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

} // namespace

TEST_CASE("ExtensionBench.allPathsAgree")
{
    // The three paths run the same guest code (the component's main core module) and the same host, so every
    // call answers alike on each: what the instruction counts compare is the host side of the calls, except
    // in load, whose host calls on the component paths also pass through wit-component's shim (a
    // call_indirect trampoline per log, state and run-command), which the hand-written path calls directly.
    auto const bytes = componentBytes();
    auto const& engine = GENERATE(from_range(Engines));
    auto const& phase = GENERATE(from_range(Phases));
    INFO(engine.name << ' ' << phase.name);
    if (engine.engine == isoline::api::ExecutionEngine::Compiled
        && !isoline::execution::hostRunsCompiledCode())
        SKIP("this host runs no compiled code");
    auto results = std::vector<ExtensionRunResult> {};
    for (auto const& path: CallPaths)
    {
        INFO(path.name);
        results.push_back(resultOf(ExtensionRunRequest { .component = bytes,
                                                         .path = path.path,
                                                         .engine = engine.engine,
                                                         .phase = phase.phase,
                                                         .iterations = 3 }));
        CHECK(results.back() == results.front());
        CHECK(checksumOf(results.back()) == checksumOf(results.front()));
    }
    auto const& result = results.front();
    // load: the guest logs `load`, the active tab and both user variables, the status command's output; asks
    // for a frame; and subscribes to title and cwd.
    CHECK(result.eventKinds == 0b11);
    CHECK(result.logs.front() == "2 load");
    CHECK(std::ranges::find(result.logs, std::string_view { "1 active tab: two" }) != result.logs.end());
    CHECK(std::ranges::find(result.logs, std::string_view { "1 var: git=main" }) != result.logs.end());
    CHECK(std::ranges::find(result.logs, std::string_view { "2 status: clean" }) != result.logs.end());
    CHECK(result.commands.front() == "status");
    CHECK(result.frames.front() == 250);
    switch (phase.phase)
    {
        case Phase::Load:
            CHECK(result.calls == 3);
            CHECK(result.logs.size() == std::size_t { 15 });
            CHECK(result.rendered.empty());
            break;
        case Phase::Update:
            CHECK(result.calls == 1 + 3);
            CHECK(result.renderRequest == 1);
            CHECK(result.rendered.empty());
            break;
        case Phase::Render:
            CHECK(result.calls == 1 + 1 + 3);
            CHECK(result.rendered == bracketed(UpdateTitle));
            break;
    }
}

TEST_CASE("ExtensionBench.phaseRunsItsIterations")
{
    // At 0 iterations a run makes only the calls its phase follows: what measure.py subtracts.
    auto const bytes = componentBytes();
    auto const& path = GENERATE(from_range(CallPaths));
    INFO(path.name);
    auto const runOf = [&](Phase phase, uint32_t iterations) {
        return resultOf(ExtensionRunRequest { .component = bytes,
                                              .path = path.path,
                                              .engine = Engines.front().engine,
                                              .phase = phase,
                                              .iterations = iterations });
    };
    auto const noLoad = runOf(Phase::Load, 0);
    CHECK(noLoad.calls == 0);
    CHECK(noLoad.logs.empty());
    CHECK(noLoad.eventKinds == 0);
    CHECK(runOf(Phase::Load, 2).calls == 2);
    auto const noUpdate = runOf(Phase::Update, 0);
    CHECK(noUpdate.calls == 1);
    CHECK(noUpdate.renderRequest == 0);
    auto const noRender = runOf(Phase::Render, 0);
    CHECK(noRender.calls == 2);
    CHECK(noRender.rendered.empty());
    CHECK(runOf(Phase::Render, 1).rendered == bracketed(UpdateTitle));
}

TEST_CASE("ExtensionBench.refusesWhatIsNotTheGuest")
{
    // A component that is not the guest fails at the step that finds it out, on every path.
    auto const& path = GENERATE(from_range(CallPaths));
    INFO(path.name);
    auto const garbage = std::to_array<std::byte>({ std::byte { 0 }, std::byte { 'a' } });
    auto const notLoaded = runExtension(ExtensionRunRequest { .component = garbage, .path = path.path });
    REQUIRE_FALSE(notLoaded.has_value());
    CHECK(notLoaded.error().error == ExtensionRunError::LoadFailed);
    // Contour's clock extension is of Contour's own world, whose imports the extension world's host lacks:
    // its main core module would serve the hand-written path, but imports what no row of the host defines.
    auto const clock = componentBytes("contour-clock/clock.wasm");
    auto const mismatched = runExtension(ExtensionRunRequest { .component = clock, .path = path.path });
    REQUIRE_FALSE(mismatched.has_value());
    CHECK(mismatched.error().error == ExtensionRunError::InstantiateFailed);
}

TEST_CASE("ExtensionBench.handWrittenNeedsOneCoreModule")
{
    // The hand-written guest (extension.wat) is the same world, so the component paths drive it as they drive
    // the C guest; but its memory and allocator live in a core module of their own, which no codec over one
    // core module reaches.
    auto const bytes = componentBytes("extension/extension.wasm");
    auto const reference = resultOf(ExtensionRunRequest {
        .component = componentBytes(), .path = CallPath::Typed, .phase = Phase::Render, .iterations = 1 });
    for (auto const path: { CallPath::Dynamic, CallPath::Typed })
        CHECK(resultOf(ExtensionRunRequest {
                  .component = bytes, .path = path, .phase = Phase::Render, .iterations = 1 })
              == reference);
    auto const handWritten =
        runExtension(ExtensionRunRequest { .component = bytes, .path = CallPath::HandWritten });
    REQUIRE_FALSE(handWritten.has_value());
    CHECK(handWritten.error().error == ExtensionRunError::ExportMissing);
}

TEST_CASE("ExtensionBench.checksumCoversEveryField")
{
    // measure.py refuses paths whose checksums differ, so a field the checksum left out could differ unseen.
    auto const base = ExtensionRunResult { .eventKinds = 3,
                                           .renderRequest = 1,
                                           .rendered = { '[', ']' },
                                           .logs = { "2 load" },
                                           .frames = { 250 },
                                           .commands = { "status" },
                                           .calls = 5 };
    auto changes = std::vector<ExtensionRunResult>(7, base);
    changes[0].eventKinds = 1;
    changes[1].renderRequest = 0;
    changes[2].rendered.push_back('x');
    changes[3].logs.front() = "2 lead";
    changes[4].frames.push_back(1);
    changes[5].commands.emplace_back();
    changes[6].calls = 4;
    for (auto const& changed: changes)
        CHECK(checksumOf(changed) != checksumOf(base));
    CHECK(checksumOf(base) == checksumOf(ExtensionRunResult { base }));
}

TEST_CASE("ExtensionBench.handWrittenChecksTheGuestsAllocator")
{
    // Contour's GuestMemory checks what cabi_realloc answers, from an export call and from a host call alike,
    // and its host calls do not nest: a cabi_realloc that calls the host while state() stores its result
    // fails.
    struct Case
    {
        std::string_view name;
        uint32_t initialMode;
        uint32_t loadMode;
        std::string_view detail; ///< The failed call's description; empty: the load succeeds.
    };
    auto const row = GENERATE(values<Case>({
        { .name = "a well-behaved allocator", .initialMode = 0, .loadMode = 0, .detail = "" },
        { .name = "misaligned while load's arguments are lowered",
          .initialMode = 1,
          .loadMode = 1,
          .detail = "load: trapped" },
        { .name = "misaligned while state() stores its result",
          .initialMode = 0,
          .loadMode = 1,
          .detail = "load: the guest trapped" },
        { .name = "calling the host while state() stores its result",
          .initialMode = 0,
          .loadMode = 2,
          .detail = "load: the guest trapped" },
    }));
    INFO(row.name);
    auto const guest = misbehavingGuest(row.initialMode, row.loadMode);
    auto const loaded = runExtension(ExtensionRunRequest {
        .component = guest, .path = CallPath::HandWritten, .phase = Phase::Load, .iterations = 1 });
    if (row.detail.empty())
    {
        REQUIRE(loaded.has_value());
        CHECK(loaded->eventKinds == 3);
        CHECK(loaded->logs.empty());
        return;
    }
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error().error == ExtensionRunError::CallFailed);
    CHECK(loaded.error().detail == row.detail);
}

TEST_CASE("ExtensionBench.tablesNameTheirRows")
{
    CHECK(rowNamed(CallPaths, "hand-written")->path == CallPath::HandWritten);
    CHECK(rowNamed(Phases, "render")->iterations == 1'000);
    CHECK(rowNamed(Phases, "load")->warmup == 100);
    CHECK(rowNamed(Engines, "reference").has_value());
    CHECK(rowNamed(Engines, "interpreter")->engine == isoline::api::ExecutionEngine::Interpreter);
    CHECK(rowNamed(Engines, "compiled")->engine == isoline::api::ExecutionEngine::Compiled);
    CHECK_FALSE(rowNamed(CallPaths, "fused").has_value());
}

TEST_CASE("HandWrittenCodec.keepsContoursChecks")
{
    // The transcription keeps every refusal of Contour's codec that the benchmark's calls pass through.
    SECTION("a (pointer, length) pair outside the memory traps")
    {
        auto memory = FakeGuestMemory { 256 };
        memory.putPair(0, 250, 16);
        auto const lifted = Codec<std::string>::load(memory, 0);
        REQUIRE_FALSE(lifted.has_value());
        CHECK(lifted.error() == CodecError::Trapped);
        auto const pairOutside = Codec<std::string>::load(memory, 252);
        REQUIRE_FALSE(pairOutside.has_value());
        CHECK(pairOutside.error() == CodecError::Trapped);
    }
    SECTION("a string that is not UTF-8 traps; one that is lifts")
    {
        auto memory = FakeGuestMemory { 256 };
        memory.putString(0, 64, "\xC0\xAF");
        auto const overlong = Codec<std::string>::load(memory, 0);
        REQUIRE_FALSE(overlong.has_value());
        CHECK(overlong.error() == CodecError::Trapped);
        memory.putString(8, 80, "caf\xC3\xA9");
        auto const valid = Codec<std::string>::load(memory, 8);
        REQUIRE(valid.has_value());
        CHECK(*valid == "caf\xC3\xA9");
    }
    SECTION("UTF-8: truncated, surrogate, above U+10FFFF, a stray continuation")
    {
        CHECK(isValidUtf8("a\xE2\x82\xAC\xF0\x9F\x98\x80"));
        CHECK_FALSE(isValidUtf8("\xE2\x82"));
        CHECK_FALSE(isValidUtf8("\xED\xA0\x80"));
        CHECK_FALSE(isValidUtf8("\xF4\x90\x80\x80"));
        CHECK_FALSE(isValidUtf8("\x80"));
        CHECK_FALSE(isValidUtf8("\xF8\x80\x80\x80\x80"));
        CHECK_FALSE(isValidUtf8("\xE2\x28\xA1"));
    }
    SECTION("a string over the lift budget traps before it is copied")
    {
        auto memory = FakeGuestMemory { 256, 4 };
        memory.putString(0, 64, "hello");
        auto const lifted = Codec<std::string>::load(memory, 0);
        REQUIRE_FALSE(lifted.has_value());
        CHECK(lifted.error() == CodecError::Trapped);
    }
    SECTION("an enum case past the last traps; flags bits past the last are dropped")
    {
        auto memory = FakeGuestMemory { 64 };
        auto const values = std::to_array<uint32_t>({ 5, 4, 0xFFFF'FFFF });
        auto reader = FlatReader { values };
        auto const level = Codec<testing::LogLevel>::liftFlat(memory, reader);
        REQUIRE_FALSE(level.has_value());
        CHECK(level.error() == CodecError::Trapped);
        auto const last = Codec<testing::LogLevel>::liftFlat(memory, reader);
        REQUIRE(last.has_value());
        CHECK(*last == testing::LogLevel::Error);
        auto const kinds = Codec<testing::EventKinds>::liftFlat(memory, reader);
        REQUIRE(kinds.has_value());
        CHECK(kinds->bits == 0x1FF);
        auto const none = Codec<testing::EventKinds>::liftFlat(memory, reader);
        REQUIRE_FALSE(none.has_value());
        CHECK(none.error() == CodecError::Trapped);
    }
    SECTION("a render over its cap is refused before it is copied")
    {
        auto memory = FakeGuestMemory { 256 };
        memory.putString(0, 64, "[title]");
        auto const capped = loadByteString(memory, 0, 6);
        REQUIRE_FALSE(capped.has_value());
        CHECK(capped.error() == CodecError::OutputTooLarge);
        auto const fits = loadByteString(memory, 0, 7);
        REQUIRE(fits.has_value());
        CHECK(*fits == "[title]");
    }
    SECTION("a record and a variant lower and lift as the Canonical ABI lays them out")
    {
        // state-snapshot is 8-aligned for its u64 at 56, and ends with font at 80; event flattens to its case
        // and the four values of user-var, its widest.
        static_assert(Codec<testing::StateSnapshot>::Alignment == 8);
        static_assert(Codec<testing::StateSnapshot>::Size == 80);
        static_assert(Codec<testing::Event>::FlatCount == 5);
        auto memory = FakeGuestMemory { 1'024 };
        auto snapshot = testing::StateSnapshot {};
        snapshot.title = "t";
        snapshot.tabs = { testing::Tab { .title = "one", .isActive = true } };
        snapshot.userVars = { { "k", "v" } };
        snapshot.unixTimeMs = 1'795'000'000'000;
        snapshot.utcOffsetMinutes = -60;
        snapshot.font.sizePt = 12.5F;
        REQUIRE(Codec<testing::StateSnapshot>::store(memory, 0, snapshot).has_value());
        auto const loaded = Codec<testing::StateSnapshot>::load(memory, 0);
        REQUIRE(loaded.has_value());
        CHECK(loaded->title == "t");
        CHECK(loaded->tabs == snapshot.tabs);
        CHECK(loaded->userVars == snapshot.userVars);
        CHECK(loaded->unixTimeMs == snapshot.unixTimeMs);
        CHECK(loaded->utcOffsetMinutes == -60);
        CHECK(loaded->font.sizePt == 12.5F);
        auto flat = FlatValues {};
        auto const event = testing::Event { std::in_place_index<5>, testing::Assignment { "a", "b" } };
        REQUIRE(Codec<testing::Event>::lowerFlat(memory, event, flat).has_value());
        CHECK(flat.size() == 5);
        CHECK(flat.front() == 5);
        auto reader = FlatReader { flat };
        auto const lifted = Codec<testing::Event>::liftFlat(memory, reader);
        REQUIRE(lifted.has_value());
        CHECK(lifted->index() == 5);
        auto const timer = testing::Event { std::in_place_index<10> };
        auto timerFlat = FlatValues {};
        REQUIRE(Codec<testing::Event>::lowerFlat(memory, timer, timerFlat).has_value());
        CHECK(timerFlat == FlatValues { 10, 0, 0, 0, 0 });
        auto const unknownCase = FlatValues { 12, 0, 0, 0, 0 };
        auto unknownReader = FlatReader { unknownCase };
        auto const unknown = Codec<testing::Event>::liftFlat(memory, unknownReader);
        REQUIRE_FALSE(unknown.has_value());
        CHECK(unknown.error() == CodecError::Trapped);
    }
    SECTION("a result lowers its case and payload")
    {
        auto memory = FakeGuestMemory { 512 };
        using CommandResult = std::expected<testing::CommandOutput, testing::CommandError>;
        auto const failed = CommandResult { std::unexpected { testing::CommandError::Denied } };
        REQUIRE(Codec<CommandResult>::store(memory, 0, failed).has_value());
        auto const loaded = Codec<CommandResult>::load(memory, 0);
        REQUIRE(loaded.has_value());
        REQUIRE_FALSE(loaded->has_value());
        CHECK(loaded->error() == testing::CommandError::Denied);
        auto const ran = CommandResult { testing::CommandOutput {
            .exitCode = 3, .standardOutput = { 'o', 'k' }, .standardError = {} } };
        REQUIRE(Codec<CommandResult>::store(memory, 32, ran).has_value());
        auto const loadedRun = Codec<CommandResult>::load(memory, 32);
        REQUIRE(loadedRun.has_value());
        REQUIRE(loadedRun->has_value());
        CHECK((*loadedRun)->exitCode == 3);
        CHECK((*loadedRun)->standardOutput == std::vector<uint8_t> { 'o', 'k' });
    }
    SECTION("a store outside the memory traps before any field is written")
    {
        auto memory = FakeGuestMemory { 128 };
        auto const stored = Codec<testing::Size>::store(memory, 124, testing::Size { .cols = 1, .rows = 2 });
        REQUIRE_FALSE(stored.has_value());
        CHECK(stored.error() == CodecError::Trapped);
        CHECK(std::ranges::all_of(memory.bytes, [](std::byte byte) { return byte == std::byte { 0 }; }));
    }
    SECTION("a record stops at its first field that fails")
    {
        // tab's title points outside the memory: its active flag behind it is never read.
        auto memory = FakeGuestMemory { 256 };
        memory.putPair(0, 250, 16);
        auto const tab = Codec<testing::Tab>::load(memory, 0);
        REQUIRE_FALSE(tab.has_value());
        CHECK(tab.error() == CodecError::Trapped);
        CHECK(memory.reads == 2); // the title's pair, and its bytes refused
    }
    SECTION("a list whose elements leave the memory traps before one is read")
    {
        auto memory = FakeGuestMemory { 256 };
        memory.putPair(0, 200, 8);
        auto const tabs = Codec<std::vector<testing::Tab>>::load(memory, 0);
        REQUIRE_FALSE(tabs.has_value());
        CHECK(tabs.error() == CodecError::Trapped);
        CHECK(memory.reads == 1); // the pair alone
        memory.putPair(8, 0xFFFF'FFF0, 4);
        auto const wrapped = Codec<std::vector<testing::Tab>>::load(memory, 8);
        REQUIRE_FALSE(wrapped.has_value());
        CHECK(wrapped.error() == CodecError::Trapped);
        CHECK(memory.reads == 2);
    }
}
