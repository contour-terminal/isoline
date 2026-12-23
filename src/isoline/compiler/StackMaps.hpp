// SPDX-License-Identifier: Apache-2.0
#pragma once

// The compiled exception and stack-map records (P5b D15, D16): what the unwinder reads of a module's code to
// find, at each return address on the stack, the Wasm frame's open labels, its try_tables and their clauses,
// the landing pad each clause goes on at, and the frame's exception roots. CompiledCode holds them as flat
// vectors that index each other; every offset is into CompiledCode::code, so they are position independent
// and P8 serializes them as they are. Pure data: the compile writes them (P5b Task 12) and the unwinder reads
// them (P5b Task 13).

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include <isoline/binary/Module.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::compiler
{

/// What names no handler: an ExceptionSite outside every try_table of its function, or the outermost
/// try_table's HandlerRecord::parent.
inline constexpr auto NoHandler = std::numeric_limits<uint32_t>::max();

/// What a call site is to the unwinder.
enum class SiteKind : uint8_t
{
    /// A call of a Wasm function, an import or a host function, or a wait's stub call: its frame is a Wasm
    /// frame.
    Call,
    Throw,     ///< A throw or throw_ref's stub call: the frame the exception starts unwinding from.
    Discarded, ///< A host tail call's out-of-line call (P5b D7): a native frame only, no Wasm frame of its
               ///< own.
};

/// The last SiteKind enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSiteKind = SiteKind::Discarded;

/// What unwinding past a site's frame does to the Wasm frames: the depth and stack it releases, the labels it
/// counts, and whether its handlers catch.
enum class SiteFrame : uint8_t
{
    Logical,  ///< A Wasm frame: its labels and the frame count as items, its handlers may catch, and leaving
              ///< it releases its depth and stack charge (ResumeTarget::logicalFrames).
    Physical, ///< A native frame only: popped (ResumeTarget::physicalFrames), nothing counted or released,
              ///< and no handler of it catches.
};

/// What a site's records may hold beyond its return address and function.
enum class SiteRecords : uint8_t
{
    Empty, ///< Nothing: label depth 0, no handler, no landing pad, and a stack map with no slot and no
           ///< opaque item (a native frame only, P5b D7).
    Kept,  ///< Its labels, handlers, landing pads and roots, as its Wasm frame has them.
};

/// One SiteKind: what the unwinder does with a frame stopped at a site of it.
struct SiteKindRow
{
    SiteKind kind;         ///< The kind; equal to the row's index.
    std::string_view name; ///< Its name, for diagnostics.
    SiteFrame frame;       ///< Whether its frame is a Wasm frame.
    /// What its records hold: what the compile writes for it (buildExceptionTables()), and what a load of an
    /// object holds it to (object::structureRules()).
    SiteRecords records;
};

/// Every SiteKind, at its enumerator's index.
inline constexpr auto SiteKindTable = std::to_array<SiteKindRow>({
    { .kind = SiteKind::Call, .name = "call", .frame = SiteFrame::Logical, .records = SiteRecords::Kept },
    { .kind = SiteKind::Throw, .name = "throw", .frame = SiteFrame::Logical, .records = SiteRecords::Kept },
    { .kind = SiteKind::Discarded,
      .name = "discarded",
      .frame = SiteFrame::Physical,
      .records = SiteRecords::Empty },
});

static_assert(meta::firstMisplacedRow<LastSiteKind>(SiteKindTable, &SiteKindRow::kind)
                  == meta::NoMisplacedRow,
              "SiteKindTable has one row per SiteKind, at its enumerator's index");

/// The row of @p kind.
[[nodiscard]] constexpr SiteKindRow const& siteKindRow(SiteKind kind) noexcept
{
    return SiteKindTable[static_cast<std::size_t>(kind)];
}

/// One call site of compiled code an exception may unwind through, keyed by its return address
/// (CompiledCode::exceptionSites, sorted by returnOffset, unique).
struct ExceptionSite
{
    uint32_t returnOffset = 0; ///< The offset into CompiledCode::code of the call's return address.
    uint32_t codeIndex = 0;    ///< The function it lies in, by its code index.
    uint32_t labelDepth = 0;   ///< The block, loop, if and try_table labels open at the site.
    /// The innermost try_table around the site, as an index into CompiledCode::handlers; NoHandler for none.
    uint32_t innermostHandler = NoHandler;
    /// The landing pad of the first clause the site tries, as an index into CompiledCode::landingPads: the
    /// clauses of its try_tables, the innermost's first, each try_table's in order, take consecutive pads.
    uint32_t firstLandingPad = 0;
    /// How many landing pads the site has from firstLandingPad on: one per clause of every try_table on its
    /// handler chain (innermostHandler, then each parent); 0 for a site without handlers, a Discarded one's.
    uint32_t landingPadCount = 0;
    uint32_t stackMap = 0;          ///< Its exception roots, as an index into CompiledCode::stackMaps.
    SiteKind kind = SiteKind::Call; ///< What its frame is to the unwinder.

    /// Whether both are the same site.
    [[nodiscard]] bool operator==(ExceptionSite const&) const = default;
};

/// One try_table of compiled code (CompiledCode::handlers): its clauses, and the try_table around it.
struct HandlerRecord
{
    uint32_t labelDepth = 0; ///< The labels open inside it, its own included.
    /// The try_table around it in its function, an index below its own; NoHandler for none.
    uint32_t parent = NoHandler;
    uint32_t clausesBegin = 0; ///< Its first clause, as an index into CompiledCode::catches.
    uint32_t clausesCount = 0; ///< The number of its clauses.

    /// Whether both are the same handler.
    [[nodiscard]] bool operator==(HandlerRecord const&) const = default;
};

/// One catch clause of a try_table of compiled code (CompiledCode::catches).
struct CatchRecord
{
    binary::CatchKind kind = binary::CatchKind::Catch; ///< What it catches, and what it hands its label.
    /// The tag it catches, as its function's module indexes it (matched through the frame's own instance's
    /// InstanceContext::tags); Catch and CatchRef only.
    uint32_t tag = 0;

    /// Whether both are the same clause.
    [[nodiscard]] bool operator==(CatchRecord const&) const = default;
};

/// The roots of one site (CompiledCode::stackMaps, sorted by codeOffset, unique): the root cells of every
/// traced reference in the reference's root set there (an exnref; and, in a compile with garbage collection,
/// an object or an externref, P20 Decision D6), dead ones included unless the root policy is Live, as
/// frame-pointer-relative spill slots, each holding a one-word RefWord; and how many items of the root set it
/// does not read. A slot may be listed twice, for two items one cell backs: each is a logical root, and the
/// cell is forwarded once (D18).
struct StackMapEntry
{
    uint32_t codeOffset = 0;  ///< The offset into CompiledCode::code of its site's return address.
    uint32_t firstSlot = 0;   ///< Its first slot, as an index into CompiledCode::stackMapSlots.
    uint32_t slotCount = 0;   ///< How many slots it has.
    uint32_t opaqueCount = 0; ///< The items of the root set it does not read: untraced or, under Live, dead.

    /// Whether both are the same entry.
    [[nodiscard]] bool operator==(StackMapEntry const&) const = default;
};

static_assert(sizeof(StackMapEntry) == StackMapEntryBytes && sizeof(int32_t) == StackMapSlotBytes,
              "the artifact cap's per-entry and per-slot bytes are the records' sizes (P5b Decision D22)");

} // namespace isoline::compiler
