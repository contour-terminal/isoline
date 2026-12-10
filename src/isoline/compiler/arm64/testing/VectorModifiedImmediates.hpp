// SPDX-License-Identifier: Apache-2.0
#pragma once

// The derivation of VectorModifiedImmediates.def, from decodeVectorModifiedImmediate() alone: what the
// generator (tools/GenerateVectorModifiedImmediates.cpp) writes, and what Arm64Immediates'
// modifiedImmediatesRoundTrip compares the checked-in table with at run time. A header, so that the generator
// links nothing of the library. Test support, linked into no shipped binary.

#include <algorithm>
#include <cstdint>
#include <ranges>
#include <tuple>
#include <vector>

#include <isoline/compiler/arm64/Immediates.hpp>

namespace isoline::compiler::arm64::testing
{

/// Every value a vector modified immediate writes, once, at the first VectorImmediateFormTable form (and
/// within it the smallest cmode, then the smallest imm8) that writes it, sorted by value.
/// @return The rows VectorModifiedImmediates.def must hold, in its order.
[[nodiscard]] inline std::vector<VectorModifiedImmediateRow> deriveVectorModifiedImmediates()
{
    struct Candidate
    {
        VectorModifiedImmediateRow row;
        std::size_t preference; ///< The order the forms, their cmodes and imm8 are tried in.
    };
    auto candidates = std::vector<Candidate> {};
    for (auto const& form: VectorImmediateFormTable)
        for (auto const step: std::views::iota(uint8_t { 0 }, form.cmodes))
            for (auto const imm8: std::views::iota(0, 256))
            {
                auto const encoding =
                    VectorModifiedImmediate { .op = form.op,
                                              .cmode =
                                                  static_cast<uint8_t>(form.cmode + (form.cmodeStep * step)),
                                              .imm8 = static_cast<uint8_t>(imm8) };
                if (auto const value = decodeVectorModifiedImmediate(encoding))
                    candidates.push_back({ .row = { .value = *value, .encoding = encoding },
                                           .preference = candidates.size() });
            }
    std::ranges::sort(candidates, {}, [](Candidate const& candidate) {
        return std::tuple { candidate.row.value, candidate.preference };
    });
    auto rows = std::vector<VectorModifiedImmediateRow> {};
    for (auto const& candidate: candidates)
        if (rows.empty() || rows.back().value != candidate.row.value)
            rows.push_back(candidate.row);
    return rows;
}

} // namespace isoline::compiler::arm64::testing
