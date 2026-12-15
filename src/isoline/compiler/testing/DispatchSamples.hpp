// SPDX-License-Identifier: Apache-2.0
#pragma once

// The modules of the dispatch golden sequences (x86-64's Lowering.dispatchSequencesAreGolden, arm64's
// Arm64Lowering.dispatchSequencesAreGolden): one per dispatched call, function 0 making it once. Test
// support, linked into no shipped binary.

#include <array>
#include <string_view>

namespace isoline::compiler::testing
{

/// A module whose function 0 makes one dispatched call.
struct DispatchSample
{
    std::string_view name; ///< The instruction.
    std::string_view wat;  ///< The module.
};

/// call_indirect, return_call_indirect and call_ref, each the only call of function 0, of type (i32) -> i32:
/// the sequence a dispatched call takes, from the table check or the null check to the call, then the host
/// path and the traps out of line.
inline constexpr auto DispatchSamples = std::to_array<DispatchSample>({
    { .name = "call_indirect", .wat = R"((module (type $t (func (param i32) (result i32))) (table 2 funcref)
          (func (param i32) (result i32) (call_indirect (type $t) (local.get 0) (local.get 0)))))" },
    { .name = "return_call_indirect",
      .wat = R"((module (type $t (func (param i32) (result i32))) (table 2 funcref)
          (func (param i32) (result i32) (return_call_indirect (type $t) (local.get 0) (local.get 0)))))" },
    { .name = "call_ref", .wat = R"((module (type $t (func (param i32) (result i32)))
          (func (param (ref null $t)) (param i32) (result i32) (call_ref $t (local.get 1) (local.get 0)))))" },
});

} // namespace isoline::compiler::testing
