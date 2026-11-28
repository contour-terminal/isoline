// SPDX-License-Identifier: Apache-2.0
//
// The unit tests' contract violation handler, linked into isoline_test where contracts are native: a check
// spelled as a contract (ISOLINE_PRE, a contract_assert) reports to the contracts runtime, not to core's fail
// handler. A
// [.contract] case asks for a normal exit after core's text (endAtContractViolation()), which CTest's row
// matches; any other violation aborts, as the runtime's default handler does.
#include <contracts>
#include <cstdio>
#include <cstdlib>

#include <isoline/runtime/testing/ContractViolation.hpp>

/// Replaces the violation handler of the contracts runtime (libstdc++exp on GCC).
/// @param violation The contract that failed.
void handle_contract_violation(std::contracts::contract_violation const& violation);

void handle_contract_violation(std::contracts::contract_violation const& violation)
{
    auto const& where = violation.location();
    std::fprintf(
        stderr, "[%s:%u] Precondition failed. %s\n", where.file_name(), where.line(), violation.comment());
    std::fflush(stderr);
    if (isoline::runtime::testing::contractViolationEnding
        == isoline::runtime::testing::ContractViolationEnding::Exit)
        std::_Exit(isoline::runtime::testing::ContractViolationExitCode);
    std::abort();
}
