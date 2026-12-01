// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>

#include <isoline/compiler/CompileError.hpp>

namespace isoline::compiler
{

/// How many live-in entries liveness charges at once, ahead of the entries the charge covers: so that a
/// charge is a call per batch, not per entry.
inline constexpr uint64_t LiveInChargeBatch = 4'096;

/// Where liveness (machine::computeLiveIntervals()) charges the live-in entries it finds, before it stores
/// them. Liveness is the one analysis whose size a function's reservation (compileReservationOf()) cannot
/// bound: it can be the product of two input dimensions, the values live across blocks × those blocks, while
/// a reservation is linear in the body. A compile charges the entries to its arena on top of the function's
/// reservation (CompileLiveInEntryBytes each), so that what the function allocates stays within what it
/// reserved, and the budget refuses the function before its liveness, not after.
class ILiveInCharge
{
  public:
    /// Charges @p entries more live-in entries, before any of them is stored.
    /// @param entries The entries.
    /// @return Nothing; or BudgetExceeded (the bytes requested, the budget as the limit) when the compile's
    ///         budget cannot take them.
    [[nodiscard]] virtual std::expected<void, CompileError> charge(uint64_t entries) = 0;

  protected:
    /// Never destroyed through: a charge is passed by reference, owned by whoever made it.
    ~ILiveInCharge() = default;
    ILiveInCharge() = default;
    ILiveInCharge(ILiveInCharge const&) = default;
    ILiveInCharge(ILiveInCharge&&) = default;
    ILiveInCharge& operator=(ILiveInCharge const&) = default;
    ILiveInCharge& operator=(ILiveInCharge&&) = default;
};

/// The charge of liveness run outside a compile (a test, a tool): nothing.
class NoLiveInCharge final: public ILiveInCharge
{
  public:
    [[nodiscard]] std::expected<void, CompileError> charge(uint64_t /*entries*/) override { return {}; }
};

} // namespace isoline::compiler
