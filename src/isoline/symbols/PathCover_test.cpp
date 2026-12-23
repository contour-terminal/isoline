// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/CodeMap.hpp>
#include <isoline/symbols/PathCover.hpp>
#include <isoline/symbols/testing/MadeUp.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

using namespace isoline::symbols;
using namespace isoline::symbols::testing;

namespace
{

constexpr auto Plenty = uint64_t { 1 } << 40U;

using Bytes = std::vector<uint8_t>;

/// Code of a function by bytes of its body, with its key.
struct Piece
{
    uint32_t begin = 0;
    uint32_t end = 0;
    uint32_t key = 0;
};

/// The places of a function whose body is @p body, as bytes of the body: 1 is its first instruction.
[[nodiscard]] std::vector<std::pair<uint32_t, uint32_t>> placesIn(Bytes const& body,
                                                                  std::vector<Piece> const& pieces,
                                                                  uint32_t setUpEnd = 0)
{
    auto const map = codeMapOf(moduleOf(std::vector<Bytes> { body }));
    auto const begin = map.bodyOf(0).value().begin;
    auto code = std::vector<CodeToCover> {};
    for (auto const& piece: pieces)
        code.push_back(
            { .range = { .begin = begin + piece.begin, .end = begin + piece.end }, .key = piece.key });
    auto budget = Plenty;
    auto const places =
        placesOnEveryWay(map.codeOf(0).value().get(), code, setUpEnd == 0 ? 0 : begin + setUpEnd, budget);
    REQUIRE(places.has_value());
    auto result = std::vector<std::pair<uint32_t, uint32_t>> {};
    for (auto const& place: *places)
    {
        CHECK(map.ordinalOf({ .function = 0, .offset = place.offset }).has_value());
        result.emplace_back(place.key, place.offset - begin);
    }
    return result;
}

using Found = std::vector<std::pair<uint32_t, uint32_t>>;

constexpr auto Nop = uint8_t { 0x01 };
constexpr auto Block = uint8_t { 0x02 };
constexpr auto Loop = uint8_t { 0x03 };
constexpr auto If = uint8_t { 0x04 };
constexpr auto Else = uint8_t { 0x05 };
constexpr auto End = uint8_t { 0x0B };
constexpr auto Br = uint8_t { 0x0C };
constexpr auto BrIf = uint8_t { 0x0D };
constexpr auto BrTable = uint8_t { 0x0E };
constexpr auto Return = uint8_t { 0x0F };
constexpr auto Unreachable = uint8_t { 0x00 };
constexpr auto TryTable = uint8_t { 0x1F };
constexpr auto Void = uint8_t { 0x40 };
constexpr auto Const = uint8_t { 0x41 };

} // namespace

TEST_CASE("PathCover.takesOnePlaceForCodeThatOneWayLeadsTo")
{
    // A loop's head before the loop and at its end: `for` without optimisation.
    CHECK(placesIn({ Nop, Loop, Void, Nop, Nop, Const, 0, BrIf, 0, End, Nop },
                   { { .begin = 1, .end = 2 }, { .begin = 5, .end = 6 } })
          == Found { { 0, 1 } });
    // Inside the loop alone: once a turn.
    CHECK(placesIn({ Nop, Loop, Void, Nop, Nop, Const, 0, BrIf, 0, End, Nop },
                   { { .begin = 4, .end = 5 }, { .begin = 6, .end = 8 } })
          == Found { { 0, 4 } });
    CHECK(placesIn({ Nop }, {}).empty());
}

TEST_CASE("PathCover.entersALoopAtItsHeadAlone")
{
    // A `continue` before the copy comes back to it: no way leaves the loop past it.
    CHECK(placesIn({ Loop, Void, Const, 0, BrIf, 0, Nop, End, Nop },
                   { { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 7 } });
}

TEST_CASE("PathCover.takesAPlaceForEachCopyThatCanBeReachedByItself")
{
    // block; const; br_if 0; [copy]; end; [copy]
    CHECK(placesIn({ Block, Void, Const, 0, BrIf, 0, Nop, End, Nop },
                   { { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 7 }, { 0, 9 } });
    // The same without the branch, and with one behind the copy.
    CHECK(placesIn({ Block, Void, Nop, End, Nop }, { { .begin = 3, .end = 4 }, { .begin = 5, .end = 6 } })
          == Found { { 0, 3 } });
    CHECK(placesIn({ Block, Void, Nop, Const, 0, BrIf, 0, End, Nop },
                   { { .begin = 3, .end = 4 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 3 } });
    // Both arms of an if, and behind them.
    CHECK(placesIn({ Const, 0, If, Void, Nop, Else, Nop, End, Nop },
                   { { .begin = 5, .end = 6 }, { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 5 }, { 0, 7 } });
    // An if without an else can be passed by.
    CHECK(placesIn({ Const, 0, If, Void, Nop, End, Nop },
                   { { .begin = 5, .end = 6 }, { .begin = 7, .end = 8 } })
          == Found { { 0, 5 }, { 0, 7 } });
    // Two keys do not serve each other.
    CHECK(placesIn({ Nop, Nop }, { { .begin = 1, .end = 2, .key = 0 }, { .begin = 2, .end = 3, .key = 1 } })
          == Found { { 0, 1 }, { 1, 2 } });
}

TEST_CASE("PathCover.takesAPlaceWhereAWayEntersTheMiddle")
{
    // One piece of code around a block's end: whoever branches there skips its beginning.
    CHECK(placesIn({ Block, Void, Const, 0, BrIf, 0, Nop, End, Nop, Nop }, { { .begin = 7, .end = 11 } })
          == Found { { 0, 7 }, { 0, 9 } });
    // The way past the end instruction itself is not the way over it.
    CHECK(placesIn({ Block, Void, Const, 0, BrIf, 0, Nop, End, Nop }, { { .begin = 8, .end = 10 } })
          == Found { { 0, 8 }, { 0, 9 } });
}

TEST_CASE("PathCover.leavesOutCodeThatIsNeverReached")
{
    CHECK(placesIn({ Return, Nop, Nop }, { { .begin = 2, .end = 4 } }).empty());
    CHECK(placesIn({ Block, Void, Br, 0, Nop, End, Nop },
                   { { .begin = 5, .end = 6 }, { .begin = 7, .end = 8 } })
          == Found { { 0, 7 } });
    // Nothing leaves the block, but the debugger counts what is behind it as reachable, and so does this.
    CHECK(placesIn({ Block, Void, Unreachable, End, Nop }, { { .begin = 5, .end = 6 } })
          == Found { { 0, 5 } });
    // But where the key has a place, it needs none there: the end of a loop without optimisation.
    CHECK(placesIn({ Block, Void, Loop, Void, Nop, Const, 0, BrIf, 1, Br, 0, End, End, Nop },
                   { { .begin = 5, .end = 6 }, { .begin = 10, .end = 14 } })
          == Found { { 0, 5 } });
    // Not so in a block that is not reached itself.
    CHECK(placesIn({ Return, Block, Void, Unreachable, End, Nop }, { { .begin = 6, .end = 7 } }).empty());
}

TEST_CASE("PathCover.followsBranchesOutOfNestedBlocks")
{
    // block block block; const; br_table 0 1 default 2; end A end B end C.
    auto const table = Bytes { Block, Void, Block, Void, Block, Void, Const, 0,   BrTable, 2,
                               0,     1,    2,     End,  Nop,   End,  Nop,   End, Nop,     Nop };
    CHECK(placesIn(table,
                   { { .begin = 15, .end = 16 }, { .begin = 17, .end = 18 }, { .begin = 19, .end = 20 } })
          == Found { { 0, 15 }, { 0, 17 }, { 0, 19 } });
    // Without the default out of all of them, and without the middle one.
    auto once = table;
    once[11] = 0;
    once[12] = 0;
    CHECK(
        placesIn(once, { { .begin = 15, .end = 16 }, { .begin = 17, .end = 18 }, { .begin = 19, .end = 20 } })
        == Found { { 0, 15 } });
    // A branch to the function's own end leaves it.
    CHECK(placesIn({ Block, Void, Const, 0, BrIf, 1, Nop, End, Nop },
                   { { .begin = 7, .end = 8 }, { .begin = 9, .end = 10 } })
          == Found { { 0, 7 } });
}

TEST_CASE("PathCover.countsWithExceptionsAnywhere")
{
    // block; try_table (catch_all 0); [copy]; end; return; end; [copy]
    CHECK(placesIn({ Block, Void, TryTable, Void, 1, 2, 0, Nop, End, Return, End, Nop },
                   { { .begin = 8, .end = 9 }, { .begin = 12, .end = 13 } })
          == Found { { 0, 8 }, { 0, 12 } });
}

TEST_CASE("PathCover.movesPlacesOutOfThePrologue")
{
    // Code in the prologue, and code of the same key at its end.
    CHECK(placesIn({ Nop, Nop, Nop, Nop }, { { .begin = 0, .end = 2 }, { .begin = 4, .end = 5 } }, 3)
          == Found { { 0, 3 } });
    // Code without an instruction: the locals.
    CHECK(placesIn({ Nop, Nop, Nop }, { { .begin = 0, .end = 1 } }, 3) == Found { { 0, 3 } });
    CHECK(placesIn({ Nop, Nop, Nop }, { { .begin = 0, .end = 1 } }).empty());
    // Where the ways part before the end, it is there.
    CHECK(placesIn({ Nop, Const, 0, BrIf, 0, Nop, Nop }, { { .begin = 1, .end = 2 } }, 7)
          == Found { { 0, 4 } });
    // The end is dead code, but not what is behind it.
    CHECK(placesIn({ Block, Void, Nop, Br, 0, Nop, End, Nop }, { { .begin = 3, .end = 4 } }, 6)
          == Found { { 0, 4 } });
}

TEST_CASE("PathCover.looksAtNoMoreThanItMay")
{
    auto const map = codeMapOf(moduleOf(std::vector<Bytes> { nops(100) }));
    auto const begin = map.bodyOf(0).value().begin;
    auto code = std::vector<CodeToCover> {};
    for (auto const key: std::views::iota(0U, 64U))
        code.push_back({ .range = { .begin = begin + 1 + key, .end = begin + 2 + key }, .key = key });
    auto const function = map.codeOf(0).value();
    // Two walks, the second for the last key alone; each ends behind its code.
    auto budget = uint64_t { 1000 };
    auto const places = placesOnEveryWay(function, code, 0, budget);
    REQUIRE(places.has_value());
    CHECK(places->size() == 64);
    CHECK(budget >= 1000 - (2 * 65));
    auto exact = 1000 - budget;
    CHECK(placesOnEveryWay(function, code, 0, exact).has_value());
    CHECK(exact == 0);
    auto tooFew = 1000 - budget - 1;
    CHECK_FALSE(placesOnEveryWay(function, code, 0, tooFew).has_value());
}

// The promise itself: whatever way runs over a key's code passes one of the key's places.

namespace
{

/// A function of random control flow, which knows how it runs: it is written and run from the same tree, and
/// nothing here looks at the walk.
class RandomFunction
{
  public:
    explicit RandomFunction(uint32_t seed): _random { seed }
    {
        // The count of locals comes first.
        _root = sequence(0, 0);
        write(_root);
    }

    [[nodiscard]] Bytes const& body() const noexcept { return _bytes; }

    /// The bytes of the body at which instructions begin, by rising byte.
    [[nodiscard]] std::vector<uint32_t> const& instructions() const noexcept { return _instructions; }

    /// Runs it once, any way.
    /// @return The bytes of the instructions run, in their order; it stops after some thousand.
    [[nodiscard]] std::vector<uint32_t> run()
    {
        _run.clear();
        static_cast<void>(run(_root));
        return _run;
    }

    /// A random number below @p bound.
    [[nodiscard]] uint32_t below(uint32_t bound) { return static_cast<uint32_t>(_random() % bound); }

  private:
    enum class Kind : uint8_t
    {
        Plain,
        Block,
        Loop,
        If,
        IfElse,
        Try,
        Br,
        BrIf,
        BrTable,
        Return,
        Unreachable,
        Throw, ///< A call of a function that may throw.
        Sequence,
    };

    struct Node
    {
        Kind kind = Kind::Plain;
        std::vector<Node> children {};
        std::vector<uint32_t> labels {}; ///< Of branches, and what a Try catches with.
        uint32_t at = 0;                 ///< The byte of its instruction; for an if, that of the `if`.
        uint32_t condition = 0;          ///< That of the constant before it.
        uint32_t otherwise = 0;          ///< That of its else.
        uint32_t end = 0;                ///< That of its end.
    };

    /// How control leaves a node: a label's depth from there, or one of these.
    static constexpr auto Falls = int64_t { -1 };
    static constexpr auto Leaves = int64_t { -2 };
    static constexpr auto Throws = int64_t { -3 };

    [[nodiscard]] Node sequence(uint32_t depth, uint32_t labels)
    {
        auto node = Node { .kind = Kind::Sequence };
        for ([[maybe_unused]] auto const index: std::views::iota(0U, 1 + below(5)))
            node.children.push_back(statement(depth, labels));
        return node;
    }

    [[nodiscard]] Node statement(uint32_t depth, uint32_t labels)
    {
        auto const choice = below(depth < 5 ? 24 : 9);
        auto node = Node {};
        auto const branch = [&](Kind kind) {
            node.kind = labels == 0 ? Kind::Plain : kind;
            for ([[maybe_unused]] auto const index:
                 std::views::iota(0U, kind == Kind::BrTable ? 1 + below(3) : 1))
                node.labels.push_back(labels == 0 ? 0 : below(labels));
        };
        auto const nest = [&](Kind kind) {
            node.kind = kind;
            if (kind == Kind::Try)
                node.labels.push_back(labels == 0 ? 0 : below(labels));
            node.children.push_back(sequence(depth + 1, labels + 1));
            if (kind == Kind::IfElse)
                node.children.push_back(sequence(depth + 1, labels + 1));
        };
        switch (choice)
        {
            case 4: branch(Kind::BrIf); break;
            case 5: branch(Kind::BrTable); break;
            case 6: branch(below(3) == 0 ? Kind::Br : Kind::BrIf); break;
            case 7: node.kind = Kind::Throw; break;
            case 8:
                if (below(4) == 0)
                    node.kind = below(2) == 0 ? Kind::Return : Kind::Unreachable;
                break;
            case 9:
            case 10:
            case 11: nest(Kind::Block); break;
            case 12:
            case 13:
            case 14: nest(Kind::Loop); break;
            case 15:
            case 16: nest(Kind::If); break;
            case 17:
            case 18: nest(Kind::IfElse); break;
            case 19:
            case 20: nest(labels == 0 ? Kind::Block : Kind::Try); break;
            default: break;
        }
        return node;
    }

    /// Writes an instruction.
    /// @return Its byte in the body, before which is the count of locals.
    uint32_t emit(std::initializer_list<uint8_t> bytes)
    {
        auto const at = static_cast<uint32_t>(_bytes.size()) + 1;
        _instructions.push_back(at);
        _bytes.insert(_bytes.end(), bytes);
        return at;
    }

    void write(Node& node)
    {
        auto const label = node.labels.empty() ? uint8_t { 0 } : static_cast<uint8_t>(node.labels.front());
        auto const writeChild = [&] {
            write(node.children.front());
            node.end = emit({ End });
        };
        switch (node.kind)
        {
            case Kind::Plain: node.at = emit({ Nop }); break;
            case Kind::Sequence:
                std::ranges::for_each(node.children, [this](Node& child) { write(child); });
                break;
            case Kind::Block:
                node.at = emit({ Block, Void });
                writeChild();
                break;
            case Kind::Loop:
                node.at = emit({ Loop, Void });
                writeChild();
                break;
            case Kind::If:
                node.condition = emit({ Const, 0 });
                node.at = emit({ If, Void });
                writeChild();
                break;
            case Kind::IfElse:
                node.condition = emit({ Const, 0 });
                node.at = emit({ If, Void });
                write(node.children.front());
                node.otherwise = emit({ Else });
                write(node.children.back());
                node.end = emit({ End });
                break;
            case Kind::Try:
                node.at = emit({ TryTable, Void, 1, 2, label });
                writeChild();
                break;
            case Kind::Br: node.at = emit({ Br, label }); break;
            case Kind::BrIf:
                node.condition = emit({ Const, 0 });
                node.at = emit({ BrIf, label });
                break;
            case Kind::BrTable: {
                node.condition = emit({ Const, 0 });
                node.at = emit({ BrTable, static_cast<uint8_t>(node.labels.size() - 1) });
                for (auto const each: node.labels)
                    _bytes.push_back(static_cast<uint8_t>(each));
                break;
            }
            case Kind::Return: node.at = emit({ Return }); break;
            case Kind::Unreachable: node.at = emit({ Unreachable }); break;
            case Kind::Throw: node.at = emit({ 0x10, 1 }); break;
        }
    }

    /// Runs a node.
    /// @return How control leaves it.
    [[nodiscard]] int64_t run(Node const& node)
    {
        constexpr auto Longest = std::size_t { 3000 };
        if (_run.size() > Longest)
            return Leaves;
        if (node.condition != 0)
            _run.push_back(node.condition);
        if (node.kind != Kind::Sequence)
            _run.push_back(node.at);
        switch (node.kind)
        {
            case Kind::Plain: return Falls;
            case Kind::Sequence:
                for (auto const& child: node.children)
                    if (auto const exit = run(child); exit != Falls)
                        return exit;
                return Falls;
            case Kind::Block: return leave(run(node.children.front()), node);
            case Kind::Loop:
                while (true)
                {
                    auto const exit = run(node.children.front());
                    if (exit != 0)
                        return leave(exit, node);
                }
            case Kind::If: return below(2) == 0 ? Falls : leave(run(node.children.front()), node);
            case Kind::IfElse: {
                if (below(2) == 0)
                    return leave(run(node.children.back()), node);
                auto const exit = run(node.children.front());
                if (exit != Falls)
                    return leave(exit, node);
                _run.push_back(node.otherwise);
                return Falls;
            }
            case Kind::Try: {
                auto const exit = run(node.children.front());
                return exit == Throws ? int64_t { node.labels.front() } : leave(exit, node);
            }
            case Kind::Br: return node.labels.front();
            case Kind::BrIf: return below(2) == 0 ? Falls : int64_t { node.labels.front() };
            case Kind::BrTable: return node.labels[below(static_cast<uint32_t>(node.labels.size()))];
            case Kind::Return:
            case Kind::Unreachable: return Leaves;
            case Kind::Throw: return below(3) == 0 ? Throws : Falls;
        }
        return Leaves;
    }

    /// How control leaves a block whose content it leaves by @p exit.
    [[nodiscard]] int64_t leave(int64_t exit, Node const& node)
    {
        if (exit == Falls)
            _run.push_back(node.end);
        if (exit < 0)
            return exit;
        return exit - 1; // 0, the block's own label, becomes Falls.
    }

    std::mt19937 _random;
    Node _root;
    Bytes _bytes;
    std::vector<uint32_t> _instructions;
    std::vector<uint32_t> _run;
};

} // namespace

TEST_CASE("PathCover.everyWayOverTheCodePassesAPlace")
{
    auto covered = std::size_t { 0 };
    auto severalPlaces = std::size_t { 0 };
    for (auto const seed: std::views::iota(0U, 3000U))
    {
        CAPTURE(seed);
        auto function = RandomFunction { seed };
        // Function 1 is what function 0 calls.
        auto const map = codeMapOf(moduleOf(std::vector<Bytes> { function.body(), Bytes {} }));
        auto const begin = map.bodyOf(0).value().begin;

        // Some instructions get a key, neighbours often the same.
        constexpr auto NoKey = uint32_t { 4 };
        auto keys = std::vector<uint32_t> {};
        auto key = NoKey;
        for ([[maybe_unused]] auto const at: function.instructions())
        {
            if (function.below(3) == 0)
                key = function.below(NoKey + 3);
            keys.push_back(std::min(key, NoKey));
        }
        auto const drawn = function.below(4) == 0
                               ? function.instructions()[function.below(static_cast<uint32_t>(
                                     std::min(function.instructions().size(), std::size_t { 5 })))]
                               : 0;
        // A call in the prologue would be one that may throw.
        auto const hasCall = std::ranges::any_of(function.instructions(), [&](uint32_t at) {
            return at < drawn && function.body()[at - 1] == 0x10;
        });
        auto const setUp = hasCall ? 0 : drawn;
        auto code = std::vector<CodeToCover> {};
        for (auto const& [index, at]: core::views::enumerate(function.instructions()))
            if (keys[index] != NoKey)
                code.push_back(
                    { .range = { .begin = begin + at, .end = begin + at + 1 }, .key = keys[index] });
        auto budget = Plenty;
        auto const places =
            placesOnEveryWay(map.codeOf(0).value().get(), code, setUp == 0 ? 0 : begin + setUp, budget);
        REQUIRE(places.has_value());
        auto stops = std::vector<std::set<uint32_t>>(NoKey);
        for (auto const& place: *places)
        {
            REQUIRE(map.ordinalOf({ .function = 0, .offset = place.offset }).has_value());
            stops[place.key].insert(place.offset - begin);
        }
        severalPlaces += static_cast<std::size_t>(
            std::ranges::count_if(stops, [](auto const& each) { return each.size() > 1; }));

        for ([[maybe_unused]] auto const round: std::views::iota(0, 40))
        {
            auto const way = function.run();
            for (auto const wanted: std::views::iota(0U, NoKey))
            {
                auto const isCode = [&](uint32_t at) {
                    auto const index = std::ranges::lower_bound(function.instructions(), at)
                                       - function.instructions().begin();
                    return keys[static_cast<std::size_t>(index)] == wanted;
                };
                auto const first = std::ranges::find_if(way, isCode);
                if (first == way.end())
                    continue;
                // Up to the code; for code in the prologue, on the rest of the way.
                auto const last = *first < setUp ? way.end() : std::next(first);
                auto const isPassed =
                    std::any_of(way.begin(), last, [&](uint32_t at) { return stops[wanted].contains(at); });
                if (!isPassed)
                    FAIL(std::format("key {} at byte {} without a place before it", wanted, *first));
                ++covered;
            }
        }
    }
    CHECK(covered > 100'000);
    CHECK(severalPlaces > 1000);
}
