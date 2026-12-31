// SPDX-License-Identifier: Apache-2.0
#pragma once

// x86-64's register file and its calling conventions, as rows. A register is the machine layer's
// PhysicalRegister numbered as the hardware encodes it (rax is General 0, r15 General 15, xmm0 Float 0), so
// that the encoder writes the number it is given into ModRM, SIB and REX. RegisterTable names each register
// and the role it has in generated code: the allocator may assign it, or it is pinned (the stack pointer,
// the frame pointer, r15 = ExecutionState*, r14 = InstanceContext*; P5 Decision "Pinned registers"). The
// three ConventionRows are the internal convention between compiled Wasm functions and the two host
// conventions (System V AMD64 and Microsoft x64), which the runtime stubs and the entry trampoline use.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>

#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/machine/Registers.hpp>

namespace isoline::compiler::x86_64
{

/// A general-purpose register, by its hardware number.
enum class Gpr : uint8_t
{
    Rax,
    Rcx,
    Rdx,
    Rbx,
    Rsp,
    Rbp,
    Rsi,
    Rdi,
    R8,
    R9,
    R10,
    R11,
    R12,
    R13,
    R14,
    R15,
};

/// An SSE register, by its hardware number.
enum class Xmm : uint8_t
{
    Xmm0,
    Xmm1,
    Xmm2,
    Xmm3,
    Xmm4,
    Xmm5,
    Xmm6,
    Xmm7,
    Xmm8,
    Xmm9,
    Xmm10,
    Xmm11,
    Xmm12,
    Xmm13,
    Xmm14,
    Xmm15,
    Xmm16, ///< xmm16 to xmm31: EVEX's alone (AVX-512 VL, P5b D24), allocatable under UpperVectorFeatures
           ///< (D26).
    Xmm17,
    Xmm18,
    Xmm19,
    Xmm20,
    Xmm21,
    Xmm22,
    Xmm23,
    Xmm24,
    Xmm25,
    Xmm26,
    Xmm27,
    Xmm28,
    Xmm29,
    Xmm30,
    Xmm31,
};

/// How many registers each of x86-64's files has (without APX).
inline constexpr auto RegistersPerFile = std::size_t { 16 };

/// How many XMM registers EVEX names: xmm0 to xmm31 (P5b D24). VEX and legacy SSE name the first
/// RegistersPerFile of them.
inline constexpr auto EvexVectorRegisters = std::size_t { 32 };

/// The names of xmm16 to xmm31, which RegisterTable does not hold: the encoder names them under EVEX, and the
/// allocator assigns them where the features have UpperVectorFeatures (AllocatableFloatWithUpper, D26).
inline constexpr auto UpperVectorRegisterNames = std::to_array<std::string_view>({ "xmm16",
                                                                                   "xmm17",
                                                                                   "xmm18",
                                                                                   "xmm19",
                                                                                   "xmm20",
                                                                                   "xmm21",
                                                                                   "xmm22",
                                                                                   "xmm23",
                                                                                   "xmm24",
                                                                                   "xmm25",
                                                                                   "xmm26",
                                                                                   "xmm27",
                                                                                   "xmm28",
                                                                                   "xmm29",
                                                                                   "xmm30",
                                                                                   "xmm31" });

/// An AVX-512 opmask register, by its hardware number. None is allocatable (D26): a row that needs one names
/// it, and an operand of one is an Immediate holding its number, as a condition code's is. As an
/// instruction's write mask, k0 means none (D24).
enum class Opmask : uint8_t
{
    K0,
    K1,
    K2,
    K3,
    K4,
    K5,
    K6,
    K7,
};

/// How many opmask registers there are.
inline constexpr auto OpmaskCount = std::size_t { 8 };

/// The opmask registers' names, by number.
inline constexpr auto OpmaskNames =
    std::to_array<std::string_view>({ "k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7" });
static_assert(OpmaskNames.size() == OpmaskCount
              && UpperVectorRegisterNames.size() == EvexVectorRegisters - RegistersPerFile);

/// @p reg as the machine layer's register: General, its hardware number.
[[nodiscard]] constexpr machine::PhysicalRegister physical(Gpr reg) noexcept
{
    return { .registerClass = machine::RegisterClass::General, .number = static_cast<uint8_t>(reg) };
}

/// @p reg as the machine layer's register: Float, its hardware number.
[[nodiscard]] constexpr machine::PhysicalRegister physical(Xmm reg) noexcept
{
    return { .registerClass = machine::RegisterClass::Float, .number = static_cast<uint8_t>(reg) };
}

/// What a register is for in generated code.
enum class RegisterRole : uint8_t
{
    Allocatable,     ///< The register allocator may assign it.
    StackPointer,    ///< rsp.
    FramePointer,    ///< rbp: kept as a frame pointer for unwinding and profilers (P7).
    ExecutionState,  ///< r15: the ExecutionState* of the invocation.
    InstanceContext, ///< r14: the InstanceContext* of the running function's instance.
};

/// One register of x86-64: the register, its name (the 64-bit one for a General register), its role.
struct RegisterRow
{
    machine::PhysicalRegister reg; ///< The register.
    std::string_view name;         ///< Its name, as Intel syntax spells it.
    RegisterRole role;             ///< What generated code uses it for.
};

/// Every register of x86-64: the General ones by number, then the Float ones by number.
inline constexpr auto RegisterTable = std::to_array<RegisterRow>({
    { .reg = physical(Gpr::Rax), .name = "rax", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::Rcx), .name = "rcx", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::Rdx), .name = "rdx", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::Rbx), .name = "rbx", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::Rsp), .name = "rsp", .role = RegisterRole::StackPointer },
    { .reg = physical(Gpr::Rbp), .name = "rbp", .role = RegisterRole::FramePointer },
    { .reg = physical(Gpr::Rsi), .name = "rsi", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::Rdi), .name = "rdi", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::R8), .name = "r8", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::R9), .name = "r9", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::R10), .name = "r10", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::R11), .name = "r11", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::R12), .name = "r12", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::R13), .name = "r13", .role = RegisterRole::Allocatable },
    { .reg = physical(Gpr::R14), .name = "r14", .role = RegisterRole::InstanceContext },
    { .reg = physical(Gpr::R15), .name = "r15", .role = RegisterRole::ExecutionState },
    { .reg = physical(Xmm::Xmm0), .name = "xmm0", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm1), .name = "xmm1", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm2), .name = "xmm2", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm3), .name = "xmm3", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm4), .name = "xmm4", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm5), .name = "xmm5", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm6), .name = "xmm6", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm7), .name = "xmm7", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm8), .name = "xmm8", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm9), .name = "xmm9", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm10), .name = "xmm10", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm11), .name = "xmm11", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm12), .name = "xmm12", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm13), .name = "xmm13", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm14), .name = "xmm14", .role = RegisterRole::Allocatable },
    { .reg = physical(Xmm::Xmm15), .name = "xmm15", .role = RegisterRole::Allocatable },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, RegisterTable.size()))
        {
            auto const& row = RegisterTable[index];
            auto const registerClass =
                index < RegistersPerFile ? machine::RegisterClass::General : machine::RegisterClass::Float;
            if (row.reg.registerClass != registerClass || row.reg.number != index % RegistersPerFile
                || row.name.empty())
                return false;
        }
        return RegisterTable.size() == 2 * RegistersPerFile;
    }(),
    "RegisterTable must hold every General register by number, then every Float register by number");

/// The row of @p reg.
/// @param reg A register of x86-64 (number below RegistersPerFile; Require).
[[nodiscard]] constexpr RegisterRow const& registerRow(machine::PhysicalRegister reg) noexcept
{
    Require(reg.number < RegistersPerFile);
    auto const offset = reg.registerClass == machine::RegisterClass::General ? 0 : RegistersPerFile;
    return RegisterTable[offset + reg.number];
}

/// The number of the one General register of RegisterTable whose role is @p role.
/// @param role A pinned role (Require: exactly one General register has it).
[[nodiscard]] consteval uint8_t generalRegisterOf(RegisterRole role) noexcept
{
    auto found = std::optional<uint8_t> {};
    for (auto const& row: std::span { RegisterTable }.first(RegistersPerFile))
        if (row.role == role)
        {
            Require(!found.has_value());
            found = row.reg.number;
        }
    Require(found.has_value());
    return *found;
}

/// The registers x86-64's generated code pins, as the fault handler reads them (TargetRow::registerRoles):
/// RegisterTable's ExecutionState, InstanceContext and FramePointer rows (r15, r14, rbp).
inline constexpr auto X64RegisterRoles =
    machine::RegisterRoles { .executionState = generalRegisterOf(RegisterRole::ExecutionState),
                             .instanceContext = generalRegisterOf(RegisterRole::InstanceContext),
                             .framePointer = generalRegisterOf(RegisterRole::FramePointer) };

/// The allocatable general registers a loop keeps free of hoisted constants (machine::TargetRow's
/// loopRegisterMargin): the temporaries selection adds beyond the values the optimizer counts (an address and
/// its bounds check, a lock cmpxchg's rax, a division's rdx).
inline constexpr auto LoopRegisterMargin = uint8_t { 4 };

static_assert(X64RegisterRoles
                  == machine::RegisterRoles { .executionState = 15,
                                              .instanceContext = 14,
                                              .framePointer = 5 },
              "x86-64 pins r15 (ExecutionState*), r14 (InstanceContext*) and rbp (the frame pointer)");

/// The General registers the allocator assigns, in its order of preference: the ones every convention lets
/// a call clobber first, so that a short-lived value costs no prologue save, then the ones the internal
/// convention preserves. Exactly the Allocatable rows of RegisterTable.
inline constexpr auto AllocatableGeneral = std::to_array<machine::PhysicalRegister>({
    physical(Gpr::Rax),
    physical(Gpr::Rcx),
    physical(Gpr::Rdx),
    physical(Gpr::Rsi),
    physical(Gpr::Rdi),
    physical(Gpr::R8),
    physical(Gpr::R9),
    physical(Gpr::R10),
    physical(Gpr::R11),
    physical(Gpr::Rbx),
    physical(Gpr::R12),
    physical(Gpr::R13),
});

/// The Float registers the allocator assigns, in its order of preference: all sixteen, by number.
inline constexpr auto AllocatableFloat = std::to_array<machine::PhysicalRegister>({
    physical(Xmm::Xmm0),
    physical(Xmm::Xmm1),
    physical(Xmm::Xmm2),
    physical(Xmm::Xmm3),
    physical(Xmm::Xmm4),
    physical(Xmm::Xmm5),
    physical(Xmm::Xmm6),
    physical(Xmm::Xmm7),
    physical(Xmm::Xmm8),
    physical(Xmm::Xmm9),
    physical(Xmm::Xmm10),
    physical(Xmm::Xmm11),
    physical(Xmm::Xmm12),
    physical(Xmm::Xmm13),
    physical(Xmm::Xmm14),
    physical(Xmm::Xmm15),
});

/// xmm16 to xmm31, by number: the XMM registers EVEX alone names (P5b D24), which RegisterTable does not
/// hold.
inline constexpr auto UpperVectorRegisters = [] {
    auto registers = std::array<machine::PhysicalRegister, EvexVectorRegisters - RegistersPerFile> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, registers.size()))
        registers[index] = physical(static_cast<Xmm>(RegistersPerFile + index));
    return registers;
}();

/// The features under which the allocator assigns xmm16 to xmm31 (P5b D26, as amended by Task 23d): AVX-512
/// F and VL, under which EVEX names them at 128 bits, and BW and DQ, because a value in one makes the encoder
/// take the EVEX form of every VEX row that reads it, and those forms of the shared rows need them (vpaddb's
/// is BW's, vxorps's DQ's): F and VL alone could emit an instruction the CPU lacks. The AVX-512 tier's set
/// (D25), which every CPU with VL has. FloatFileTable's row names it; nothing else decides the file.
inline constexpr auto UpperVectorFeatures = machine::CpuFeatures {}
                                                .with(machine::CpuFeature::Avx512F)
                                                .with(machine::CpuFeature::Avx512Vl)
                                                .with(machine::CpuFeature::Avx512Bw)
                                                .with(machine::CpuFeature::Avx512Dq);

/// The Float registers the allocator assigns under UpperVectorFeatures, in its order of preference:
/// AllocatableFloat's sixteen, then xmm16 to xmm31 by number (P5b D26). Every convention but a poll's lets a
/// call clobber the upper ones, as System V and Microsoft x64 do and WasmInternal preserves no vector, so no
/// prologue saves one and Windows' unwind codes, which cannot name one, need not; they come last, so that a
/// function of few live vectors keeps to the sixteen every encoding names and copies none for a row
/// without an EVEX form (RegisterSubset::Low16).
inline constexpr auto AllocatableFloatWithUpper = [] {
    auto registers =
        std::array<machine::PhysicalRegister, AllocatableFloat.size() + UpperVectorRegisters.size()> {};
    std::ranges::copy(UpperVectorRegisters, std::ranges::copy(AllocatableFloat, registers.begin()).out);
    return registers;
}();

/// One size of x86-64's Float file: the registers the allocator assigns where the features have the row's.
struct FloatFileRow
{
    machine::CpuFeatures requirement;                     ///< The features the file needs.
    std::span<machine::PhysicalRegister const> registers; ///< Its allocatable registers, in preference order.
};

/// x86-64's Float file by features, smallest first (P5b D26): a compile's is the last row whose requirement
/// its features have (allocatableFloat()). Each row's file extends the one before it.
inline constexpr auto FloatFileTable = std::to_array<FloatFileRow>({
    { .requirement = machine::CpuFeatures {}, .registers = AllocatableFloat },
    { .requirement = UpperVectorFeatures, .registers = AllocatableFloatWithUpper },
});

static_assert(
    [] {
        if (FloatFileTable.front().requirement != machine::CpuFeatures {}
            || FloatFileTable.front().registers.size() != AllocatableFloat.size())
            return false;
        for (auto const index: std::views::iota(std::size_t { 1 }, FloatFileTable.size()))
        {
            auto const& smaller = FloatFileTable[index - 1];
            auto const& larger = FloatFileTable[index];
            if (!larger.requirement.containsAll(smaller.requirement)
                || larger.requirement == smaller.requirement
                || larger.registers.size() <= smaller.registers.size()
                || !std::ranges::equal(smaller.registers, larger.registers.first(smaller.registers.size())))
                return false;
        }
        // The largest file is xmm0 to xmm31, each once.
        auto listed = machine::RegisterSet {};
        for (auto const reg: FloatFileTable.back().registers)
        {
            if (reg.registerClass != machine::RegisterClass::Float || reg.number >= EvexVectorRegisters
                || listed.contains(reg))
                return false;
            listed = listed.with(reg);
        }
        return FloatFileTable.back().registers.size() == EvexVectorRegisters;
    }(),
    "FloatFileTable must grow row by row from AllocatableFloat, each file extending the one before, to xmm0 "
    "to "
    "xmm31");

/// The Float registers the allocator assigns in code for @p features, in its order of preference: the last
/// FloatFileTable row whose requirement they have (P5b D26).
/// @param features The compile's CPU features.
/// @return AllocatableFloat; or, under UpperVectorFeatures, AllocatableFloatWithUpper.
[[nodiscard]] constexpr std::span<machine::PhysicalRegister const> allocatableFloat(
    machine::CpuFeatures features) noexcept
{
    auto registers = FloatFileTable.front().registers;
    for (auto const& row: FloatFileTable)
        if (features.containsAll(row.requirement))
            registers = row.registers;
    return registers;
}

/// Whether @p order lists exactly the Allocatable registers of @p registerClass in RegisterTable, each once.
[[nodiscard]] constexpr bool isAllocationOrderOf(std::span<machine::PhysicalRegister const> order,
                                                 machine::RegisterClass registerClass) noexcept
{
    auto listed = machine::RegisterSet {};
    for (auto const reg: order)
    {
        if (reg.registerClass != registerClass || reg.number >= RegistersPerFile || listed.contains(reg)
            || registerRow(reg).role != RegisterRole::Allocatable)
            return false;
        listed = listed.with(reg);
    }
    auto allocatable = std::size_t { 0 };
    for (auto const& row: RegisterTable)
        if (row.reg.registerClass == registerClass && row.role == RegisterRole::Allocatable)
            ++allocatable;
    return allocatable == order.size();
}

static_assert(isAllocationOrderOf(AllocatableGeneral, machine::RegisterClass::General)
                  && AllocatableGeneral.size() == 12,
              "AllocatableGeneral must list the 12 Allocatable General registers, each once");
static_assert(isAllocationOrderOf(AllocatableFloat, machine::RegisterClass::Float)
                  && AllocatableFloat.size() == 16,
              "AllocatableFloat must list the 16 Allocatable Float registers, each once");

/// The integer argument registers of the internal and the System V convention: rdi, rsi, rdx, rcx, r8, r9.
inline constexpr auto SystemVIntegerArguments = std::to_array<machine::PhysicalRegister>({
    physical(Gpr::Rdi),
    physical(Gpr::Rsi),
    physical(Gpr::Rdx),
    physical(Gpr::Rcx),
    physical(Gpr::R8),
    physical(Gpr::R9),
});

/// The float argument registers of the internal and the System V convention: xmm0–xmm7.
inline constexpr auto SystemVFloatArguments = std::to_array<machine::PhysicalRegister>({
    physical(Xmm::Xmm0),
    physical(Xmm::Xmm1),
    physical(Xmm::Xmm2),
    physical(Xmm::Xmm3),
    physical(Xmm::Xmm4),
    physical(Xmm::Xmm5),
    physical(Xmm::Xmm6),
    physical(Xmm::Xmm7),
});

/// The integer result registers of the internal and the System V convention: rax, rdx.
inline constexpr auto SystemVIntegerResults = std::to_array<machine::PhysicalRegister>({
    physical(Gpr::Rax),
    physical(Gpr::Rdx),
});

/// The float result registers of the internal and the System V convention: xmm0, xmm1.
inline constexpr auto SystemVFloatResults = std::to_array<machine::PhysicalRegister>({
    physical(Xmm::Xmm0),
    physical(Xmm::Xmm1),
});

/// The integer argument registers of the Microsoft x64 convention: rcx, rdx, r8, r9.
inline constexpr auto Windows64IntegerArguments = std::to_array<machine::PhysicalRegister>({
    physical(Gpr::Rcx),
    physical(Gpr::Rdx),
    physical(Gpr::R8),
    physical(Gpr::R9),
});

/// The float argument registers of the Microsoft x64 convention: xmm0–xmm3.
inline constexpr auto Windows64FloatArguments = std::to_array<machine::PhysicalRegister>({
    physical(Xmm::Xmm0),
    physical(Xmm::Xmm1),
    physical(Xmm::Xmm2),
    physical(Xmm::Xmm3),
});

/// The integer result register of the Microsoft x64 convention: rax.
inline constexpr auto Windows64IntegerResults =
    std::to_array<machine::PhysicalRegister>({ physical(Gpr::Rax) });

/// The float result register of the Microsoft x64 convention: xmm0.
inline constexpr auto Windows64FloatResults =
    std::to_array<machine::PhysicalRegister>({ physical(Xmm::Xmm0) });

/// What System V AMD64 preserves across a call: rbx, rbp and r12–r15.
inline constexpr auto SystemVCalleeSaved = machine::RegisterSet::of({
    physical(Gpr::Rbx),
    physical(Gpr::Rbp),
    physical(Gpr::R12),
    physical(Gpr::R13),
    physical(Gpr::R14),
    physical(Gpr::R15),
});

/// The internal convention between compiled Wasm functions (P5 Decision "Calling conventions are rows"):
/// System V's argument and result registers, value by value, the results past rax, rdx / xmm0, xmm1 in the
/// caller's area, whose pointer is a hidden first argument. It preserves what System V does, the pinned r14
/// and r15 among them, so that a callee keeps the caller's context registers and a value may live across a
/// call in rbx, r12 or r13.
inline constexpr auto WasmInternalConvention = machine::ConventionRow {
    .convention = machine::Convention::WasmInternal,
    .integerArguments = SystemVIntegerArguments,
    .floatArguments = SystemVFloatArguments,
    .integerResults = SystemVIntegerResults,
    .floatResults = SystemVFloatResults,
    .calleeSaved = SystemVCalleeSaved,
    .preservedWidth = machine::PreservedWidth::None,
    .slots = machine::ArgumentSlots::Independent,
    .shadowSpaceBytes = 0,
    .stackSlotBytes = 8,
    .stackArgumentCleanup = machine::StackArgumentCleanup::Callee,
    .stackAlignment = 16,
    .aggregateResults = machine::AggregateResults::SplitAcrossRegisters,
    .aggregateRegisterBytes = 0,
    .resultAreaPointer = std::nullopt,
    .pointerReturned = machine::PointerReturned::No,
};

/// The System V AMD64 convention (Linux, the BSDs, macOS): 16 bytes of results in registers, a larger
/// aggregate through a hidden pointer in rdi, given back in rax.
inline constexpr auto SystemVConvention = machine::ConventionRow {
    .convention = machine::Convention::SystemV,
    .integerArguments = SystemVIntegerArguments,
    .floatArguments = SystemVFloatArguments,
    .integerResults = SystemVIntegerResults,
    .floatResults = SystemVFloatResults,
    .calleeSaved = SystemVCalleeSaved,
    .preservedWidth = machine::PreservedWidth::None,
    .slots = machine::ArgumentSlots::Independent,
    .shadowSpaceBytes = 0,
    .stackSlotBytes = 8,
    .stackArgumentCleanup = machine::StackArgumentCleanup::Caller,
    .stackAlignment = 16,
    .aggregateResults = machine::AggregateResults::HiddenPointerBeyond,
    .aggregateRegisterBytes = 16,
    .resultAreaPointer = std::nullopt,
    .pointerReturned = machine::PointerReturned::Yes,
};

/// The Microsoft x64 convention (Windows): shared argument positions, 32 bytes of shadow space, rbx, rbp,
/// rdi, rsi, r12–r15 and xmm6–xmm15 preserved; 8 bytes of results in rax, a larger aggregate through a
/// hidden pointer in rcx, given back in rax.
inline constexpr auto Windows64Convention = machine::ConventionRow {
    .convention = machine::Convention::Windows64,
    .integerArguments = Windows64IntegerArguments,
    .floatArguments = Windows64FloatArguments,
    .integerResults = Windows64IntegerResults,
    .floatResults = Windows64FloatResults,
    .calleeSaved = machine::RegisterSet::of({
        physical(Gpr::Rbx),
        physical(Gpr::Rbp),
        physical(Gpr::Rdi),
        physical(Gpr::Rsi),
        physical(Gpr::R12),
        physical(Gpr::R13),
        physical(Gpr::R14),
        physical(Gpr::R15),
        physical(Xmm::Xmm6),
        physical(Xmm::Xmm7),
        physical(Xmm::Xmm8),
        physical(Xmm::Xmm9),
        physical(Xmm::Xmm10),
        physical(Xmm::Xmm11),
        physical(Xmm::Xmm12),
        physical(Xmm::Xmm13),
        physical(Xmm::Xmm14),
        physical(Xmm::Xmm15),
    }),
    .preservedWidth = machine::PreservedWidth::Full,
    .slots = machine::ArgumentSlots::Shared,
    .shadowSpaceBytes = 32,
    .stackSlotBytes = 8,
    .stackArgumentCleanup = machine::StackArgumentCleanup::Caller,
    .stackAlignment = 16,
    .aggregateResults = machine::AggregateResults::HiddenPointerBeyond,
    .aggregateRegisterBytes = 8,
    .resultAreaPointer = std::nullopt,
    .pointerReturned = machine::PointerReturned::Yes,
};

/// The scratch register of a poll's fast path. Pseudo::Poll, a loop's, holds the interrupter's step word in
/// it (runtime::Interrupter); where it charges a step, its slow path gives back what it took from the
/// countdown by adding this register, so nothing may overwrite it before that undo. Pseudo::PollStored holds
/// the word's address in it, and then, where it charges nothing, the countdown it tests;
/// Pseudo::PollCountdown does not use it. It is what a poll clobbers, its slow path keeping every other
/// register its host call would clobber (pollSlowPath()). Every register more is one a loop cannot keep
/// across its poll.
inline constexpr auto PollScratch = std::to_array({ physical(Gpr::Rax) });

/// A poll's convention (machine::Convention::Safepoint): it preserves every register but PollScratch, xmm16
/// to xmm31 among them, on either host, and passes nothing.
inline constexpr auto SafepointConvention = machine::ConventionRow {
    .convention = machine::Convention::Safepoint,
    .integerArguments = {},
    .floatArguments = {},
    .integerResults = {},
    .floatResults = {},
    .calleeSaved =
        [] {
            auto saved = machine::RegisterSet {};
            for (auto const& row: RegisterTable)
                if (!std::ranges::contains(PollScratch, row.reg))
                    saved = saved.with(row.reg);
            // xmm16 to xmm31 too, where they are allocated (P5b D26): a loop keeps its vectors in them across
            // its polls, and the slow path saves what its host call would clobber of them.
            for (auto const reg: UpperVectorRegisters)
                saved = saved.with(reg);
            return saved;
        }(),
    .preservedWidth = machine::PreservedWidth::Full,
    .slots = machine::ArgumentSlots::Independent,
    .shadowSpaceBytes = 0,
    .stackSlotBytes = 8,
    .stackArgumentCleanup = machine::StackArgumentCleanup::Caller,
    .stackAlignment = 16,
    .aggregateResults = machine::AggregateResults::SplitAcrossRegisters,
    .aggregateRegisterBytes = 0,
    .resultAreaPointer = std::nullopt,
    .pointerReturned = machine::PointerReturned::No,
};

/// x86-64's conventions, one row per machine::Convention, in enumerator order.
inline constexpr auto ConventionTable = std::to_array<machine::ConventionRow const*>({
    &WasmInternalConvention,
    &SystemVConvention,
    &Windows64Convention,
    &SafepointConvention,
});

/// x86-64's last convention: ConventionTable holds WasmInternal through it (the ones after it are arm64's).
inline constexpr auto X64LastConvention = machine::Convention::Safepoint;

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const* row: ConventionTable)
        {
            if (static_cast<std::size_t>(row->convention) != index)
                return false;
            // Every convention preserves the pinned registers: a call never changes a context register.
            for (auto const& reg: RegisterTable)
                if (reg.role != RegisterRole::Allocatable && reg.role != RegisterRole::StackPointer
                    && !row->calleeSaved.contains(reg.reg))
                    return false;
            ++index;
        }
        return index == static_cast<std::size_t>(X64LastConvention) + 1;
    }(),
    "ConventionTable must hold one row per x86-64 Convention, at the index of its enumerator, each "
    "preserving "
    "the pinned registers");

/// The internal convention of a module whose functions reload the InstanceContext register after every call
/// (machine::ContextReload::AfterEveryCall, P5b Decision D7): WasmInternal's, but for r14, which it does not
/// preserve. A cross-instance tail call returns to its tail caller's caller with the callee's context in r14,
/// so each function of such a module keeps its own in its frame's context slot (contextSlot()) and reloads it
/// after every call instead.
inline constexpr auto WasmInternalContextReloadConvention = [] {
    auto row = WasmInternalConvention;
    row.calleeSaved = row.calleeSaved.without(physical(Gpr::R14));
    return row;
}();

/// x86-64's internal conventions, one row per machine::ContextReload, in enumerator order: what a call
/// between compiled functions of a module of that ContextReload is made under.
inline constexpr auto InternalConventionTable = std::to_array<machine::ConventionRow const*>({
    &WasmInternalConvention,
    &WasmInternalContextReloadConvention,
});

static_assert(
    [] {
        if (InternalConventionTable.size() != static_cast<std::size_t>(machine::LastContextReload) + 1)
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, InternalConventionTable.size()))
        {
            auto const* row = InternalConventionTable[index];
            if (row->convention != machine::Convention::WasmInternal)
                return false;
            // Each preserves the pinned registers, but the context-reload row the InstanceContext one, which
            // it must not: its functions reload it, and a callee may leave another instance's there.
            auto const reloads =
                static_cast<machine::ContextReload>(index) == machine::ContextReload::AfterEveryCall;
            for (auto const& reg: RegisterTable)
            {
                auto const exempt = reloads && reg.role == RegisterRole::InstanceContext;
                if (reg.role != RegisterRole::Allocatable && reg.role != RegisterRole::StackPointer
                    && row->calleeSaved.contains(reg.reg) == exempt)
                    return false;
            }
        }
        return true;
    }(),
    "InternalConventionTable must hold one WasmInternal row per ContextReload, at the index of its "
    "enumerator, "
    "each preserving the pinned registers but the context-reload row r14");

/// x86-64's internal convention for a module of @p reload.
/// @param reload Whether the module's functions reload the InstanceContext register after every call.
/// @return Its row of InternalConventionTable.
[[nodiscard]] constexpr machine::ConventionRow const& internalConventionRow(
    machine::ContextReload reload) noexcept
{
    return *InternalConventionTable[static_cast<std::size_t>(reload)];
}

/// x86-64's row of @p convention.
/// @param convention One of x86-64's conventions, WasmInternal through X64LastConvention (Require: another
///                   architecture's, such as Aapcs64, has no row here).
[[nodiscard]] constexpr machine::ConventionRow const& conventionRow(machine::Convention convention) noexcept
{
    Require(static_cast<std::size_t>(convention) < ConventionTable.size());
    return *ConventionTable[static_cast<std::size_t>(convention)];
}

/// x86-64's frame rule (P5 Decision "Native frames are bounded by a published per-target rule"): per Wasm
/// stack value at most 8 B of spill, 8 B of outgoing argument, 8 B of result area and 8 B of slack, 16 B of
/// each in a function that involves a v128 (P5b Decision D5); 256 B for the saved registers, alignment, the
/// return address, rbp and the three context values.
inline constexpr auto X64FrameRule =
    machine::FrameRule { .bytesPerStackValue = 32, .bytesPerWideStackValue = 64, .frameOverhead = 256 };

/// x86-64's stack rule: 16-byte alignment at every call, an 8-byte return address, a General register saved
/// in 8 bytes and a Float one in 16 (Microsoft x64 preserves xmm6–xmm15 whole), and the prologue's
/// `push rbp`.
inline constexpr auto X64StackRule = machine::StackRule {
    .alignment = 16,
    .returnAddressBytes = 8,
    .savedRegisterBytes = { 8, 16 },
    .framePointerBytes = 8,
    .saveAreaAlignment = 1,
};

/// The most bytes of stack arguments an x86-64 function pops as it returns (callee-pop, P5b Decision D7):
/// what `ret imm16`'s immediate holds. A signature past it (some 8'190 parameters, beyond the default
/// DecodeLimits) is refused FrameTooLarge, a limit of this target alone (arm64 pops any size).
inline constexpr auto X64PoppedBytesLimit = uint32_t { std::numeric_limits<uint16_t>::max() };

/// x86-64's code limit (ITarget::codeLimit()): what its call and jmp rel32 reach, 2 GiB − 1.
inline constexpr auto X64CodeLimit =
    static_cast<uint64_t>(machine::maximumDisplacement(machine::fixupKindRow(machine::FixupKind::Rel32)));

} // namespace isoline::compiler::x86_64
