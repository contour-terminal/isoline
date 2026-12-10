// SPDX-License-Identifier: Apache-2.0
#pragma once

// Calling conventions as rows. A convention is what a call passes where: the argument and result registers
// of each class, how the two classes share the argument registers, the registers a callee preserves, the
// shadow space and the stack's alignment. Each target owns the rows of its conventions (x86-64's in its
// Registers.hpp, P6's arm64 ones in its own), in these shapes; assignArguments() and assignResults() read
// any of them alike. Which convention the host uses (the runtime stubs, the entry trampoline) is a row
// lookup per (architecture, ABI), hostConvention(), so that a cross-compiled artifact names its host's
// convention without the building host's CMake selection (amended for P6, 2026-11-26: F2).

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::machine
{

/// A calling convention.
enum class Convention : uint8_t
{
    WasmInternal, ///< Between compiled Wasm functions: the target's own.
    SystemV,      ///< The System V AMD64 ABI: Linux, the BSDs, macOS on x86-64.
    Windows64,    ///< The Microsoft x64 convention: shadow space, xmm6–15 and rdi/rsi callee-saved.
    /// A poll's call out of line: its slow path keeps every register the host's call would clobber but the
    /// few its fast path uses as scratch, so that a poll clobbers only those and a loop's values stay in
    /// their registers across its back edge. It takes no arguments and returns no results.
    Safepoint,
    /// The Arm 64-bit procedure call standard, as Linux, macOS and Windows on arm64 all call the host-call
    /// boundary: x0–x7 and v0–v7, x19–x28 and the low halves of v8–v15 preserved, x18 reserved.
    Aapcs64,
};

/// The last Convention enumerator.
inline constexpr auto LastConvention = Convention::Aapcs64;

/// How a convention hands out argument registers to the two classes.
enum class ArgumentSlots : uint8_t
{
    /// Each class counts on its own: the n-th integer argument takes the n-th integer register, whatever
    /// floats came before it (System V, AAPCS64, Isoline's internal conventions).
    Independent,
    /// The classes share one count: the n-th argument takes the n-th register of its own class, and a
    /// stack slot once n passes either class's registers (the Microsoft x64 convention).
    Shared,
};

/// How a convention returns a call's results.
enum class AggregateResults : uint8_t
{
    /// Value by value: each takes the next result register of its class, and once a class's run out, the
    /// next slot of the caller's result area (Isoline's WasmInternal conventions).
    SplitAcrossRegisters,
    /// As one aggregate of stackSlotBytes words (the host-call boundary passes only 32- and 64-bit integers
    /// and pointers, P5 Decision "Calling conventions are rows"): in the result registers, each value in the
    /// next of its class, when the aggregate takes at most aggregateRegisterBytes; otherwise wholly in
    /// memory, through a pointer to the caller's area passed in resultAreaPointer, or as a hidden first
    /// argument when the row has none (which shifts the arguments by one), and given back in the first
    /// integer result register when pointerReturned says so. System V AMD64: 16 bytes, rax and rdx or xmm0
    /// and xmm1, the pointer in rdi and back in rax. Microsoft x64: 8 bytes in rax, whatever the member's
    /// type (a struct of one double returns in rax, not xmm0; only a scalar double returns in xmm0), the
    /// pointer in rcx and back in rax. AAPCS64: 16 bytes, the pointer in x8, not given back.
    ///
    /// The rule holds for what the host-call boundary uses (P5 amendment I8): non-member functions returning
    /// a trivially copyable struct of 64-bit integer words, or one such word. It does not describe Microsoft
    /// x64's member functions, which return any aggregate through a hidden pointer passed in rdx after
    /// `this`, nor any non-trivially-copyable type, which every ABI returns through the hidden pointer; so no
    /// stub is a member function or returns one. As the boundary returns integer words only, a host row's
    /// float result registers are never used for an aggregate.
    HiddenPointerBeyond,
};

/// Whether a callee gives the hidden result pointer back.
enum class PointerReturned : uint8_t
{
    No,  ///< It does not (AAPCS64's x8).
    Yes, ///< In the first integer result register (System V and Microsoft x64's rax).
};

/// Who takes a call's stack arguments off the stack (P5b Decision D7).
enum class StackArgumentCleanup : uint8_t
{
    /// The caller: its outgoing area holds them, and the stack pointer is where it was after the call (the
    /// host conventions, and P5's internal one).
    Caller,
    /// The callee, as it returns: x86-64's `ret imm16`, arm64's `add sp` before `ret`. A tail call may then
    /// hand its own callee a stack-argument area of another size than its caller gave it, which is what lets
    /// a chain of tail calls with stack arguments run in constant native stack. A caller whose call passed
    /// stack arguments re-subtracts them after it; a call whose arguments all fit in registers is P5's.
    Callee,
};

/// The last StackArgumentCleanup enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastStackArgumentCleanup = StackArgumentCleanup::Callee;

/// How much of each callee-saved Float register a convention preserves (P5b Decision D4): the General ones
/// are preserved whole. A set names registers, not widths, so this decides which values may live across a
/// call in one (calleeSavedFor()).
enum class PreservedWidth : uint8_t
{
    None,  ///< No Float register is preserved (System V; x86-64's WasmInternal).
    Low64, ///< The low 64 bits: a float or a double survives a call, a v128 does not (AAPCS64's v8–v15).
    Full,  ///< The whole 128 bits (Microsoft x64's xmm6–15; x86-64's Safepoint, which saves with movaps).
};

/// The last PreservedWidth enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastPreservedWidth = PreservedWidth::Full;

/// One PreservedWidth: the bytes of a Float register it keeps across a call.
struct PreservedWidthRow
{
    PreservedWidth width; ///< The width; equal to the row's index.
    uint32_t bytes;       ///< The bytes of each callee-saved Float register a callee keeps.
};

/// Every PreservedWidth's bytes, in enumerator order.
inline constexpr auto PreservedWidthTable = std::to_array<PreservedWidthRow>({
    { .width = PreservedWidth::None, .bytes = 0 },
    { .width = PreservedWidth::Low64, .bytes = 8 },
    { .width = PreservedWidth::Full, .bytes = 16 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: PreservedWidthTable)
            if (static_cast<std::size_t>(row.width) != index++)
                return false;
        return index == static_cast<std::size_t>(LastPreservedWidth) + 1;
    }(),
    "PreservedWidthTable must hold one row per PreservedWidth, at the index of its enumerator");

/// One calling convention of a target. Every field is required: a row names each, so that no convention
/// inherits a value meant for another.
struct ConventionRow
{
    Convention convention;                              ///< Which convention this is.
    std::span<PhysicalRegister const> integerArguments; ///< General-class argument registers, in order.
    std::span<PhysicalRegister const> floatArguments;   ///< Float-class argument registers, in order.
    std::span<PhysicalRegister const> integerResults;   ///< General-class result registers, in order.
    std::span<PhysicalRegister const> floatResults;     ///< Float-class result registers, in order.
    /// The registers a callee preserves; every other one a call clobbers. A set names registers, not widths:
    /// how much of a Float one survives is preservedWidth, and which of them keep a value of a given type is
    /// calleeSavedFor()'s (Microsoft x64 preserves xmm6–15 whole, 128 bits; AAPCS64 only the low 64 bits of
    /// v8–v15, so a V128 value lives across no call in one, P5b's F9).
    RegisterSet calleeSaved;
    /// How much of each callee-saved Float register survives a call (P5b Decision D4).
    PreservedWidth preservedWidth;
    ArgumentSlots slots;       ///< How the classes share argument registers.
    uint32_t shadowSpaceBytes; ///< Stack the caller reserves at the bottom of its frame for the callee.
    uint32_t stackSlotBytes;   ///< The bytes one stack argument or result-area value takes.
    /// Who takes the stack arguments off the stack: the callee for the WasmInternal rows (P5b Decision D7;
    /// the targets lower it from P5b Tasks 6 and 7), the caller for every host row and Safepoint.
    StackArgumentCleanup stackArgumentCleanup;
    /// The stack pointer's alignment wherever the convention requires it: at every call on x86-64 (the frame
    /// may be misaligned between calls), at every instruction boundary on arm64, where the hardware checks
    /// sp. A frame keeps it by its size (checkFrame()), since every call leaves from the frame's bottom.
    uint32_t stackAlignment;
    AggregateResults aggregateResults; ///< How the results are returned.
    /// HiddenPointerBeyond: the most bytes of results returned in registers; unused otherwise.
    uint32_t aggregateRegisterBytes;
    /// Where the pointer to the result area is passed (arm64's x8); none: as a hidden first argument.
    std::optional<PhysicalRegister> resultAreaPointer;
    PointerReturned pointerReturned; ///< HiddenPointerBeyond: whether the callee gives the pointer back.
};

/// Where a convention places one argument or result.
struct StackOffset
{
    uint32_t bytes = 0; ///< Its offset in the stack argument area, or in the result area.

    /// Whether both name the same place.
    [[nodiscard]] constexpr bool operator==(StackOffset const&) const noexcept = default;
};

/// Where one argument or result goes: a register, or a place in memory.
using ValueLocation = std::variant<PhysicalRegister, StackOffset>;

/// Where a call's results go beyond registers.
enum class ResultArea : uint8_t
{
    None,          ///< Every result is in a register.
    CallerArea,    ///< SplitAcrossRegisters: the results past the registers, in the caller's area.
    HiddenPointer, ///< HiddenPointerBeyond: every result, in memory through the hidden pointer.
};

/// Where a convention places a call's arguments, or its results.
struct Assignment
{
    std::pmr::vector<ValueLocation> locations; ///< Per value, in order, where it goes.
    /// The bytes of memory the values take beyond the registers: for arguments the outgoing argument area
    /// (shadow space included, rounded to the stack alignment); for results the result area (0 when every
    /// result is in a register).
    uint32_t memoryBytes = 0;
    ResultArea area = ResultArea::None; ///< For results: where they go beyond registers.
};

/// Where a convention places a whole call: its results, and its arguments with the hidden result pointer,
/// when there is one, as the first.
struct CallAssignment
{
    Assignment arguments; ///< The arguments; the hidden pointer's location first when the results take one.
    Assignment results;   ///< The results.
    /// Where the pointer to the result area is passed, when the results go through one (CallerArea or
    /// HiddenPointer): the row's resultAreaPointer, or the first argument's place.
    std::optional<ValueLocation> resultPointer;
    /// Where the callee gives the hidden pointer back, when it does.
    std::optional<PhysicalRegister> returnedPointer;
};

/// The register class of a value of @p type: General for I32, I64, Ref and Pointer, Float for F32, F64 and
/// V128 (P5b Decision D4).
/// @param type The type.
/// @return Its class.
[[nodiscard]] RegisterClass registerClassOf(intermediate::Type type) noexcept;

/// The width of a value of @p type in its register: Vector for a V128, Word for every other.
/// @param type The type.
/// @return Its width.
[[nodiscard]] ValueWidth valueWidthOf(intermediate::Type type) noexcept;

/// The registers of @p row that keep a value of @p registerClass, @p valueBytes wide, across a call: its
/// callee-saved registers of that class, when the convention preserves that many bytes of them (General ones
/// whole; Float ones as preservedWidth says), and none otherwise. So a value that must survive a call is
/// spilled unless it fits (AAPCS64 keeps a double in d8–d15, never a v128).
/// @param row The convention.
/// @param registerClass The value's class.
/// @param valueBytes The value's width (intermediate::TypeTable's bytes: a v128's is 16).
/// @return The registers.
[[nodiscard]] RegisterSet calleeSavedFor(ConventionRow const& row,
                                         RegisterClass registerClass,
                                         uint32_t valueBytes) noexcept;

/// The registers of @p row that keep a value of @p type across a call: calleeSavedFor() of its class and
/// width.
/// @param row The convention.
/// @param type The value's type.
/// @return The registers.
[[nodiscard]] RegisterSet calleeSavedFor(ConventionRow const& row, intermediate::Type type) noexcept;

/// Places the arguments of @p types under @p row: registers of each value's class in the row's order, as
/// its ArgumentSlots says, then the stack in stackSlotBytes slots above the shadow space, a V128 in a 16-byte
/// one at a 16-byte offset. A Ref is integer class, a V128 Float class.
/// @param row The convention.
/// @param types The arguments' types, in order.
/// @param memory What the assignment allocates from.
/// @return Each argument's place, and the outgoing argument area's size.
[[nodiscard]] Assignment assignArguments(ConventionRow const& row,
                                         std::span<intermediate::Type const> types,
                                         std::pmr::memory_resource& memory);

/// Places the results of @p types under @p row, as its AggregateResults says.
/// @param row The convention.
/// @param types The results' types, in order.
/// @param memory What the assignment allocates from.
/// @return Each result's place, the result area's size (0 when all are in registers) and its kind.
[[nodiscard]] Assignment assignResults(ConventionRow const& row,
                                       std::span<intermediate::Type const> types,
                                       std::pmr::memory_resource& memory);

/// Places a whole call under @p row: its results, then its arguments, the hidden result pointer first when
/// the results go through one and the row passes it as an argument (Microsoft x64 shifts the arguments by
/// one; System V by one integer register; a row with resultAreaPointer shifts nothing).
/// @param row The convention.
/// @param parameters The arguments' types, in order, without the hidden pointer.
/// @param results The results' types, in order.
/// @param memory What the assignment allocates from.
[[nodiscard]] CallAssignment assignCall(ConventionRow const& row,
                                        std::span<intermediate::Type const> parameters,
                                        std::span<intermediate::Type const> results,
                                        std::pmr::memory_resource& memory);

/// Which convention the host of one (architecture, ABI) uses.
struct HostConventionRow
{
    Architecture architecture = Architecture::X64;        ///< The instruction set.
    OperatingSystemAbi abi = OperatingSystemAbi::SystemV; ///< The operating-system ABI.
    Convention convention = Convention::SystemV;          ///< The host's convention there.
};

/// The host convention of every (architecture, ABI) with a backend, sorted by architecture, then ABI.
inline constexpr auto HostConventionTable = std::to_array<HostConventionRow>({
    { .architecture = Architecture::X64,
      .abi = OperatingSystemAbi::SystemV,
      .convention = Convention::SystemV },
    { .architecture = Architecture::X64,
      .abi = OperatingSystemAbi::Windows,
      .convention = Convention::Windows64 },
    // macOS on x86-64 uses the System V convention; it is an ABI row of its own for its platform rules.
    { .architecture = Architecture::X64,
      .abi = OperatingSystemAbi::Apple,
      .convention = Convention::SystemV },
    // arm64: one host convention for every ABI. The three differ in nothing the host-call boundary uses
    // (x18 is reserved everywhere; no stub takes stack, variadic or narrow arguments), only in their
    // hardening rows (P6 Decision "Calling conventions are rows").
    { .architecture = Architecture::Arm64,
      .abi = OperatingSystemAbi::SystemV,
      .convention = Convention::Aapcs64 },
    { .architecture = Architecture::Arm64,
      .abi = OperatingSystemAbi::Windows,
      .convention = Convention::Aapcs64 },
    { .architecture = Architecture::Arm64,
      .abi = OperatingSystemAbi::Apple,
      .convention = Convention::Aapcs64 },
});

static_assert(
    [] {
        auto const key = [](HostConventionRow const& row) {
            return (static_cast<uint32_t>(row.architecture) << 8U) | static_cast<uint32_t>(row.abi);
        };
        for (auto const index: std::views::iota(std::size_t { 1 }, HostConventionTable.size()))
            if (key(HostConventionTable[index - 1]) >= key(HostConventionTable[index]))
                return false;
        return true;
    }(),
    "HostConventionTable must be sorted by (architecture, ABI), one row each");

/// Whether @p target's (architecture, ABI) has a row of HostConventionTable.
/// @param target The target.
/// @return Whether it has.
[[nodiscard]] bool hasHostConvention(TargetDescription const& target) noexcept;

/// The convention the host of @p target uses: what the runtime stubs and the entry trampoline are called
/// with. A row lookup in HostConventionTable.
/// @param target A target whose (architecture, ABI) has a row (hasHostConvention(); Require): every target
///               with a backend.
/// @return Its host convention.
[[nodiscard]] Convention hostConvention(TargetDescription const& target) noexcept;

} // namespace isoline::compiler::machine
