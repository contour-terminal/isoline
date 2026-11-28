// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <cstdint>
#include <cstdlib>
#include <format>
#include <iostream>
#include <string_view>

namespace isoline::runtime::testing
{

/// The exit status of a process that a contract check ended on purpose (endAtContractViolation()).
/// Not zero, so a run that reaches a [.contract] case by a wildcard fails rather than ending early
/// and looking green.
inline constexpr auto ContractViolationExitCode = 3;

/// How a violated native contract ends the process (ContractViolationHandler.cpp, linked into the unit tests
/// where contracts are native): as the contracts runtime ends it, or as endAtContractViolation() asks.
enum class ContractViolationEnding : uint8_t
{
    Abort, ///< Printed, then std::abort(): any violation but a [.contract] case's.
    Exit,  ///< Printed as core prints a failed Require(), then std::_Exit(ContractViolationExitCode).
};

/// How the next violated native contract ends the process: Abort until endAtContractViolation() runs.
inline auto contractViolationEnding = ContractViolationEnding::Abort;

/// Makes the next failed Require() or Guarantee(), or violated native contract, end the process normally,
/// after printing its text as core does ("[file:line] Precondition failed. condition"), instead of by
/// abort().
///
/// For the [.contract] test cases, each of which violates one contract on purpose: CTest runs each in
/// a process of its own and passes it on the check's text (tests/CMakeLists.txt). It judges a
/// process a signal ended as failed whatever it printed, hence the normal exit. The handler stays
/// installed for the rest of the process, which the violation ends.
inline void endAtContractViolation()
{
    // A check spelled as a native contract (GCC 16's -fcontracts) reaches the violation handler, not core's.
    contractViolationEnding = ContractViolationEnding::Exit;
    core::setFailHandler(
        [](std::string_view text, std::string_view message, std::string_view file, int line) {
            std::cerr << std::format("[{}:{}] {} {}\n", file, line, message, text) << std::flush;
            std::_Exit(ContractViolationExitCode);
        });
}

} // namespace isoline::runtime::testing
