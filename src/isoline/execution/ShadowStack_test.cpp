// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
#include <functional>
#include <map>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Disassembler.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/FaultHandlerAccess.hpp>
#include <isoline/execution/testing/SentinelThunk.hpp>
#include <isoline/execution/testing/ShadowStacks.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace x64 = isoline::compiler::x86_64;

using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::TargetDescription;
using isoline::execution::FaultHandler;
using isoline::execution::FaultHandlerConfig;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::FaultHandlerAccess;
using isoline::execution::testing::guardConfig;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::moduleOf;
using isoline::runtime::Abrupt;
using isoline::runtime::HostContext;
using isoline::runtime::I32;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

constexpr auto Deterministic = isoline::runtime::ExecutionMode::Deterministic;

/// endbr64: the landing pad of every indirect target.
constexpr auto Endbr64 = std::to_array<std::byte>(
    { std::byte { 0xf3 }, std::byte { 0x0f }, std::byte { 0x1e }, std::byte { 0xfa } });

/// x86-64's shadow-stack row.
constexpr auto const& CetRow =
    isoline::compiler::machine::shadowStackRow(isoline::compiler::machine::Architecture::X64);

/// Skips the calling [shadow-stack] case unless this process runs on a shadow stack, or fails it where it
/// could and should (execution/testing/ShadowStacks.hpp).
void requireShadowStacks()
{
    auto const status = isoline::platform::makeSystemShadowStackStatus();
    auto const decision = isoline::execution::testing::shadowStackDecisionOf(
        *status, isoline::execution::testing::ThisShadowStackBuild);
    if (decision.action == isoline::execution::testing::ShadowStackCase::Skips)
        SKIP(decision.reason);
    if (decision.action == isoline::execution::testing::ShadowStackCase::Fails)
        FAIL(decision.reason);
}

/// One instruction decoded at an offset.
struct Decoded
{
    uint64_t offset = 0;                    ///< Where it starts.
    uint64_t end = 0;                       ///< Where the next one starts.
    x64::DecodedInstruction instruction {}; ///< It.
    std::string text {};                    ///< Its text.
};

/// The instructions of @p bytes from @p offset on, until the end or the first undecodable byte.
[[nodiscard]] std::vector<Decoded> decodedFrom(std::span<uint8_t const> bytes, uint64_t offset)
{
    auto decoded = std::vector<Decoded> {};
    while (offset < bytes.size())
    {
        auto const instruction = x64::decodeInstruction(bytes.subspan(offset));
        if (!instruction)
            break;
        decoded.push_back(Decoded { .offset = offset,
                                    .end = offset + instruction->length,
                                    .instruction = *instruction,
                                    .text = x64::textOf(*instruction) });
        offset += instruction->length;
    }
    return decoded;
}

/// Whether @p decoded starts with @p sequence, a ShadowStackRow sequence (compiler/machine/ShadowStack.hpp):
/// each line's text, a branch's mnemonic and target by its label instead (`.done` past the sequence).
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
        auto const& at = decoded[static_cast<std::size_t>(index)];
        UNSCOPED_INFO("at " << at.offset << ": " << at.text << ", expected " << line);
        auto const space = line.find(' ');
        auto const operand = line.substr(space + 1);
        if (!operand.starts_with('.'))
        {
            if (at.text != line)
                return false;
            continue;
        }
        auto const label = labels.find(operand);
        if (label == labels.end() || !at.text.starts_with(line.substr(0, space + 1))
            || at.end + static_cast<uint64_t>(at.instruction.relative) != label->second)
            return false;
    }
    return true;
}

/// The first decoded instruction whose text starts with @p prefix, by index; none if none does.
[[nodiscard]] std::optional<std::size_t> firstStartingWith(std::span<Decoded const> decoded,
                                                           std::string_view prefix)
{
    auto const found = std::ranges::find_if(
        decoded, [&](Decoded const& instruction) { return instruction.text.starts_with(prefix); });
    if (found == decoded.end())
        return std::nullopt;
    return static_cast<std::size_t>(found - decoded.begin());
}

/// A trampoline of @p abi's x86-64 target, emitted alone, and its trap exit's offset.
struct EmittedTrampoline
{
    std::vector<uint8_t> bytes; ///< Its code.
    uint64_t trapExit = 0;      ///< Where its trap exit starts.
};

[[nodiscard]] EmittedTrampoline trampolineOf(OperatingSystemAbi abi)
{
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto const target = x64::X64Target::create(
        TargetDescription { .architecture = isoline::compiler::machine::Architecture::X64, .abi = abi });
    REQUIRE(target.has_value());
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto const trapExit = buffer.createLabel();
    target->emitEntryTrampoline(buffer, trapExit);
    auto const offset = buffer.labelOffset(trapExit);
    REQUIRE(offset.has_value());
    // The branches' displacements, which the buffer fills in once every label is bound.
    REQUIRE(buffer.resolve().has_value());
    return EmittedTrampoline { .bytes = { buffer.bytes().begin(), buffer.bytes().end() },
                               .trapExit = *offset };
}

/// Whether a memory operand addresses the trampoline's own frame: rsp or rbp, no index.
[[nodiscard]] bool addressesTheFrame(isoline::compiler::machine::MemoryOperand const& memory)
{
    return memory.index.kind != isoline::compiler::machine::RegisterKind::Physical
           && (memory.base == isoline::compiler::machine::RegisterName::of(x64::physical(x64::Gpr::Rsp))
               || memory.base == isoline::compiler::machine::RegisterName::of(x64::physical(x64::Gpr::Rbp)));
}

/// A module whose one function takes no arguments: what a shim is called through (its adapter).
constexpr auto ShimModule = std::string_view { "(module (func))" };

/// What a shim run saw: the trampoline's status and the slot's word.
struct ShimRun
{
    uint32_t status = 0;    ///< The trampoline's EntryStatus.
    uint64_t savedWord = 0; ///< The word in the trampoline's SavedShadowStackPointer slot.
};

/// What a slot shim does to the trampoline's slot before it jumps to the trap exit.
enum class SlotShim : uint8_t
{
    Keeps,      ///< It leaves the slot as the trampoline saved it.
    Overwrites, ///< It stores StaleSavedPointer there and StaleRcx in rcx: a process whose shadow stack was
                ///< on at the save and is off at the trap exit (glibc's permissive mode, on a dlopen of an
                ///< unmarked object inside a host call), whose rdsspq leaves rcx as it was.
};

/// A shadow-stack pointer the trampoline could have saved: non-zero, 8-aligned, far above any current one.
constexpr auto StaleSavedPointer = int64_t { 0x7fff'ffff'f000 };

/// What rcx holds at the trap exit, as a no-op rdsspq would leave it: non-zero and below StaleSavedPointer,
/// so that an unwind reading it would count entries to pop.
constexpr auto StaleRcx = int64_t { 0x1000 };

/// Runs a hand-encoded function through the trampoline of ShimModule: it copies the trampoline's slot
/// (SavedShadowStackPointerOffset above ExecutionState::entryStackPointer) into the first cell, does what
/// @p shim says to it, and jumps to the trap exit, two calls (the trampoline's of the adapter, the adapter's
/// of it) above the saved pointer.
[[nodiscard]] ShimRun runSlotShim(SlotShim shim = SlotShim::Keeps)
{
    auto created = CompiledInstance::create(moduleOf(ShimModule), hostConfig(Deterministic, {}));
    REQUIRE(created.has_value());
    auto const& code = (*created)->code();
    auto const trapExit = reinterpret_cast<std::uintptr_t>(code.at(code.compiled().trapExitOffset));
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto buffer = isoline::compiler::machine::CodeBuffer { arena };
    auto assembler = x64::Assembler { buffer, {}, nullptr };
    auto const r11 = x64::physicalOperand(x64::Gpr::R11);
    auto const rax = x64::physicalOperand(x64::Gpr::Rax);
    auto const rcx = x64::physicalOperand(x64::Gpr::Rcx);
    auto const entryStackPointer = static_cast<int64_t>(
        isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::EntryStackPointer).offset);
    auto const slot = x64::at(x64::Gpr::R11, isoline::compiler::machine::SavedShadowStackPointerOffset);
    assembler.emit(x64::Mnemonic::Mov64RM, { r11, x64::at(x64::Gpr::R15, entryStackPointer) });
    assembler.emit(x64::Mnemonic::Mov64RM, { rax, slot });
    // The adapter keeps the cells in r10 up to its call.
    assembler.emit(x64::Mnemonic::Mov64MR, { x64::at(x64::Gpr::R10, 0), rax });
    if (shim == SlotShim::Overwrites)
    {
        assembler.emit(x64::Mnemonic::Mov64RI, { rax, x64::immediate(StaleSavedPointer) });
        assembler.emit(x64::Mnemonic::Mov64MR, { slot, rax });
        assembler.emit(x64::Mnemonic::Mov64RI, { rcx, x64::immediate(StaleRcx) });
    }
    assembler.emit(x64::Mnemonic::Mov64RI, { r11, x64::immediate(static_cast<int64_t>(trapExit)) });
    assembler.emit(x64::Mnemonic::Jmp64R, { r11 });
    REQUIRE_FALSE(assembler.failure().has_value());
    auto sealed = isoline::execution::testing::systemCodeMemory().seal(
        isoline::execution::SealRequest { .code = std::as_bytes(buffer.bytes()) });
    REQUIRE(sealed.has_value());
    auto values = std::vector<isoline::runtime::RawValue>(1);
    auto state = isoline::compiler::ExecutionState {};
    auto const context = isoline::compiler::InstanceContext {};
    auto const status =
        code.trampoline()(&state, &context, code.adapter(0), (*sealed)->code().data(), values.data());
    return ShimRun { .status = status, .savedWord = values[0].words[0] };
}

/// How a host function ends.
using HostOutcome = std::expected<void, Abrupt>;

/// The trap @p outcome ended with; none for a value.
template <typename Outcome>
[[nodiscard]] std::optional<TrapCode> trapOf(Outcome const& outcome)
{
    if (outcome.has_value())
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&outcome.error());
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

/// $deep recurses @p depth deep and ends in unreachable; $ok returns 7.
constexpr auto DeepTrapModule = std::string_view { R"((module
  (func $deep (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $deep (i32.sub (local.get 0) (i32.const 1))))
      (else unreachable)))
  (func $ok (result i32) (i32.const 7)))
)" };

} // namespace

TEST_CASE("Encoder.cetRowsMatchTheOracle")
{
    // The CET rows' bytes are what llvm-mc reads as their intended text: their lines of the cached agreement
    // (tests/encoding/x86_64.golden, which Encoder.matchesTheCachedAgreement checks every sample against).
    auto stream = std::ifstream { ISOLINE_SOURCE_DIR "/tests/encoding/x86_64.golden" };
    REQUIRE(stream.good());
    auto golden = std::vector<std::string> {};
    for (auto line = std::string {}; std::getline(stream, line);)
        golden.push_back(line);
    for (auto const expected: { std::string_view { "f3 0f 1e fa\tendbr64\tEndbr64" },
                                std::string_view { "f3 48 0f 1e c8\trdsspq rax\tRdsspq" },
                                std::string_view { "f3 48 0f ae e9\tincsspq rcx\tIncsspq" },
                                std::string_view { "3e ff e0\tnotrack jmp rax\tNotrackJmp" } })
    {
        CAPTURE(expected);
        CHECK(std::ranges::contains(golden, expected));
    }
}

TEST_CASE("ShadowStack.rowsAreFoundByArchitecture")
{
    for (auto const& row: isoline::compiler::machine::ShadowStackTable)
    {
        CAPTURE(std::to_underlying(row.architecture));
        CHECK(&isoline::compiler::machine::shadowStackRow(row.architecture) == &row);
    }
}

TEST_CASE("Trampoline.savesTheShadowStackPointerInItsFrame")
{
    // The save, after the frame is built and before the parameters reach their registers: the pointer read
    // once into the frame's lowest word, which the adapter's call leaves where entryStackPointer records it.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(static_cast<int>(abi));
        auto const trampoline = trampolineOf(abi);
        auto const decoded = decodedFrom(trampoline.bytes, 0);
        REQUIRE_FALSE(decoded.empty());
        CHECK(decoded.front().text == "endbr64");
        auto const save = firstStartingWith(decoded, CetRow.save.front());
        REQUIRE(save.has_value());
        CHECK(startsWithSequence(std::span { decoded }.subspan(*save), CetRow.save));
        auto const executionRegister = firstStartingWith(decoded, "mov r15, ");
        auto const recorded = std::ranges::find_if(decoded, [](Decoded const& instruction) {
            return instruction.text.starts_with("mov qword ptr [r15 + ")
                   && instruction.text.ends_with("], rsp");
        });
        auto const call = firstStartingWith(decoded, "call ");
        REQUIRE(executionRegister.has_value());
        REQUIRE(call.has_value());
        CHECK(*save < *executionRegister);
        // entryStackPointer is recorded from rsp as the save left it: no push or allocation in between.
        REQUIRE(recorded != decoded.end());
        auto const recordedAt = static_cast<std::size_t>(std::ranges::distance(decoded.begin(), recorded));
        CHECK(recordedAt < *call);
        for (auto const& between: std::span { decoded }.subspan(*save, *call - *save))
            CHECK_FALSE((between.text.starts_with("push ") || between.text.starts_with("sub rsp")));
        // Every frame-building instruction lies before it: the frame pointer, and each XMM save.
        auto const framePointer = firstStartingWith(decoded, "lea rbp, [rsp");
        REQUIRE(framePointer.has_value());
        CHECK(*framePointer < *save);
        for (auto const [index, instruction]: core::views::enumerate(decoded))
            if (instruction.text.starts_with("movaps xmmword ptr [rsp"))
                CHECK(static_cast<std::size_t>(index) < *save);
    }
}

TEST_CASE("Trampoline.trapExitUnwindsTheShadowStack")
{
    // The trap exit: its landing pad, rbp and rsp back from entryStackPointer (as P5's), then the unwind,
    // whose every branch leaves for the status and the restores.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(static_cast<int>(abi));
        auto const trampoline = trampolineOf(abi);
        auto const decoded = decodedFrom(trampoline.bytes, trampoline.trapExit);
        REQUIRE(decoded.size() > 4 + CetRow.unwind.size());
        CHECK(decoded[0].text == "endbr64");
        CHECK(decoded[1].text.starts_with("mov r11, qword ptr [r15 + "));
        CHECK(decoded[2].text.starts_with("lea rbp, [r11 + "));
        CHECK(decoded[3].text == "mov rsp, r11");
        CHECK(startsWithSequence(std::span { decoded }.subspan(4), CetRow.unwind));
        auto const after = 4 + CetRow.unwind.size();
        CHECK(decoded[after].text
              == std::format("mov eax, {}", std::to_underlying(isoline::compiler::EntryStatus::Pending)));
        CHECK(decoded[after + 1].text.starts_with("jmp "));
    }
}

TEST_CASE("Trampoline.faultResumesAtTheCallsReturnSite")
{
    // ExecutionState::faultResume is recorded as the return address of the adapter's call, which the shadow
    // stack holds while generated code runs (Windows admits no other continuation under enforced CET), and
    // that site leaves through the trap exit when a trap is pending, else returns as before.
    auto const faultResume =
        std::format("mov qword ptr [r15 + {}], rcx",
                    isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::FaultResume).offset);
    auto const pendingKind =
        std::format("cmp byte ptr [r15 + {}], {}",
                    isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::Pending).offset
                        + isoline::compiler::layoutOf(isoline::compiler::PendingAbruptField::Kind).offset,
                    std::to_underlying(isoline::compiler::PendingKind::None));
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(static_cast<int>(abi));
        auto const trampoline = trampolineOf(abi);
        auto const decoded = decodedFrom(trampoline.bytes, 0);
        auto const address = firstStartingWith(decoded, "lea rcx, [rip");
        auto const call = firstStartingWith(decoded, "call rax");
        REQUIRE(address.has_value());
        REQUIRE(call.has_value());
        REQUIRE(*address + 1 < *call);
        REQUIRE(*call + 3 < decoded.size());
        CHECK(decoded[*address + 1].text == faultResume);
        auto const& lea = decoded[*address];
        CHECK(lea.end + static_cast<uint64_t>(lea.instruction.relative) == decoded[*call].end);
        CHECK(decoded[*call + 1].text == pendingKind);
        auto const& leave = decoded[*call + 2];
        CHECK(leave.text.starts_with("jne "));
        CHECK(leave.end + static_cast<uint64_t>(leave.instruction.relative) == trampoline.trapExit);
        CHECK(decoded[*call + 3].text == "xor eax, eax");
    }
}

TEST_CASE("Trampoline.neverWritesThroughTheCallersExecutionRegister")
{
    // Until the trampoline loads r15 with its execution state, r15 is the caller's: every memory operand
    // before that addresses the trampoline's own frame (rsp or rbp), the shadow-stack save's store included.
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(static_cast<int>(abi));
        auto const trampoline = trampolineOf(abi);
        auto const decoded = decodedFrom(trampoline.bytes, 0);
        auto const executionRegister = firstStartingWith(decoded, "mov r15, ");
        REQUIRE(executionRegister.has_value());
        for (auto const& instruction: std::span { decoded }.first(*executionRegister))
            for (auto const& operand: instruction.instruction.explicitOperands())
                if (auto const* memory = std::get_if<isoline::compiler::machine::MemoryOperand>(&operand))
                {
                    CAPTURE(instruction.text);
                    CHECK(addressesTheFrame(*memory));
                }
    }
    // Executed: the thunk's r15 sentinel is no address at all (non-canonical), so a store through it faults;
    // the trampoline runs from it, returns, and gives it back.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    auto const r15 = isoline::execution::testing::sentinelOf(x64::physical(x64::Gpr::R15));
    auto const upper = r15 >> 47U;
    CHECK((upper != 0 && upper != 0x1'ffffU));
    auto created = CompiledInstance::create(moduleOf(DeepTrapModule), hostConfig(Deterministic, {}));
    REQUIRE(created.has_value());
    auto thunk = isoline::execution::testing::SentinelThunk { (*created)->code().trampoline() };
    auto const called = (*created)->callThrough(thunk.entry(), 1, {});
    CHECK(called == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { .bits = 7 } } });
    thunk.checkRestored();
}

TEST_CASE("ShadowStack.offIsANoOp")
{
    // Without shadow stacks the read gives 0, the slot holds it, and the trap exit skips the unwind: incsspq,
    // which faults where shadow stacks are off, never runs.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    if (isoline::platform::makeSystemShadowStackStatus()->enforcement()
        == isoline::platform::ShadowStackEnforcement::Enforced)
        SKIP("this process runs on a shadow stack: ShadowStack.trapExitPopsToTheSavedPointer covers it");
    auto const run = runSlotShim();
    CHECK(run.savedWord == 0);
    CHECK(run.status == std::to_underlying(isoline::compiler::EntryStatus::Pending));
}

TEST_CASE("ShadowStack.offSinceTheSaveIsANoOp")
{
    // Shadow stacks on at the save and off at the trap exit: the slot holds a pointer, rdsspq is a no-op and
    // would leave rcx as the code left it (StaleRcx), so the unwind clears rcx before the read and leaves on
    // a 0 pointer: incsspq, which faults where shadow stacks are off (SIGILL), never runs.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    if (isoline::platform::makeSystemShadowStackStatus()->enforcement()
        == isoline::platform::ShadowStackEnforcement::Enforced)
        SKIP("this process runs on a shadow stack, which glibc locks on: it cannot turn it off since the "
             "save");
    auto const run = runSlotShim(SlotShim::Overwrites);
    CHECK(run.savedWord == 0);
    CHECK(run.status == std::to_underlying(isoline::compiler::EntryStatus::Pending));
}

TEST_CASE("ShadowStack.trapExitPopsToTheSavedPointer", "[shadow-stack]")
{
    // On a shadow stack: the slot holds the pointer the trampoline read (a return address's slot, 8-aligned),
    // and a jump into the trap exit two calls deep pops both before the trampoline's ret, which matches.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    requireShadowStacks();
    auto const run = runSlotShim();
    CHECK(run.savedWord != 0);
    CHECK(run.savedWord % CetRow.entryBytes == 0);
    CHECK(run.status == std::to_underlying(isoline::compiler::EntryStatus::Pending));
}

TEST_CASE("ShadowStack.trapUnwindsTheShadowStack", "[shadow-stack]")
{
    // 200 and 300 compiled frames deep, unreachable: the trap exit pops every return address above the saved
    // pointer (the 300-deep run more than one incsspq's 255, so the loop pops twice; 200 with the adapter's
    // stays within one), the trampoline's ret matches, the process lives (a mismatch is #CP, SIGSEGV), and
    // the instance runs on, trapping alike again.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    requireShadowStacks();
    auto created = CompiledInstance::create(moduleOf(DeepTrapModule), hostConfig(Deterministic, {}));
    REQUIRE(created.has_value());
    for (auto const depth: { uint32_t { 200 }, uint32_t { 300 }, uint32_t { 0 } })
    {
        CAPTURE(depth);
        CHECK(trapOf((*created)->call(0, std::vector<Value> { I32 { .bits = depth } }))
              == TrapCode::Unreachable);
        CHECK((*created)->call(1, {})
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { .bits = 7 } } });
    }
}

TEST_CASE("ShadowStack.faultTrapUnwindsTheShadowStack", "[shadow-stack]")
{
    // A trap that is a fault, not a jump: 200 frames deep, an out-of-bounds load of guard-page code (Wasmtime
    // parity: no check, the access lands in the guard) faults, and the fault handler's return resumes at the
    // trampoline's return site (ExecutionState::faultResume), which leaves through the trap exit. Linux's
    // sigreturn brings back the shadow stack as deep as the fault left it; Windows' NtContinue admits the
    // site because the shadow stack holds it, and pops past it. The exit pops whatever is left back to the
    // saved pointer, the trampoline's ret matches, and the instance runs on.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    requireShadowStacks();
    constexpr auto DeepFaultModule = std::string_view { R"((module
  (memory 1)
  (func $deep (param i32 i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $deep (i32.sub (local.get 0) (i32.const 1)) (local.get 1)))
      (else (i32.load (local.get 1)))))
  (func $ok (result i32) (i32.const 7)))
)" };
    constexpr auto MemoryCap = uint64_t { 16 } << 16;
    auto handler = FaultHandler::install(FaultHandlerConfig {}, isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto options = isoline::execution::testing::InstanceOptions { .faultHandler = *handler };
    options.limits.maxMemoryBytes = MemoryCap;
    auto const layout = isoline::runtime::layoutOf(isoline::runtime::LayoutRow::WasmtimeParity,
                                                   MemoryCap,
                                                   isoline::platform::SystemVirtualMemory {}.pageSize());
    auto created = CompiledInstance::create(
        moduleOf(DeepFaultModule), guardConfig(Deterministic, layout), std::move(options));
    REQUIRE(created.has_value());
    for (auto const depth: { uint32_t { 200 }, uint32_t { 300 }, uint32_t { 0 } })
    {
        CAPTURE(depth);
        auto const faultsBefore = FaultHandlerAccess::convertedFaults(**handler);
        CHECK(
            trapOf((*created)->call(0, std::vector<Value> { I32 { .bits = depth }, I32 { .bits = 65'536 } }))
            == TrapCode::OutOfBoundsMemoryAccess);
        CHECK(FaultHandlerAccess::convertedFaults(**handler) == faultsBefore + 1);
        CHECK((*created)->call(1, {})
              == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { .bits = 7 } } });
    }
}

TEST_CASE("ShadowStack.nestedTrapRestoresTheOuterEntry", "[shadow-stack]")
{
    // A → host → B traps deep; the host absorbs it and returns; A then traps itself. Each trampoline frame
    // holds its own saved pointer, so the inner trap exit pops back to B's entry and the outer one to A's:
    // both balanced, twice over.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    requireShadowStacks();
    constexpr auto Nesting = std::string_view { R"((module
  (import "host" "f" (func $nested))
  (func $a (call $nested) unreachable)
  (func $b (drop (call $deep (i32.const 100))))
  (func $deep (param i32) (result i32)
    (if (result i32) (local.get 0)
      (then (call $deep (i32.sub (local.get 0) (i32.const 1))))
      (else unreachable)))
  (func $ok (result i32) (i32.const 7)))
)" };
    auto nestedTraps = std::vector<std::optional<TrapCode>> {};
    auto const imports = [&nestedTraps](isoline::runtime::Store& store) {
        auto const address = store.addHostFunction(
            isoline::binary::FuncType {},
            isoline::runtime::makeHostFunction(
                [&nestedTraps](HostContext& context,
                               std::span<Value const> /*arguments*/,
                               std::span<Value> /*results*/) noexcept -> HostOutcome {
                    auto const& caller = context.store().moduleInstance(*context.callerInstance());
                    nestedTraps.push_back(trapOf(context.invoke(caller.functions[2], {}, {})));
                    return {};
                }));
        REQUIRE(address.has_value());
        return std::vector { isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                             .address = *address } };
    };
    auto created =
        CompiledInstance::create(moduleOf(Nesting),
                                 hostConfig(Deterministic, {}),
                                 isoline::execution::testing::InstanceOptions { .imports = imports });
    REQUIRE(created.has_value());
    for ([[maybe_unused]] auto const attempt: { 1, 2 })
        CHECK(trapOf((*created)->call(0, {})) == TrapCode::Unreachable);
    CHECK(nestedTraps == std::vector<std::optional<TrapCode>>(2, TrapCode::Unreachable));
    CHECK((*created)->call(3, {})
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { .bits = 7 } } });
}

TEST_CASE("Lowering.landingPadsAtEveryIndirectTarget")
{
    // Every address reached indirectly starts with endbr64 (IBT's landing pad, a NOP where IBT is off): the
    // trampoline, the trap exit, each adapter and each function (a call_indirect target). A br_table jumps
    // through its table with notrack jmp, so its targets carry none. The code runs.
    if (!hostRunsCompiledCode())
        SKIP("the code is x86-64's");
    constexpr auto Indirect = std::string_view { R"((module
  (type $t (func (param i32) (result i32)))
  (table 2 funcref)
  (elem (i32.const 0) $a $b)
  (func $a (type $t) (local.get 0))
  (func $b (type $t) (i32.add (local.get 0) (i32.const 1)))
  (func $dispatch (param i32) (result i32) (call_indirect (type $t) (local.get 0) (local.get 0)))
  (func $switch (param i32) (result i32)
    (block (block (block (block (br_table 0 1 2 3 (local.get 0)))
      (return (i32.const 10))) (return (i32.const 11))) (return (i32.const 12)))
    (i32.const 13)))
)" };
    auto created = CompiledInstance::create(moduleOf(Indirect), hostConfig(Deterministic, {}));
    REQUIRE(created.has_value());
    auto const& compiled = (*created)->code().compiled();
    auto const startsWithPad = [&](uint32_t offset) {
        return std::ranges::equal(std::span { compiled.code }.subspan(offset, Endbr64.size()), Endbr64);
    };
    CHECK(startsWithPad(compiled.trampolineOffset));
    CHECK(startsWithPad(compiled.trapExitOffset));
    for (auto const [index, offset]: core::views::enumerate(compiled.functionOffsets))
    {
        CAPTURE(index);
        CHECK(startsWithPad(offset));
        CHECK(startsWithPad(compiled.adapterOffsets[static_cast<std::size_t>(index)]));
    }
    // $switch's instructions, up to the trampoline, its jump table (a data range) skipped.
    auto const bytes =
        std::span { reinterpret_cast<uint8_t const*>(compiled.code.data()), compiled.code.size() };
    auto mnemonics = std::vector<x64::Mnemonic> {};
    auto offset = uint64_t { compiled.functionOffsets[3] };
    while (offset < compiled.trampolineOffset)
    {
        auto const data =
            std::ranges::find_if(compiled.dataRanges, [&](isoline::compiler::CodeRange const& range) {
                return range.offset == offset;
            });
        if (data != compiled.dataRanges.end())
        {
            offset += data->size;
            continue;
        }
        auto const instruction = x64::decodeInstruction(bytes.subspan(offset));
        if (!instruction)
            break; // the pad before the trampoline
        mnemonics.push_back(instruction->mnemonic);
        offset += instruction->length;
    }
    CHECK(std::ranges::count(mnemonics, x64::Mnemonic::NotrackJmp) == 1);
    CHECK(std::ranges::count(mnemonics, x64::Mnemonic::Jmp64R) == 0);
    for (auto const& [selector, expected]:
         { std::pair { 0U, 10U }, std::pair { 1U, 11U }, std::pair { 3U, 13U }, std::pair { 9U, 13U } })
    {
        CAPTURE(selector);
        CHECK(
            (*created)->call(3, std::vector<Value> { I32 { .bits = selector } })
            == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { .bits = expected } } });
    }
    CHECK((*created)->call(2, std::vector<Value> { I32 { .bits = 1 } })
          == std::expected<std::vector<Value>, Abrupt> { std::vector<Value> { I32 { .bits = 2 } } });
}
