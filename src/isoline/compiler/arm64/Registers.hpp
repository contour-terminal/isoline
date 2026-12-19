// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's register file, its calling conventions and its frame rule, as rows. A register is the machine
// layer's PhysicalRegister numbered as the hardware encodes it (x0 is General 0, x30 General 30, v0 Float 0),
// so that the encoder writes the number it is given into the instruction word's register fields. The
// hardware encodes both the stack pointer and the zero register as 31, by the operand slot; here they are two
// registers, General 31 the stack pointer and General 32 the zero register (no register of the file, so that
// nothing allocates it), so that an operand says which one it means and the encoder refuses the one its slot
// cannot name (Encoder.hpp; P6 Review Focus 1).
//
// GeneralRegisterTable names each General register, the role it has in generated code (P6 Decision
// "Register file") and whether AAPCS64 preserves it across a call: x16/x17 (IP0/IP1) are the scratch
// registers, never allocated; x18 is reserved on every ABI; x27 = InstanceContext*, x28 = ExecutionState*,
// x29 the frame pointer, x30 the link register. FloatRegisterTable does the same for v0–v31, all of which
// the allocator assigns as scalars. Everything else is derived from the two tables: the allocation orders,
// and the set both conventions preserve. The three ConventionRows are the internal convention between
// compiled Wasm functions, AAPCS64, the one host convention of every arm64 ABI (P6 Decision "Calling
// conventions are rows"), which the runtime stubs and the entry trampoline use, and a poll's Safepoint.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/RegisterRoles.hpp>
#include <isoline/compiler/machine/Registers.hpp>

namespace isoline::compiler::arm64
{

/// A general-purpose register, by its hardware number; the zero register, which the hardware encodes as 31
/// too, past them.
enum class GeneralRegister : uint8_t
{
    X0,
    X1,
    X2,
    X3,
    X4,
    X5,
    X6,
    X7,
    X8,
    X9,
    X10,
    X11,
    X12,
    X13,
    X14,
    X15,
    X16,
    X17,
    X18,
    X19,
    X20,
    X21,
    X22,
    X23,
    X24,
    X25,
    X26,
    X27,
    X28,
    FramePointer, ///< x29.
    LinkRegister, ///< x30.
    StackPointer, ///< 31 in a slot that names the stack pointer: sp (wsp).
    Zero,         ///< xzr (wzr): 31 in a slot that names the zero register; no row of the file.
};

/// A SIMD and floating-point register, by its hardware number.
enum class FloatRegister : uint8_t
{
    V0,
    V1,
    V2,
    V3,
    V4,
    V5,
    V6,
    V7,
    V8,
    V9,
    V10,
    V11,
    V12,
    V13,
    V14,
    V15,
    V16,
    V17,
    V18,
    V19,
    V20,
    V21,
    V22,
    V23,
    V24,
    V25,
    V26,
    V27,
    V28,
    V29,
    V30,
    V31,
};

/// How many registers each of arm64's files has.
inline constexpr auto RegistersPerFile = std::size_t { 32 };

/// @p reg as the machine layer's register: General, its hardware number.
[[nodiscard]] constexpr machine::PhysicalRegister physical(GeneralRegister reg) noexcept
{
    return { .registerClass = machine::RegisterClass::General, .number = static_cast<uint8_t>(reg) };
}

/// @p reg as the machine layer's register: Float, its hardware number.
[[nodiscard]] constexpr machine::PhysicalRegister physical(FloatRegister reg) noexcept
{
    return { .registerClass = machine::RegisterClass::Float, .number = static_cast<uint8_t>(reg) };
}

/// What a General register is for in generated code.
enum class RegisterRole : uint8_t
{
    Allocatable, ///< The register allocator may assign it.
    /// x16/x17 (IP0/IP1): branch relaxation, stub calls, the bounds check's end value, frame offsets beyond
    /// the immediate range and the stack probe loop; never allocated, live within one sequence only.
    Scratch,
    Reserved,        ///< x18, the platform register: never read or written.
    ExecutionState,  ///< x28: the ExecutionState* of the invocation.
    InstanceContext, ///< x27: the InstanceContext* of the running function's instance.
    FramePointer,    ///< x29: always a valid frame record (Apple and Windows require one).
    LinkRegister,    ///< x30: the return address a bl or blr writes.
    StackPointer,    ///< 31 as sp, 16-byte aligned at every instruction boundary.
};

/// Whether AAPCS64 preserves a register across a call.
enum class CalleeSaved : uint8_t
{
    No,  ///< A call may clobber it.
    Yes, ///< The callee preserves it (a Float register: its low 64 bits).
};

/// One General register of arm64: the register, its name, its role and whether a call preserves it.
struct RegisterRow
{
    GeneralRegister reg;     ///< The register.
    std::string_view name;   ///< Its 64-bit name, as the Arm syntax spells it without aliases.
    RegisterRole role;       ///< What generated code uses it for.
    CalleeSaved calleeSaved; ///< Whether AAPCS64 preserves it.
};

/// Every General register of arm64, by number.
inline constexpr auto GeneralRegisterTable = std::to_array<RegisterRow>({
    { .reg = GeneralRegister::X0,
      .name = "x0",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X1,
      .name = "x1",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X2,
      .name = "x2",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X3,
      .name = "x3",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X4,
      .name = "x4",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X5,
      .name = "x5",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X6,
      .name = "x6",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X7,
      .name = "x7",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X8,
      .name = "x8",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X9,
      .name = "x9",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X10,
      .name = "x10",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X11,
      .name = "x11",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X12,
      .name = "x12",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X13,
      .name = "x13",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X14,
      .name = "x14",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X15,
      .name = "x15",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X16,
      .name = "x16",
      .role = RegisterRole::Scratch,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X17,
      .name = "x17",
      .role = RegisterRole::Scratch,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X18,
      .name = "x18",
      .role = RegisterRole::Reserved,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::X19,
      .name = "x19",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X20,
      .name = "x20",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X21,
      .name = "x21",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X22,
      .name = "x22",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X23,
      .name = "x23",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X24,
      .name = "x24",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X25,
      .name = "x25",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X26,
      .name = "x26",
      .role = RegisterRole::Allocatable,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X27,
      .name = "x27",
      .role = RegisterRole::InstanceContext,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::X28,
      .name = "x28",
      .role = RegisterRole::ExecutionState,
      .calleeSaved = CalleeSaved::Yes },
    { .reg = GeneralRegister::FramePointer,
      .name = "x29",
      .role = RegisterRole::FramePointer,
      .calleeSaved = CalleeSaved::Yes },
    // The link register is not preserved: the call itself writes it.
    { .reg = GeneralRegister::LinkRegister,
      .name = "x30",
      .role = RegisterRole::LinkRegister,
      .calleeSaved = CalleeSaved::No },
    { .reg = GeneralRegister::StackPointer,
      .name = "sp",
      .role = RegisterRole::StackPointer,
      .calleeSaved = CalleeSaved::No },
});

/// The General register of @p role: the first row of GeneralRegisterTable with it (Require: one has it; a
/// constant expression's caller fails to compile on it).
[[nodiscard]] constexpr GeneralRegister registerWithRole(RegisterRole role) noexcept
{
    auto const found = std::ranges::find(GeneralRegisterTable, role, &RegisterRow::role);
    Require(found != GeneralRegisterTable.end());
    return found->reg;
}

/// The pinned registers, by their role's row: what generated code and P7's fault handler read them as.
inline constexpr auto ExecutionStateRegister = registerWithRole(RegisterRole::ExecutionState);
inline constexpr auto InstanceContextRegister = registerWithRole(RegisterRole::InstanceContext); ///< x27.

/// The registers arm64's generated code pins, as the fault handler reads them (TargetRow::registerRoles):
/// GeneralRegisterTable's ExecutionState, InstanceContext and FramePointer rows (x28, x27, x29).
inline constexpr auto Arm64RegisterRoles = machine::RegisterRoles {
    .executionState = std::to_underlying(ExecutionStateRegister),
    .instanceContext = std::to_underlying(InstanceContextRegister),
    .framePointer = std::to_underlying(registerWithRole(RegisterRole::FramePointer)),
};

/// The allocatable general registers a loop keeps free of hoisted constants (machine::TargetRow's
/// loopRegisterMargin): the temporaries selection adds beyond the values the optimizer counts (an address and
/// its bounds check, an LL/SC loop's status and loaded value, a constant LSE operand).
inline constexpr auto LoopRegisterMargin = uint8_t { 6 };

static_assert(Arm64RegisterRoles
                  == machine::RegisterRoles { .executionState = 28,
                                              .instanceContext = 27,
                                              .framePointer = 29 },
              "arm64 pins x28 (ExecutionState*), x27 (InstanceContext*) and x29 (the frame pointer)");

/// The scratch registers (IP0, IP1), in their rows' order: an address or value an encode-time sequence
/// forms, live within that sequence only.
inline constexpr auto FirstScratch = registerWithRole(RegisterRole::Scratch);
inline constexpr auto SecondScratch = static_cast<GeneralRegister>(std::to_underlying(FirstScratch) + 1);

static_assert(
    ExecutionStateRegister == GeneralRegister::X28 && InstanceContextRegister == GeneralRegister::X27
        && FirstScratch == GeneralRegister::X16 && SecondScratch == GeneralRegister::X17,
    "the pinned roles are P6's row: x28 the execution state, x27 the instance context; x16, x17 scratch");

/// One Float register of arm64: the register, its name and whether a call preserves it. Every one is
/// allocatable as a scalar.
struct FloatRegisterRow
{
    FloatRegister reg;       ///< The register.
    std::string_view name;   ///< Its vector name, as the Arm syntax spells it.
    CalleeSaved calleeSaved; ///< Whether AAPCS64 preserves it: v8–v15, their low 64 bits only.
};

/// Every Float register of arm64, by number.
inline constexpr auto FloatRegisterTable = std::to_array<FloatRegisterRow>({
    { .reg = FloatRegister::V0, .name = "v0", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V1, .name = "v1", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V2, .name = "v2", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V3, .name = "v3", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V4, .name = "v4", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V5, .name = "v5", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V6, .name = "v6", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V7, .name = "v7", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V8, .name = "v8", .calleeSaved = CalleeSaved::Yes },
    { .reg = FloatRegister::V9, .name = "v9", .calleeSaved = CalleeSaved::Yes },
    { .reg = FloatRegister::V10, .name = "v10", .calleeSaved = CalleeSaved::Yes },
    { .reg = FloatRegister::V11, .name = "v11", .calleeSaved = CalleeSaved::Yes },
    { .reg = FloatRegister::V12, .name = "v12", .calleeSaved = CalleeSaved::Yes },
    { .reg = FloatRegister::V13, .name = "v13", .calleeSaved = CalleeSaved::Yes },
    { .reg = FloatRegister::V14, .name = "v14", .calleeSaved = CalleeSaved::Yes },
    { .reg = FloatRegister::V15, .name = "v15", .calleeSaved = CalleeSaved::Yes },
    { .reg = FloatRegister::V16, .name = "v16", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V17, .name = "v17", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V18, .name = "v18", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V19, .name = "v19", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V20, .name = "v20", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V21, .name = "v21", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V22, .name = "v22", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V23, .name = "v23", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V24, .name = "v24", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V25, .name = "v25", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V26, .name = "v26", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V27, .name = "v27", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V28, .name = "v28", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V29, .name = "v29", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V30, .name = "v30", .calleeSaved = CalleeSaved::No },
    { .reg = FloatRegister::V31, .name = "v31", .calleeSaved = CalleeSaved::No },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 0 }, RegistersPerFile))
            if (static_cast<std::size_t>(GeneralRegisterTable[index].reg) != index
                || static_cast<std::size_t>(FloatRegisterTable[index].reg) != index
                || GeneralRegisterTable[index].name.empty() || FloatRegisterTable[index].name.empty())
                return false;
        return GeneralRegisterTable.size() == RegistersPerFile
               && FloatRegisterTable.size() == RegistersPerFile;
    }(),
    "GeneralRegisterTable and FloatRegisterTable must hold every register of their file, by number");

namespace detail
{
    /// Whether the allocator may assign General register @p row.
    [[nodiscard]] constexpr bool isAllocatable(RegisterRow const& row) noexcept
    {
        return row.role == RegisterRole::Allocatable;
    }

    /// Whether the allocator may assign Float register @p row: every one.
    [[nodiscard]] constexpr bool isAllocatable(FloatRegisterRow const& /*row*/) noexcept
    {
        return true;
    }

    /// How many registers of @p table the allocator may assign.
    template <typename Table>
    [[nodiscard]] constexpr std::size_t allocatableCount(Table const& table) noexcept
    {
        return static_cast<std::size_t>(
            std::ranges::count_if(table, [](auto const& row) { return isAllocatable(row); }));
    }

    /// The allocatable registers of @p table in the allocator's order of preference: the ones a call clobbers
    /// first, so that a short-lived value costs no prologue save, then the ones it preserves; by number
    /// within each.
    template <std::size_t Count, typename Table>
    [[nodiscard]] constexpr std::array<machine::PhysicalRegister, Count> allocationOrderOf(
        Table const& table) noexcept
    {
        auto order = std::array<machine::PhysicalRegister, Count> {};
        auto next = std::size_t { 0 };
        for (auto const saved: { CalleeSaved::No, CalleeSaved::Yes })
            for (auto const& row: table)
                if (isAllocatable(row) && row.calleeSaved == saved)
                    order[next++] = physical(row.reg);
        return order;
    }

    /// The registers of @p table AAPCS64 preserves, added to @p set.
    template <typename Table>
    [[nodiscard]] constexpr machine::RegisterSet withCalleeSaved(machine::RegisterSet set,
                                                                 Table const& table) noexcept
    {
        for (auto const& row: table)
            if (row.calleeSaved == CalleeSaved::Yes)
                set = set.with(physical(row.reg));
        return set;
    }
} // namespace detail

/// The General registers the allocator assigns, in its order of preference: x0–x15, then x19–x26. Derived
/// from GeneralRegisterTable's Allocatable rows.
inline constexpr auto AllocatableGeneral =
    detail::allocationOrderOf<detail::allocatableCount(GeneralRegisterTable)>(GeneralRegisterTable);

/// The Float registers the allocator assigns, in its order of preference: v0–v7 and v16–v31, then v8–v15.
/// Derived from FloatRegisterTable.
inline constexpr auto AllocatableFloat =
    detail::allocationOrderOf<detail::allocatableCount(FloatRegisterTable)>(FloatRegisterTable);

// P7's fault handler reads the context of a faulting frame from x27, x28 and x29 (P7 Task 14's carry), so
// none of the three may ever be allocated: each keeps its pinned value at every instruction of generated
// code.
static_assert(
    [] {
        for (auto const reg: AllocatableGeneral)
            if (reg == physical(GeneralRegister::X27) || reg == physical(GeneralRegister::X28)
                || reg == physical(GeneralRegister::FramePointer))
                return false;
        return true;
    }(),
    "x27, x28 and x29 hold the pinned context P7's fault handler reads: never allocatable");

/// The registers the allocator never assigns that a call may write: every GeneralRegisterTable row that is
/// neither Allocatable nor callee-saved, but the stack pointer (which a call returns as it found it) and the
/// platform register (never read or written): x16, x17 and the link register x30.
inline constexpr auto UnallocatedCallerSaved = [] {
    auto set = machine::RegisterSet {};
    for (auto const& row: GeneralRegisterTable)
        if (row.role != RegisterRole::Allocatable && row.calleeSaved == CalleeSaved::No
            && row.role != RegisterRole::StackPointer && row.role != RegisterRole::Reserved)
            set = set.with(physical(row.reg));
    return set;
}();

static_assert(UnallocatedCallerSaved
                  == machine::RegisterSet::of({ physical(GeneralRegister::X16),
                                                physical(GeneralRegister::X17),
                                                physical(GeneralRegister::LinkRegister) }),
              "a call writes x16, x17 and x30 beyond the allocatable registers it clobbers");

/// What AAPCS64 preserves across a call: x19–x28, the frame pointer x29, and the low 64 bits of v8–v15.
/// Derived from both tables' CalleeSaved column.
inline constexpr auto Aapcs64CalleeSaved =
    detail::withCalleeSaved(detail::withCalleeSaved({}, GeneralRegisterTable), FloatRegisterTable);

/// The integer argument registers of both conventions: x0–x7.
inline constexpr auto IntegerArguments = std::to_array<machine::PhysicalRegister>({
    physical(GeneralRegister::X0),
    physical(GeneralRegister::X1),
    physical(GeneralRegister::X2),
    physical(GeneralRegister::X3),
    physical(GeneralRegister::X4),
    physical(GeneralRegister::X5),
    physical(GeneralRegister::X6),
    physical(GeneralRegister::X7),
});

/// The float argument registers of both conventions: v0–v7.
inline constexpr auto FloatArguments = std::to_array<machine::PhysicalRegister>({
    physical(FloatRegister::V0),
    physical(FloatRegister::V1),
    physical(FloatRegister::V2),
    physical(FloatRegister::V3),
    physical(FloatRegister::V4),
    physical(FloatRegister::V5),
    physical(FloatRegister::V6),
    physical(FloatRegister::V7),
});

/// The integer result registers of both conventions: x0, x1.
inline constexpr auto IntegerResults = std::to_array<machine::PhysicalRegister>({
    physical(GeneralRegister::X0),
    physical(GeneralRegister::X1),
});

/// The float result registers of both conventions: v0, v1.
inline constexpr auto FloatResults = std::to_array<machine::PhysicalRegister>({
    physical(FloatRegister::V0),
    physical(FloatRegister::V1),
});

/// What a poll preserves (machine::Convention::Safepoint): every register the allocator assigns, and what
/// AAPCS64 preserves besides. Its fast path needs no scratch register beyond x16 and x17, which are never
/// allocated, so a poll clobbers nothing a loop keeps a value in: its slow path keeps every allocatable
/// register the host call would clobber (pollKeptRegisters()).
inline constexpr auto SafepointCalleeSaved = [] {
    auto saved = Aapcs64CalleeSaved;
    for (auto const& row: GeneralRegisterTable)
        if (row.role == RegisterRole::Allocatable)
            saved = saved.with(physical(row.reg));
    for (auto const& row: FloatRegisterTable)
        saved = saved.with(physical(row.reg));
    return saved;
}();

/// arm64's conventions, WasmInternal, Aapcs64, then Safepoint.
///
/// WasmInternal, between compiled Wasm functions: AAPCS64's argument and result registers, value by value,
/// the results past x0, x1 / v0, v1 in the caller's area, whose pointer is passed in x8 (AAPCS64's indirect
/// result register), so that no argument shifts. It preserves what AAPCS64 does, the pinned x27 and x28
/// among them, so that a callee keeps the caller's context registers.
///
/// Aapcs64, the host convention of every arm64 ABI (Linux, macOS, Windows): 16 bytes of results in x0:x1 (a
/// stub's StubResult), a larger aggregate through a pointer in x8, not given back. x18 is reserved
/// everywhere, and the host-call boundary takes no stack, variadic or narrow arguments, so the three ABIs
/// differ in nothing this row describes.
///
/// Safepoint, a poll's call out of line: no arguments or results, every allocatable register preserved
/// (SafepointCalleeSaved), a Float register's 16 bytes whole (PreservedWidth::Full): the slow path of a
/// function of vectors keeps each Float register as a q, v8–v15 among them, whose upper halves the host call
/// clobbers (PollFloatSaveBytes), so that no vector a loop keeps in a register is spilled around its poll
/// (#210's review, S1). A function without vectors keeps them as d registers: none of its values is wider.
inline constexpr auto ConventionRows = std::array<machine::ConventionRow, 3> { {
    {
        .convention = machine::Convention::WasmInternal,
        .integerArguments = IntegerArguments,
        .floatArguments = FloatArguments,
        .integerResults = IntegerResults,
        .floatResults = FloatResults,
        .calleeSaved = Aapcs64CalleeSaved,
        .preservedWidth = machine::PreservedWidth::Low64,
        .slots = machine::ArgumentSlots::Independent,
        .shadowSpaceBytes = 0,
        .stackSlotBytes = 8,
        .stackArgumentCleanup = machine::StackArgumentCleanup::Callee,
        .stackAlignment = 16,
        .aggregateResults = machine::AggregateResults::SplitAcrossRegisters,
        .aggregateRegisterBytes = 0,
        .resultAreaPointer = physical(GeneralRegister::X8),
        .pointerReturned = machine::PointerReturned::No,
    },
    {
        .convention = machine::Convention::Aapcs64,
        .integerArguments = IntegerArguments,
        .floatArguments = FloatArguments,
        .integerResults = IntegerResults,
        .floatResults = FloatResults,
        .calleeSaved = Aapcs64CalleeSaved,
        .preservedWidth = machine::PreservedWidth::Low64,
        .slots = machine::ArgumentSlots::Independent,
        .shadowSpaceBytes = 0,
        .stackSlotBytes = 8,
        .stackArgumentCleanup = machine::StackArgumentCleanup::Caller,
        .stackAlignment = 16,
        .aggregateResults = machine::AggregateResults::HiddenPointerBeyond,
        .aggregateRegisterBytes = 16,
        .resultAreaPointer = physical(GeneralRegister::X8),
        .pointerReturned = machine::PointerReturned::No,
    },
    {
        .convention = machine::Convention::Safepoint,
        .integerArguments = {},
        .floatArguments = {},
        .integerResults = {},
        .floatResults = {},
        .calleeSaved = SafepointCalleeSaved,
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
    },
} };

static_assert(
    [] {
        if (ConventionRows.size() != 3 || ConventionRows[0].convention != machine::Convention::WasmInternal
            || ConventionRows[1].convention != machine::Convention::Aapcs64
            || ConventionRows[2].convention != machine::Convention::Safepoint)
            return false;
        // Every convention preserves the pinned registers: a call never changes a context register or the
        // frame pointer.
        for (auto const& convention: ConventionRows)
            for (auto const& row: GeneralRegisterTable)
                if ((row.role == RegisterRole::ExecutionState || row.role == RegisterRole::InstanceContext
                     || row.role == RegisterRole::FramePointer)
                    && !convention.calleeSaved.contains(physical(row.reg)))
                    return false;
        return true;
    }(),
    "ConventionRows must hold WasmInternal, Aapcs64, then Safepoint, each preserving the pinned registers");

/// The internal convention of a module whose functions reload the InstanceContext register after every call
/// (machine::ContextReload::AfterEveryCall, P5b Decision D7): WasmInternal's, but for x27, which it does not
/// preserve. A cross-instance tail call returns to its tail caller's caller with the callee's context in x27,
/// so each function of such a module keeps its own in its frame's context slot (contextSlot()) and reloads it
/// after every call instead.
inline constexpr auto WasmInternalContextReloadConvention = [] {
    auto row = ConventionRows[0];
    row.calleeSaved = row.calleeSaved.without(physical(InstanceContextRegister));
    return row;
}();

/// arm64's internal conventions, one row per machine::ContextReload, in enumerator order: what a call between
/// compiled functions of a module of that ContextReload is made under.
inline constexpr auto InternalConventionTable = std::to_array<machine::ConventionRow const*>({
    ConventionRows.data(),
    &WasmInternalContextReloadConvention,
});

static_assert(
    [] {
        if (InternalConventionTable.size() != static_cast<std::size_t>(machine::LastContextReload) + 1)
            return false;
        for (auto const index: std::views::iota(std::size_t { 0 }, InternalConventionTable.size()))
        {
            auto const* convention = InternalConventionTable[index];
            if (convention->convention != machine::Convention::WasmInternal)
                return false;
            // Each preserves the pinned registers, but the context-reload row the InstanceContext one, which
            // it must not: its functions reload it, and a callee may leave another instance's there.
            auto const reloads =
                static_cast<machine::ContextReload>(index) == machine::ContextReload::AfterEveryCall;
            for (auto const& row: GeneralRegisterTable)
            {
                auto const exempt = reloads && row.role == RegisterRole::InstanceContext;
                if ((row.role == RegisterRole::ExecutionState || row.role == RegisterRole::InstanceContext
                     || row.role == RegisterRole::FramePointer)
                    && convention->calleeSaved.contains(physical(row.reg)) == exempt)
                    return false;
            }
        }
        return true;
    }(),
    "InternalConventionTable must hold one WasmInternal row per ContextReload, at the index of its "
    "enumerator, "
    "each preserving the pinned registers but the context-reload row x27");

/// arm64's internal convention for a module of @p reload.
/// @param reload Whether the module's functions reload the InstanceContext register after every call.
/// @return Its row of InternalConventionTable.
[[nodiscard]] constexpr machine::ConventionRow const& internalConventionRow(
    machine::ContextReload reload) noexcept
{
    return *InternalConventionTable[static_cast<std::size_t>(reload)];
}

/// arm64's row of @p convention.
/// @param convention WasmInternal, Aapcs64 or Safepoint (Require: another architecture's, such as SystemV,
/// has no row
///                   here).
/// @return Its row.
[[nodiscard]] machine::ConventionRow const& conventionRow(machine::Convention convention) noexcept;

/// The most integer arguments a runtime stub or the entry trampoline takes: AAPCS64's argument registers, so
/// that no host call passes an argument on the stack.
inline constexpr uint32_t MaximumStubIntegerArguments = 8;

/// The most float arguments a runtime stub or the entry trampoline takes: AAPCS64's argument registers (the
/// host-call boundary passes none today).
inline constexpr uint32_t MaximumStubFloatArguments = 8;

static_assert(MaximumStubIntegerArguments == IntegerArguments.size()
                  && MaximumStubFloatArguments == FloatArguments.size(),
              "a stub's arguments must fit the host convention's argument registers");

/// arm64's frame rule (P6 Decision "Frame rule {32, 256}"): per Wasm stack value at most 8 B of spill, 8 B
/// of outgoing argument, 8 B of result area and 8 B of slack, 16 B of each in a function that involves a v128
/// (P5b Decision D5: {32, 64, 256}); 256 B for the frame record x29/x30 (16),
/// x19–x26 (64), d8–d15 (64), the context values (24) and alignment, at most 168 + 15. No frame past
/// 256 MiB − 16: the most Windows' alloc_l describes (2^24 − 1 units of 16 bytes), refused as FrameTooLarge
/// rather than allocated without a record that unwinds it.
inline constexpr auto FrameRuleRow = machine::FrameRule { .bytesPerStackValue = 32,
                                                          .bytesPerWideStackValue = 64,
                                                          .frameOverhead = 256,
                                                          .largestFrameBytes = uint64_t { 0xFF'FFFF } * 16 };

/// arm64's stack rule: sp 16-byte aligned, a bl that pushes nothing (the return address is in x30), a
/// General register saved in 8 bytes and a Float one in 8 (AAPCS64 preserves the low 64 bits of v8–v15), and
/// the 16-byte frame record x29/x30 the prologue stores first, which is not among the saved registers.
/// Incoming stack arguments are at [x29, #16].
inline constexpr auto StackRuleRow = machine::StackRule {
    .alignment = 16,
    .returnAddressBytes = 0,
    .savedRegisterBytes = { 8, 8 },
    .framePointerBytes = 16,
    .saveAreaAlignment = 16,
    .framePointerPlacement = machine::FramePointerPlacement::BelowTheSaves,
};

// The Float column saves 8 bytes because AAPCS64 preserves only the low 64 bits of v8–v15, and no caller may
// keep more in them across a call. The rows say so (PreservedWidth::Low64), and machine::calleeSavedFor()
// keeps a v128 out of v8–v15 across a call (P5b Decision D4): the register allocator clobbers them at every
// call of a function of vectors (LinearScan.cpp's forEachPartlyPreserved(), F9), so no vector's upper half
// needs saving.

static_assert(
    std::ranges::all_of(
        InternalConventionTable,
        [](machine::ConventionRow const* row) {
            return StackRuleRow.savedRegisterBytes[std::to_underlying(machine::RegisterClass::Float)]
                   >= machine::PreservedWidthTable[std::to_underlying(row->preservedWidth)].bytes;
        }),
    "the prologue's Float saves must cover what WasmInternal preserves of v8–v15");

/// The bytes the slow path of a poll in a function of vectors keeps each Float register in: a q register's
/// (str q, ldr q). What makes the Safepoint convention's PreservedWidth::Full true, which the assertion below
/// holds it to.
inline constexpr auto PollFloatSaveBytes = uint32_t { 16 };

static_assert(
    PollFloatSaveBytes
        >= machine::PreservedWidthTable[std::to_underlying(ConventionRows[2].preservedWidth)].bytes,
    "a poll's slow path must keep every Float register as wide as the Safepoint convention preserves");

} // namespace isoline::compiler::arm64
