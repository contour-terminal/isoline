// SPDX-License-Identifier: Apache-2.0
#pragma once

// Building the compiled exception and stack-map records (StackMaps.hpp, P5b Decisions D15 and D16) from what
// each function's allocation and encoding placed: its safepoints' return addresses, their roots' cells as
// frame-pointer-relative slots, its handlers and their clauses, and its landing pads. The tables come out
// sorted by return address over the whole module, however the functions and their out-of-line paths laid
// their calls out, and equal for equal input, whatever the heap (StackMaps.sortedAndDeterministic).

#include <cstdint>
#include <expected>
#include <span>
#include <vector>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>

namespace isoline::compiler
{

/// One safepoint as its function's encoding placed it.
struct SiteRecord
{
    uint32_t returnOffset = 0;         ///< Its return address, as an offset into the module's code.
    SiteKind kind = SiteKind::Call;    ///< What its frame is to the unwinder.
    uint32_t labelDepth = 0;           ///< The labels open at it.
    uint32_t handler = NoHandler;      ///< Its innermost handler, by index among its function's; NoHandler.
    uint32_t opaqueCount = 0;          ///< The items of its root set that hold no exnref.
    std::span<int32_t const> slots {}; ///< Its roots' cells, frame-pointer relative.
    std::span<uint32_t const> landingPads {}; ///< Per exception edge, in unwind order, its pad's code offset.
};

/// One function's part of the records.
struct FunctionSites
{
    uint32_t codeIndex = 0;                     ///< The function, by its code index.
    std::span<HandlerRecord const> handlers {}; ///< Its try_tables with clauses, parents by its own indices.
    std::span<CatchRecord const> catches {};    ///< Their clauses, clausesBegin by its own indices.
    std::span<SiteRecord const> sites {};       ///< Its safepoints, in any order.
};

/// The records of a module's code, as CompiledCode holds them (its exceptionSites to stackMapSlots).
struct ExceptionTables
{
    std::vector<ExceptionSite> exceptionSites {}; ///< Sorted by returnOffset, unique.
    std::vector<HandlerRecord> handlers {};       ///< Each function's in a run, a parent before its children.
    std::vector<CatchRecord> catches {};          ///< Each handler's clauses in a run.
    std::vector<uint32_t> landingPads {};         ///< Per site, its clauses' pads in a run.
    std::vector<StackMapEntry> stackMaps {};      ///< Sorted by codeOffset, unique: one per site.
    std::vector<int32_t> stackMapSlots {};        ///< Each map's slots in a run.

    /// Whether both are the same records.
    [[nodiscard]] bool operator==(ExceptionTables const&) const = default;
};

/// Builds the records of @p functions: each function's handlers and clauses rebased onto the module's, each
/// site's map and pads, every site then in the order of its return address (one map per site, so the maps
/// are sorted by codeOffset too). A Discarded site is a native frame only (P5b Decision D7): it keeps no
/// roots, no handler and no pads, whatever its record says. Iterative; O(n log n) in the sites.
/// @param functions The functions with safepoints, in any order; each site's return offset unique.
/// @param limits The caps: a function's slots over all its sites at most maxStackMapSlots.
/// @return The records; or TooManyStackMapSlots, naming the function.
[[nodiscard]] std::expected<ExceptionTables, CompileError> buildExceptionTables(
    std::span<FunctionSites const> functions, CompileLimits const& limits);

/// The site of @p returnOffset among @p sites, sorted by returnOffset: what the unwinder looks a return
/// address up in, wherever its call lies, in its function's body or in an out-of-line path after it.
/// @return It; null where no site has that return address.
[[nodiscard]] ExceptionSite const* findExceptionSite(std::span<ExceptionSite const> sites,
                                                     uint32_t returnOffset) noexcept;

/// The offset of the frame pointer from the frame's bottom under @p rule: below the caller's frame pointer
/// the prologue saved and what the call pushed (x86-64: rbp at the saved rbp, the saves below it); and, where
/// the frame pointer stands at the save area's bottom, below the saves and the context slot too (arm64: x29
/// at its frame record, the area above it).
/// @param frame The function's frame.
/// @param rule The target's stack rule.
[[nodiscard]] constexpr int64_t framePointerOffset(machine::FrameLayout const& frame,
                                                   machine::StackRule const& rule) noexcept
{
    auto const top =
        static_cast<int64_t>(frame.totalBytes) - rule.returnAddressBytes - rule.framePointerBytes;
    if (rule.framePointerPlacement == machine::FramePointerPlacement::AboveTheSaves)
        return top;
    return top - static_cast<int64_t>(rule.saveAreaBytes(frame.calleeSaved, frame.contextSlotBytes));
}

/// A frame's spill range, frame-pointer relative (FrameDescription::spillOffset and spillBytes): where its
/// root cells lie (P5b Decision D16).
struct SpillRange
{
    int32_t offset = 0; ///< Its start, from the frame pointer.
    uint32_t bytes = 0; ///< Its bytes.

    /// Whether both are the same range.
    [[nodiscard]] constexpr bool operator==(SpillRange const&) const noexcept = default;
};

/// The spill range of @p frame under @p rule.
[[nodiscard]] constexpr SpillRange spillRangeOf(machine::FrameLayout const& frame,
                                                machine::StackRule const& rule) noexcept
{
    return SpillRange { .offset = static_cast<int32_t>(static_cast<int64_t>(frame.spillOffset)
                                                       - framePointerOffset(frame, rule)),
                        .bytes = static_cast<uint32_t>(frame.spillBytes) };
}

/// Appends the slots of @p safepoint of @p function, allocated with @p frame, to @p slots: each root's cell,
/// frame-pointer relative, in its roots' order (Require: every root has its cell). A Discarded site has none.
/// @param function The allocated function.
/// @param safepoint One of its safepoints.
/// @param frame Its frame.
/// @param rule The target's stack rule.
/// @param slots Where the slots go.
void appendRootSlots(machine::MachineFunction const& function,
                     machine::MachineSafepoint const& safepoint,
                     machine::FrameLayout const& frame,
                     machine::StackRule const& rule,
                     std::vector<int32_t>& slots);

} // namespace isoline::compiler
