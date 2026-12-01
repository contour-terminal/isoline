// SPDX-License-Identifier: Apache-2.0
#pragma once

// The shadow-stack exit seam (P7 Decisions "Shadow stacks: the saved pointer lives in the trampoline's own
// frame"). A trap exit resets the stack pointer past every generated frame; where the process runs on a
// shadow stack (CET on x86-64, GCS on arm64), the shadow stack must be popped back as far, or the
// trampoline's own `ret` mismatches it and the process ends. So the trampoline reads the shadow-stack pointer
// once, after its frame is built and before it calls the adapter, into its own frame's slot
// SavedShadowStackPointerOffset bytes above ExecutionState::entryStackPointer; the trap exit, once it has
// reset the stack pointer, reads the slot and, when it is not zero, pops the shadow stack back to it before
// the restores and the `ret`. Where shadow stacks are off the read gives 0 (each architecture's read is a
// hint-space no-op there) and the unwind is skipped. Each invocation's trampoline frame holds its own, so
// nesting is correct by construction: no per-invocation state outside that frame.
//
// One row per architecture: its kind, the unit and the reach of its pop, and the sequences as the
// instructions' text, which the shape tests read the emitted code against (ShadowStack_test). A sequence's
// line may start with a label, `.name: `; a branch names one as its operand, `.done` being the instruction
// after the sequence.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::machine
{

/// The shadow stack an architecture's processes may run on.
enum class ShadowStackKind : uint8_t
{
    None,     ///< None.
    IntelCet, ///< Intel CET's shadow stack (x86-64): rdsspq reads its pointer, incsspq pops it.
    ArmGcs,   ///< Arm's Guarded Control Stack (arm64, FEAT_GCS): gcspr_el0 holds its pointer, gcspopm pops.
};

/// The last ShadowStackKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastShadowStackKind = ShadowStackKind::ArmGcs;

/// Where the trampoline keeps the shadow-stack pointer it read: its frame's lowest word, this many bytes
/// above ExecutionState::entryStackPointer, on every architecture. 0 where the process runs on no shadow
/// stack.
inline constexpr auto SavedShadowStackPointerOffset = uint32_t { 0 };

/// The bytes the slot takes.
inline constexpr auto SavedShadowStackPointerBytes = uint32_t { 8 };

/// One architecture's shadow-stack exit.
struct ShadowStackRow
{
    Architecture architecture;       ///< The architecture; equal to the row's index.
    ShadowStackKind kind;            ///< Its shadow stack.
    uint32_t entryBytes;             ///< One return address's bytes on it: the unit the unwind counts in.
    uint32_t mostPopsPerInstruction; ///< How many entries one pop instruction discards at most.
    std::span<std::string_view const> save;   ///< The trampoline's read into its slot.
    std::span<std::string_view const> unwind; ///< The trap exit's pop back to the slot's pointer.
};

/// x86-64's save: 0 where shadow stacks are off (rdsspq is a no-op there), then the slot.
inline constexpr auto IntelCetSave = std::to_array<std::string_view>({
    "xor eax, eax",
    "rdsspq rax",
    "mov qword ptr [rsp], rax",
});

/// x86-64's unwind, once rsp is entryStackPointer again: nothing for a 0 slot, a 0 current pointer or a
/// balanced shadow stack; otherwise the entries above the saved pointer, (saved − current) / 8, popped by
/// incsspq at most 255 at a time (it takes its count's low byte). incsspq faults where shadow stacks are off:
/// the 0 slot excludes a process that never had them, and the 0 current pointer one that turned them off
/// after the save (glibc's permissive mode, on a dlopen of an unmarked object inside a host call), where
/// rdsspq is a no-op and would leave rcx as it was.
inline constexpr auto IntelCetUnwind = std::to_array<std::string_view>({
    "mov rax, qword ptr [rsp]",
    "test rax, rax",
    "je .done",
    "xor ecx, ecx",
    "rdsspq rcx",
    "test rcx, rcx",
    "je .done",
    "sub rax, rcx",
    "shr rax, 3",
    "je .done",
    "mov ecx, 255",
    ".loop: cmp rax, rcx",
    "jbe .last",
    "incsspq rcx",
    "sub rax, rcx",
    "jmp .loop",
    ".last: incsspq rax",
});

/// arm64's save (P6 emits it; Task 7 proves it): 0 where GCS is off (chkfeat is a hint there), then the slot.
inline constexpr auto ArmGcsSave = std::to_array<std::string_view>({
    "mov x16, #1",
    "chkfeat x16",
    "tbnz x16, #0, .none",
    "mrs x17, gcspr_el0",
    "b .store",
    ".none: mov x17, xzr",
    ".store: str x17, [sp]",
});

/// arm64's unwind: nothing for a 0 slot; otherwise gcspopm until gcspr_el0 reaches the saved pointer.
inline constexpr auto ArmGcsUnwind = std::to_array<std::string_view>({
    "ldr x16, [sp]",
    "cbz x16, .done",
    ".loop: mrs x17, gcspr_el0",
    "cmp x17, x16",
    "b.hs .done",
    "gcspopm x17",
    "b .loop",
});

/// The rows, at their architectures' indexes.
inline constexpr auto ShadowStackTable = std::to_array<ShadowStackRow>({
    { .architecture = Architecture::X64,
      .kind = ShadowStackKind::IntelCet,
      .entryBytes = 8,
      .mostPopsPerInstruction = 255,
      .save = IntelCetSave,
      .unwind = IntelCetUnwind },
    { .architecture = Architecture::Arm64,
      .kind = ShadowStackKind::ArmGcs,
      .entryBytes = 8,
      .mostPopsPerInstruction = 1,
      .save = ArmGcsSave,
      .unwind = ArmGcsUnwind },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: ShadowStackTable)
            if (std::to_underlying(row.architecture) != index++)
                return false;
        return index == std::size_t { std::to_underlying(LastArchitecture) } + 1;
    }(),
    "ShadowStackTable holds one row per Architecture, at its enumerator's index");

/// The shadow-stack row of @p architecture.
/// @param architecture The architecture.
/// @return Its row.
[[nodiscard]] constexpr ShadowStackRow const& shadowStackRow(Architecture architecture) noexcept
{
    return ShadowStackTable[std::to_underlying(architecture)];
}

} // namespace isoline::compiler::machine
