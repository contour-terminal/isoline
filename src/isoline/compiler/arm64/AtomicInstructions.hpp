// SPDX-License-Identifier: Apache-2.0
#pragma once

// How an arm64 atomic read-modify-write or compare-exchange is made, an AtomicReadModifyWrite or
// AtomicCompareExchange row's parameter (Selection.def): on its own so that the selection table names it
// without the lowering sequences that interpret it (Lowering.hpp's atomics section).

#include <cstdint>

namespace isoline::compiler::arm64
{

/// How an atomic read-modify-write or compare-exchange is made.
enum class AtomicInstructions : uint8_t
{
    Exclusive,             ///< An LL/SC loop of ldaxr and stlxr: every arm64.
    LargeSystemExtensions, ///< FEAT_LSE's single instruction (CpuFeature::Lse).
};

} // namespace isoline::compiler::arm64
