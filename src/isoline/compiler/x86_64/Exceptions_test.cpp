// SPDX-License-Identifier: Apache-2.0
// Exception handling on x86-64 (P5b Task 14, Decisions D15–D18): throw sites that record the exit frame
// rip-relatively, landing pads that start with endbr64 and reload r14 from the context slot, the resume
// sequence with CET's pop of the native frames left, and what they do when executed, against the reference
// interpreter: every payload type, a null throw_ref, a catch to a loop's label, a catch in another instance
// than the thrower's, the catching frame's callers' registers, and the shadow stack under CET. Executed where
// the host runs x86-64 code (natively, or under Rosetta 2 on an arm64 Mac), compiled and then skipped
// elsewhere; the shapes are read on every host, for each OS's row.

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostArchitecture.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/StackMapBuilder.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/RequireShadowStacks.hpp>
#include <isoline/execution/testing/SentinelThunk.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace x64 = isoline::compiler::x86_64;

using isoline::Feature;
using isoline::compiler::CompileConfig;
using isoline::compiler::CompiledCode;
using isoline::compiler::ExecutionStateField;
using isoline::compiler::layoutOf;
using isoline::compiler::ResumeTargetField;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::compileModule;
using isoline::execution::testing::configFor;
using isoline::execution::testing::hostRuns;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::InstanceOptions;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::Abrupt;
using isoline::runtime::ExecutionMode;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Thrown;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

using Called = std::expected<std::vector<Value>, Abrupt>;

/// Both execution modes.
constexpr auto Modes = std::to_array({ ExecutionMode::Deterministic, ExecutionMode::Production });

/// Whether this host runs the x86-64 code these cases compile.
[[nodiscard]] bool hostRunsX64Code() noexcept
{
    return hostRunsCompiledCode() && hostRuns(Architecture::X64);
}

/// A compile for x86-64 in @p mode under @p abi's row with exception handling and tail calls among its
/// features, as an engine that enables them compiles (its calls then sites, whatever the module uses).
[[nodiscard]] CompileConfig exceptionConfig(ExecutionMode mode, OperatingSystemAbi abi)
{
    auto config = configFor(Architecture::X64, mode, {});
    config.target.abi = abi;
    config.features = config.features.with(Feature::ExceptionHandling).with(Feature::TailCall);
    return config;
}

/// @p module compiled for x86-64 in @p mode and instantiated with @p options; compiled, then skipped, on a
/// host that runs no x86-64 code.
[[nodiscard]] std::unique_ptr<CompiledInstance> compiled(
    std::shared_ptr<isoline::validate::ValidatedModule const> const& module,
    ExecutionMode mode,
    InstanceOptions options = {})
{
    auto const config = exceptionConfig(mode, isoline::HostOperatingSystemAbi);
    if (!hostRunsX64Code())
    {
        REQUIRE(compileModule(*module, config).has_value());
        SKIP("the code is x86-64's");
    }
    auto instance = CompiledInstance::create(module, config, std::move(options));
    if (!instance)
        UNSCOPED_INFO("refused: " << describe(instance.error()));
    REQUIRE(instance.has_value());
    return std::move(*instance);
}

/// The code of @p wat compiled for x86-64 under @p abi's row, on any host.
[[nodiscard]] CompiledCode codeFor(std::string_view wat, OperatingSystemAbi abi)
{
    auto const code = compileModule(*moduleOf(wat), exceptionConfig(ExecutionMode::Deterministic, abi));
    if (!code)
        UNSCOPED_INFO("refused: " << describe(code.error()));
    REQUIRE(code.has_value());
    return (*code)->compiled();
}

/// One instruction of compiled code, decoded.
struct Decoded
{
    uint64_t offset = 0;                    ///< Where it starts.
    uint64_t end = 0;                       ///< Where the next one starts.
    x64::DecodedInstruction instruction {}; ///< It.
    std::string text {};                    ///< Its text.
};

/// Every function's instructions of @p code, each function decoded from its start until its end or the first
/// bytes that are no instruction (its constants, a jump table).
[[nodiscard]] std::vector<Decoded> decodedOf(CompiledCode const& code)
{
    auto const bytes = std::span { reinterpret_cast<uint8_t const*>(code.code.data()), code.code.size() };
    auto decoded = std::vector<Decoded> {};
    for (auto const [index, start]: core::views::enumerate(code.functionOffsets))
    {
        auto const next = static_cast<std::size_t>(index) + 1;
        auto const end = next < code.functionOffsets.size() ? uint64_t { code.functionOffsets[next] }
                                                            : uint64_t { bytes.size() };
        auto offset = uint64_t { start };
        while (offset < end)
        {
            auto const instruction = x64::decodeInstruction(bytes.subspan(static_cast<std::size_t>(offset)));
            if (!instruction)
                break;
            decoded.push_back(Decoded { .offset = offset,
                                        .end = offset + instruction->length,
                                        .instruction = *instruction,
                                        .text = x64::textOf(*instruction) });
            offset += instruction->length;
        }
    }
    return decoded;
}

/// `[r15 + offset]`'s text as llvm-mc spells a qword access of it.
[[nodiscard]] std::string stateQword(ExecutionStateField field)
{
    return std::format("qword ptr [r15 + {}]", layoutOf(field).offset);
}

/// The text of a ResumeTarget field's access through r15, of @p width.
[[nodiscard]] std::string resumeField(ResumeTargetField field, std::string_view width)
{
    return std::format(
        "{} ptr [r15 + {}]", width, layoutOf(ExecutionStateField::Resume).offset + layoutOf(field).offset);
}

/// Whether @p decoded starts with @p sequence, a ShadowStackRow sequence: each line's text, a branch's
/// mnemonic and target by its label instead (`.done` past the sequence).
[[nodiscard]] bool startsWithSequence(std::span<Decoded const> decoded,
                                      std::span<std::string_view const> sequence)
{
    if (decoded.size() < sequence.size())
        return false;
    auto labels = std::map<std::string, uint64_t, std::less<>> {};
    auto lines = std::vector<std::string_view> {};
    for (auto const [index, line]: core::views::enumerate(sequence))
    {
        auto text = line;
        if (text.starts_with('.'))
        {
            auto const colon = text.find(": ");
            labels.emplace(std::string { text.substr(0, colon) },
                           decoded[static_cast<std::size_t>(index)].offset);
            text.remove_prefix(colon + 2);
        }
        lines.push_back(text);
    }
    labels.emplace(".done", decoded[sequence.size() - 1].end);
    for (auto const [index, line]: core::views::enumerate(lines))
    {
        auto const& instruction = decoded[static_cast<std::size_t>(index)];
        auto const space = line.find(' ');
        auto const operand = line.substr(space + 1);
        if (operand.starts_with('.'))
        {
            auto const target = static_cast<int64_t>(instruction.end) + instruction.instruction.relative;
            if (!instruction.text.starts_with(line.substr(0, space + 1)) || !labels.contains(operand)
                || std::cmp_not_equal(labels.find(operand)->second, target))
                return false;
            continue;
        }
        if (instruction.text != line)
            return false;
    }
    return true;
}

/// Whether @p called ended with @p trap.
[[nodiscard]] bool trapped(Called const& called, TrapCode trap)
{
    if (called)
        return false;
    auto const* ended = std::get_if<Trap>(&called.error());
    return ended != nullptr && ended->code == trap;
}

/// The results @p values, as a call's.
[[nodiscard]] Called resultsOf(std::vector<Value> values)
{
    return Called { std::move(values) };
}

/// A throw, a throw_ref, a call of a host import and a tail call of it, each in a function of its own, and
/// a catch around each kind: the module the shapes are read from.
constexpr auto Sites = std::string_view { R"((module
  (import "host" "f" (func $host (param i32)))
  (tag $e (param i32))
  (func (param i32) (throw $e (local.get 0)))
  (func (param exnref) (throw_ref (local.get 0)))
  (func (param i32) (call $host (local.get 0)))
  (func (param i32) (return_call $host (local.get 0)))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call 1 (local.get 0)))
      (i32.const -1))
    (block $all
      (try_table (catch_all $all) (call $host (local.get 0))))
    (i32.add (i32.const 1)))
))" };

} // namespace

TEST_CASE("X86_64Exceptions.resumeSequenceShape")
{
    // The resume sequence (P5b Decision D15): Resume tested in rax (anything else to the pending exit),
    // physicalFrames into eax, the CET row's pop of that many entries, then rbp, rsp and an indirect jmp to
    // the pad, read from ExecutionState::resume. One per function that may take Resume: every one whose stub
    // calls may unwind.
    auto const& pop = isoline::compiler::machine::shadowStackRow(Architecture::X64).pop;
    REQUIRE_FALSE(pop.empty());
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        INFO("abi " << static_cast<int>(abi));
        auto const code = codeFor(Sites, abi);
        auto const decoded = decodedOf(code);
        auto found = std::size_t { 0 };
        for (auto const [position, instruction]: core::views::enumerate(decoded))
        {
            auto const at = static_cast<std::size_t>(position);
            if (instruction.text != "cmp rax, 2" || at + 3 + pop.size() + 4 > decoded.size())
                continue;
            ++found;
            CHECK(decoded[at + 1].text.starts_with("jne "));
            CHECK(decoded[at + 2].text
                  == std::format("mov eax, {}", resumeField(ResumeTargetField::PhysicalFrames, "dword")));
            auto const rest = std::span { decoded }.subspan(at + 3);
            CHECK(startsWithSequence(rest, pop));
            CHECK(rest[pop.size()].text
                  == std::format("mov rbp, {}", resumeField(ResumeTargetField::FramePointer, "qword")));
            CHECK(rest[pop.size() + 1].text
                  == std::format("mov rsp, {}", resumeField(ResumeTargetField::StackPointer, "qword")));
            CHECK(rest[pop.size() + 2].text
                  == std::format("mov rax, {}", resumeField(ResumeTargetField::LandingPad, "qword")));
            CHECK(rest[pop.size() + 3].text == "jmp rax");
        }
        // The throw, the throw_ref, the call of the host, its tail call and the catcher.
        CHECK(found == 5);
        // Every landing pad starts with endbr64, then r14 from the context slot, which the prologue pushed.
        REQUIRE_FALSE(code.landingPads.empty());
        auto const slot = isoline::compiler::contextSlot(Architecture::X64).frameOffset;
        for (auto const pad: code.landingPads)
        {
            INFO("pad at " << pad);
            auto const first = std::ranges::find(decoded, uint64_t { pad }, &Decoded::offset);
            REQUIRE(first != decoded.end());
            CHECK(first->text == "endbr64");
            REQUIRE(std::next(first) != decoded.end());
            CHECK(std::next(first)->text == std::format("mov r14, qword ptr [rbp - {}]", -slot));
        }
    }
}

TEST_CASE("X86_64Exceptions.stubExitRecordsFrameAndReturn")
{
    // P5b Decision D17 on x86-64: before every call that may unwind (Throw, ThrowReference, CallHost), lea of
    // the return address the walk starts at into rax, its store, then rbp's. That address is the call's own
    // for a throw and a host tail call's Discarded site, or the dispatched call's in-line return address for
    // its host path; either way a site of the code.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        INFO("abi " << static_cast<int>(abi));
        auto const code = codeFor(Sites, abi);
        auto const decoded = decodedOf(code);
        auto recorded = std::vector<uint64_t> {};
        auto const storeAddress =
            std::format("mov {}, rax", stateQword(ExecutionStateField::ExitReturnAddress));
        auto const storeFrame = std::format("mov {}, rbp", stateQword(ExecutionStateField::ExitFramePointer));
        for (auto const [position, instruction]: core::views::enumerate(decoded))
        {
            auto const at = static_cast<std::size_t>(position);
            if (instruction.text != storeFrame)
                continue;
            REQUIRE(at >= 2);
            CHECK(decoded[at - 1].text == storeAddress);
            auto const& lea = decoded[at - 2];
            REQUIRE(lea.text.starts_with("lea rax, [rip "));
            recorded.push_back(
                static_cast<uint64_t>(static_cast<int64_t>(lea.end) + lea.instruction.relative));
        }
        // The throw, the throw_ref, the host call's and the host tail call's own, the catcher's throw-free
        // host call (its in-line site) and its call's: one per call that may unwind; and each non-tail host
        // call's typed branch's before its adapter, for a context callable
        // (docs/design/typed-host-functions.md), at the same site.
        CHECK(recorded.size() == 7);
        for (auto const returnOffset: recorded)
        {
            INFO("exit at " << returnOffset);
            CHECK(
                isoline::compiler::findExceptionSite(code.exceptionSites, static_cast<uint32_t>(returnOffset))
                != nullptr);
        }
        CHECK(std::ranges::count(code.exceptionSites,
                                 isoline::compiler::SiteKind::Discarded,
                                 &isoline::compiler::ExceptionSite::kind)
              == 1);
    }
    // Executed: the host function throws an exception of its caller's tag, which unwinds from the exit frame
    // CallHost's host path recorded, the dispatched call's site, to the catch_all around it; the throw before
    // it unwinds from its own. The invocation's scope gives the outer exit frame back: none outside.
    auto const module = moduleOf(Sites);
    auto options = InstanceOptions {};
    options.imports = [](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} },
            isoline::runtime::makeHostFunction(
                [](isoline::runtime::HostContext& context,
                   std::span<Value const> arguments,
                   std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const caller = context.callerInstance();
                    if (!caller)
                        return std::unexpected { Abrupt { Trap { TrapCode::Unreachable } } };
                    auto const exception = context.addException(
                        context.store().moduleInstance(*caller).tags[0], std::vector<Value> { arguments[0] });
                    if (!exception)
                        return std::unexpected { exception.error() };
                    return std::unexpected { Abrupt { Thrown { .exception = *exception } } };
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    for (auto const mode: Modes)
    {
        INFO("mode " << static_cast<int>(mode));
        auto instance = compiled(module, mode, options);
        auto const arguments = std::vector<Value> { I32 { 41 } };
        CHECK(instance->call(4, arguments) == resultsOf({ I32 { 42 } }));
        CHECK(instance->call(4, arguments) == runReference(module, 4, arguments, options).outcome);
        CHECK(instance->state().exitFramePointer == 0);
    }
}

TEST_CASE("X86_64Exceptions.payloadOfEveryTypeArrives")
{
    // A payload of every number type, a null and a non-null externref, an exnref (null too), and 40 values,
    // past every argument register and spread over 40 cells: each arrives where its pad reads it, as the
    // reference hands it on.
    constexpr auto Wat = std::string_view { R"((module
  (tag $mixed (param i32 i64 f32 f64 externref externref))
  (tag $wide (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
                    i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64))
  (tag $holds (param exnref))
  (tag $small (param i32))
  (func $throwMixed (param externref)
    (throw $mixed (i32.const -7) (i64.const 0x1122334455667788) (f32.const 1.5) (f64.const -2.25)
                  (ref.null extern) (local.get 0)))
  (func (param externref) (result i32 i64 f32 f64 externref externref)
    (block $h (result i32 i64 f32 f64 externref externref)
      (try_table (catch $mixed $h) (call $throwMixed (local.get 0)))
      (unreachable)))
  (func $throwWide (param i64)
    (throw $wide
      (local.get 0) (i64.const 1) (i64.const 2) (i64.const 3) (i64.const 4) (i64.const 5) (i64.const 6)
      (i64.const 7) (i64.const 8) (i64.const 9) (i64.const 10) (i64.const 11) (i64.const 12) (i64.const 13)
      (i64.const 14) (i64.const 15) (i64.const 16) (i64.const 17) (i64.const 18) (i64.const 19)
      (i64.const 20) (i64.const 21) (i64.const 22) (i64.const 23) (i64.const 24) (i64.const 25)
      (i64.const 26) (i64.const 27) (i64.const 28) (i64.const 29) (i64.const 30) (i64.const 31)
      (i64.const 32) (i64.const 33) (i64.const 34) (i64.const 35) (i64.const 36) (i64.const 37)
      (i64.const 38) (i64.add (local.get 0) (i64.const 39))))
  (func (param i64) (result i64)
    (block $h (result i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64
                      i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
      (try_table (catch $wide $h) (call $throwWide (local.get 0)))
      (unreachable))
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add)
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add)
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add)
    (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add) (i64.add))
  (func (param i32) (result i32)
    (block $got (result exnref)
      (try_table (catch $holds $got)
        (block $h (result exnref)
          (try_table (catch_all_ref $h) (throw $small (local.get 0)))
          (unreachable))
        (throw $holds))
      (unreachable))
    (block $last (param exnref) (result i32)
      (try_table (param exnref) (catch $small $last) (throw_ref))
      (unreachable))
    (block $null (result exnref)
      (try_table (catch $holds $null) (throw $holds (ref.null exn)))
      (unreachable))
    (ref.is_null)
    (i32.add))
))" };
    auto const module = moduleOf(Wat);
    for (auto const mode: Modes)
    {
        INFO("mode " << static_cast<int>(mode));
        auto instance = compiled(module, mode);
        auto const external =
            isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Extern,
                                    .heap = { .kind = isoline::binary::AbstractHeapType::Extern },
                                    .address = 42 };
        auto const mixedArguments = std::vector<Value> { external };
        auto const mixed = instance->call(1, mixedArguments);
        CHECK(mixed == runReference(module, 1, mixedArguments).outcome);
        REQUIRE(mixed.has_value());
        CHECK(mixed->at(0) == Value { I32 { static_cast<uint32_t>(-7) } });
        CHECK(mixed->at(5) == Value { external });
        auto const wideArguments = std::vector<Value> { I64 { 1000 } };
        auto const wide = instance->call(3, wideArguments);
        CHECK(wide == runReference(module, 3, wideArguments).outcome);
        CHECK(wide == resultsOf({ I64 { 1000 + 741 + 1039 } }));
        auto const references = std::vector<Value> { I32 { 9 } };
        CHECK(instance->call(4, references) == runReference(module, 4, references).outcome);
        CHECK(instance->call(4, references) == resultsOf({ I32 { 10 } }));
    }
}

TEST_CASE("X86_64Exceptions.throwRefNullTraps")
{
    // throw_ref of a null traps NullExceptionReference, which no catch_all catches, in both modes and as the
    // reference ends it; the instance runs on.
    constexpr auto Wat = std::string_view { R"((module
  (tag $e)
  (func (result i32)
    (block $h (try_table (catch_all $h) (throw_ref (ref.null exn))))
    (i32.const 1))
  (func (result i32)
    (block $h (try_table (catch_all $h) (throw $e)))
    (i32.const 2))
))" };
    auto const module = moduleOf(Wat);
    for (auto const mode: Modes)
    {
        auto instance = compiled(module, mode);
        auto const none = std::vector<Value> {};
        CHECK(trapped(instance->call(0, none), TrapCode::NullExceptionReference));
        CHECK(trapped(runReference(module, 0, none).outcome, TrapCode::NullExceptionReference));
        CHECK(instance->call(1, none) == resultsOf({ I32 { 2 } }));
    }
}

TEST_CASE("X86_64Exceptions.crossInstanceCatchReloadsContext")
{
    // Instance B throws from its own frame, with its own one-page memory; instance A, which imports B's
    // thrower and tag, catches it, then reads its own two-page memory at its first and its last byte (its
    // base and its bound: B's bound would trap the second read) and calls through its own table (its dispatch
    // view): the pad reloaded A's r14 from A's context slot. A landing pad that kept the r14 the stub
    // returned with, B's, reads B's byte, traps on the bound, or calls B's table.
    constexpr auto Thrower = std::string_view { R"((module
  (memory (export "memory") 1)
  (data (i32.const 0) "\0b")
  (table 1 funcref)
  (elem (i32.const 0) $eight)
  (func $eight (result i32) (i32.const 8))
  (tag $e (export "e") (param i32))
  (func (export "throw") (param i32) (throw $e (i32.load8_u (i32.const 0))))
))" };
    constexpr auto Catcher = std::string_view { R"((module
  (import "b" "throw" (func $throw (param i32)))
  (import "b" "e" (tag $e (param i32)))
  (memory 2)
  (data (i32.const 0) "\0a")
  (data (i32.const 131071) "\0c")
  (table funcref (elem $seven))
  (func $seven (result i32) (i32.const 7))
  (func (export "catch") (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $e $h) (call $throw (local.get 0)))
      (i32.const -1)
      (return))
    (i32.shl (i32.const 8))
    (i32.add (i32.load8_u (i32.const 0)))
    (i32.shl (i32.const 8))
    (i32.add (i32.load8_u (i32.const 131071)))
    (i32.shl (i32.const 8))
    (i32.add (call_indirect (result i32) (i32.const 0))))
))" };
    for (auto const mode: Modes)
    {
        INFO("mode " << static_cast<int>(mode));
        auto thrower = compiled(moduleOf(Thrower), mode);
        auto const& own = thrower->store().moduleInstance(thrower->context().moduleInstance);
        using isoline::runtime::ExternValue;
        auto const catcher = thrower->instantiateBeside(
            moduleOf(Catcher),
            { ExternValue { .kind = isoline::binary::ExternKind::Func, .address = own.functions[1] },
              ExternValue { .kind = isoline::binary::ExternKind::Tag, .address = own.tags[0] } });
        REQUIRE(catcher.has_value());
        // The catcher's functions: the import, $seven, then "catch".
        auto const result = thrower->invoke((*catcher)[2], std::vector<Value> { I32 { 1 } });
        CHECK(result == resultsOf({ I32 { (0x0bU << 24) | (0x0aU << 16) | (0x0cU << 8) | 7U } }));
    }
}

TEST_CASE("X86_64Exceptions.catchToALoopPolls")
{
    // A catch whose label is a loop's goes round it again: its pad polls LoopBackEdge first, as the
    // reference's branch to that label does, so each site polls as often as the reference's.
    constexpr auto Wat = std::string_view { R"((module
  (tag $e (param i32))
  (func $thrower (param i32) (throw $e (local.get 0)))
  (func (param i32) (result i32) (local $sum i32)
    (i32.const 0)
    (loop $again (param i32)
      (local.set $sum (i32.add (local.get $sum)))
      (if (i32.eqz (local.get 0)) (then (return (local.get $sum))))
      (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
      (try_table (catch $e $again) (call $thrower (local.get 0))))
    (i32.const -1))
))" };
    auto const module = moduleOf(Wat);
    for (auto const mode: Modes)
    {
        INFO("mode " << static_cast<int>(mode));
        auto polls = isoline::runtime::testing::PollCounter {};
        auto instance = compiled(module, mode, InstanceOptions { .observer = &polls });
        auto const arguments = std::vector<Value> { I32 { 6 } };
        auto const outcome = instance->call(1, arguments);
        auto referencePolls = isoline::runtime::testing::PollCounter {};
        auto const reference =
            runReference(module, 1, arguments, InstanceOptions { .observer = &referencePolls });
        CHECK(outcome == reference.outcome);
        CHECK(outcome == resultsOf({ I32 { 5 + 4 + 3 + 2 + 1 } }));
        CHECK(polls.count(isoline::runtime::PollSite::LoopBackEdge) >= 6);
        for (auto const& row: isoline::runtime::PollSiteTable)
        {
            INFO(row.name);
            CHECK(polls.count(row.site) == referencePolls.count(row.site));
        }
    }
}

TEST_CASE("X86_64Exceptions.catchRestoresTheCatchersCallers")
{
    // #71's review focus 5: the catching frame's callers get their registers back intact. $outer keeps eight
    // values live across its call of $catcher, which the allocator keeps in the internal convention's
    // callee-saved registers; $catcher catches what $clobber throws after it wrote every register it could.
    // The frames the catch left never restored what they saved, so only the catching frame's own saves,
    // every callee-saved register (its call with exception edges clobbers them all), give them back. Called
    // through a thunk that fills the host convention's preserved registers with sentinels, which must hold
    // them afterwards too.
    constexpr auto Wat = std::string_view { R"((module
  (tag $e (param i64))
  (func $clobber (param i64)
    (local $a i64) (local $b i64) (local $c i64) (local $d i64) (local $f i64) (local $g i64)
    (local $h i64) (local $i i64) (local $j i64) (local $k i64)
    (local.set $a (i64.mul (local.get 0) (i64.const 3)))
    (local.set $b (i64.add (local.get $a) (i64.const 5)))
    (local.set $c (i64.mul (local.get $b) (local.get $a)))
    (local.set $d (i64.xor (local.get $c) (local.get $b)))
    (local.set $f (i64.add (local.get $d) (local.get $c)))
    (local.set $g (i64.sub (local.get $f) (local.get $a)))
    (local.set $h (i64.mul (local.get $g) (local.get $d)))
    (local.set $i (i64.or (local.get $h) (local.get $b)))
    (local.set $j (i64.add (local.get $i) (local.get $f)))
    (local.set $k (i64.xor (local.get $j) (local.get $g)))
    (throw $e (i64.add (i64.add (i64.add (local.get $a) (local.get $b)) (i64.add (local.get $c) (local.get $d)))
                       (i64.add (i64.add (local.get $f) (local.get $g))
                                (i64.add (i64.add (local.get $h) (local.get $i))
                                         (i64.add (local.get $j) (local.get $k)))))))
  (func $catcher (param i64) (result i64)
    (block $h (result i64)
      (try_table (catch $e $h) (call $clobber (local.get 0)))
      (i64.const -1)))
  (func (param i64) (result i64)
    (local $a i64) (local $b i64) (local $c i64) (local $d i64) (local $f i64) (local $g i64)
    (local $h i64) (local $i i64)
    (local.set $a (i64.add (local.get 0) (i64.const 1)))
    (local.set $b (i64.add (local.get 0) (i64.const 2)))
    (local.set $c (i64.add (local.get 0) (i64.const 3)))
    (local.set $d (i64.add (local.get 0) (i64.const 4)))
    (local.set $f (i64.add (local.get 0) (i64.const 5)))
    (local.set $g (i64.add (local.get 0) (i64.const 6)))
    (local.set $h (i64.add (local.get 0) (i64.const 7)))
    (local.set $i (i64.add (local.get 0) (i64.const 8)))
    (drop (call $catcher (local.get 0)))
    (i64.add (i64.add (i64.add (local.get $a) (local.get $b)) (i64.add (local.get $c) (local.get $d)))
             (i64.add (i64.add (local.get $f) (local.get $g)) (i64.add (local.get $h) (local.get $i)))))
))" };
    auto const module = moduleOf(Wat);
    for (auto const mode: Modes)
    {
        INFO("mode " << static_cast<int>(mode));
        auto instance = compiled(module, mode);
        auto const arguments = std::vector<Value> { I64 { 1000 } };
        auto const expected = resultsOf({ I64 { (8 * 1000) + 36 } });
        CHECK(instance->call(2, arguments) == expected);
        CHECK(runReference(module, 2, arguments).outcome == expected);
        auto thunk = isoline::execution::testing::SentinelThunk { instance->code().trampoline() };
        CHECK(instance->callThrough(thunk.entry(), 2, arguments) == expected);
        thunk.checkRestored();
    }
}

TEST_CASE("X86_64Exceptions.shadowStackPopsPhysicalFrames", "[shadow-stack]")
{
    // Under CET's shadow stack: every catch pops exactly the native frames it left, a host tail call's
    // Discarded one among them (its frame still in place, its Wasm frame released before the call), so that
    // the catching frame's ret, and every one after it, meets its own entry. A wrong count ends the process
    // at the next ret (#CP).
    isoline::execution::testing::requireShadowStacks();
    constexpr auto Wat = std::string_view { R"((module
  (import "host" "tag" (tag $t (param i32)))
  (import "host" "throws" (func $throws (param i32)))
  (tag $e (param i32))
  (func $tail (param i32) (return_call $throws (local.get 0)))
  (func $recurse (param i32)
    (if (i32.eqz (local.get 0)) (then (throw $e (i32.const 7))))
    (call $recurse (i32.sub (local.get 0) (i32.const 1))))
  (func (param i32) (result i32)
    (block $h (result i32)
      (try_table (catch $t $h) (call $tail (local.get 0)))
      (i32.const -1)
      (return))
    (block $g (result i32)
      (try_table (catch $e $g) (call $recurse (local.get 0)))
      (i32.const -1)
      (return))
    (i32.add))
))" };
    auto tag = isoline::runtime::TagAddr {};
    auto options = InstanceOptions {};
    options.imports = [&](isoline::runtime::Store& store) {
        tag = store
                  .addTag(store.internType(
                      isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} }))
                  .value();
        auto const address = store.addHostFunction(
            isoline::binary::FuncType { .params = { isoline::binary::I32 }, .results = {} },
            isoline::runtime::makeHostFunction(
                [&](isoline::runtime::HostContext& context,
                    std::span<Value const> arguments,
                    std::span<Value> /*results*/) noexcept -> std::expected<void, Abrupt> {
                    auto const exception = context.addException(tag, std::vector<Value> { arguments[0] });
                    if (!exception)
                        return std::unexpected { exception.error() };
                    return std::unexpected { Abrupt { Thrown { .exception = *exception } } };
                }));
        REQUIRE(address.has_value());
        return std::vector {
            isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Tag, .address = tag },
            isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func, .address = *address }
        };
    };
    auto const module = moduleOf(Wat);
    for (auto const mode: Modes)
    {
        auto instance = compiled(module, mode, options);
        for (auto const depth: { 0U, 1U, 2U, 50U, 300U })
        {
            INFO("depth " << depth);
            auto const arguments = std::vector<Value> { I32 { depth } };
            CHECK(instance->call(2, arguments) == resultsOf({ I32 { depth + 7 } }));
            CHECK(instance->call(2, arguments) == runReference(module, 2, arguments, options).outcome);
        }
    }
}
