// SPDX-License-Identifier: Apache-2.0
#pragma once

// One frame description per function, adapter and the trampoline, feeding every unwind format (P7 Decision
// "One frame description, feeding every unwind format"): each prologue emitter records, through
// machine::CodeBuffer::recordUnwind(), one UnwindRecord per instruction that moves the stack pointer, saves a
// callee-saved register or establishes the frame pointer, in prologue order; and one FrameDescription per
// range of code that unwinds alike (machine::CodeBuffer::recordFrame()). Windows targets encode them into
// RUNTIME_FUNCTIONs and unwind blobs (WindowsUnwind.hpp); POSIX registers none, its walkers follow the
// frame-pointer chain. Position independent: every offset is into CompiledCode::code.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>

#include <isoline/meta/EnumRows.hpp>

namespace isoline::compiler
{

/// What one prologue instruction does to the frame, as an unwinder undoes it.
enum class UnwindOperation : uint8_t
{
    /// x86-64 `push reg`: registerNumber is saved at the stack pointer, which moved down 8 bytes.
    PushNonvolatile,
    /// The frame pointer registerNumber is the stack pointer plus size bytes (x86-64 `mov rbp, rsp` with
    /// size 0, or `lea rbp, [rsp + size]`; arm64 `mov x29, sp`).
    SetFramePointer,
    /// x86-64 `sub rsp, size` with size at most AllocateSmallLimit.
    AllocateSmall,
    /// x86-64 `sub rsp, size` (or a probe loop) with size past AllocateSmallLimit.
    AllocateLarge,
    /// x86-64 `movaps [frame + size], xmm<registerNumber>`: all 128 bits, size bytes above the frame's
    /// base (the stack pointer at the end of the fixed allocation).
    SaveXmm128,
    /// arm64 `stp x29, x30, [sp, #-size]!`: the frame record pushed, size bytes reserved (Windows'
    /// save_fplr_x).
    SaveFramePointerPair,
    /// arm64 `stp x<registerNumber>, x<registerNumber + 1>, [sp, #size]` (save_regp: x19 up, size at most
    /// 504).
    SaveRegisterPair,
    /// arm64 `stp d<registerNumber>, d<registerNumber + 1>, [sp, #size]` (save_fregp: d8 up, size at most
    /// 504).
    SaveFloatPair,
    /// arm64 `sub sp, sp, #size`, size a multiple of 16 (alloc_s, alloc_m or alloc_l by its size).
    AllocateStack,
    /// arm64 `paciasp` or `pacibsp` (the frame's ReturnAddressSigning names the key): lr signed (pac_sign_lr,
    /// which makes Windows' unwinder strip the reloaded lr). Present exactly when the frame signs.
    SignReturnAddress,
    /// arm64 `str x<registerNumber>, [sp, #size]`: one register no adjacent one pairs with (save_reg: x19 up,
    /// size at most 504).
    SaveRegister,
    /// arm64 `str d<registerNumber>, [sp, #size]` (save_freg: d8 up, size at most 504).
    SaveFloat,
};

/// The last UnwindOperation enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastUnwindOperation = UnwindOperation::SaveFloat;

/// The number of UnwindOperation enumerators, as LastUnwindOperation counts them.
inline constexpr auto UnwindOperationCount = static_cast<std::size_t>(LastUnwindOperation) + 1;

/// Whether a frame signs its return address (arm64 pointer authentication; P6's OsHardeningRow decides).
enum class ReturnAddressSigning : uint8_t
{
    None,           ///< It does not (every x86-64 frame).
    KeyASpModifier, ///< `paciasp`: key A, the stack pointer as the modifier.
    KeyBSpModifier, ///< `pacibsp`: key B, the stack pointer as the modifier (Windows' pac_sign_lr).
};

/// The last ReturnAddressSigning enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastReturnAddressSigning = ReturnAddressSigning::KeyBSpModifier;

/// One ReturnAddressSigning: the arm64 instructions that sign the return address in the prologue and
/// authenticate it before the return. Every unwinder strips the reloaded lr (`xpaclri`), which removes a code
/// of either key, so the unwind tables do not depend on the key.
struct ReturnAddressSigningRow
{
    ReturnAddressSigning signing = ReturnAddressSigning::None; ///< The signing; equal to its index.
    std::string_view name;                                     ///< Its name, for diagnostics.
    uint32_t signInstruction = 0; ///< The prologue's first instruction (a HINT); 0 where nothing signs.
    uint32_t authenticateInstruction = 0; ///< The instruction before `ret` (a HINT); 0 where nothing signs.
};

/// Every ReturnAddressSigning, at its enumerator's index: HINT #25/#29 (key A), HINT #27/#31 (key B), which
/// execute as NOPs on a processor without pointer authentication.
inline constexpr auto ReturnAddressSigningTable = std::to_array<ReturnAddressSigningRow>({
    { .signing = ReturnAddressSigning::None, .name = "none" },
    { .signing = ReturnAddressSigning::KeyASpModifier,
      .name = "key-a-sp",
      .signInstruction = 0xd503'233f,           // paciasp
      .authenticateInstruction = 0xd503'23bf }, // autiasp
    { .signing = ReturnAddressSigning::KeyBSpModifier,
      .name = "key-b-sp",
      .signInstruction = 0xd503'237f,           // pacibsp
      .authenticateInstruction = 0xd503'23ff }, // autibsp
});

static_assert(meta::firstMisplacedRow<LastReturnAddressSigning>(ReturnAddressSigningTable,
                                                                &ReturnAddressSigningRow::signing)
                  == meta::NoMisplacedRow,
              "ReturnAddressSigningTable has one row per enumerator, at its index");

/// The row of @p signing.
[[nodiscard]] constexpr ReturnAddressSigningRow const& returnAddressSigningRow(
    ReturnAddressSigning signing) noexcept
{
    return ReturnAddressSigningTable[std::to_underlying(signing)];
}

/// The largest allocation x86-64's AllocateSmall describes: Windows' UWOP_ALLOC_SMALL holds 8 to 128 bytes.
inline constexpr auto AllocateSmallLimit = uint32_t { 128 };

/// One prologue instruction's effect on the frame.
struct UnwindRecord
{
    uint32_t function = 0;      ///< The index into CompiledCode::frames of the frame it belongs to.
    uint8_t prologueOffset = 0; ///< The offset, from the frame's start, just past the instruction.
    UnwindOperation operation = UnwindOperation::PushNonvolatile; ///< What it does.
    uint8_t registerNumber = 0; ///< The register it saves or establishes: its hardware number.
    uint32_t size = 0;          ///< Its bytes: the allocation, the frame pointer's or the save's offset.

    /// Whether both are the same record.
    [[nodiscard]] bool operator==(UnwindRecord const&) const = default;
};

/// One range of code that unwinds alike: a function, an out-of-line path entered with a frame of its own
/// shape (x86-64's pre-frame range: the FunctionEntry poll's slow path and the exits before the pushes), an
/// adapter, or the trampoline. Frames are code ranges, not one per function (CompiledCode::frames).
struct FrameDescription
{
    uint32_t functionOffset = 0; ///< Where it starts in CompiledCode::code.
    uint32_t functionBytes = 0;  ///< Its bytes.
    /// The bytes of its prologue: the last record's prologueOffset; 0 for a range entered with its frame
    /// already built, whose records describe that frame at its first byte.
    uint32_t prologueBytes = 0;
    uint32_t firstRecord = 0; ///< Its first record's index into CompiledCode::unwindRecords.
    uint32_t recordCount = 0; ///< How many records it has, in prologue order.
    ReturnAddressSigning signing = ReturnAddressSigning::None; ///< Whether it signs its return address.
    /// Where its spill slots start, relative to the frame pointer: every stack-map slot of its function's
    /// sites lies in [spillOffset, spillOffset + spillBytes) (P5b D16). Recorded on a function's own frame
    /// alone, whose cells the sites of a range it resumes after a tail call name too. 0, with spillBytes 0,
    /// for every other range and for a function without safepoints.
    int32_t spillOffset = 0;
    uint32_t spillBytes = 0; ///< The bytes of its spill slots.

    /// Whether both are the same description.
    [[nodiscard]] bool operator==(FrameDescription const&) const = default;
};

/// What one prologue instruction does to the stack and frame pointers: what an unwinder replays a frame's
/// records by to find the stack pointer of its body (frameBodyBytes()).
enum class StackEffect : uint8_t
{
    None,             ///< Neither moves: a save into the frame already allocated, or lr signed.
    PushesWord,       ///< The stack pointer moves down one word (x86-64's `push`).
    MovesBySize,      ///< The stack pointer moves down the record's size (an allocation, arm64's `stp …]!`).
    SetsFramePointer, ///< The frame pointer becomes the stack pointer plus the record's size.
};

/// One UnwindOperation's effect on the stack and frame pointers.
struct UnwindStackEffectRow
{
    UnwindOperation operation = UnwindOperation::PushNonvolatile; ///< The operation; equal to its index.
    StackEffect effect = StackEffect::None;                       ///< What it does to them.
};

/// Every UnwindOperation's StackEffect, at its enumerator's index.
inline constexpr auto UnwindStackEffectTable = std::to_array<UnwindStackEffectRow>({
    { .operation = UnwindOperation::PushNonvolatile, .effect = StackEffect::PushesWord },
    { .operation = UnwindOperation::SetFramePointer, .effect = StackEffect::SetsFramePointer },
    { .operation = UnwindOperation::AllocateSmall, .effect = StackEffect::MovesBySize },
    { .operation = UnwindOperation::AllocateLarge, .effect = StackEffect::MovesBySize },
    { .operation = UnwindOperation::SaveXmm128, .effect = StackEffect::None },
    { .operation = UnwindOperation::SaveFramePointerPair, .effect = StackEffect::MovesBySize },
    { .operation = UnwindOperation::SaveRegisterPair, .effect = StackEffect::None },
    { .operation = UnwindOperation::SaveFloatPair, .effect = StackEffect::None },
    { .operation = UnwindOperation::AllocateStack, .effect = StackEffect::MovesBySize },
    { .operation = UnwindOperation::SignReturnAddress, .effect = StackEffect::None },
    { .operation = UnwindOperation::SaveRegister, .effect = StackEffect::None },
    { .operation = UnwindOperation::SaveFloat, .effect = StackEffect::None },
});

static_assert(meta::firstMisplacedRow<LastUnwindOperation>(UnwindStackEffectTable,
                                                           &UnwindStackEffectRow::operation)
                  == meta::NoMisplacedRow,
              "UnwindStackEffectTable has one row per UnwindOperation, at its enumerator's index");

/// The bytes a frame's body keeps between its frame pointer and its stack pointer, once its prologue ran:
/// what the unwinder sets the stack pointer of a frame it resumes in from
/// (compiler::ResumeTarget::stackPointer). Wasm frames have a fixed size, so the body's stack pointer is the
/// one every landing pad of it runs at.
/// @param records The frame's prologue records, in prologue order; one of them sets the frame pointer.
/// @return The frame pointer minus the body's stack pointer.
[[nodiscard]] constexpr uint64_t frameBodyBytes(std::span<UnwindRecord const> records) noexcept
{
    constexpr auto WordBytes = uint64_t { 8 };
    auto moved = uint64_t { 0 }; // How far the stack pointer moved down from the frame's entry.
    auto framePointer = moved;   // How far below the entry's stack pointer the frame pointer lies.
    for (auto const& record: records)
    {
        switch (UnwindStackEffectTable[std::to_underlying(record.operation)].effect)
        {
            case StackEffect::None: break;
            case StackEffect::PushesWord: moved += WordBytes; break;
            case StackEffect::MovesBySize: moved += record.size; break;
            case StackEffect::SetsFramePointer: framePointer = moved - record.size; break;
        }
    }
    return moved - framePointer;
}

/// The x86-64 operation that describes `sub rsp, @p bytes`.
/// @param bytes The allocation.
/// @return AllocateSmall up to AllocateSmallLimit, else AllocateLarge.
[[nodiscard]] constexpr UnwindOperation x86AllocationOf(uint64_t bytes) noexcept
{
    return bytes <= AllocateSmallLimit ? UnwindOperation::AllocateSmall : UnwindOperation::AllocateLarge;
}

} // namespace isoline::compiler
