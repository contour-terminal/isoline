// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/symbols/detail/FrameBaseLocal.hpp>
#include <isoline/symbols/detail/LocalWrites.hpp>

using isoline::binary::CatchClause;
using isoline::binary::CatchKind;
using isoline::binary::Function;
using isoline::binary::Instruction;
using isoline::symbols::detail::frameBaseLocalAt;
using isoline::symbols::detail::LocalState;

namespace
{

using enum isoline::binary::Opcode;

/// Where the code section begins, which addresses do not count from.
constexpr auto CodeSection = uint32_t { 1000 };

/// The local with the frame base.
constexpr auto Base = uint32_t { 1 };

/// The state of the local at each instruction of a function: `.` where it is unchanged, and `x` where it may
/// have been overwritten.
[[nodiscard]] std::string statesIn(Function function)
{
    auto const places = std::views::iota(0U, static_cast<uint32_t>(function.body.size()));
    for (auto const index: places)
        function.instructionOffsets.push_back(CodeSection + 10 + (2 * index));
    auto result = std::string {};
    for (auto const index: places)
        result += frameBaseLocalAt(function, CodeSection, Base, 10 + (uint64_t { 2 } * index))
                          == LocalState::Unchanged
                      ? '.'
                      : 'x';
    return result;
}

/// A function of these instructions.
[[nodiscard]] Function functionOf(std::vector<Instruction> body)
{
    auto result = Function {};
    result.body = std::move(body);
    return result;
}

[[nodiscard]] Instruction to(isoline::binary::Opcode opcode, uint32_t label)
{
    return Instruction { .opcode = opcode, .a = label };
}

constexpr auto Nothing = Instruction { .opcode = Nop };
constexpr auto Write = Instruction { .opcode = LocalSet, .a = Base };
constexpr auto Closed = Instruction { .opcode = End };
constexpr auto Opened = Instruction { .opcode = Block };
constexpr auto Looped = Instruction { .opcode = Loop };
constexpr auto Constant = Instruction { .opcode = I32Const, .a = 32 };
constexpr auto Subtract = Instruction { .opcode = I32Sub };
constexpr auto Align = Instruction { .opcode = I32And };
constexpr auto Pointer = Instruction { .opcode = GlobalGet };
constexpr auto Trap = Instruction { .opcode = Unreachable };

} // namespace

TEST_CASE("FrameBaseLocal.followsTheWays", "[symbols]")
{
    /// A function, and the state at each of its instructions.
    struct Row
    {
        std::string_view what;
        std::vector<Instruction> body;
        std::string_view states;
    };
    auto const rows = std::vector<Row> {
        { "never written: an argument", { Nothing, Nothing, Closed }, "..." },
        { "by the prologue alone", { Nothing, Write, Nothing, Closed }, "xx.." },
        { "again, by a tee", { Write, Nothing, to(LocalTee, Base), Nothing, Closed }, "x..xx" },
        { "its own value", { Write, to(LocalGet, Base), Write, Nothing, Closed }, "x...." },
        { "the value of another local", { Write, to(LocalGet, 2), Write, Nothing, Closed }, "x..xx" },
        { "another local", { Write, to(LocalSet, 2), Nothing, Closed }, "x..." },
        { "from two globals, of which one is not the stack pointer",
          { Pointer, Pointer, Write, Nothing, Closed },
          "xxx.." },
        { "in a loop, so not by a prologue", { Looped, Write, Nothing, Closed, Closed }, "..xxx" },
        { "behind a call, so not by a prologue", { to(Call, 0), Write, Nothing, Closed }, "..xx" },
        { "by a prologue that calls for the stack pointer and sets it by a call",
          { to(Call, 0), Constant, Subtract, to(LocalTee, Base), to(Call, 1), Nothing, Closed },
          "xxxx..." },
        { "by such a prologue without optimisation",
          { to(Call, 0),
            to(LocalSet, 2),
            to(LocalGet, 2),
            Constant,
            Subtract,
            Write,
            to(LocalGet, Base),
            to(Call, 1),
            Closed },
          "xxxxxx..." },
        { "by such a prologue, and again",
          { to(Call, 0), Constant, Subtract, Write, to(Call, 1), Write, Nothing, Closed },
          "xxxx..xx" },
        { "behind two calls, so not by a prologue",
          { to(Call, 0), to(Call, 1), Constant, Subtract, Write, Nothing, Closed },
          ".....xx" },
        { "by a prologue that aligns it, without optimisation",
          { Pointer,
            to(LocalSet, 2),
            to(LocalGet, 2),
            to(LocalSet, 3),
            to(LocalGet, 2),
            Constant,
            Subtract,
            Write,
            to(LocalGet, Base),
            Constant,
            Align,
            Write,
            to(LocalGet, Base),
            to(GlobalSet, 0),
            Nothing,
            Closed },
          "xxxxxxxxxxxx...." },
        { "aligned a second time, so not by the prologue",
          { Pointer,
            Constant,
            Subtract,
            Constant,
            Align,
            Write,
            to(LocalGet, Base),
            Constant,
            Align,
            Write,
            Nothing,
            Closed },
          "xxxxxx....xx" },
        { "aligned behind the prologue",
          { Pointer,
            Constant,
            Subtract,
            to(LocalTee, Base),
            to(GlobalSet, 0),
            to(LocalGet, Base),
            Constant,
            Align,
            Write,
            Nothing,
            Closed },
          "xxxx.....xx" },
        { "aligned from a value that it had by a tee",
          { Pointer, Constant, Subtract, to(LocalTee, Base), Constant, Align, Write, Nothing, Closed },
          "xxxx...xx" },
        { "by a constant behind the prologue's write",
          { Pointer, Constant, Subtract, Write, to(LocalGet, Base), Constant, Write, Nothing, Closed },
          "xxxx...xx" },
        { "by a prologue that calls for the stack pointer and copies it",
          { to(Call, 0),
            to(LocalSet, 2),
            to(LocalGet, 2),
            Constant,
            Subtract,
            to(LocalSet, 2),
            to(LocalGet, 2),
            Write,
            to(LocalGet, 2),
            to(Call, 1),
            Nothing,
            Closed },
          "xxxxxxxx...." },
        { "by a prologue that calls for the stack pointer in a block",
          { Opened,
            to(Call, 0),
            Constant,
            Subtract,
            to(LocalTee, Base),
            to(Call, 1),
            Closed,
            Nothing,
            Closed },
          "xxxxx...." },
        { "by a prologue that copies the address behind the call that sets the stack pointer",
          { to(Call, 0),
            Constant,
            Subtract,
            to(LocalTee, 2),
            to(Call, 1),
            to(LocalGet, 2),
            to(LocalTee, Base),
            Nothing,
            Closed },
          "xxxxxxx.." },
        { "by such a prologue without optimisation, with another alignment",
          { to(Call, 0),
            to(LocalSet, 2),
            to(LocalGet, 2),
            to(LocalSet, 3),
            to(LocalGet, 2),
            Constant,
            Subtract,
            to(LocalSet, 4),
            to(LocalGet, 4),
            Constant,
            Align,
            to(LocalSet, 4),
            to(LocalGet, 4),
            Write,
            to(LocalGet, 4),
            to(Call, 1),
            Nothing,
            Closed },
          "xxxxxxxxxxxxxx...." },
        { "by the caller's stack pointer behind the prologue",
          { Pointer,
            to(LocalTee, 2),
            Constant,
            Subtract,
            to(LocalTee, Base),
            to(GlobalSet, 0),
            to(LocalGet, 2),
            Write,
            Nothing,
            Closed },
          "xxxxx...xx" },
        { "by what is computed behind the call that sets the stack pointer",
          { to(Call, 0),
            Constant,
            Subtract,
            to(LocalTee, 2),
            to(Call, 1),
            to(LocalGet, 2),
            Constant,
            Align,
            Write,
            Nothing,
            Closed },
          ".........xx" },
        { "by what a call in a block gave",
          { Opened, to(Call, 0), Write, Nothing, Closed, Closed },
          "...xxx" },
        { "in a branch that never returns",
          { Write, Opened, to(BrIf, 0), Write, Nothing, Trap, Closed, Nothing, Closed },
          "x...xx..." },
        { "in a branch that returns",
          { Write, Opened, to(BrIf, 0), Write, to(Return, 0), Closed, Nothing, Closed },
          "x...x..." },
        { "in a branch that goes on",
          { Write, Opened, to(BrIf, 0), Write, Closed, Nothing, Closed },
          "x...xxx" },
        { "in a branch that leaves the block around",
          { Write, Opened, Opened, to(BrIf, 0), Write, to(Br, 1), Closed, Nothing, Closed, Nothing, Closed },
          "x....x...xx" },
        { "in a branch that leaves the function by a branch",
          { Write, Opened, to(BrIf, 0), Write, to(Br, 1), Closed, Nothing, Closed },
          "x...x..." },
        { "in an if",
          { Write, to(If, 0), Write, to(Else, 0), Nothing, Closed, Nothing, Closed },
          "x..x..xx" },
        { "in an if that never returns, without an else",
          { Write, to(If, 0), Write, Trap, Closed, Nothing, Closed },
          "x..x..." },
        { "in an else that never returns",
          { Write, to(If, 0), Nothing, to(Else, 0), Write, Trap, Closed, Nothing, Closed },
          "x....x..." },
        { "in a loop, by the turn before",
          { Write, Looped, Nothing, Write, to(BrIf, 0), Closed, Nothing, Closed },
          "x.xxxxxx" },
        { "in a loop, on the way out of it",
          { Write, Opened, Looped, Nothing, to(BrIf, 0), Write, to(Br, 1), Closed, Closed, Nothing, Closed },
          "x.....x..xx" },
        { "in a loop, in a branch that never returns",
          { Write, Looped, Nothing, Opened, to(BrIf, 0), Write, Trap, Closed, to(BrIf, 0), Closed, Closed },
          "x.....x...." },
        { "in a loop within one, by a turn of the outer",
          { Write,
            Looped,
            Nothing,
            Looped,
            Nothing,
            to(BrIf, 0),
            Closed,
            Write,
            to(BrIf, 0),
            Closed,
            Closed },
          "x.xxxxxxxxx" },
        { "out of a loop, found by its second turn",
          { Write, Opened, Looped, to(BrIf, 1), Write, to(Br, 0), Closed, Closed, Nothing, Closed },
          "x..xxx..xx" },
        { "behind a throw", { Write, Write, to(Throw, 0), Nothing, Closed }, "x.x.." },
        { "behind a tail call", { Write, Write, to(ReturnCall, 0), Nothing, Closed }, "x.x.." },
    };
    for (auto const& row: rows)
    {
        CAPTURE(row.what);
        CHECK(statesIn(functionOf(row.body)) == row.states);
    }
}

TEST_CASE("FrameBaseLocal.behindTheFunction", "[symbols]")
{
    // No way leads behind the end, wherever the local was written.
    auto function = functionOf({ to(Call, 0), Write, Nothing, Closed });
    function.instructionOffsets = { CodeSection + 10, CodeSection + 12, CodeSection + 14, CodeSection + 16 };
    CHECK(frameBaseLocalAt(function, CodeSection, Base, 14) == LocalState::MaybeOverwritten);
    CHECK(frameBaseLocalAt(function, CodeSection, Base, 18) == LocalState::Unchanged);
}

TEST_CASE("FrameBaseLocal.followsTablesOfLabels", "[symbols]")
{
    // The first label leads behind the block, the default one out of the function.
    auto function = functionOf({ Write,
                                 Opened,
                                 Opened,
                                 to(BrIf, 0),
                                 Write,
                                 Instruction { .opcode = BrTable, .a = 0, .b = 2 },
                                 Closed,
                                 Nothing,
                                 Closed,
                                 Nothing,
                                 Closed });
    function.brTableLabels = { 1, 2 };
    CHECK(statesIn(function) == "x....x...xx");
}

TEST_CASE("FrameBaseLocal.followsExceptions", "[symbols]")
{
    auto const tryTable = Instruction { .opcode = TryTable, .b = 1, .c = 0 };
    auto const call = to(Call, 0);
    auto const statesWith = [](std::vector<Instruction> body) {
        auto function = functionOf(std::move(body));
        // To the block around.
        function.catchClauses = { CatchClause { .kind = CatchKind::CatchAll, .label = 0 } };
        return statesIn(std::move(function));
    };
    // Its handler is behind the first block.
    CHECK(statesWith({ Write, Opened, tryTable, call, Write, Closed, Trap, Closed, Nothing, Closed })
          == "x....xx...");
    CHECK(statesWith({ Write, Opened, tryTable, Write, call, Closed, Trap, Closed, Nothing, Closed })
          == "x...xxx.xx");
    // From a block within, and by a throw.
    CHECK(statesWith({ Write,
                       Opened,
                       tryTable,
                       Opened,
                       to(BrIf, 0),
                       Write,
                       to(Throw, 0),
                       Closed,
                       Closed,
                       Trap,
                       Closed,
                       Nothing,
                       Closed })
          == "x.....x....xx");
}

TEST_CASE("FrameBaseLocal.givesUpOnEntangledLoops", "[symbols]")
{
    // Each loop leads back to the one around it from its beginning, so that each time through the function
    // finds the write at the head of one more.
    auto const statesOf = [](uint32_t depth) {
        auto body = std::vector<Instruction> { Write, Nothing };
        for ([[maybe_unused]] auto const index: std::views::iota(0U, depth))
        {
            body.push_back(Looped);
            body.push_back(to(BrIf, 1));
        }
        body.insert(body.end(), { Write, to(BrIf, 0) });
        body.resize(body.size() + depth, Closed);
        body.push_back(Closed);
        return statesIn(functionOf(std::move(body)));
    };
    // The instruction in the outermost loop.
    CHECK(statesOf(3).at(3) == 'x');
    CHECK(statesOf(40).at(3) == 'x');
    // Before them all nothing was written.
    CHECK(statesOf(40).at(2) == '.');
}
