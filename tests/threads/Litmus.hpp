// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <set>
#include <string_view>
#include <vector>

namespace isoline::testing
{

/// One agent of a litmus row: the body of its `run` function, whose locations are sequentially consistent
/// atomic words of one shared memory, x at 0 and y at 8.
struct LitmusAgent
{
    std::string_view body; ///< The body of `run`, in the text format.
    uint32_t results = 0;  ///< How many i32 values `run` returns: the values it loaded, in its order.
};

/// One litmus row: its agents, and every outcome sequential consistency allows, which is what a seq-cst
/// program on a correct engine may show and all it may show (T3; D10).
struct LitmusRow
{
    std::string_view name;           ///< The test's usual name.
    std::vector<LitmusAgent> agents; ///< Its agents, each run on a store of its own.
    /// The words read once every agent ended, appended to the outcome: where the outcome is the final
    /// memory, not what the agents loaded.
    std::vector<uint32_t> finalWords;
    /// Each outcome SC allows: every agent's results in agent order, then the final words.
    std::set<std::vector<uint32_t>> allowed;
};

/// The litmus rows: store buffering, message passing, load buffering, independent reads of independent
/// writes, and 2+2W. Adding a row is adding an entry.
/// @return The rows.
[[nodiscard]] inline std::vector<LitmusRow> const& litmusRows()
{
    static auto const rows = std::vector<LitmusRow> {
        // SB: each agent stores to one location and loads the other; both loading 0 needs a load before
        // the other agent's store, which follows its own store.
        { .name = "SB",
          .agents = { { .body =
                            "(i32.atomic.store (i32.const 0) (i32.const 1)) (i32.atomic.load (i32.const 8))",
                        .results = 1 },
                      { .body =
                            "(i32.atomic.store (i32.const 8) (i32.const 1)) (i32.atomic.load (i32.const 0))",
                        .results = 1 } },
          .finalWords = {},
          .allowed = { { 0, 1 }, { 1, 0 }, { 1, 1 } } },
        // MP: data at x, then the flag at y; a reader that sees the flag must see the data.
        { .name = "MP",
          .agents = { { .body = "(i32.atomic.store (i32.const 0) (i32.const 1)) "
                                "(i32.atomic.store (i32.const 8) (i32.const 1))",
                        .results = 0 },
                      { .body = "(i32.atomic.load (i32.const 8)) (i32.atomic.load (i32.const 0))",
                        .results = 2 } },
          .finalWords = {},
          .allowed = { { 0, 0 }, { 0, 1 }, { 1, 1 } } },
        // LB: each agent loads one location, then stores to the other; both loading 1 is a cycle.
        { .name = "LB",
          .agents = { { .body =
                            "(i32.atomic.load (i32.const 0)) (i32.atomic.store (i32.const 8) (i32.const 1))",
                        .results = 1 },
                      { .body =
                            "(i32.atomic.load (i32.const 8)) (i32.atomic.store (i32.const 0) (i32.const 1))",
                        .results = 1 } },
          .finalWords = {},
          .allowed = { { 0, 0 }, { 0, 1 }, { 1, 0 } } },
        // IRIW: two writers, two readers reading in opposite orders; the readers may not disagree on the
        // order of the writes (1, 0 and 1, 0). Every other outcome is allowed.
        { .name = "IRIW",
          .agents = { { .body = "(i32.atomic.store (i32.const 0) (i32.const 1))", .results = 0 },
                      { .body = "(i32.atomic.store (i32.const 8) (i32.const 1))", .results = 0 },
                      { .body = "(i32.atomic.load (i32.const 0)) (i32.atomic.load (i32.const 8))",
                        .results = 2 },
                      { .body = "(i32.atomic.load (i32.const 8)) (i32.atomic.load (i32.const 0))",
                        .results = 2 } },
          .finalWords = {},
          .allowed = { { 0, 0, 0, 0 },
                       { 0, 0, 0, 1 },
                       { 0, 0, 1, 0 },
                       { 0, 0, 1, 1 },
                       { 0, 1, 0, 0 },
                       { 0, 1, 0, 1 },
                       { 0, 1, 1, 0 },
                       { 0, 1, 1, 1 },
                       { 1, 0, 0, 0 },
                       { 1, 0, 0, 1 },
                       { 1, 0, 1, 1 },
                       { 1, 1, 0, 0 },
                       { 1, 1, 0, 1 },
                       { 1, 1, 1, 0 },
                       { 1, 1, 1, 1 } } },
        // 2+2W: each agent writes both locations, in opposite orders; the final values are the outcome, and
        // 1, 1 would need each agent's second write before the other's first.
        { .name = "2+2W",
          .agents = { { .body = "(i32.atomic.store (i32.const 0) (i32.const 1)) "
                                "(i32.atomic.store (i32.const 8) (i32.const 2))",
                        .results = 0 },
                      { .body = "(i32.atomic.store (i32.const 8) (i32.const 1)) "
                                "(i32.atomic.store (i32.const 0) (i32.const 2))",
                        .results = 0 } },
          .finalWords = { 0, 8 },
          .allowed = { { 1, 2 }, { 2, 1 }, { 2, 2 } } },
    };
    return rows;
}

} // namespace isoline::testing
