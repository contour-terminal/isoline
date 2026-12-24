// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <ranges>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/dwarf/Ranges.hpp>
#include <isoline/symbols/detail/LocalWrites.hpp>

using isoline::binary::Function;
using isoline::binary::Instruction;
using isoline::dwarf::AddressRange;
using isoline::symbols::detail::LocalWrites;

namespace
{

using enum isoline::binary::Opcode;

/// Where the code section begins, which addresses do not count from.
constexpr auto CodeSection = uint32_t { 1000 };

/// The address of an instruction: each has two bytes.
[[nodiscard]] constexpr uint64_t at(uint32_t index) noexcept
{
    return 10 + (uint64_t { 2 } * index);
}

/// A function of these instructions.
[[nodiscard]] Function functionOf(std::vector<Instruction> body)
{
    auto result = Function {};
    result.body = std::move(body);
    for (auto const index: std::views::iota(0U, static_cast<uint32_t>(result.body.size())))
        result.instructionOffsets.push_back(CodeSection + static_cast<uint32_t>(at(index)));
    return result;
}

[[nodiscard]] Instruction local(isoline::binary::Opcode opcode, uint32_t index)
{
    return Instruction { .opcode = opcode, .a = index };
}

} // namespace

TEST_CASE("LocalWrites.isOverwritten", "[symbols]")
{
    constexpr auto Mine = uint32_t { 1 };
    auto const nop = Instruction { .opcode = Nop };
    auto const write = local(LocalSet, Mine);
    auto const loop = Instruction { .opcode = Loop };
    auto const block = Instruction { .opcode = Block };
    auto const end = Instruction { .opcode = End };
    /// What is asked of a function, by the numbers of its instructions.
    struct Row
    {
        std::string_view what;
        std::vector<Instruction> body;
        uint32_t begin; ///< The range's first instruction.
        uint32_t end;   ///< The one behind its last.
        uint32_t pc;
        bool isOverwritten;
    };
    auto const rows = std::vector<Row> {
        { "before", { nop, write, nop, end }, 0, 4, 2, true },
        { "at the place itself, which has not run", { nop, write, nop, end }, 0, 4, 1, false },
        { "behind", { nop, nop, write, end }, 0, 4, 1, false },
        { "the first instruction of the range", { write, nop, end }, 0, 3, 1, true },
        { "before the range", { write, nop, nop, end }, 1, 4, 2, false },
        { "behind the range", { nop, nop, write, end }, 0, 2, 1, false },
        { "a tee", { nop, local(LocalTee, Mine), nop, end }, 0, 4, 2, true },
        { "another local", { nop, local(LocalSet, 2), local(LocalTee, 0), nop, end }, 0, 5, 3, false },
        { "its own value", { local(LocalGet, Mine), write, nop, end }, 0, 4, 2, false },
        { "its own value, by a tee",
          { local(LocalGet, Mine), local(LocalTee, Mine), nop, end },
          0,
          4,
          2,
          false },
        { "the value of another local", { local(LocalGet, 2), write, nop, end }, 0, 4, 2, true },
        { "a computed value", { local(LocalGet, Mine), nop, write, nop, end }, 0, 5, 3, true },
        { "in a branch that may have run",
          { Instruction { .opcode = If }, write, end, nop, end },
          0,
          5,
          3,
          true },
        // The turn before wrote it.
        { "behind, in a loop", { nop, loop, nop, write, nop, end, end }, 0, 7, 2, true },
        { "at the place itself, in a loop", { nop, loop, nop, write, nop, end, end }, 0, 7, 3, true },
        { "in the loop, asked before it", { nop, loop, nop, write, end, end }, 0, 6, 0, false },
        { "in the loop, asked at its beginning", { nop, loop, nop, write, end, end }, 0, 6, 1, false },
        { "behind the loop", { nop, loop, nop, end, write, end }, 0, 6, 2, false },
        { "in the outer one of two loops", { nop, loop, loop, nop, end, write, end, end }, 0, 8, 3, true },
        { "in a loop beside", { nop, loop, nop, end, loop, write, end, end }, 0, 8, 2, false },
        { "in a loop with a block", { loop, block, nop, end, write, end, end }, 0, 7, 2, true },
        // Where the loop began before the range, each turn comes by the range's beginning.
        { "behind, in a loop around the range", { loop, nop, nop, write, end, end }, 2, 5, 2, false },
        // The next range says what the local has from there on.
        { "in the loop behind the range", { nop, loop, nop, nop, write, end, end }, 0, 3, 2, false },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto const writes = LocalWrites::of(functionOf(row.body), CodeSection);
        CHECK(writes.isOverwritten(Mine, { .begin = at(row.begin), .end = at(row.end) }, at(row.pc))
              == row.isOverwritten);
    }
}

TEST_CASE("LocalWrites.withoutARange", "[symbols]")
{
    auto const everything = AddressRange { .begin = 0, .end = std::numeric_limits<uint64_t>::max() };
    auto const none = LocalWrites::of(functionOf({ Instruction { .opcode = End } }), CodeSection);
    CHECK_FALSE(none.isOverwritten(0, everything, at(0)));
    auto const one =
        LocalWrites::of(functionOf({ local(LocalSet, 0), Instruction { .opcode = End } }), CodeSection);
    CHECK(one.isOverwritten(0, everything, at(1)));
    CHECK_FALSE(one.isOverwritten(1, everything, at(1)));
    CHECK(one.keptBytes() > none.keptBytes());
}
