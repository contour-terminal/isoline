// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <utility>

#include <isoline/meta/EnumRows.hpp>

namespace isoline::fiber
{

/// Why a fiber, or the stack it runs on, could not be made.
enum class FiberError : uint8_t
{
    OutOfAddressSpace,      ///< The system refused to reserve the stack's address space.
    CommitRefused,          ///< The system refused to make the stack's pages readable and writable.
    ShadowStackUnavailable, ///< The process runs on a shadow stack and the system refused to map the fiber's.
    Unsupported,            ///< This build has no fiber backend for its target (FiberBackend::None).
    SystemRefused,          ///< The backend's system call refused (Task 2's WindowsFiber and UContext rows).
    BudgetSpent,            ///< A charging allocator's budget for fiber stacks would be passed.
};

/// The last FiberError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastFiberError = FiberError::BudgetSpent;

/// One FiberError and what it says.
struct FiberErrorRow
{
    FiberError error = FiberError::OutOfAddressSpace; ///< The error; equal to the row's index.
    std::string_view text;                            ///< What it says, for a message.
};

/// Every FiberError, at its enumerator's index.
inline constexpr auto FiberErrorTable = std::to_array<FiberErrorRow>({
    { .error = FiberError::OutOfAddressSpace, .text = "the system refused the fiber stack's address space" },
    { .error = FiberError::CommitRefused, .text = "the system refused to commit the fiber stack" },
    { .error = FiberError::ShadowStackUnavailable, .text = "the system refused the fiber's shadow stack" },
    { .error = FiberError::Unsupported, .text = "this build has no fiber backend for its target" },
    { .error = FiberError::SystemRefused, .text = "the fiber backend's system call refused" },
    { .error = FiberError::BudgetSpent, .text = "the fiber stack budget is spent" },
});

static_assert(meta::firstMisplacedRow<LastFiberError>(FiberErrorTable, &FiberErrorRow::error)
                  == meta::NoMisplacedRow,
              "FiberErrorTable has one row per enumerator, at its index");

/// What @p error says.
/// @param error The error.
/// @return Its row's text.
[[nodiscard]] constexpr std::string_view describe(FiberError error) noexcept
{
    return FiberErrorTable[std::to_underlying(error)].text;
}

} // namespace isoline::fiber
