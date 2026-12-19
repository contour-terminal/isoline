// SPDX-License-Identifier: Apache-2.0
#pragma once

// The published bound on a native frame: one row per target (ITarget::frameRule()). A function's frame is
// at most bytesPerStackValue bytes per Wasm stack value it charges (its frame cost) plus a fixed overhead,
// so that the native stack a store needs follows from its limits alone (P5 Decision "Native frames are
// bounded by a published per-target rule"). x86-64's row is {32, 64, 256}: per stack value at most 8 B of
// spill, 8 B of outgoing argument, 8 B of result area and 8 B of slack, twice that for a function that
// involves a v128 (P5b Decision D5: 16 B of each); the overhead covers the saved registers, alignment, the
// return address, the frame pointer and the three context values.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <initializer_list>
#include <limits>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/WideValues.hpp>

namespace isoline::compiler::machine
{

/// The stack every prologue keeps free below its frame for what may run there before the callee's own frame
/// exists or outside any frame: a callee's entry (its return address, the saved frame pointer, the entry
/// poll's slow path) and the deepest runtime stub that is not a host call. What `rsp − frameBytes <
/// nativeStackFloor` checks before a frame is allocated, the floor being the native stack limit plus this
/// reserve (P5 Decision "Native stack limit from the real stack"). Published for every target: the stubs are
/// the same C++ on each.
inline constexpr auto StubReserveBytes = uint64_t { 16 } * 1024;

/// The largest frame a function whose frame is only checked (intermediate::FrameAccounting::CheckedOnly: no
/// call, stub or poll but its entry's runs while the frame lives) builds without a native stack check of its
/// own. Every way into it ran one that kept StubReserveBytes free below: its caller's prologue, a tail
/// caller's (whose frame the tail call released), or the host entry's room for the entry. Its entry poll's
/// slow path runs before the frame, within that reserve as every callee's does, and nothing runs on the frame
/// but the function itself, so a frame this small fits beside it with the reserve's margin to spare. Wasmtime
/// checks no leaf's stack either.
inline constexpr auto UncheckedLeafFrameBytes = uint64_t { 1024 };
static_assert(UncheckedLeafFrameBytes * 8 <= StubReserveBytes,
              "a leaf's unchecked frame takes a small part of the reserve");

/// The stack a runtime stub other than a host call may take below its caller, at the most, on one
/// architecture: what StackBounds.stubReserveCoversEveryStub measures every stub against by stack painting,
/// on every build flavour of it. The stubs are the same C++ everywhere, but each architecture compiles them
/// to frames of its own, and ASan's are the largest. With the architecture's entry path (its return address
/// or frame record, saved frame pointer and entry poll's saves) it must fit StubReserveBytes.
struct StubStackBudgetRow
{
    Architecture architecture; ///< The architecture; equal to the row's index.
    uint64_t bytes;            ///< The most stack a stub there may take.
};

/// Every architecture's stub budget. x86-64's is P5's 8 KiB, which its deepest stub (MemoryGrow, 7'312 bytes
/// under ASan) keeps. arm64's is the most measured, by half again, to a multiple of 256: TableGrow's 9'152
/// bytes under ASan on ubuntu-24.04-arm, 13'824.
inline constexpr auto StubStackBudgetTable = std::to_array<StubStackBudgetRow>({
    { .architecture = Architecture::X64, .bytes = uint64_t { 8 } * 1024 },
    { .architecture = Architecture::Arm64, .bytes = 13'824 },
});

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: StubStackBudgetTable)
            if (static_cast<std::size_t>(row.architecture) != index++ || row.bytes >= StubReserveBytes)
                return false;
        return index == ArchitectureCount;
    }(),
    "StubStackBudgetTable must hold one row per Architecture, at the index of its enumerator, each within "
    "StubReserveBytes");

/// The stack a runtime stub other than a host call may take on @p architecture, at the most.
[[nodiscard]] constexpr uint64_t stubStackBudgetBytes(Architecture architecture) noexcept
{
    return StubStackBudgetTable[static_cast<std::size_t>(architecture)].bytes;
}

/// The largest stub budget of any architecture: what a build for several at once is held to.
inline constexpr auto LargestStubStackBudgetBytes =
    std::ranges::max(StubStackBudgetTable, {}, &StubStackBudgetRow::bytes).bytes;

/// A target's bound on a native frame.
struct FrameRule
{
    uint32_t bytesPerStackValue = 0; ///< The most frame bytes per Wasm stack value a function charges.
    /// The most frame bytes per Wasm stack value of a function that involves a v128 (WideValues::Yes).
    uint32_t bytesPerWideStackValue = 0;
    uint32_t frameOverhead = 0; ///< The frame bytes every function may take beyond those.
    /// The most bytes any frame may take, whatever its stack values: what the target's code and unwind
    /// records can describe (arm64: Windows' alloc_l, 2^24 − 1 units of 16 bytes); unbounded by default.
    uint64_t largestFrameBytes = std::numeric_limits<uint64_t>::max();

    /// The most frame bytes per stack value of code that involves @p values.
    /// @param values Whether it involves a v128.
    /// @return bytesPerWideStackValue for wide code; bytesPerStackValue otherwise.
    [[nodiscard]] constexpr uint32_t bytesPerValue(WideValues values) const noexcept
    {
        return values == WideValues::Yes ? bytesPerWideStackValue : bytesPerStackValue;
    }

    /// Whether both rules bound frames alike.
    [[nodiscard]] constexpr bool operator==(FrameRule const&) const noexcept = default;
};

/// The most bytes a frame of @p frameCost stack values may take under @p rule:
/// bytesPerValue(@p values) × frameCost + frameOverhead, saturated at the largest uint64_t, and at most
/// largestFrameBytes.
/// @param rule The target's rule.
/// @param frameCost The Wasm stack values the function charges.
/// @param values Whether the function involves a v128, which takes the wide rate.
/// @return The bound.
[[nodiscard]] constexpr uint64_t maximumFrameBytes(FrameRule rule,
                                                   uint64_t frameCost,
                                                   WideValues values) noexcept
{
    constexpr auto Largest = std::numeric_limits<uint64_t>::max();
    auto const perValue = uint64_t { rule.bytesPerValue(values) };
    if (perValue != 0 && frameCost > (Largest - rule.frameOverhead) / perValue)
        return rule.largestFrameBytes;
    return std::min((perValue * frameCost) + rule.frameOverhead, rule.largestFrameBytes);
}

/// Where a target's prologue leaves the frame pointer relative to its save area (P5b Decision D16: what a
/// stack map's frame-pointer-relative slots are measured from).
enum class FramePointerPlacement : uint8_t
{
    /// Above the saves, at the caller's saved frame pointer below the return address: x86-64's push rbp,
    /// then its pushes of the callee-saved registers below it.
    AboveTheSaves,
    /// At the save area's bottom: arm64's frame record, which its prologue's first stp pushes with the
    /// whole area, the context slot and the callee-saved registers above it.
    BelowTheSaves,
};

/// A target's stack rule: the stack pointer's alignment every call leaves with, and what a call pushes.
struct StackRule
{
    uint32_t alignment = 0;          ///< The stack pointer's alignment at every call (x86-64 and arm64: 16).
    uint32_t returnAddressBytes = 0; ///< What a call pushes on the stack (x86-64: 8; arm64, with its link
                                     ///< register: 0).
    /// The bytes a prologue's save of one callee-saved register takes, per RegisterClass: a set names
    /// registers, not widths (ConventionRow::calleeSaved). x86-64: 8 and 16 (Microsoft x64 preserves xmm6–15
    /// whole); arm64: 8 and 8 (AAPCS64 preserves the low 64 bits of v8–v15).
    std::array<uint32_t, RegisterClassCount> savedRegisterBytes {};
    /// What the prologue saves of the caller's frame pointer, below the return address (x86-64: 8, its
    /// `push rbp`; arm64: 16, the frame record x29/x30 its first `stp` stores, outside the saved registers:
    /// AAPCS64 preserves x29, and the link register x30 is the return address a `bl` does not push). Counted
    /// before the frame is aligned, so every call still leaves aligned.
    uint32_t framePointerBytes = 0;
    /// What the save area rounds up to (x86-64: 1, its pushes; arm64: 16, as the prologue pushes the record
    /// and the saves with one stp pre-index, which keeps sp 16-aligned: an odd register's word is padded).
    uint32_t saveAreaAlignment = 0;
    /// Where the frame pointer stands against the save area.
    FramePointerPlacement framePointerPlacement = FramePointerPlacement::AboveTheSaves;

    /// The bytes a prologue saves for @p saved: each register at its class's width, rounded up to the save
    /// area's alignment.
    [[nodiscard]] constexpr uint64_t savedBytes(RegisterSet const& saved) const noexcept
    {
        return saveAreaBytes(saved, 0);
    }

    /// The bytes of a save area that holds @p saved and a context slot of @p contextSlotBytes beside them
    /// (P5b Decision D7): one area, rounded up to its alignment as a whole, as arm64's prologue lays the slot
    /// out among the saves.
    [[nodiscard]] constexpr uint64_t saveAreaBytes(RegisterSet const& saved,
                                                   uint64_t contextSlotBytes) const noexcept
    {
        auto bytes = contextSlotBytes;
        for (auto const registerClass: { RegisterClass::General, RegisterClass::Float })
            bytes += uint64_t { saved.countIn(registerClass) }
                     * savedRegisterBytes[static_cast<std::size_t>(registerClass)];
        auto const unit = uint64_t { std::max(saveAreaAlignment, uint32_t { 1 }) };
        return ((bytes + unit - 1) / unit) * unit;
    }

    /// Whether both rules are alike.
    [[nodiscard]] constexpr bool operator==(StackRule const&) const noexcept = default;
};

/// Whether a frame of @p totalBytes keeps @p rule's size bound for a function of @p frameCost stack values.
/// @param rule The target's rule.
/// @param frameCost The Wasm stack values the function charges.
/// @param values Whether the function involves a v128.
/// @param totalBytes The frame's size.
/// @return Nothing; or FrameTooLarge, with what the frame needs and what the rule allows, a refusal of
///         the function (an implementation limit, never a Require: guest input reaches it).
[[nodiscard]] constexpr std::expected<void, CompileError> checkFrameSize(FrameRule rule,
                                                                         uint64_t frameCost,
                                                                         WideValues values,
                                                                         uint64_t totalBytes) noexcept
{
    auto const limit = maximumFrameBytes(rule, frameCost, values);
    if (totalBytes > limit)
        return std::unexpected { CompileError {
            .code = CompileErrorCode::FrameTooLarge, .requested = totalBytes, .limit = limit } };
    return {};
}

/// Whether a frame of @p totalBytes keeps @p rule's largest frame: the bound of a frame the rule's charge per
/// stack value does not describe, an entry adapter's, whose size follows its signature.
/// @param rule The target's rule.
/// @param totalBytes The frame's size.
/// @return Nothing; or FrameTooLarge, with what the frame needs and largestFrameBytes (an implementation
///         limit: guest input reaches it).
[[nodiscard]] constexpr std::expected<void, CompileError> checkLargestFrame(FrameRule rule,
                                                                            uint64_t totalBytes) noexcept
{
    if (totalBytes > rule.largestFrameBytes)
        return std::unexpected { CompileError { .code = CompileErrorCode::FrameTooLarge,
                                                .requested = totalBytes,
                                                .limit = rule.largestFrameBytes } };
    return {};
}

/// Whether @p frame keeps the target's rules: its size bound, and the stack at every call.
///
/// Every call leaves from the frame's bottom: calls to Wasm functions, the runtime stubs and the poll's slow
/// path (PollSlow) alike, as no instruction of the body moves the stack pointer. So one alignment covers
/// every call site: the frame's size, what the call into it pushed included, is a multiple of the stack
/// alignment. And every function calls the host convention (its entry poll's slow path), so its outgoing area
/// holds that convention's shadow space, which the callee may write, and the spill slots lie above it.
/// @param rule The target's frame rule.
/// @param stack The target's stack rule.
/// @param host The host convention's row (the stubs').
/// @param frameCost The Wasm stack values the function charges.
/// @param values Whether the function involves a v128.
/// @param frame The frame.
/// @return Nothing; FrameTooLarge for a frame past the size bound (guest input reaches it); or
///         InternalVerificationFailed (pass "frame") for one that misaligns a call, lacks the shadow space or
///         lays its spills into the outgoing area: an allocator bug refused, never run.
[[nodiscard]] constexpr std::expected<void, CompileError> checkFrame(FrameRule rule,
                                                                     StackRule stack,
                                                                     ConventionRow const& host,
                                                                     uint64_t frameCost,
                                                                     WideValues values,
                                                                     FrameLayout const& frame) noexcept
{
    if (auto const sized = checkFrameSize(rule, frameCost, values, frame.totalBytes); !sized)
        return sized;
    auto const alignment = std::max(stack.alignment, host.stackAlignment);
    // Above the spills: the saved registers and the context slot of a module that reloads its context (one
    // save area, P5b Decision D7), the caller's frame pointer and the return address.
    auto const reserved = stack.returnAddressBytes + stack.framePointerBytes
                          + stack.saveAreaBytes(frame.calleeSaved, frame.contextSlotBytes);
    auto const top = frame.totalBytes >= reserved ? frame.totalBytes - reserved : 0;
    auto const aligned = alignment != 0 && frame.totalBytes % alignment == 0;
    auto const shadowed = frame.outgoingBytes >= host.shadowSpaceBytes;
    auto const spillsAbove = frame.spillOffset >= frame.outgoingBytes && frame.spillBytes <= top
                             && frame.spillOffset <= top - frame.spillBytes;
    if (!aligned || !shadowed || !spillsAbove || frame.totalBytes < reserved)
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "frame" } };
    return {};
}

/// Whether @p frame's outgoing area covers every call site of @p function: each call's stack arguments and
/// result area, as the selector recorded them (MachineFunction::addCallSite()).
/// @return Nothing; or InternalVerificationFailed (pass "frame") for an area too small for a call: an
///         allocator bug refused, never run.
[[nodiscard]] inline std::expected<void, CompileError> checkOutgoingArea(MachineFunction const& function,
                                                                         FrameLayout const& frame) noexcept
{
    for (auto const& site: function.callSites())
        if (site.outgoingBytes > frame.outgoingBytes)
            return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                    .pass = "frame" } };
    return {};
}

} // namespace isoline::compiler::machine
