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
// after the sequence. A fixed-width architecture's row also carries the sequences encoded, one instruction
// word per line of text, which its backend emits verbatim (arm64: P6's obligation 5); the encoding oracle
// holds the words to the text (tests/encoding/arm64-sequences.golden, ShadowStack.gcsRowMatchesTheOracle).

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
    std::string_view name;           ///< Its name, which its sequences' oracle rows start with (ArmGcsSave).
    uint32_t entryBytes;             ///< One return address's bytes on it: the unit the unwind counts in.
    uint32_t mostPopsPerInstruction; ///< How many entries one pop instruction discards at most.
    std::span<std::string_view const> save;   ///< The trampoline's read into its slot.
    std::span<std::string_view const> unwind; ///< The trap exit's pop back to the slot's pointer.
    std::span<std::byte const> saveCode;      ///< save encoded, for a backend to emit as is; empty where
                                              ///< the backend's encoder renders it (x86-64's, from
                                              ///< compiler/x86_64/Encodings.def).
    std::span<std::byte const> unwindCode;    ///< unwind encoded, likewise.
    /// An exception's resume (P5b Decision D15): the pop of exactly as many entries as the unwinder left
    /// native frames (compiler::ResumeTarget::physicalFrames), whose count the backend loads first (x86-64:
    /// into rax; arm64: into w17); nothing where the process runs on no shadow stack.
    std::span<std::string_view const> pop;
    std::span<std::byte const> popCode; ///< pop encoded, likewise.
};

/// The bytes of arm64 instruction words, each little-endian, as they lie in memory.
/// @param words The words.
/// @return Their bytes.
template <std::size_t Count>
[[nodiscard]] constexpr std::array<std::byte, 4 * Count> arm64CodeOf(
    std::array<uint32_t, Count> const& words) noexcept
{
    auto bytes = std::array<std::byte, 4 * Count> {};
    auto index = std::size_t { 0 };
    for (auto const word: words)
        for (auto const shift: { 0U, 8U, 16U, 24U })
            bytes[index++] = static_cast<std::byte>((word >> shift) & 0xffU);
    return bytes;
}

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

/// x86-64's pop of an exception's resume (P5b Decision D15), the count of entries in rax: nothing where
/// shadow stacks are off (rdsspq is a no-op there and leaves rcx 0, and incsspq would fault) or for no
/// entry; otherwise the entries, each the return address of one native frame the unwinder left, popped by
/// incsspq at most 255 at a time, so that the catching frame's ret meets its own entry on top.
inline constexpr auto IntelCetPop = std::to_array<std::string_view>({
    "xor ecx, ecx",
    "rdsspq rcx",
    "test rcx, rcx",
    "je .done",
    "test rax, rax",
    "je .done",
    "mov ecx, 255",
    ".loop: cmp rax, rcx",
    "jbe .last",
    "incsspq rcx",
    "sub rax, rcx",
    "jmp .loop",
    ".last: incsspq rax",
});

/// arm64's save (P6 emits it, as ArmGcsSaveCode): 0 where GCS is off, then the slot. chkfeat x16 clears x16's
/// bit 0 where GCS is enabled for the process; elsewhere, FEAT_GCS or not, it is a hint (HINT #40) and leaves
/// it set, so gcspr_el0, undefined without FEAT_GCS, is read only where GCS is on.
inline constexpr auto ArmGcsSave = std::to_array<std::string_view>({
    "mov x16, #1",
    "chkfeat x16",
    "tbnz x16, #0, .none",
    "mrs x17, gcspr_el0",
    "b .store",
    ".none: mov x17, xzr",
    ".store: str x17, [sp]",
});

/// arm64's unwind (P6 emits it, as ArmGcsUnwindCode): nothing where GCS is off now, nothing for a 0 slot;
/// otherwise gcspopm until gcspr_el0, which grows down as sp does, is back at the saved pointer: one entry a
/// pop. The unwind asks chkfeat again, as the save did, rather than trust a slot that is not 0: GCS can be
/// off at the trap although it was on at the save (a host call that disables it, should a C library ever
/// offer that), and gcspr_el0 and gcspopm are undefined, or trapped, where it is off. So a stale slot is
/// skipped, as x86-64's row skips one by its 0 current pointer.
inline constexpr auto ArmGcsUnwind = std::to_array<std::string_view>({
    "mov x16, #1",
    "chkfeat x16",
    "tbnz x16, #0, .done",
    "ldr x16, [sp]",
    "cbz x16, .done",
    ".loop: mrs x17, gcspr_el0",
    "cmp x17, x16",
    "b.hs .done",
    "gcspopm x17",
    "b .loop",
});

/// arm64's pop of an exception's resume (P5b Decision D15; P6 emits it, as ArmGcsPopCode), the count of
/// entries in w17: nothing where GCS is off now (chkfeat, as the unwind asks), else gcspopm once an entry,
/// each the return address of one native frame the unwinder left, so that the catching frame's ret meets its
/// own entry on top.
inline constexpr auto ArmGcsPop = std::to_array<std::string_view>({
    "mov x16, #1",
    "chkfeat x16",
    "tbnz x16, #0, .done",
    ".loop: cbz w17, .done",
    "gcspopm x16",
    "sub w17, w17, #1",
    "b .loop",
});

/// ArmGcsSave encoded (Arm ARM, A64 base and FEAT_GCS encodings), word by word.
inline constexpr auto ArmGcsSaveCode = arm64CodeOf(std::to_array<uint32_t>({
    0xd280'0030, // mov x16, #1              MOVZ x16, #1
    0xd503'251f, // chkfeat x16              HINT #40
    0x3700'0070, // tbnz x16, #0, .none      TBNZ, b40 = 0, imm14 = 3
    0xd53b'2531, // mrs x17, gcspr_el0       MRS, GCSPR_EL0 = S3_3_C2_C5_1
    0x1400'0002, // b .store                 B, imm26 = 2
    0xaa1f'03f1, // .none: mov x17, xzr      ORR x17, xzr, xzr
    0xf900'03f1, // .store: str x17, [sp]    STR (unsigned offset), imm12 = 0
}));

/// ArmGcsUnwind encoded, word by word.
inline constexpr auto ArmGcsUnwindCode = arm64CodeOf(std::to_array<uint32_t>({
    0xd280'0030, // mov x16, #1              MOVZ x16, #1
    0xd503'251f, // chkfeat x16              HINT #40
    0x3700'0110, // tbnz x16, #0, .done      TBNZ, b40 = 0, imm14 = 8
    0xf940'03f0, // ldr x16, [sp]            LDR (unsigned offset), imm12 = 0
    0xb400'00d0, // cbz x16, .done           CBZ, imm19 = 6
    0xd53b'2531, // .loop: mrs x17, gcspr_el0
    0xeb10'023f, // cmp x17, x16             SUBS xzr, x17, x16
    0x5400'0062, // b.hs .done               B.cond, imm19 = 3, cond = HS
    0xd52b'7731, // gcspopm x17              SYSL x17, #3, C7, C7, #1
    0x17ff'fffc, // b .loop                  B, imm26 = -4
}));

/// ArmGcsPop encoded, word by word.
inline constexpr auto ArmGcsPopCode = arm64CodeOf(std::to_array<uint32_t>({
    0xd280'0030, // mov x16, #1              MOVZ x16, #1
    0xd503'251f, // chkfeat x16              HINT #40
    0x3700'00b0, // tbnz x16, #0, .done      TBNZ, b40 = 0, imm14 = 5
    0x3400'0091, // .loop: cbz w17, .done    CBZ (32-bit), imm19 = 4
    0xd52b'7730, // gcspopm x16              SYSL x16, #3, C7, C7, #1
    0x5100'0631, // sub w17, w17, #1         SUB (immediate, 32-bit)
    0x17ff'fffd, // b .loop                  B, imm26 = -3
}));

static_assert(ArmGcsSaveCode.size() == 4 * ArmGcsSave.size()
                  && ArmGcsUnwindCode.size() == 4 * ArmGcsUnwind.size()
                  && ArmGcsPopCode.size() == 4 * ArmGcsPop.size(),
              "arm64's sequences are encoded one word per line of their text");
static_assert(SavedShadowStackPointerOffset == 0, "arm64's encodings address the slot as [sp]");

/// The rows, at their architectures' indexes.
inline constexpr auto ShadowStackTable = std::to_array<ShadowStackRow>({
    { .architecture = Architecture::X64,
      .kind = ShadowStackKind::IntelCet,
      .name = "IntelCet",
      .entryBytes = 8,
      .mostPopsPerInstruction = 255,
      .save = IntelCetSave,
      .unwind = IntelCetUnwind,
      .saveCode = {},
      .unwindCode = {},
      .pop = IntelCetPop,
      .popCode = {} },
    { .architecture = Architecture::Arm64,
      .kind = ShadowStackKind::ArmGcs,
      .name = "ArmGcs",
      .entryBytes = 8,
      .mostPopsPerInstruction = 1,
      .save = ArmGcsSave,
      .unwind = ArmGcsUnwind,
      .saveCode = ArmGcsSaveCode,
      .unwindCode = ArmGcsUnwindCode,
      .pop = ArmGcsPop,
      .popCode = ArmGcsPopCode },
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
