// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/testing/CanonicalEpilogue.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SentinelThunk.hpp>
#include <isoline/execution/testing/UnwindProbeCode.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/testing/VirtualUnwind.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::RegisterClass;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::SentinelThunk;
using isoline::platform::testing::FunctionEntry;
using isoline::platform::testing::UnwoundFrame;
using isoline::platform::testing::VirtualUnwinding;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::Value;

namespace
{

/// A host function's import, then $inner, which calls it, and $outer, which keeps eight integers and eight
/// floats live across its call of $inner (so it saves callee-saved registers, and the floats overwrite every
/// XMM register the host preserves).
[[nodiscard]] std::string unwoundModule()
{
    auto text =
        std::string { "(module\n (import \"host\" \"capture\" (func $capture))\n"
                      " (func $inner (param $a i64) (result i64) (call $capture) (i64.add (local.get $a) "
                      "(i64.const 1)))\n"
                      " (func $outer (param $a i64) (param $b f64) (result i64)\n" };
    for (auto const index: std::views::iota(0, 8))
        text += std::format("  (local $i{0} i64) (local $x{0} f64)\n", index);
    for (auto const index: std::views::iota(0, 8))
        text += std::format("  (local.set $i{0} (i64.mul (local.get $a) (i64.const {1})))\n"
                            "  (local.set $x{0} (f64.mul (local.get $b) (f64.const {1})))\n",
                            index,
                            index + 3);
    text += "  (local.set $a (call $inner (local.get $a)))\n  (local.get $a)\n";
    for (auto const index: std::views::iota(0, 8))
        text += std::format("  (local.get $i{0}) i64.add (i64.trunc_sat_f64_s (local.get $x{0})) i64.add\n",
                            index);
    return text + " ))\n";
}

/// $outer's code index (the import has none).
constexpr auto Outer = uint32_t { 1 };

/// $outer's arguments, and what it returns for them: $inner's 2 + 1, Σ 2·(3..10) = 104, and Σ of 1.5·(3..10)
/// each truncated = 76.
[[nodiscard]] std::vector<Value> outerArguments()
{
    return { isoline::runtime::I64 { .bits = 2 },
             isoline::runtime::F64 { .bits = std::bit_cast<uint64_t>(1.5) } };
}
constexpr auto OuterResult = uint64_t { 3 + 104 + 76 };

/// What a capture saw: the frames the system's unwinder recovered, from the capture up.
struct Capture
{
    uint64_t stopAt = 0;                 ///< Where the walk ends: the thunk's return address.
    std::vector<UnwoundFrame> frames {}; ///< The first capture's frames.
    uint32_t taken = 0;                  ///< How often it was asked to capture.

    /// Captures once, the first time.
    void capture()
    {
        if (taken++ == 0)
            frames = isoline::platform::testing::unwindFromHere(stopAt, 64);
    }
};

/// The imports of unwoundModule(): $capture, which captures into @p capture.
[[nodiscard]] std::function<std::vector<isoline::runtime::ExternValue>(isoline::runtime::Store&)>
importsCapturing(Capture& capture)
{
    return [&capture](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction(
                [&capture](isoline::runtime::HostContext& /*context*/,
                           std::span<Value const> /*arguments*/,
                           std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    capture.capture();
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
}

/// An observer that captures at the first FunctionEntry poll: in its slow path, before the frame is built.
class EntryPollCapture final: public isoline::runtime::IPollObserver
{
  public:
    explicit EntryPollCapture(Capture& capture) noexcept: _capture { &capture } {}

    void onPoll(isoline::runtime::PollSite site) noexcept override
    {
        if (site == isoline::runtime::PollSite::FunctionEntry)
            _capture->capture();
    }

  private:
    Capture* _capture;
};

/// Which frame of @p code holds @p address, by index; none outside the code or every frame.
[[nodiscard]] std::optional<std::size_t> frameAt(isoline::compiler::CompiledCode const& code,
                                                 uint64_t base,
                                                 uint64_t address)
{
    for (auto const [index, frame]: core::views::enumerate(code.frames))
        if (address >= base + frame.functionOffset
            && address < base + frame.functionOffset + frame.functionBytes)
            return static_cast<std::size_t>(index);
    return std::nullopt;
}

/// Checks @p capture's walk: every generated frame unwound through its registered table, the trampoline, an
/// adapter and $outer among them; and the thunk's frame recovered whole: rip, rsp and every register the host
/// preserves, all 128 bits of an XMM one.
void checkWalk(Capture const& capture, CompiledInstance const& instance, SentinelThunk const& thunk)
{
    auto const& compiled = instance.code().compiled();
    auto const base = reinterpret_cast<std::uintptr_t>(instance.code().at(0));
    REQUIRE(capture.taken >= 1);
    REQUIRE_FALSE(capture.frames.empty());
    auto const& caller = capture.frames.back();
    REQUIRE(caller.instructionPointer == thunk.returnAddress());
    auto visited = std::vector<std::size_t> {};
    for (auto const [index, frame]: core::views::enumerate(capture.frames))
    {
        auto const at = frameAt(compiled, base, frame.instructionPointer);
        if (!at)
            continue;
        visited.push_back(*at);
        // In the adapter's and the trampoline's frames, the registers both conventions preserve and neither
        // the adapter nor the trampoline writes still hold the thunk's sentinels: what each generated callee
        // pushed was unwound back into its register (a record naming the wrong register would not be).
        auto const& described = compiled.frames[*at];
        auto const entryCode = described.functionOffset >= compiled.trampolineOffset;
        if (entryCode)
            for (auto const reg: { isoline::compiler::x86_64::Gpr::Rbx,
                                   isoline::compiler::x86_64::Gpr::R12,
                                   isoline::compiler::x86_64::Gpr::R13 })
            {
                auto const physical = isoline::compiler::x86_64::physical(reg);
                CAPTURE(index, static_cast<int>(physical.number));
                CHECK(frame.general[physical.number] == thunk.sentinel(physical, 0));
            }
        // The step out of it used its table: the system found its function entry.
        auto const next = static_cast<std::size_t>(index) + 1;
        REQUIRE(next < capture.frames.size());
        CHECK(capture.frames[next].entry == FunctionEntry::Found);
    }
    auto const frameOf = [&](uint32_t offset) {
        return frameAt(compiled, base, base + offset);
    };
    CHECK(std::ranges::contains(visited, frameOf(compiled.trampolineOffset).value()));
    CHECK(std::ranges::contains(visited, frameOf(compiled.adapterOffsets[Outer]).value()));
    // $outer: its own range, or (captured in its entry poll) the slow path's range right after it.
    auto const outer = frameOf(compiled.functionOffsets[Outer]).value();
    CHECK(std::ranges::any_of(visited, [&](std::size_t frame) {
        return frame == outer || (frame == outer + 1 && compiled.frames[frame].prologueBytes == 0);
    }));
    CHECK(caller.stackPointer == thunk.stackPointerAtCall());
    for (auto const reg: thunk.preserved())
    {
        CAPTURE(static_cast<int>(reg.registerClass), static_cast<int>(reg.number));
        if (reg.registerClass == RegisterClass::General)
            CHECK(caller.general[reg.number] == thunk.sentinel(reg, 0));
        else
        {
            CHECK(caller.floats[reg.number][0] == thunk.sentinel(reg, 0));
            CHECK(caller.floats[reg.number][1] == thunk.sentinel(reg, 1));
        }
    }
}

/// A continuable exception's code: no system code's, a customer bit set (bit 29).
constexpr auto ContinuableCode = uint32_t { 0x2000'1507 };

} // namespace

TEST_CASE("UnwindExecuted.virtualUnwindRecoversTheCaller", "[windows]")
{
    // The system's unwinder walks from a capture inside compiled code's callees out through every generated
    // frame (each function, the entry poll's slow path, the adapter, the trampoline), using the table the
    // code registered, and recovers the trampoline's caller exactly: its rip, its rsp, and every register the
    // host preserves (xmm6–15 too) as the trampoline saved them. The caller is a SentinelThunk, so each is
    // known.
    if (isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Unsupported)
        SKIP("this platform registers no unwind tables a test can drive");
    if (!hostRuns(Architecture::X64))
        SKIP("the sentinel thunk and the walk's checks are x86-64's (arm64CompiledFramesUnwind is arm64's)");
    auto capture = Capture {};
    SECTION("from a host function two calls deep")
    {
        auto options = InstanceOptions {};
        options.imports = importsCapturing(capture);
        auto created = CompiledInstance::create(
            moduleOf(unwoundModule()), hostConfig(ExecutionMode::Production, {}), options);
        REQUIRE(created.has_value());
        auto const thunk = SentinelThunk { (*created)->code().trampoline() };
        capture.stopAt = thunk.returnAddress();
        auto const called = (*created)->callThrough(thunk.entry(), Outer, outerArguments());
        REQUIRE(called.has_value());
        CHECK(*called == std::vector<Value> { isoline::runtime::I64 { .bits = OuterResult } });
        checkWalk(capture, **created, thunk);
        auto const base = reinterpret_cast<std::uintptr_t>((*created)->code().at(0));
        auto const& compiled = (*created)->code().compiled();
        auto const inner = frameAt(compiled, base, base + compiled.functionOffsets[0]);
        CHECK(std::ranges::any_of(capture.frames, [&](UnwoundFrame const& frame) {
            return frameAt(compiled, base, frame.instructionPointer) == inner;
        }));
    }
    SECTION("from the FunctionEntry poll's slow path, before the frame is built")
    {
        // Observed, every poll takes its slow path: $outer's entry poll captures, below its frame pointer.
        auto observer = EntryPollCapture { capture };
        auto options = InstanceOptions {};
        options.imports = importsCapturing(capture);
        options.observer = &observer;
        auto created = CompiledInstance::create(
            moduleOf(unwoundModule()), hostConfig(ExecutionMode::Deterministic, {}), options);
        REQUIRE(created.has_value());
        auto const thunk = SentinelThunk { (*created)->code().trampoline() };
        capture.stopAt = thunk.returnAddress();
        auto const called = (*created)->callThrough(thunk.entry(), Outer, outerArguments());
        REQUIRE(called.has_value());
        checkWalk(capture, **created, thunk);
        // The walk started in the slow path's own range, entered with its frame already built.
        auto const& compiled = (*created)->code().compiled();
        auto const base = reinterpret_cast<std::uintptr_t>((*created)->code().at(0));
        CHECK(std::ranges::any_of(capture.frames, [&](UnwoundFrame const& frame) {
            auto const at = frameAt(compiled, base, frame.instructionPointer);
            return at && compiled.frames[*at].prologueBytes == 0;
        }));
    }
}

TEST_CASE("UnwindExecuted.exceptionDispatchedThroughCompiledFrames", "[windows]")
{
    // An exception raised in a host function two calls deep is dispatched through every compiled frame to a
    // frame-based handler above the trampoline, which continues it: the dispatcher's walk found each frame's
    // unwind information (without it the walk leaves the stack and the process dies), and the call returns.
    if (isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Unsupported)
        SKIP("this platform registers no unwind tables a test can drive");
    if (!hostRuns(Architecture::X64))
        SKIP("the sentinel thunk and the walk's checks are x86-64's (arm64CompiledFramesUnwind is arm64's)");
    auto raised = uint32_t { 0 };
    auto options = InstanceOptions {};
    options.imports = [&raised](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction(
                [&raised](isoline::runtime::HostContext& /*context*/,
                          std::span<Value const> /*arguments*/,
                          std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    ++raised;
                    isoline::platform::testing::raiseContinuable(ContinuableCode);
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto created = CompiledInstance::create(
        moduleOf(unwoundModule()), hostConfig(ExecutionMode::Production, {}), options);
    REQUIRE(created.has_value());
    struct Call
    {
        CompiledInstance* instance = nullptr;
        std::optional<std::expected<std::vector<Value>, Abrupt>> result {};
    };
    auto call = Call { .instance = created->get() };
    auto const taken = isoline::platform::testing::runUnderContinuingHandler(
        [](void* context) {
            auto& self = *static_cast<Call*>(context);
            self.result = self.instance->call(Outer, outerArguments());
        },
        &call,
        ContinuableCode);
    CHECK(raised == 1);
    CHECK(taken == 1);
    REQUIRE(call.result.has_value());
    REQUIRE(call.result->has_value());
    CHECK(**call.result == std::vector<Value> { isoline::runtime::I64 { .bits = OuterResult } });
}

TEST_CASE("UnwindExecuted.driverMatchesThePlatformRow")
{
    // The test unwinder is driven exactly where the platform registers function tables (x64's or arm64's),
    // and where it is not a handler still runs its body (so a test that skips its checks still ran its code).
    using isoline::platform::UnwindRegistrationKind;
    auto const registers =
        isoline::platform::ThisPlatform.unwind == UnwindRegistrationKind::WindowsFunctionTableX64
        || isoline::platform::ThisPlatform.unwind == UnwindRegistrationKind::WindowsFunctionTableArm64;
    CHECK((isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Supported) == registers);
    auto ran = uint32_t { 0 };
    auto const taken = isoline::platform::testing::runUnderContinuingHandler(
        [](void* context) { ++*static_cast<uint32_t*>(context); }, &ran, ContinuableCode);
    CHECK(ran == 1);
    CHECK(taken == 0);
    if (!registers)
        CHECK(isoline::platform::testing::unwindFromHere(0, 4).empty());
}

namespace
{

/// Functions that call none outside the code (so every step stays in it): $id; $saves, which keeps eight
/// integers live across a call (callee-saved pushes); $large, whose frame is past a page (the probe loop);
/// $trap, which leaves through the trap exit from two calls deep.
[[nodiscard]] std::string steppedModule()
{
    auto text = std::string { "(module\n (func $id (param i64) (result i64) local.get 0)\n"
                              " (func $saves (param $a i64) (result i64)\n" };
    for (auto const index: std::views::iota(0, 8))
        text += std::format("  (local $i{0} i64)\n", index);
    for (auto const index: std::views::iota(0, 8))
        text +=
            std::format("  (local.set $i{0} (i64.mul (local.get $a) (i64.const {1})))\n", index, index + 3);
    text += "  (local.set $a (call $id (local.get $a)))\n  (local.get $a)\n";
    for (auto const index: std::views::iota(0, 8))
        text += std::format("  (local.get $i{}) i64.add\n", index);
    text += " )\n (func $large (param $a i64) (result i64)\n";
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local $l{0} i64)\n", index);
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local.set $l{0} (i64.add (local.get $a) (i64.const {0})))\n", index);
    text += "  (local.set $a (call $saves (local.get $a)))\n  (local.get $a)\n";
    for (auto const index: std::views::iota(0, 600))
        text += std::format("  (local.get $l{}) i64.add\n", index);
    return text
           + " )\n (func $trap (param $a i64) (result i64) (drop (call $saves (local.get $a))) "
             "unreachable)\n)\n";
}

/// One activation of a frame the stepping entered: the frame, and the registers at its first instruction.
struct Activation
{
    std::size_t frame = 0;                                ///< Its function's (or entry's) frame.
    isoline::platform::testing::SteppedBoundary entry {}; ///< The boundary at its first instruction.
};

/// The tallies of what the stepped walk checked.
struct SteppedTally
{
    std::size_t prologue = 0; ///< Prologue boundaries checked.
    std::size_t epilogue = 0; ///< Epilogue boundaries checked.
    std::size_t entries = 0;  ///< Frames entered.
};

/// The [start, end) offsets, within @p code, of every canonical epilogue of @p frame.
[[nodiscard]] std::vector<std::pair<uint64_t, uint64_t>> epiloguesOf(
    isoline::compiler::CompiledCode const& code, isoline::compiler::FrameDescription const& frame)
{
    auto const encoded = isoline::compiler::x86_64::testing::canonicalEpilogueOf(
        std::span { code.unwindRecords }.subspan(frame.firstRecord, frame.recordCount));
    auto const epilogue = std::as_bytes(std::span { encoded });
    auto const range = std::span { code.code }.subspan(frame.functionOffset, frame.functionBytes);
    auto found = std::vector<std::pair<uint64_t, uint64_t>> {};
    auto rest = range;
    while (true)
    {
        auto const match = std::ranges::search(rest, epilogue);
        if (match.empty())
            break;
        auto const start = static_cast<uint64_t>(match.data() - code.code.data());
        found.emplace_back(start, start + epilogue.size());
        rest = std::span { match.data() + match.size(), rest.data() + rest.size() };
    }
    return found;
}

/// Checks every boundary of @p steps that lies in a prologue or an epilogue of @p code (sealed at @p base):
/// one unwind step from it recovers the frame's caller exactly as it was at the frame's first instruction:
/// its rip (the return address there), its rsp, rbp and every register the frame's records push or save.
/// At every boundary, rbp lies at or above rsp.
[[nodiscard]] SteppedTally checkSteps(isoline::compiler::CompiledCode const& code,
                                      uint64_t base,
                                      std::span<isoline::platform::testing::SteppedBoundary const> steps)
{
    auto epilogues = std::vector<std::vector<std::pair<uint64_t, uint64_t>>> {};
    for (auto const& frame: code.frames)
        epilogues.push_back(epiloguesOf(code, frame));
    auto stack = std::vector<Activation> {};
    auto tally = SteppedTally {};
    constexpr auto Rbp = std::size_t { 5 };
    for (auto const [index, step]: core::views::enumerate(steps))
    {
        auto const rip = step.at.instructionPointer;
        CAPTURE(index, rip - base);
        CHECK(step.at.general[Rbp] >= step.at.stackPointer);
        auto const at = frameAt(code, base, rip);
        REQUIRE(at.has_value());
        // A pre-frame range belongs to the function before it.
        auto const owner = code.frames[*at].prologueBytes == 0 ? *at - 1 : *at;
        auto const offset = rip - base - code.frames[*at].functionOffset;
        if (offset == 0 && owner == *at)
        {
            stack.push_back(Activation { .frame = owner, .entry = step });
            ++tally.entries;
        }
        while (!stack.empty() && stack.back().frame != owner)
            stack.pop_back(); // returned, or left through the trap exit
        REQUIRE_FALSE(stack.empty());
        auto const& frame = code.frames[*at];
        auto const inPrologue = frame.prologueBytes != 0 && offset <= frame.prologueBytes;
        auto const inEpilogue = std::ranges::any_of(epilogues[*at], [&](auto const& range) {
            return rip - base >= range.first && rip - base < range.second;
        });
        if (!inPrologue && !inEpilogue)
            continue;
        ++(inPrologue ? tally.prologue : tally.epilogue);
        auto const& entry = stack.back().entry;
        CHECK(step.at.entry == FunctionEntry::Found);
        CHECK(step.caller.instructionPointer == entry.stackTop);
        CHECK(step.caller.stackPointer == entry.at.stackPointer + 8);
        CHECK(step.caller.general[Rbp] == entry.at.general[Rbp]);
        auto const& described = code.frames[owner];
        for (auto const& record:
             std::span { code.unwindRecords }.subspan(described.firstRecord, described.recordCount))
        {
            CAPTURE(std::to_underlying(record.operation), record.registerNumber);
            if (record.operation == isoline::compiler::UnwindOperation::PushNonvolatile)
                CHECK(step.caller.general[record.registerNumber] == entry.at.general[record.registerNumber]);
            if (record.operation == isoline::compiler::UnwindOperation::SaveXmm128)
                CHECK(step.caller.floats[record.registerNumber] == entry.at.floats[record.registerNumber]);
        }
    }
    return tally;
}

} // namespace

TEST_CASE("UnwindExecuted.everyPrologueAndEpilogueBoundaryUnwinds", "[windows]")
{
    // Asynchronous unwinding, instruction by instruction: the trampoline is single-stepped (the trap flag,
    // set by its caller) through the adapter, every function and their returns, and out through the trap
    // exit; at every boundary of a prologue or an epilogue, the system's unwinder, from the registers there,
    // recovers the frame's caller as it was when the frame was entered (a profiler or a debugger stops
    // anywhere). Natively only (Windows MSVC, windows-cfg-cet), where single steps are required: wine
    // delivers the trap flag's exceptions by its own emulation, which is not what is under test.
    if (isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Unsupported)
        SKIP("this platform registers no unwind tables a test can drive");
    if (!hostRuns(Architecture::X64))
        SKIP("the sentinel thunk and the walk's checks are x86-64's (arm64CompiledFramesUnwind is arm64's)");
    if (isoline::platform::testing::hostSystem() == isoline::platform::testing::HostSystem::Wine)
        SKIP("wine's single-step delivery is its own emulation; native Windows CI runs this case");
    auto created =
        CompiledInstance::create(moduleOf(steppedModule()), hostConfig(ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto const thunk = SentinelThunk { (*created)->code().trampoline(),
                                       isoline::execution::testing::ThunkStepping::TheCall };
    auto const& compiled = (*created)->code().compiled();
    auto const base = reinterpret_cast<std::uintptr_t>((*created)->code().at(0));
    auto const end = base + compiled.frames.back().functionOffset + compiled.frames.back().functionBytes;
    struct Call
    {
        CompiledInstance* instance = nullptr;
        SentinelThunk const* thunk = nullptr;
        uint32_t function = 0;
        std::vector<Value> arguments {};
        std::optional<std::expected<std::vector<Value>, Abrupt>> result {};
    };
    auto tally = SteppedTally {};
    for (auto const function: { uint32_t { 2 }, uint32_t { 3 } })
    {
        CAPTURE(function);
        auto call = Call { .instance = created->get(),
                           .thunk = &thunk,
                           .function = function,
                           .arguments = { isoline::runtime::I64 { .bits = 2 } } };
        auto const steps = isoline::platform::testing::recordSteps(
            [](void* context) {
                auto& self = *static_cast<Call*>(context);
                self.result = self.instance->callThrough(self.thunk->entry(), self.function, self.arguments);
            },
            &call,
            base,
            end,
            std::size_t { 1 } << 20U);
        REQUIRE(call.result.has_value());
        CHECK(call.result->has_value() == (function == 2));
        // Single steps are required: a system that delivered none would pass every check below vacuously.
        REQUIRE_FALSE(steps.empty());
        CHECK(steps.front().at.instructionPointer == base + compiled.trampolineOffset);
        auto const checked = checkSteps(compiled, base, steps);
        tally.prologue += checked.prologue;
        tally.epilogue += checked.epilogue;
        tally.entries += checked.entries;
    }
    // Each call enters the trampoline, an adapter and three functions ($large or $trap, $saves, $id).
    CHECK(tally.entries == 10);
    CHECK(tally.prologue > 0);
    CHECK(tally.epilogue > 0);
}

namespace
{

/// Tail calls whose sequences the single-stepped case walks (P5b Decision D7): $grows grows its
/// stack-argument area (none to four words), $wide shrinks it (four to none), $self jumps to its own entry,
/// each through registers saved and restored around it.
constexpr auto SteppedTailCalls = std::string_view { R"((module
  (func $leaf (param i64) (result i64) (local.get 0))
  (func $wide (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)
    (return_call $leaf (i64.add (local.get 1) (local.get 9))))
  (func $grows (param i64) (result i64)
    (return_call $wide (local.get 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4)
                       (i64.const 5) (i64.const 6) (i64.const 7) (i64.const 8) (i64.const 9)))
  (func $self (param i64) (result i64) (local i64 i64 i64 i64)
    (local.set 1 (i64.mul (local.get 0) (i64.const 3)))
    (local.set 2 (call $leaf (local.get 1)))
    (if (result i64) (i64.eqz (local.get 0))
      (then (call $grows (local.get 2)))
      (else (return_call $self (i64.sub (local.get 0) (i64.const 1)))))))
)" };

} // namespace

TEST_CASE("WindowsUnwind.tailCallSequenceSingleSteps", "[windows]")
{
    // A growing, a shrinking and a self tail call, single-stepped as everyPrologueAndEpilogueBoundaryUnwinds
    // steps: at every boundary of a tail call's sequence (its link-only range, where rbp is the moved frame
    // link, and its `lea rsp, [rbp]; pop rbp` before the jump), the system's unwinder finds the frame's
    // caller as it was when the frame was entered: its rip and rbp (its rsp is the callee's to pop, P5b D7).
    // Natively only, as that case.
    if (isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Unsupported)
        SKIP("this platform registers no unwind tables a test can drive");
    if (!hostRuns(Architecture::X64))
        SKIP("the sentinel thunk and the walk's checks are x86-64's");
    if (isoline::platform::testing::hostSystem() == isoline::platform::testing::HostSystem::Wine)
        SKIP("wine's single-step delivery is its own emulation; native Windows CI runs this case");
    auto created =
        CompiledInstance::create(moduleOf(SteppedTailCalls), hostConfig(ExecutionMode::Production, {}));
    REQUIRE(created.has_value());
    auto const thunk = SentinelThunk { (*created)->code().trampoline(),
                                       isoline::execution::testing::ThunkStepping::TheCall };
    auto const& compiled = (*created)->code().compiled();
    auto const base = reinterpret_cast<std::uintptr_t>((*created)->code().at(0));
    auto const end = base + compiled.frames.back().functionOffset + compiled.frames.back().functionBytes;
    struct Call
    {
        CompiledInstance* instance = nullptr;
        SentinelThunk const* thunk = nullptr;
        std::optional<std::expected<std::vector<Value>, Abrupt>> result {};
    };
    auto call = Call { .instance = created->get(), .thunk = &thunk };
    auto const steps = isoline::platform::testing::recordSteps(
        [](void* context) {
            auto& self = *static_cast<Call*>(context);
            self.result = self.instance->callThrough(
                self.thunk->entry(), 3, std::vector<Value> { isoline::runtime::I64 { .bits = 3 } });
        },
        &call,
        base,
        end,
        std::size_t { 1 } << 20U);
    REQUIRE(call.result.has_value());
    REQUIRE(call.result->has_value());
    REQUIRE_FALSE(steps.empty());
    // The tail epilogue's bytes: `lea rsp, [rbp + 0]; pop rbp`, which a jump follows.
    constexpr auto TailEpilogue = std::to_array<std::byte>({ std::byte { 0x48 },
                                                             std::byte { 0x8d },
                                                             std::byte { 0x65 },
                                                             std::byte { 0x00 },
                                                             std::byte { 0x5d } });
    auto const inTailEpilogue = [&](uint64_t offset) {
        for (auto const back: std::views::iota(uint64_t { 0 }, uint64_t { TailEpilogue.size() + 1 }))
        {
            if (offset < back)
                break;
            auto const start = offset - back;
            if (start + TailEpilogue.size() <= compiled.code.size()
                && std::ranges::equal(std::span { compiled.code }.subspan(start, TailEpilogue.size()),
                                      TailEpilogue))
                return true;
        }
        return false;
    };
    auto stack = std::vector<Activation> {};
    auto checked = std::size_t { 0 };
    constexpr auto Rbp = std::size_t { 5 };
    for (auto const [index, step]: core::views::enumerate(steps))
    {
        auto const rip = step.at.instructionPointer;
        CAPTURE(index, rip - base);
        auto const at = frameAt(compiled, base, rip);
        REQUIRE(at.has_value());
        auto const linkOnly = compiled.frames[*at].prologueBytes == 0;
        auto const owner = linkOnly ? *at - 1 : *at;
        auto const offset = rip - base - compiled.frames[*at].functionOffset;
        if (offset == 0 && !linkOnly)
            stack.push_back(Activation { .frame = owner, .entry = step });
        while (!stack.empty() && stack.back().frame != owner)
            stack.pop_back();
        REQUIRE_FALSE(stack.empty());
        if (!linkOnly && !inTailEpilogue(rip - base))
            continue;
        ++checked;
        auto const& entry = stack.back().entry;
        CHECK(step.at.entry == FunctionEntry::Found);
        CHECK(step.caller.instructionPointer == entry.stackTop);
        CHECK(step.caller.general[Rbp] == entry.at.general[Rbp]);
    }
    CHECK(checked > 0);
}

namespace
{

/// What the arm64 probe's capture saw: the frames the system's unwinder recovered from inside it.
struct ProbeCapture
{
    uint64_t stopAt = 0;                 ///< The return address into outer, where the walk ends.
    std::vector<UnwoundFrame> frames {}; ///< The first capture's frames.
    uint32_t taken = 0;                  ///< How often it was asked to capture.
};

/// The capture the probe's capture fills (x0 is probe's frame pointer, so no context reaches it).
thread_local ProbeCapture* probeCaptureOfThisThread = nullptr;

/// Captures once, the first time: the walk from here.
ISOLINE_TEST_NOINLINE void captureFromProbe(void* /*framePointer*/)
{
    auto& capture = *probeCaptureOfThisThread;
    if (capture.taken++ == 0)
        capture.frames = isoline::platform::testing::unwindFromHere(capture.stopAt, 16);
}

} // namespace

TEST_CASE("UnwindExecuted.arm64CompiledFramesUnwind", "[windows]")
{
    // The system's unwinder walks from a capture inside P6-compiled code's callee out through every generated
    // frame, by the Windows arm64 tables the code registered: $inner, $outer (whose prologue saves
    // callee-saved registers), the adapter and the trampoline, each step out of one through its function
    // entry, and on into the host frame that called the trampoline, above every generated one. Wherever the
    // host runs arm64 code (windows-11-arm, whose compiled engine is withheld while its float row is
    // portable, runs the backend's own suites).
    if (isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Unsupported)
        SKIP("this platform registers no unwind tables a test can drive");
    if (!hostRuns(Architecture::Arm64))
        SKIP("the code is arm64's");
    auto capture = Capture {};
    auto options = InstanceOptions {};
    options.imports = importsCapturing(capture);
    auto created = CompiledInstance::create(
        moduleOf(unwoundModule()),
        isoline::execution::testing::configFor(Architecture::Arm64, ExecutionMode::Production, {}),
        options);
    REQUIRE(created.has_value());
    auto const called = (*created)->call(Outer, outerArguments());
    REQUIRE(called.has_value());
    CHECK(*called == std::vector<Value> { isoline::runtime::I64 { .bits = OuterResult } });
    auto const& compiled = (*created)->code().compiled();
    auto const base = reinterpret_cast<std::uintptr_t>((*created)->code().at(0));
    REQUIRE(capture.taken >= 1);
    auto visited = std::vector<std::size_t> {};
    auto left = false;
    for (auto const [index, frame]: core::views::enumerate(capture.frames))
    {
        auto const at = frameAt(compiled, base, frame.instructionPointer);
        if (!at)
        {
            // The first frame outside the code past a generated one: the trampoline's caller.
            left = !visited.empty();
            if (left)
                break;
            continue;
        }
        visited.push_back(*at);
        auto const next = static_cast<std::size_t>(index) + 1;
        REQUIRE(next < capture.frames.size());
        CHECK(capture.frames[next].entry == FunctionEntry::Found);
        CHECK(capture.frames[next].stackPointer > frame.stackPointer);
    }
    CHECK(left);
    auto const frameOf = [&](uint32_t offset) {
        return frameAt(compiled, base, base + offset).value();
    };
    for (auto const expected: { frameOf(compiled.functionOffsets[0]),
                                frameOf(compiled.functionOffsets[Outer]),
                                frameOf(compiled.adapterOffsets[Outer]),
                                frameOf(compiled.trampolineOffset) })
    {
        CAPTURE(expected);
        CHECK(std::ranges::contains(visited, expected));
    }
}

TEST_CASE("UnwindExecuted.arm64VirtualUnwindRecoversTheCaller", "[windows]")
{
    // The system's unwinder walks from a capture through the probe's frame, by the Windows arm64 table the
    // probe registered, into outer: it recovers outer's pc (the return address, unsigned though a signed
    // probe saved it signed: pac_sign_lr), its sp and fp, and every callee-saved register, x19–x28 and
    // d8–d15, as outer set them; the probe frame itself shows the probe's own sentinels.
    using isoline::execution::testing::outerSentinelOf;
    using isoline::execution::testing::ProbeRegisterFile;
    using isoline::execution::testing::probeSentinelOf;
    if (isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Unsupported)
        SKIP("this platform registers no unwind tables a test can drive");
    if (isoline::platform::ThisPlatform.architecture != isoline::platform::Architecture::Arm64)
        SKIP("the probe is arm64 code");
    auto const& row = isoline::execution::testing::UnwindProbeRows[GENERATE(
        range(std::size_t { 0 }, isoline::execution::testing::UnwindProbeRows.size()))];
    CAPTURE(row.name);
    auto const probe = isoline::execution::testing::SealedUnwindProbe {
        isoline::execution::testing::unwindProbeCodeOf(row)
    };
    auto capture = ProbeCapture { .stopAt = probe.addressOf(probe.code().outerReturnOffset) };
    probeCaptureOfThisThread = &capture;
    probe.run(&captureFromProbe);
    probeCaptureOfThisThread = nullptr;
    REQUIRE(capture.taken == 1);
    REQUIRE(capture.frames.size() == 2);
    auto const& inProbe = capture.frames[0];
    auto const& inOuter = capture.frames[1];
    CHECK(inProbe.instructionPointer == probe.addressOf(probe.code().probeReturnOffset));
    CHECK(inProbe.entry == FunctionEntry::Found);
    CHECK(inOuter.instructionPointer == capture.stopAt);
    CHECK(inOuter.entry == FunctionEntry::Found);
    CHECK(inOuter.stackPointer - inProbe.stackPointer
          == isoline::execution::testing::ProbeSaveBytes + row.allocation);
    CHECK(inOuter.general[29] == inOuter.stackPointer); // outer's fp: its sp after its record's push
    CHECK(inProbe.general[29] == inOuter.stackPointer - isoline::execution::testing::ProbeSaveBytes);
    for (auto const number: std::views::iota(uint32_t { 19 }, uint32_t { 29 }))
    {
        CAPTURE(number);
        CHECK(inOuter.general[number] == outerSentinelOf(ProbeRegisterFile::General, number));
    }
    for (auto const number: std::views::iota(uint32_t { 8 }, uint32_t { 16 }))
    {
        CAPTURE(number);
        CHECK(inOuter.floats[number][0] == outerSentinelOf(ProbeRegisterFile::Float, number));
    }
    // What the probe changed, as it left it before the call: x19, x20, d8, d9.
    CHECK(inProbe.general[19] == probeSentinelOf(ProbeRegisterFile::General, 19));
    CHECK(inProbe.floats[9][0] == probeSentinelOf(ProbeRegisterFile::Float, 9));
}

TEST_CASE("UnwindExecuted.arm64UnwindsFromInsideTheStackProbe", "[windows]")
{
    // A frame of a page or more calls stackProbe between its saves and its allocation, and its unwind codes
    // describe the movz and the bl as nops. From inside stackProbe (a breakpoint where its ret was, every
    // page touched), the system's unwinder steps out of the leaf into probe right after its bl, part-way
    // through its prologue, and from there into outer: outer's pc, sp and fp, and every callee-saved register
    // as outer set them. Nothing of the allocation is undone: none is made yet.
    using isoline::execution::testing::outerSentinelOf;
    using isoline::execution::testing::ProbeRegisterFile;
    if (isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Unsupported)
        SKIP("this platform registers no unwind tables a test can drive");
    if (isoline::platform::ThisPlatform.architecture != isoline::platform::Architecture::Arm64)
        SKIP("the probe is arm64 code");
    auto const row =
        std::ranges::find_if(isoline::execution::testing::UnwindProbeRows, [](auto const& candidate) {
            return isoline::execution::testing::probesTheStack(candidate.allocation);
        });
    REQUIRE(row != isoline::execution::testing::UnwindProbeRows.end());
    auto probe =
        isoline::execution::testing::SealedUnwindProbe { isoline::execution::testing::breakingInStackProbe(
            isoline::execution::testing::unwindProbeCodeOf(*row)) };
    auto const stopAt = probe.addressOf(probe.code().outerReturnOffset);
    auto const frames = isoline::platform::testing::unwindFromBreakpoint(
        [](void* context) {
            static_cast<isoline::execution::testing::SealedUnwindProbe const*>(context)->run(
                [](void* /*framePointer*/) {});
        },
        &probe,
        stopAt,
        16);
    REQUIRE(frames.size() == 2);
    auto const& inProbe = frames[0];
    auto const& inOuter = frames[1];
    CHECK(inProbe.instructionPointer == probe.addressOf(probe.code().stackProbeCallReturnOffset));
    CHECK(inProbe.entry == FunctionEntry::Found);
    CHECK(inOuter.instructionPointer == stopAt);
    CHECK(inOuter.entry == FunctionEntry::Found);
    CHECK(inOuter.stackPointer - inProbe.stackPointer == isoline::execution::testing::ProbeSaveBytes);
    CHECK(inOuter.general[29] == inOuter.stackPointer);
    CHECK(inProbe.general[29] == inProbe.stackPointer);
    for (auto const number: std::views::iota(uint32_t { 19 }, uint32_t { 29 }))
    {
        CAPTURE(number);
        CHECK(inOuter.general[number] == outerSentinelOf(ProbeRegisterFile::General, number));
    }
    for (auto const number: std::views::iota(uint32_t { 8 }, uint32_t { 16 }))
    {
        CAPTURE(number);
        CHECK(inOuter.floats[number][0] == outerSentinelOf(ProbeRegisterFile::Float, number));
    }
}
