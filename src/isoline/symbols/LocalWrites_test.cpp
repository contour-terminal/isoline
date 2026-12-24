// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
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
using isoline::symbols::detail::LocalState;
using isoline::symbols::detail::LocalStates;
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

constexpr auto Plenty = uint64_t { 1 } << 30U;

/// What is known of a local at a place of a function.
[[nodiscard]] LocalState stateIn(Function const& function,
                                 uint32_t local,
                                 AddressRange const& code,
                                 uint64_t pc,
                                 uint64_t mostBytes = Plenty)
{
    auto const writes =
        std::make_shared<LocalWrites const>(LocalWrites::of(function, CodeSection, mostBytes));
    CHECK(writes->keptBytes() <= std::max<uint64_t>(mostBytes, sizeof(LocalWrites)));
    return LocalStates { writes, pc }.of(local, { .code = code });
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
        { "in a loop with a handler",
          { loop, Instruction { .opcode = TryTable }, nop, end, write, end, end },
          0,
          7,
          2,
          true },
        { "in the loop within a loop that began before the range",
          { loop, nop, loop, nop, end, write, end, end },
          1,
          8,
          3,
          false },
        { "in a loop with a block", { loop, block, nop, end, write, end, end }, 0, 7, 2, true },
        // Where the loop began before the range, each turn comes by the range's beginning.
        { "behind, in a loop around the range", { loop, nop, nop, write, end, end }, 2, 5, 2, false },
        // The next range says what the local has from there on.
        { "in the loop behind the range", { nop, loop, nop, nop, write, end, end }, 0, 3, 2, false },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        auto const state =
            stateIn(functionOf(row.body), Mine, { .begin = at(row.begin), .end = at(row.end) }, at(row.pc));
        CHECK(state == (row.isOverwritten ? LocalState::MaybeOverwritten : LocalState::Unchanged));
    }
}

TEST_CASE("LocalWrites.withoutARange", "[symbols]")
{
    auto const everything = AddressRange { .begin = 0, .end = std::numeric_limits<uint64_t>::max() };
    auto const none = functionOf({ Instruction { .opcode = End } });
    CHECK(stateIn(none, 0, everything, at(0)) == LocalState::Unchanged);
    auto const one = functionOf({ local(LocalSet, 0), Instruction { .opcode = End } });
    CHECK(stateIn(one, 0, everything, at(1)) == LocalState::MaybeOverwritten);
    CHECK(stateIn(one, 1, everything, at(1)) == LocalState::Unchanged);
}

TEST_CASE("LocalWrites.aLoopWhoseTypeHasANumber", "[symbols]")
{
    // The first instruction in the loop lies three bytes behind it, and the range begins there.
    auto function = functionOf({ Instruction { .opcode = Loop },
                                 Instruction { .opcode = Nop },
                                 local(LocalSet, 0),
                                 Instruction { .opcode = End },
                                 Instruction { .opcode = End } });
    function.instructionOffsets = { 1010, 1013, 1014, 1016, 1017 };
    // Each turn comes by the beginning of this one, but not by that of one that holds the loop.
    CHECK(stateIn(function, 0, { .begin = 13, .end = 17 }, 13) == LocalState::Unchanged);
    CHECK(stateIn(function, 0, { .begin = 10, .end = 17 }, 13) == LocalState::MaybeOverwritten);
}

TEST_CASE("LocalWrites.anEntryForTheWrite", "[symbols]")
{
    // A write of local 1 at 10, and one of local 200 at 14, whose number takes two bytes.
    auto function = functionOf({ local(LocalSet, 1),
                                 Instruction { .opcode = Nop },
                                 local(LocalSet, 200),
                                 Instruction { .opcode = Nop },
                                 Instruction { .opcode = End } });
    function.instructionOffsets = { 1010, 1012, 1014, 1017, 1018 };
    auto const states =
        LocalStates { std::make_shared<LocalWrites const>(LocalWrites::of(function, CodeSection, Plenty)),
                      17 };
    /// What is known of a local that is named from 10 on, by entries that begin there and at some more
    /// places.
    auto const with = [&](uint32_t index, std::vector<uint64_t> entries) {
        entries.insert(entries.begin(), 10);
        return states.of(index, { .code = { .begin = 10, .end = 18 }, .entries = entries });
    };
    CHECK(with(1, {}) == LocalState::MaybeOverwritten);
    CHECK(with(1, { 12 }) == LocalState::Overwritten);
    CHECK(with(1, { 13 }) == LocalState::MaybeOverwritten);
    CHECK(with(1, { 17 }) == LocalState::MaybeOverwritten);
    // It stays so in the entries that follow.
    CHECK(with(1, { 12, 14, 17 }) == LocalState::Overwritten);
    CHECK(with(200, { 17 }) == LocalState::Overwritten);
    CHECK(with(200, { 12, 16 }) == LocalState::MaybeOverwritten);
    // What was said from there on only is of the value written.
    auto const own = std::vector<uint64_t> { 10, 12 };
    CHECK(states.of(1, { .code = { .begin = 12, .end = 18 }, .entries = own }) == LocalState::Unchanged);
}

TEST_CASE("LocalWrites.loopsAreFoundByThoseAroundThem", "[symbols]")
{
    // Three loops in a row in a fourth, the second with one of its own; each writes the local of its number.
    auto const loop = Instruction { .opcode = Loop };
    auto const nop = Instruction { .opcode = Nop };
    auto const end = Instruction { .opcode = End };
    auto const function = functionOf({ loop,
                                       nop, // 0: writes 0
                                       loop,
                                       nop,
                                       local(LocalSet, 1),
                                       end, // 2
                                       loop,
                                       nop,
                                       loop,
                                       nop,
                                       local(LocalSet, 3), // 6 and 8
                                       end,
                                       nop,
                                       local(LocalSet, 2),
                                       end, // 11
                                       loop,
                                       nop,
                                       local(LocalSet, 4),
                                       end, // 15
                                       nop,
                                       local(LocalSet, 0),
                                       end,
                                       nop,
                                       end }); // 19
    auto const all = AddressRange { .begin = at(0), .end = at(24) };
    /// Which locals may be another where a function stands.
    auto const writtenAt = [&](uint32_t pc) {
        auto result = std::vector<uint32_t> {};
        for (auto const index: std::views::iota(0U, 5U))
            if (stateIn(function, index, { .begin = at(pc == 0 ? 0 : 1), .end = all.end }, at(pc))
                != LocalState::Unchanged)
                result.push_back(index);
        return result;
    };
    using Locals = std::vector<uint32_t>;
    CHECK(writtenAt(0).empty());
    CHECK(writtenAt(1).empty());               // The outer loop began before the claim.
    CHECK(writtenAt(3) == Locals { 1 });       // in the first one
    CHECK(writtenAt(7) == Locals { 1, 2, 3 }); // in the second one, whose inner one comes
    CHECK(writtenAt(9) == Locals { 1, 2, 3 });
    CHECK(writtenAt(12) == Locals { 1, 2, 3 });
    CHECK(writtenAt(16) == Locals { 1, 2, 3, 4 });
    CHECK(writtenAt(19) == Locals { 1, 2, 3, 4 });
    CHECK(writtenAt(22) == Locals { 0, 1, 2, 3, 4 });
    // From the outer one's beginning on all of it counts.
    CHECK(stateIn(function, 4, all, at(3)) == LocalState::MaybeOverwritten);
    CHECK(stateIn(function, 0, all, at(7)) == LocalState::MaybeOverwritten);
}

TEST_CASE("LocalWrites.withinABudget", "[symbols]")
{
    auto body = std::vector<Instruction> {};
    for ([[maybe_unused]] auto const each: std::views::iota(0, 1000))
        body.insert(body.end(),
                    { Instruction { .opcode = Loop }, local(LocalSet, 1), Instruction { .opcode = End } });
    body.push_back({ .opcode = End });
    auto const function = functionOf(std::move(body));
    auto const all = AddressRange { .begin = at(0), .end = at(3001) };
    CHECK(stateIn(function, 1, all, at(3000)) == LocalState::MaybeOverwritten);
    CHECK(stateIn(function, 0, all, at(3000)) == LocalState::Unchanged);
    // Of one that takes too much nothing is known, whatever is asked, and next to nothing is kept.
    CHECK(stateIn(function, 1, all, at(3000), 4000) == LocalState::Unjudged);
    CHECK(stateIn(function, 0, all, at(0), 4000) == LocalState::Unjudged);
    CHECK(LocalWrites::of(function, CodeSection, 4000).keptBytes() == sizeof(LocalWrites));
    // Blocks that are open count, too.
    auto const nested = functionOf(std::vector<Instruction>(10'000, Instruction { .opcode = Block }));
    CHECK(stateIn(nested, 0, all, at(0), 4000) == LocalState::Unjudged);
    // A loop that writes nothing is not kept.
    auto idle = std::vector<Instruction> {};
    for ([[maybe_unused]] auto const each: std::views::iota(0, 1000))
        idle.insert(idle.end(), { Instruction { .opcode = Loop }, Instruction { .opcode = End } });
    auto const withoutWrites = functionOf(std::move(idle));
    CHECK(LocalWrites::of(withoutWrites, CodeSection, 4000).keptBytes() == sizeof(LocalWrites));
}
