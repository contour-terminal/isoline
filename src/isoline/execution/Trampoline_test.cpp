// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/execution/testing/SentinelThunk.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>

namespace x64 = isoline::compiler::x86_64;

using isoline::compiler::EntryTrampoline;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::TargetDescription;
using isoline::execution::SealRequest;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::SentinelThunk;
using isoline::execution::testing::systemCodeMemory;
using isoline::runtime::F32;
using isoline::runtime::F64;
using isoline::runtime::I32;
using isoline::runtime::I64;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

constexpr auto Deterministic = isoline::runtime::ExecutionMode::Deterministic;

/// How a clobbering function leaves, by its code index less 2: a trap in its callee $g, a return through $id,
/// or a memory.fill out of bounds, whose stub returns Pending.
constexpr auto ClobberingExits = std::to_array<std::string_view>({
    "(local.set $a (call $g (local.get $a)))",
    "(local.set $a (call $id (local.get $a)))",
    "(memory.fill (i32.const 65000) (i32.const 0) (i32.const 1000))",
});

/// Functions that keep 16 integers live across a call or a stub, and have 16 floats live at once before it,
/// so that they write rbx, r12, r13 and every XMM register; then each leaves as its ClobberingExits row says.
[[nodiscard]] std::string clobberingModule()
{
    auto text = std::string { "(module\n (memory 1)\n (func $g (param i64) (result i64) unreachable)\n"
                              " (func $id (param i64) (result i64) local.get 0)\n" };
    for (auto const exit: ClobberingExits)
    {
        text += std::format(" (func (param $a i64) (param $b f64) (result i64)\n");
        for (auto const index: std::views::iota(0, 16))
            text += std::format("  (local $i{0} i64) (local $x{0} f64)\n", index);
        for (auto const index: std::views::iota(0, 16))
            text += std::format("  (local.set $i{0} (i64.mul (local.get $a) (i64.const {1})))\n"
                                "  (local.set $x{0} (f64.mul (local.get $b) (f64.const {1})))\n",
                                index,
                                index + 3);
        text += "  (local.set $a (i64.trunc_sat_f64_s ";
        for ([[maybe_unused]] auto const index: std::views::iota(0, 15))
            text += "(f64.add ";
        text += "(local.get $x0)";
        for (auto const index: std::views::iota(1, 16))
            text += std::format(" (local.get $x{}))", index);
        text += std::format("))\n  {}\n  (local.get $a)\n", exit);
        for (auto const index: std::views::iota(0, 16))
            text += std::format("  (local.get $i{}) i64.add\n", index);
        text += " )\n";
    }
    return text + ")\n";
}

/// How a stack recorder returns past the stack arguments the internal convention passed it (callee-pop, P5b
/// Decision D7).
enum class RecorderReturn : uint8_t
{
    /// Its code ends in its return, which pops none: its adapter takes sp back from its frame pointer.
    LeavesArguments,
    /// Its code ends in `ret imm16`'s opcode, the stack-argument bytes it pops to follow (little-endian), as
    /// a compiled function's do: its adapter takes rsp back from rsp (releaseStack()).
    PopsArguments,
};

/// One architecture's function that stores its stack pointer at its entry into a uint64_t and returns: its
/// code before the slot's address, the address (8 bytes, little-endian), and its code after it.
struct StackRecorderRow
{
    isoline::compiler::machine::Architecture architecture; ///< The architecture.
    std::span<std::byte const> beforeAddress;              ///< The code before the address.
    std::span<std::byte const> afterAddress;               ///< The code after it.
    RecorderReturn returns;                                ///< How it returns past its stack arguments.
};

/// x86-64's `mov rax, imm64` (the address follows), then `mov [rax], rsp; ret imm16` (the bytes follow).
constexpr auto X64RecorderBefore = std::to_array<std::byte>({ std::byte { 0x48 }, std::byte { 0xb8 } });
constexpr auto X64RecorderAfter = std::to_array<std::byte>(
    { std::byte { 0x48 }, std::byte { 0x89 }, std::byte { 0x20 }, std::byte { 0xc2 } });

/// arm64's `bti c; ldr x16, #20; mov x17, sp; str x17, [x16]; ret; nop`, little-endian, the address as the
/// literal ldr loads (8-aligned, as the code starts at a 16-byte offset of its mapping).
constexpr auto Arm64RecorderBefore = std::to_array<std::byte>({
    std::byte { 0x5f }, std::byte { 0x24 }, std::byte { 0x03 }, std::byte { 0xd5 }, // bti c
    std::byte { 0xb0 }, std::byte { 0x00 }, std::byte { 0x00 }, std::byte { 0x58 }, // ldr x16, #20
    std::byte { 0xf1 }, std::byte { 0x03 }, std::byte { 0x00 }, std::byte { 0x91 }, // mov x17, sp
    std::byte { 0x11 }, std::byte { 0x02 }, std::byte { 0x00 }, std::byte { 0xf9 }, // str x17, [x16]
    std::byte { 0xc0 }, std::byte { 0x03 }, std::byte { 0x5f }, std::byte { 0xd6 }, // ret
    std::byte { 0x1f }, std::byte { 0x20 }, std::byte { 0x03 }, std::byte { 0xd5 }, // nop
});

/// Every compiled backend's architecture's stack recorder.
constexpr auto StackRecorderTable = std::to_array<StackRecorderRow>({
    { .architecture = isoline::compiler::machine::Architecture::X64,
      .beforeAddress = X64RecorderBefore,
      .afterAddress = X64RecorderAfter,
      .returns = RecorderReturn::PopsArguments },
    { .architecture = isoline::compiler::machine::Architecture::Arm64,
      .beforeAddress = Arm64RecorderBefore,
      .afterAddress = {},
      .returns = RecorderReturn::LeavesArguments },
});

} // namespace

TEST_CASE("Trampoline.trapExitRestoresCalleeSaved")
{
    // Every way out of the trampoline restores every register the host preserves, all 128 bits of an XMM one:
    // a return, the trap exit from a trap site, from a stub that returned Pending, and from an interrupted
    // poll. The thunk is x86-64's; Arm64Trampoline.trapExitRestoresCalleeSaved is arm64's.
    if (!hostRunsCompiledCode()
        || !isoline::execution::testing::hostRuns(isoline::compiler::machine::Architecture::X64))
        SKIP("the sentinel thunk is x86-64 code");
    auto const module = moduleOf(clobberingModule());
    auto const arguments =
        std::vector<Value> { I64 { .bits = 2 }, F64 { .bits = std::bit_cast<uint64_t>(1.5) } };
    SECTION("a trap in a callee, its caller's registers in use")
    {
        auto created = CompiledInstance::create(module, hostConfig(Deterministic, {}));
        REQUIRE(created.has_value());
        auto thunk = SentinelThunk { (*created)->code().trampoline() };
        auto const called = (*created)->callThrough(thunk.entry(), 2, arguments);
        REQUIRE_FALSE(called.has_value());
        CHECK(called.error() == isoline::runtime::Abrupt { Trap { TrapCode::Unreachable } });
        thunk.checkRestored();
    }
    SECTION("a return")
    {
        auto created = CompiledInstance::create(module, hostConfig(Deterministic, {}));
        REQUIRE(created.has_value());
        auto thunk = SentinelThunk { (*created)->code().trampoline() };
        auto const called = (*created)->callThrough(thunk.entry(), 3, arguments);
        REQUIRE(called.has_value());
        // 2·(3 + … + 18), and the floats' sum, 1.5·(3 + … + 18) = 252, through $id.
        CHECK(*called == std::vector<Value> { I64 { .bits = 252 + (2 * 168) } });
        thunk.checkRestored();
    }
    SECTION("a stub that returned Pending: memory.fill out of bounds")
    {
        auto created = CompiledInstance::create(module, hostConfig(Deterministic, {}));
        REQUIRE(created.has_value());
        auto thunk = SentinelThunk { (*created)->code().trampoline() };
        auto const called = (*created)->callThrough(thunk.entry(), 4, arguments);
        REQUIRE_FALSE(called.has_value());
        CHECK(called.error() == isoline::runtime::Abrupt { Trap { TrapCode::OutOfBoundsMemoryAccess } });
        thunk.checkRestored();
    }
    SECTION("an interrupted poll: $id's entry, after its caller wrote its registers")
    {
        // Observed, every poll takes PollSlow; the second FunctionEntry poll ($id's) interrupts the store.
        auto polls = isoline::runtime::testing::PollCounter { isoline::runtime::testing::PollTrigger {
            .site = isoline::runtime::PollSite::FunctionEntry, .ordinal = 2 } };
        auto created =
            CompiledInstance::create(module,
                                     hostConfig(Deterministic, {}),
                                     isoline::execution::testing::InstanceOptions { .observer = &polls });
        REQUIRE(created.has_value());
        polls.interruptAtTrigger((*created)->store().interrupter());
        auto thunk = SentinelThunk { (*created)->code().trampoline() };
        auto const called = (*created)->callThrough(thunk.entry(), 3, arguments);
        REQUIRE_FALSE(called.has_value());
        CHECK(called.error() == isoline::runtime::Abrupt { Trap { TrapCode::Interrupted } });
        thunk.checkRestored();
    }
}

TEST_CASE("Trampoline.savesWhatTheHostPreserves")
{
    // Both host rows, on every host: Microsoft x64 saves xmm6–15 whole and finds its fifth argument on the
    // stack.
    auto arena = std::pmr::monotonic_buffer_resource {};
    auto const countOf = [](std::span<uint8_t const> bytes, std::array<uint8_t, 2> pattern) {
        auto count = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 1 }, bytes.size()))
            if (bytes[index - 1] == pattern[0] && bytes[index] == pattern[1])
                ++count;
        return count;
    };
    struct Row
    {
        OperatingSystemAbi abi;
        std::size_t floatSaves;
    };
    for (auto const& [abi, floatSaves]:
         std::to_array<Row>({ { OperatingSystemAbi::SystemV, 0 }, { OperatingSystemAbi::Windows, 10 } }))
    {
        auto const target = x64::X64Target::create(
            TargetDescription { .architecture = isoline::compiler::machine::Architecture::X64, .abi = abi });
        REQUIRE(target.has_value());
        auto buffer = isoline::compiler::machine::CodeBuffer { arena };
        auto const trapExit = buffer.createLabel();
        target->emitEntryTrampoline(buffer, trapExit);
        CAPTURE(static_cast<int>(abi));
        REQUIRE(buffer.labelOffset(trapExit).has_value());
        CHECK(countOf(buffer.bytes(), { 0x0f, 0x29 }) == floatSaves); // movaps m128, xmm
        CHECK(countOf(buffer.bytes(), { 0x0f, 0x28 }) == floatSaves); // movaps xmm, m128
        CHECK(buffer.bytes().back() != 0xc3);                         // the trap exit's jump comes last
    }
}

TEST_CASE("Trampoline.trapExitSetsTheFramePointerBeforeTheStackPointer")
{
    // The trap exit, past its landing pad, takes the trampoline's frame back from
    // ExecutionState::entryStackPointer: rbp first (from r11), then rsp, so that rbp never points below rsp
    // and, once rbp is the trampoline's frame pointer again, the unwinder recovers the trampoline's caller
    // (rsp first would leave the callee's rbp below it).
    auto arena = std::pmr::monotonic_buffer_resource {};
    for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
    {
        CAPTURE(static_cast<int>(abi));
        auto const target = x64::X64Target::create(
            TargetDescription { .architecture = isoline::compiler::machine::Architecture::X64, .abi = abi });
        REQUIRE(target.has_value());
        auto buffer = isoline::compiler::machine::CodeBuffer { arena };
        auto const trapExit = buffer.createLabel();
        target->emitEntryTrampoline(buffer, trapExit);
        auto const exitOffset = buffer.labelOffset(trapExit);
        REQUIRE(exitOffset.has_value());
        auto const records = buffer.unwindRecords();
        auto const framePointer = std::ranges::find(records,
                                                    isoline::compiler::UnwindOperation::SetFramePointer,
                                                    &isoline::compiler::UnwindRecord::operation);
        REQUIRE(framePointer != records.end());
        auto expected = isoline::compiler::machine::CodeBuffer { arena };
        auto assembler = x64::Assembler { expected, {}, nullptr };
        auto const entryStackPointer = static_cast<int64_t>(
            isoline::compiler::layoutOf(isoline::compiler::ExecutionStateField::EntryStackPointer).offset);
        assembler.emit(x64::Mnemonic::Endbr64, {}); // a fault handler resumes here too
        assembler.emit(x64::Mnemonic::Mov64RM,
                       { x64::physicalOperand(x64::Gpr::R11), x64::at(x64::Gpr::R15, entryStackPointer) });
        assembler.emit(x64::Mnemonic::Lea64RM,
                       { x64::physicalOperand(x64::Gpr::Rbp),
                         x64::at(x64::Gpr::R11, static_cast<int64_t>(framePointer->size)) });
        assembler.emit(x64::Mnemonic::Mov64RR,
                       { x64::physicalOperand(x64::Gpr::Rsp), x64::physicalOperand(x64::Gpr::R11) });
        REQUIRE_FALSE(assembler.failure().has_value());
        REQUIRE(*exitOffset + expected.bytes().size() <= buffer.bytes().size());
        CHECK(std::ranges::equal(buffer.bytes().subspan(*exitOffset, expected.bytes().size()),
                                 expected.bytes()));
    }
}

TEST_CASE("Trampoline.adaptersPassEveryValue")
{
    // More values than the internal convention has registers for, each way, of every type: the adapter's
    // stack arguments, its result area through the hidden pointer, and a Ref's word to and from its cell.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Module = std::string_view { R"((module
  (func (param i64 i64 i64 i64 i64 i64 i64 i64 f64 f64 f64 f64 f64 f64 f64 f64 f64 f64 externref i32 f32 externref)
        (result i64 f64 externref i32 f32 externref i64 f64 i64 f64)
    (local.get 7) (local.get 17) (local.get 21) (local.get 19) (local.get 20)
    (local.get 18) (local.get 0) (local.get 8) (i64.add (local.get 6) (local.get 5)) (local.get 16)))
)" };
    auto created = CompiledInstance::create(moduleOf(Module), hostConfig(Deterministic, {}));
    REQUIRE(created.has_value());
    auto& instance = **created;
    auto arguments = std::vector<Value> {};
    for (auto const index: std::views::iota(uint64_t { 0 }, uint64_t { 8 }))
        arguments.emplace_back(I64 { .bits = 100 + index });
    for (auto const index: std::views::iota(0, 10))
        arguments.emplace_back(F64 { .bits = std::bit_cast<uint64_t>(0.5 + index) });
    auto const first =
        Ref { .kind = RefKind::Extern, .heap = isoline::binary::ExternRef.heap, .address = 77 };
    auto const second = isoline::runtime::nullReference(isoline::binary::ExternRef.heap);
    arguments.emplace_back(first);
    arguments.emplace_back(I32 { .bits = 0xffff'fffe });
    arguments.emplace_back(F32 { .bits = std::bit_cast<uint32_t>(-2.25F) });
    arguments.emplace_back(second);
    auto const called = instance.call(0, arguments);
    REQUIRE(called.has_value());
    CHECK(*called
          == std::vector<Value> { I64 { .bits = 107 },
                                  F64 { .bits = std::bit_cast<uint64_t>(9.5) },
                                  second,
                                  I32 { .bits = 0xffff'fffe },
                                  F32 { .bits = std::bit_cast<uint32_t>(-2.25F) },
                                  first,
                                  I64 { .bits = 100 },
                                  F64 { .bits = std::bit_cast<uint64_t>(0.5) },
                                  I64 { .bits = 211 },
                                  F64 { .bits = std::bit_cast<uint64_t>(8.5) } });
}

TEST_CASE("Trampoline.entryOverheadCoversTheEntry")
{
    // EntryOverheadBytes, against the trampoline's and the adapter's real layout on the host's backend: the
    // stack from the host's call of the trampoline to the function's entry is within it for a type that fits
    // the registers, and within it plus entryAdapterAreaBytes() for one that does not. A function that
    // records its stack pointer at its entry stands in for the compiled one.
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    auto recorded = uint64_t { 0 };
    auto const row =
        std::ranges::find(StackRecorderTable, isoline::HostArchitecture, &StackRecorderRow::architecture);
    REQUIRE(row != StackRecorderTable.end());
    auto const target = isoline::compiler::machine::createTarget(hostConfig(Deterministic, {}).target);
    REQUIRE(target.has_value());
    auto memory = std::pmr::unsynchronized_pool_resource {};
    for (auto const params: { std::size_t { 0 }, std::size_t { 6 }, std::size_t { 200 } })
    {
        INFO(params << " i64 parameters");
        auto padded = std::vector<std::byte>(16, std::byte { 0xcc });
        std::ranges::copy(row->beforeAddress, std::back_inserter(padded));
        std::ranges::copy(
            std::bit_cast<std::array<std::byte, 8>>(reinterpret_cast<std::uintptr_t>(&recorded)),
            std::back_inserter(padded));
        std::ranges::copy(row->afterAddress, std::back_inserter(padded));
        if (row->returns == RecorderReturn::PopsArguments)
        {
            auto const arguments = std::vector(params, isoline::compiler::intermediate::Type::I64);
            auto const popped = isoline::compiler::x86_64::poppedBytesOf(
                (*target)->conventionRow(isoline::compiler::machine::Convention::WasmInternal),
                arguments,
                {},
                memory);
            REQUIRE(popped <= std::numeric_limits<uint16_t>::max());
            padded.push_back(static_cast<std::byte>(popped & 0xFFU));
            padded.push_back(static_cast<std::byte>(popped >> 8U));
        }
        auto sealed = systemCodeMemory().seal(SealRequest { .code = padded });
        REQUIRE(sealed.has_value());
        auto const* recorder = (*sealed)->code().subspan(16).data();
        auto text = std::string { "(module (func (param" };
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, params))
            text.append(" i64");
        text.append(")))");
        auto const validated = moduleOf(text);
        auto created = CompiledInstance::create(validated, hostConfig(Deterministic, {}));
        REQUIRE(created.has_value());
        auto const& code = (*created)->code();
        auto values = std::vector<isoline::runtime::RawValue>(std::max<std::size_t>(params, 1));
        auto state = isoline::compiler::ExecutionState {};
        auto const context = isoline::compiler::InstanceContext {};
        auto const before = isoline::execution::currentStackAddress();
        auto const status = code.trampoline()(&state, &context, code.adapter(0), recorder, values.data());
        CHECK(status == std::to_underlying(isoline::compiler::EntryStatus::Returned));
        auto const atEntry = static_cast<std::uintptr_t>(recorded);
        REQUIRE(atEntry < before);
        // The frame address is the caller's stack pointer less the function's return address and saved frame
        // pointer (x86-64), or its frame record (arm64): 16 bytes either way.
        auto const taken = static_cast<uint64_t>(before - atEntry) + 16;
        auto const area = (*target)->entryAdapterAreaBytes(validated->module().funcType(0));
        CAPTURE(taken, area);
        // The measurement, against the published bound, for the reports (F7).
        std::cout << std::format(
            "entry overhead, {} i64 parameters: {} bytes taken, {} of them the adapter's "
            "area, against EntryOverheadBytes {} + the area\n",
            params,
            taken,
            area,
            isoline::execution::EntryOverheadBytes);
        CHECK(taken <= isoline::execution::EntryOverheadBytes + area);
        // The internal convention passes the first parameters in registers: x86-64's six, arm64's eight.
        auto const registers = (*target)
                                   ->conventionRow(isoline::compiler::machine::Convention::WasmInternal)
                                   .integerArguments.size();
        if (params <= registers)
            CHECK(area == 0);
        else
            CHECK(area >= (params - registers) * 8);
    }
}
