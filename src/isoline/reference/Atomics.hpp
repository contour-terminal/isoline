// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/runtime/AtomicExecution.hpp>

// The reference interpreter's own step of an atomic access (P21 B-I1): what it reads, what it writes and
// whether it writes, written out plainly from the threads proposal's text rather than taken from the kernels
// every other engine runs (runtime::executeAtomicAccess()), so that the differential lane T1 (reference ×
// interpreter) catches a fault in those. Only the order of the checks before the access stays shared
// (runtime::checkAtomicAddress() and its AtomicTrapOrderTable): it is a table, not a computation.

namespace isoline::reference
{

/// Whether an atomic access wrote the bytes it accessed.
enum class AtomicWrite : uint8_t
{
    None,    ///< It only read them: a load, or a compare-exchange whose expected value did not match.
    Written, ///< It wrote them, perhaps with what they held.
};

/// What one atomic access did.
struct AtomicStep
{
    uint64_t result;   ///< What it pushes, as raw bits of its value type: what the bytes held; 0 for a store.
    AtomicWrite write; ///< Whether it wrote the bytes.
};

/// The value an atomic @p operation leaves in @p widthBytes bytes that held @p old, by the threads proposal's
/// text: the operands wrap to the width first, and the result is masked to it. A load leaves @p old, as does
/// a compare-exchange whose expected value differs from it.
/// Precondition (checked): @p widthBytes is 1, 2, 4 or 8.
/// @param operation The operation.
/// @param widthBytes The bytes it accesses.
/// @param old What the bytes held, zero-extended.
/// @param operands Its operands after the address (runtime::AtomicOperands).
/// @return What the bytes then hold, zero-extended.
[[nodiscard]] uint64_t atomicNextValue(binary::AtomicOperation operation,
                                       uint32_t widthBytes,
                                       uint64_t old,
                                       runtime::AtomicOperands const& operands) noexcept;

/// Executes the atomic access @p row at the checked effective address @p effective of @p memory: on a shared
/// memory as a sequentially consistent compare-exchange loop over the build's atomic cell, which retries
/// until no other agent wrote between its read and its write; on an unshared one as a plain read and write
/// of little-endian bytes. A load and a compare-exchange that does not match write nothing.
/// @param row The access.
/// @param memory The memory; @p effective is aligned to the row's width and within its length.
/// @param effective The effective address.
/// @param operands Its operands (runtime::AtomicOperands).
/// @return What it pushes, and whether it wrote.
[[nodiscard]] AtomicStep executeAtomicStep(binary::AtomicAccessRow const& row,
                                           runtime::AtomicMemory const& memory,
                                           uint64_t effective,
                                           runtime::AtomicOperands const& operands) noexcept;

} // namespace isoline::reference
