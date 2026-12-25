// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>

namespace isoline::wit
{

/// The caps on what reading WIT may cost, given to every reader of WIT when it is constructed and fixed
/// thereafter.
///
/// WIT is input an embedder may not control: every resource reading it holds grows with the text, and
/// these caps bound each one, so that a hostile package costs a positioned error, never memory or time
/// beyond them.
struct WitLimits
{
    /// The largest source file accepted, in bytes. Required below 2^32: positions keep 32-bit lines.
    std::size_t maxSourceBytes = std::size_t { 16 } << 20U;

    /// The most files one package graph may read.
    uint32_t maxFiles = 4'096;

    /// The most packages one package graph may hold.
    uint32_t maxPackages = 1'024;

    /// The longest identifier, version or integer token accepted, in bytes.
    uint32_t maxIdentifierBytes = 1'024;

    /// The deepest nesting of type expressions accepted: P11's maxTypeDepth, so that every type a WIT
    /// document spells is one a component may carry. Resolution holds types to it through named types and
    /// aliases too (wit-parser 0.264's MAX_TYPE_DEPTH): a type this many deep is refused.
    uint32_t maxTypeNesting = 100;

    /// The most syntax nodes (items, functions, fields, cases, type expressions) one document may hold.
    uint32_t maxItems = 1'000'000;

    /// The most syntax nodes every document of one package graph may hold together (maxItems for each).
    uint32_t maxGraphItems = 4'000'000;

    /// The most source bytes every file of one package graph may hold together (maxSourceBytes for each).
    std::size_t maxGraphSourceBytes = std::size_t { 64 } << 20U;

    /// The most entries every world of one package graph may hold together, as `include` and elaboration
    /// make them: an `include` copies the included world's entries, so a chain of worlds each including the
    /// one before holds quadratically many.
    uint32_t maxWorldEntries = 1'000'000;
};

} // namespace isoline::wit
