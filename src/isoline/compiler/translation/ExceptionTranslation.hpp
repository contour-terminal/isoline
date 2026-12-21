// SPDX-License-Identifier: Apache-2.0
#pragma once

// Exception handling's translation, as data and pure decisions (P5b Decisions D15 and D16): whether a
// module's calls are safepoints at all, which values a safepoint's root set reads, and where a landing pad
// finds the values its clause hands its label. The translator emits the safepoints, the exception edges and
// the landing pads from these.

#include <array>
#include <cstdint>
#include <span>

#include <isoline/Features.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::compiler::translation
{

/// Whether a module's calls are safepoints (P5b Decision D16).
enum class ExceptionSites : uint8_t
{
    /// None is: the module uses no exception handling, so no exception is thrown, caught or held in its
    /// frames, and its code is P5's (Compiler.p5CorpusIsByteIdenticalAtAll).
    None,
    /// Every call of the function index space and every throw is a safepoint: its exception roots and its
    /// root set's count, and, inside a try_table, its exception edges.
    AtEveryCall,
};

/// Whether a value holds an exnref (P5b Decision D16): what a safepoint's root set reads rather than counts.
enum class ExceptionReference : uint8_t
{
    No,  ///< A number, a vector, a function or an external reference, or a constant null: counted, not read.
    Yes, ///< An exnref: a root.
};

/// Which references a safepoint's root set reads (P20 Decisions D2, D6, D8).
enum class TracedReferences : uint8_t
{
    Exceptions, ///< Exnrefs only (P5b Decision D16): a compile without garbage collection.
    /// Exnrefs, every reference of the any hierarchy (an i31's and a null's too, which a collection leaves),
    /// and every externref, which may hold an externalized object (D2); never a function reference.
    ExceptionsAndObjects,
};

/// Which references a compile of @p features roots: objects too where they hold garbage collection
/// (rootMotionFor()), whether or not the module uses the feature, since an externref of any module may hold
/// an externalized object.
/// @param features The compile's features (CompileConfig::features).
/// @param lowered The features its target lowers (ITarget::loweredFeatures()).
[[nodiscard]] constexpr TracedReferences tracedReferencesFor(FeatureSet features, FeatureSet lowered) noexcept
{
    return rootMotionFor(features, lowered) == RootMotion::Moving ? TracedReferences::ExceptionsAndObjects
                                                                  : TracedReferences::Exceptions;
}

/// Whether a value is one of a safepoint's roots: what its root set reads rather than counts.
enum class RootReference : uint8_t
{
    No,  ///< A number, a vector, a function reference, or a reference the compile does not trace: counted.
    Yes, ///< A traced reference: a root, its cell read.
};

/// Under which TracedReferences a reference of an abstract heap is a root.
enum class TracedBy : uint8_t
{
    Never,      ///< None: a function reference, or bot, which no value has.
    Exceptions, ///< Both: the exception hierarchy's.
    Objects,    ///< ExceptionsAndObjects: the any and the extern hierarchies'.
    Composite,  ///< A concrete type: ExceptionsAndObjects for a struct or an array type, never a function's.
};

/// One abstract heap and when a reference of it is a root.
struct TracedHeapRow
{
    binary::AbstractHeapType heap; ///< The heap; equal to the row's index.
    TracedBy tracedBy;             ///< When a reference of it is a root.
};

/// Every abstract heap, at its enumerator's index.
inline constexpr auto TracedHeapTable = std::to_array<TracedHeapRow>({
    { .heap = binary::AbstractHeapType::Func, .tracedBy = TracedBy::Never },
    { .heap = binary::AbstractHeapType::Extern, .tracedBy = TracedBy::Objects },
    { .heap = binary::AbstractHeapType::Exn, .tracedBy = TracedBy::Exceptions },
    { .heap = binary::AbstractHeapType::NoFunc, .tracedBy = TracedBy::Never },
    { .heap = binary::AbstractHeapType::NoExtern, .tracedBy = TracedBy::Objects },
    { .heap = binary::AbstractHeapType::NoExn, .tracedBy = TracedBy::Exceptions },
    { .heap = binary::AbstractHeapType::Bot, .tracedBy = TracedBy::Never },
    { .heap = binary::AbstractHeapType::Any, .tracedBy = TracedBy::Objects },
    { .heap = binary::AbstractHeapType::Eq, .tracedBy = TracedBy::Objects },
    { .heap = binary::AbstractHeapType::I31, .tracedBy = TracedBy::Objects },
    { .heap = binary::AbstractHeapType::Struct, .tracedBy = TracedBy::Objects },
    { .heap = binary::AbstractHeapType::Array, .tracedBy = TracedBy::Objects },
    { .heap = binary::AbstractHeapType::None, .tracedBy = TracedBy::Objects },
    { .heap = binary::AbstractHeapType::Concrete, .tracedBy = TracedBy::Composite },
});

static_assert(meta::firstMisplacedRow<binary::LastAbstractHeapType>(TracedHeapTable, &TracedHeapRow::heap)
                  == meta::NoMisplacedRow,
              "TracedHeapTable has one row per AbstractHeapType, at its enumerator's index");

/// Whether a value of @p type is a root under @p traced (TracedHeapTable).
/// @param type The value type.
/// @param traced The compile's traced references.
/// @param module The module, whose type section a concrete heap type indexes.
/// @return Yes for a root; No otherwise.
[[nodiscard]] RootReference rootReferenceOf(binary::ValueType const& type,
                                            TracedReferences traced,
                                            binary::Module const& module) noexcept;

/// Whether @p module uses exception handling anywhere: a tag, defined or imported; an exnref at any type
/// position (a function type, a local, a global, a table's element, a block type, ref.null's heap, a typed
/// select's types); or an instruction of the feature (try_table, throw, throw_ref). One pass over the module,
/// iterative.
/// @param module The module.
/// @return AtEveryCall where it does; None otherwise.
[[nodiscard]] ExceptionSites exceptionSitesOf(binary::Module const& module);

/// Whether a compile of @p features makes its calls safepoints (P5b Decision D6): where the set holds
/// exception handling, every module's, whether it uses the feature or not; and where it holds garbage
/// collection (P20 Decision D5), since any callee may collect and any frame may hold an object.
/// @param features The compile's features (CompileConfig::features).
/// @param lowered The features its target lowers (ITarget::loweredFeatures()).
/// @return AtEveryCall where it does; None otherwise.
[[nodiscard]] constexpr ExceptionSites exceptionSitesFor(FeatureSet features, FeatureSet lowered) noexcept
{
    return features.has(Feature::ExceptionHandling) || rootMotionFor(features, lowered) == RootMotion::Moving
               ? ExceptionSites::AtEveryCall
               : ExceptionSites::None;
}

/// Whether a value of @p type holds an exnref: a reference into the exception hierarchy (exn, noexn).
/// @param type The value type.
/// @return Yes for one; No otherwise.
[[nodiscard]] ExceptionReference exceptionReferenceOf(binary::ValueType const& type) noexcept;

/// The ExecutionState::hostScratch cell a landing pad reads the caught exnref from, for a clause that hands
/// it to its label (binary::handsReference()): the cell after the payload's, which the unwinder writes the
/// payload to one value per cell (P5b Decision D15).
/// @param payload The values of the payload the clause hands its label: its tag's parameters for a clause
///                that catches by tag, none for catch_all_ref.
/// @return The cell.
[[nodiscard]] constexpr uint32_t exceptionReferenceCell(std::span<binary::ValueType const> payload) noexcept
{
    return static_cast<uint32_t>(payload.size());
}

/// Whether @p edges more exception edges keep a function's within @p limits, its @p carried so far included.
/// @param carried The edges its safepoints carry so far.
/// @param edges The edges of the next safepoint.
/// @param limits The compile's caps (maxExceptionEdges).
/// @return Whether they do.
[[nodiscard]] constexpr bool withinEdgeCap(uint64_t carried,
                                           uint64_t edges,
                                           CompileLimits const& limits) noexcept
{
    return edges <= limits.maxExceptionEdges && carried <= limits.maxExceptionEdges - edges;
}

/// Whether a safepoint of @p roots more roots keeps a function's stack-map slots within @p limits, its
/// @p listed so far included: each root is one slot (P5b Decision D16).
/// @param listed The slots its safepoints list so far.
/// @param roots The roots of the next safepoint.
/// @param limits The compile's caps (maxStackMapSlots).
/// @return Whether they do.
[[nodiscard]] constexpr bool withinStackMapSlotCap(uint64_t listed,
                                                   uint64_t roots,
                                                   CompileLimits const& limits) noexcept
{
    return roots <= limits.maxStackMapSlots && listed <= limits.maxStackMapSlots - roots;
}

} // namespace isoline::compiler::translation
