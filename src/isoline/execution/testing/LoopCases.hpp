// SPDX-License-Identifier: Apache-2.0
#pragma once

// The executed loop cases every backend runs: loops whose shape the code generator changes (latch
// rotation, a counter's branch on its own flags, constants and the interrupt flag's address hoisted under a
// register budget, a read-modify-write of an unshared memory, accesses whose index's known bits drop a
// check), compiled from WebAssembly with the passes, called, and their result compared with what the loop
// computes, worked out here independently of the code. Test support.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/execution/testing/AtomicCases.hpp>
#include <isoline/execution/testing/CompileOne.hpp>

namespace isoline::execution::testing::loops
{

/// One executed loop: a module of one function (i32) -> i64, its argument, and what it returns.
struct LoopCase
{
    std::string name;   ///< What it exercises.
    std::string module; ///< The module, in the text format.
    uint32_t argument;  ///< What the function is called with.
    uint64_t expected;  ///< What it returns.
    /// The jumps back to its header its code keeps (x86-64's jmp, arm64's b): latches that
    /// machine::latchesBeforeHeaders() leaves after their header. It moves one latch per header, and only one
    /// that its layout predecessor's two-way branch falls past.
    uint32_t backwardJumps = 0;
};

/// A loop of @p width live i64 accumulators, each adding its own constant every iteration, @p count times:
/// more constants and values than any budget leaves room for once @p width is large, so that hoisting stops
/// at the budget; returns the accumulators' xor.
inline LoopCase pressureCase(uint32_t width, uint32_t count)
{
    auto locals = std::string {};
    auto body = std::string {};
    auto result = std::string { "(i64.const 0)" };
    auto expected = uint64_t { 0 };
    for (auto const index: std::views::iota(uint32_t { 1 }, width + 1))
    {
        auto const constant = (uint64_t { 0x1234'5678'9ULL } * index) + index;
        locals += " (local i64)";
        body += std::format(" (local.set {0} (i64.add (local.get {0}) (i64.const {1})))", index, constant);
        result = std::format("(i64.xor {} (local.get {}))", result, index);
        expected ^= constant * count;
    }
    return { .name = std::format("{} accumulators", width),
             .module = std::format(
                 "(module (func (param i32) (result i64){}"
                 " (loop $next{} (br_if $next (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                 " {}))",
                 locals,
                 body,
                 result),
             .argument = count,
             .expected = expected };
}

/// A loop whose latch passes its two carried values back swapped, (a, b) to (b, a), @p count times, each
/// iteration folding a into an order-sensitive sum: the latch's arguments are a cycle, which the moves into
/// the header's parameters must break.
inline LoopCase swappingCase(uint32_t count)
{
    auto expected = uint64_t { 0 };
    auto a = uint64_t { 1 };
    auto b = uint64_t { 10 };
    for ([[maybe_unused]] auto const iteration: std::views::iota(uint32_t { 0 }, count))
    {
        expected = (expected * 3) + a;
        std::swap(a, b);
    }
    return { .name = "latch arguments swapped",
             .module =
                 "(module (func (param i32) (result i64) (local i64 i64 i64 i64)"
                 " (local.set 1 (i64.const 1)) (local.set 2 (i64.const 10))"
                 " (loop $next (local.set 3 (i64.add (i64.mul (local.get 3) (i64.const 3)) (local.get 1)))"
                 " (local.set 4 (local.get 1)) (local.set 1 (local.get 2)) (local.set 2 (local.get 4))"
                 " (br_if $next (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                 " (local.get 3)))",
             .argument = count,
             .expected = expected };
}

/// The executed loop cases.
inline std::vector<LoopCase> loopCases()
{
    auto cases = std::vector<LoopCase> {
        // A counter counted down to zero: the back edge is the counter's own branch.
        { .name = "counting down",
          .module = "(module (func (param i32) (result i64) (local i64)"
                    " (loop $next (local.set 1 (i64.add (local.get 1) (i64.const 3)))"
                    " (br_if $next (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                    " (local.get 1)))",
          .argument = 1000,
          .expected = 3000 },
        // A counter that wraps through zero's neighbour: its flags tell zero from every other value.
        { .name = "counting up to zero",
          .module = "(module (func (param i32) (result i64) (local i64)"
                    " (loop $next (local.set 1 (i64.add (local.get 1) (i64.const 1)))"
                    " (br_if $next (local.tee 0 (i32.add (local.get 0) (i32.const 1)))))"
                    " (local.get 1)))",
          .argument = 0xFFFF'FF00U,
          .expected = 0x100 },
        // Nested loops: the inner latch rotates inside the outer loop.
        { .name = "nested",
          .module = "(module (func (param i32) (result i64) (local i32 i64)"
                    " (loop $outer (local.set 1 (i32.const 7))"
                    " (loop $inner (local.set 2 (i64.add (local.get 2) (i64.const 2)))"
                    " (br_if $inner (local.tee 1 (i32.sub (local.get 1) (i32.const 1)))))"
                    " (br_if $outer (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                    " (local.get 2)))",
          .argument = 50,
          .expected = uint64_t { 50 } * 7 * 2 },
        // Two loops in sequence: the first exits into the second's header, and both rotate.
        { .name = "loops in sequence",
          .module = "(module (func (param i32) (result i64) (local i64)"
                    " (loop $first (local.set 1 (i64.add (local.get 1) (i64.const 3)))"
                    " (br_if $first (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                    " (local.set 0 (i32.const 9))"
                    " (loop $second (local.set 1 (i64.add (local.get 1) (i64.const 5)))"
                    " (br_if $second (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                    " (local.get 1)))",
          .argument = 40,
          .expected = (uint64_t { 40 } * 3) + (uint64_t { 9 } * 5) },
        // An unshared memory's read-modify-write, its result dropped, every iteration: a plain access.
        { .name = "unshared read-modify-write",
          .module =
              "(module (memory 1 1) (func (param i32) (result i64)"
              " (loop $next (drop (i32.atomic.rmw.add (i32.const 8) (i32.const 3)))"
              " (drop (i64.atomic.rmw.sub (i32.const 16) (i64.const 1)))"
              " (drop (i32.atomic.rmw.xor (i32.const 24) (local.get 0)))"
              " (br_if $next (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
              " (i64.add (i64.add (i64.extend_i32_u (i32.atomic.load (i32.const 8)))"
              " (i64.atomic.load (i32.const 16))) (i64.extend_i32_u (i32.atomic.load (i32.const 24))))))",
          .argument = 6,
          // 3 · 6, then 0 − 6 as an i64, then 6 ^ 5 ^ 4 ^ 3 ^ 2 ^ 1 = 7.
          .expected = 18 + (uint64_t { 0 } - 6) + 7 },
        // A window of a shared memory's words, each stored and loaded again atomically: the index's low bits
        // are known 0, so no alignment check stays, and its bound keeps the end below 2^32, so arm64 forms
        // it with one W add; the window's last word ends at the memory's last byte, which its bounds check
        // admits. Returns 1 + 2 + ... + 20000.
        { .name = "a window of atomic words",
          .module = "(module (memory 1 1 shared) (func (param i32) (result i64) (local i64)"
                    " (loop $next"
                    " (i32.atomic.store (i32.and (i32.shl (local.get 0) (i32.const 2)) (i32.const 0xFFFC))"
                    " (local.get 0))"
                    " (local.set 1 (i64.add (local.get 1) (i64.extend_i32_u (i32.atomic.load (i32.and"
                    " (i32.shl (local.get 0) (i32.const 2)) (i32.const 0xFFFC))))))"
                    " (br_if $next (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                    " (local.get 1)))",
          .argument = 20000,
          .expected = uint64_t { 20000 } * 20001 / 2 },
        // A loop with a second exit, a br_if out of its body ahead of its latch: the rotated latch keeps the
        // early exit's branch where it was. Exits when the counter reaches 17: 84 iterations of 2 each.
        { .name = "several exits",
          .module = "(module (func (param i32) (result i64) (local i64)"
                    " (block $done (loop $next (local.set 1 (i64.add (local.get 1) (i64.const 2)))"
                    " (br_if $done (i32.eq (local.get 0) (i32.const 17)))"
                    " (br_if $next (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))))"
                    " (local.get 1)))",
          .argument = 100,
          .expected = uint64_t { 84 } * 2 },
        // Two back edges into one header, each its own poll: a br_if taken on an odd counter, and a br_table
        // whose two cases jump to the header and whose default leaves it, which an even counter reaches: 150
        // back edges by the br_if, 149 by the br_table, which leaves at 0. Neither latch moves before the
        // header: each polls in a block of its own after the body, and neither block's layout predecessor is
        // a two-way branch past it, so both stay jumps back. Returns 1 + 2 + ... + 300.
        { .name = "a br_table into the header",
          .module = "(module (func (param i32) (result i64) (local i64)"
                    " (block $done (loop $next"
                    " (local.set 1 (i64.add (local.get 1) (i64.extend_i32_u (local.get 0))))"
                    " (local.set 0 (i32.sub (local.get 0) (i32.const 1)))"
                    " (br_if $next (i32.and (local.get 0) (i32.const 1)))"
                    " (br_table $next $next $done (select (i32.const 2) (i32.and (local.get 0) (i32.const 1))"
                    " (i32.eqz (local.get 0))))))"
                    " (local.get 1)))",
          .argument = 300,
          .expected = uint64_t { 300 } * 301 / 2,
          .backwardJumps = 2 },
        // A loop around a call, which hoists nothing: its poll loads the interrupt flag's address where it
        // polls.
        { .name = "a loop around a call",
          .module = "(module (func (param i32) (result i64) (local i64)"
                    " (loop $next (local.set 1 (i64.add (local.get 1) (call $three)))"
                    " (br_if $next (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))"
                    " (local.get 1))"
                    " (func $three (result i64) (i64.const 3)))",
          .argument = 500,
          .expected = 1500 },
    };
    for (auto const width: { 2U, 12U, 40U })
        cases.push_back(pressureCase(width, 100));
    cases.push_back(swappingCase(25));
    return cases;
}

/// Compiles @p row for @p config with the passes and, where @p executes, runs it: it returns its expected
/// value.
inline void runLoopCase(LoopCase const& row,
                        compiler::CompileConfig const& config,
                        atomics::Execution executes)
{
    CAPTURE(row.name);
    auto const module = moduleOf(row.module);
    if (executes == atomics::Execution::CompileOnly)
    {
        CHECK(compileModule(*module, config, nullptr, nullptr).has_value());
        return;
    }
    auto created = CompiledInstance::create(module, config);
    REQUIRE(created.has_value());
    auto const called =
        (*created)->call(0, std::array { runtime::Value { runtime::I32 { .bits = row.argument } } });
    REQUIRE(called.has_value());
    REQUIRE(called->size() == 1);
    CHECK(atomics::bitsOf(called->front()) == row.expected);
}

} // namespace isoline::execution::testing::loops
