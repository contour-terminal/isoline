// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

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
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SentinelThunk.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/testing/VirtualUnwind.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::machine::RegisterClass;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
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
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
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
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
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
    // The test unwinder is driven exactly where the platform registers x64 function tables, and where it is
    // not a handler still runs its body (so a test that skips its checks still ran its code).
    auto const registers = isoline::platform::ThisPlatform.unwind
                           == isoline::platform::UnwindRegistrationKind::WindowsFunctionTableX64;
    CHECK((isoline::platform::testing::virtualUnwinding() == VirtualUnwinding::Supported) == registers);
    auto ran = uint32_t { 0 };
    auto const taken = isoline::platform::testing::runUnderContinuingHandler(
        [](void* context) { ++*static_cast<uint32_t*>(context); }, &ran, ContinuableCode);
    CHECK(ran == 1);
    CHECK(taken == 0);
    if (!registers)
        CHECK(isoline::platform::testing::unwindFromHere(0, 4).empty());
}
