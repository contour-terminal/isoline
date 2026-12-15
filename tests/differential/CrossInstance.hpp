// SPDX-License-Identifier: Apache-2.0
#pragma once

// Pairs of instances in one store, a consumer whose imports are a provider's exports, as the differential
// harness compares them: the calls between them cross instances, so that a callee runs in its own instance's
// context and a caller gets its own back after a call into the other one (P5b Decision D7, the dispatch
// rows' context load). The fuzz targets generate one module at a time (docs/fuzzing.md); these pairs are what
// stands in for a linked-pair target until it exists.

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "DifferentialRunner.hpp"
#include "Observation.hpp"

namespace isoline::differential
{

/// Two modules' texts: a provider, and a consumer that imports from it under the module name "provider".
struct InstancePair
{
    std::string provider; ///< The provider's text, instantiated first.
    std::string consumer; ///< The consumer's text, whose imports name the provider's exports.
};

/// A random pair of @p seed (the same pair for the same seed): a provider of functions of type
/// `(i32) -> i32` that read and write its own global and memory, tail-call each other and may trap, its table
/// of them; and a consumer with a global and a memory of its own whose functions reach the provider's by
/// return_call of an import, return_call_indirect through the provider's table and through a table of its own
/// holding imports, return_call_ref and call_ref of an import's reference, each of its exports reading its
/// own state after its call.
/// @param seed The pair's seed.
/// @return The pair.
[[nodiscard]] InstancePair generateInstancePair(uint64_t seed);

/// What @p participant makes of @p pair in @p lane: the provider and the consumer instantiated in one store
/// of FuzzLimits, the consumer's imports bound to the provider's exports by name, each of the consumer's
/// function exports called with each of @p arguments, in export order, then both instances' globals and
/// memories. One line each: a call's export, argument and outcome; an instance's state. Run on a thread of
/// the participant's stack when it names one.
/// @return The lines; or why the participant did not lower a module.
[[nodiscard]] std::expected<std::vector<std::string>, LoweringRefusal> instancePairCalls(
    Participant const& participant, Lane lane, InstancePair const& pair, std::span<uint32_t const> arguments);

} // namespace isoline::differential
