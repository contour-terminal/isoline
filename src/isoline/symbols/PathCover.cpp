// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/PathCover.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/debug/CodeLocation.hpp>

namespace isoline::symbols
{

namespace
{

    /// A set of keys, those of one walk, for which there is a way to a point of the function that passed none
    /// of their places; and whether there is a way at all.
    using Ways = uint64_t;

    /// In Ways: the point can be reached.
    constexpr auto Reached = Ways { 1 } << 63U;

    /// Every key, at a point that can be reached.
    constexpr auto AllWays = ~Ways { 0 };

    /// How many keys one walk looks at.
    constexpr auto KeysPerWalk = uint32_t { 63 };

    /// Whether an instruction opens a block, so that what follows is run again without it.
    [[nodiscard]] constexpr bool opensBlock(binary::Opcode opcode) noexcept
    {
        using enum binary::Opcode;
        return opcode == Block || opcode == Loop || opcode == TryTable;
    }

    /// Whether a run has a place.
    enum class PlaceIn : uint8_t
    {
        No,
        Inside,  ///< Not at its beginning: some ways enter it behind that, past no other place.
        AtBegin, ///< At its beginning, or for one in the prologue at the end of that.
    };

    /// What the walks learn of a run.
    struct Run
    {
        uint32_t key = 0;
        std::optional<uint32_t> first; ///< Where a place at its beginning would be, if it can be reached.
        PlaceIn place = PlaceIn::No;
    };

    /// One walk over a function's body.
    class Walk
    {
      public:
        /// Looks at the keys from @p firstKey on.
        Walk(binary::Function const& function,
             std::span<CodeToCover const> code,
             uint32_t setUpEnd,
             uint32_t firstKey,
             std::span<Run> runs,
             std::vector<CoveringPlace>& places) noexcept:
            _function { &function },
            _code { code },
            _setUpEnd { setUpEnd },
            _firstKey { firstKey },
            _runs { runs },
            _places { &places }
        {
        }

        /// Walks up to the end of the code.
        /// @param stepBudget How many instructions may be looked at; afterwards what is left.
        /// @return Whether that sufficed.
        [[nodiscard]] bool run(uint64_t& stepBudget)
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, _function->body.size()))
            {
                if (_code.empty() && _waiting == 0)
                    break;
                if (stepBudget == 0)
                    return false;
                --stepBudget;
                auto const offset = _function->instructionOffsets[index];
                arrive(index, offset);
                execute(_function->body[index], offset);
            }
            return true;
        }

      private:
        /// A block, loop, if or try_table that is open.
        struct Frame
        {
            Ways outside = 0;  ///< At its beginning.
            Ways leaving = 0;  ///< Of the branches to its end; those to a loop's head do not matter.
            Ways skipping = 0; ///< Past an if's arms: from the if to its else, or to its end without one.
            binary::Opcode opcode {};
        };

        /// Takes the places that the instruction at @p offset has to be.
        void arrive(std::size_t index, uint32_t offset)
        {
            // Code that has no instruction, such as the locals before the first one, only matters in the
            // prologue.
            while (!_code.empty() && _code.front().range.end <= offset)
            {
                if (_code.front().range.begin < _setUpEnd)
                    wait(_code.front());
                _code = _code.subspan(1);
            }
            auto const isCode = !_code.empty() && _code.front().range.begin <= offset;
            if (isCode && offset < _setUpEnd)
                wait(_code.front());
            else if (isCode && goesOnInside(index))
                _waiting &= ~bitOf(_code.front().key); // What waits has its place in there too.
            else if (isCode)
                reach(_code.front(), offset);
            if (offset >= _setUpEnd)
                takeWaiting(offset);
        }

        /// Notes that code in the prologue is reached, whose place is to come.
        void wait(CodeToCover const& code)
        {
            _waiting |= _here & bitOf(code.key);
            if (bitOf(code.key) != 0)
                _runs[code.run].place = PlaceIn::AtBegin;
        }

        /// Whether the instruction opens a block and the code goes on with what is in it. Then the place is
        /// in there: a branch back to a loop does not come by here.
        [[nodiscard]] bool goesOnInside(std::size_t index)
        {
            // The first instruction from here on that opens nothing; there is one, as the last closes the
            // body. It is looked for once for blocks that begin one in the other.
            if (!_inside.has_value() || *_inside < index)
            {
                auto const rest = std::span { _function->body }.subspan(index);
                _inside = index
                          + static_cast<std::size_t>(
                              std::ranges::find_if_not(rest, opensBlock, &binary::Instruction::opcode)
                              - rest.begin());
            }
            if (*_inside == index)
                return false;
            auto const offset = _function->instructionOffsets[*_inside];
            auto const code = std::ranges::upper_bound(
                _code, offset, {}, [](CodeToCover const& each) { return each.range.end; });
            return code != _code.end() && code->range.begin <= offset && code->run == _code.front().run;
        }

        /// Takes a place for code at @p offset if some way gets here past none.
        void reach(CodeToCover const& code, uint32_t offset)
        {
            auto const key = bitOf(code.key);
            if (key == 0 || _here == 0)
                return;
            auto& run = _runs[code.run];
            if (!run.first.has_value())
                run.first = offset;
            if ((_here & key) != 0 && run.place != PlaceIn::AtBegin)
                run.place = run.first == offset ? PlaceIn::AtBegin : PlaceIn::Inside;
            take(key, offset);
        }

        /// Follows the ways from an instruction to those behind it.
        void execute(binary::Instruction const& instruction, uint32_t offset)
        {
            using enum binary::Opcode;
            switch (instruction.opcode)
            {
                case Block:
                case Loop: open(instruction.opcode); break;
                case If:
                    takeWaiting(offset);
                    open(instruction.opcode);
                    _frames.back().skipping = _here;
                    break;
                case TryTable:
                    // What is thrown inside goes to a label outside, from any point; none is reached in more
                    // ways than the beginning.
                    for (auto const& clause: binary::catchClausesOf(*_function, instruction))
                        branch(clause.label);
                    open(instruction.opcode);
                    break;
                case Else:
                    takeWaiting(offset);
                    _frames.back().leaving |= _here;
                    _here = std::exchange(_frames.back().skipping, 0);
                    break;
                case End: close(); break;
                case Br:
                    takeWaiting(offset);
                    branch(instruction.a);
                    _here = 0;
                    break;
                case BrTable:
                    takeWaiting(offset);
                    for (auto const label: binary::labelsOf(*_function, instruction))
                        branch(label);
                    _here = 0;
                    break;
                case BrIf:
                case BrOnNull:
                case BrOnNonNull:
                case BrOnCast:
                case BrOnCastFail:
                    takeWaiting(offset);
                    branch(instruction.a);
                    break;
                case Return:
                case ReturnCall:
                case ReturnCallIndirect:
                case ReturnCallRef:
                case Throw:
                case ThrowRef:
                case Unreachable:
                    takeWaiting(offset);
                    _here = 0;
                    break;
                default: break;
            }
        }

        void open(binary::Opcode opcode) { _frames.push_back(Frame { .outside = _here, .opcode = opcode }); }

        void close()
        {
            // The one that closes the function.
            if (_frames.empty())
                return;
            auto const frame = _frames.back();
            _frames.pop_back();
            // A branch to a loop goes to its head, which every way into the loop passed.
            if (frame.opcode != binary::Opcode::Loop)
                _here |= frame.leaving | frame.skipping;
            // Nothing leaves the block, but the validator and so the debugger take what follows for
            // reachable.
            if (_here == 0 && frame.outside != 0)
                _here = Reached;
        }

        /// Adds the ways here to those to the label @p depth.
        void branch(uint32_t depth)
        {
            // Else the label is the function's own: a return.
            if (depth < _frames.size())
                _frames[_frames.size() - 1 - depth].leaving |= _here;
        }

        /// Makes @p offset a place of the keys in @p keys that get here past none of their own.
        void take(Ways keys, uint32_t offset)
        {
            auto missing = keys & _here & ~Reached;
            _here &= ~missing;
            while (missing != 0)
            {
                _places->push_back(CoveringPlace {
                    .key = _firstKey + static_cast<uint32_t>(std::countr_zero(missing)), .offset = offset });
                missing &= missing - 1;
            }
        }

        void takeWaiting(uint32_t offset) { take(std::exchange(_waiting, 0), offset); }

        /// The bit of a key; none for a key of another walk.
        [[nodiscard]] Ways bitOf(uint32_t key) const noexcept
        {
            return key < _firstKey || key - _firstKey >= KeysPerWalk ? 0 : Ways { 1 } << (key - _firstKey);
        }

        binary::Function const* _function;
        std::span<CodeToCover const> _code; ///< That from the current instruction on.
        uint32_t _setUpEnd;
        uint32_t _firstKey;
        std::span<Run> _runs;
        std::vector<CoveringPlace>* _places;
        std::vector<Frame> _frames;
        std::optional<std::size_t> _inside; ///< What goesOnInside() found last.
        Ways _here = AllWays;               ///< At the current instruction.
        Ways _waiting = 0;                  ///< Keys with code in the prologue, whose place is to come.
    };

    /// Gives each run a place that has none and is a copy of one that has, as placesOnEveryWay() says; and
    /// each key that has none its first run's.
    void placeCopies(std::span<CodeToCover const> code,
                     std::span<Run> runs,
                     std::vector<CoveringPlace>& places)
    {
        // A key without a place has code that only the validator takes for reachable.
        auto placed = std::set<uint32_t> {};
        for (auto const& run: runs)
            if (run.place != PlaceIn::No)
                placed.insert(run.key);
        auto const placeAtBegin = [&places](Run& run) {
            if (run.place == PlaceIn::AtBegin || !run.first.has_value())
                return;
            places.push_back(CoveringPlace { .key = run.key, .offset = *run.first });
            run.place = PlaceIn::AtBegin;
        };
        for (auto& run: runs)
            if (run.first.has_value() && placed.insert(run.key).second)
                placeAtBegin(run);

        // The runs of each key and column; a run that got a place gives one to those of its columns. Where a
        // column of a key is not known, it is taken for that of every run, so all of them are copies.
        auto keysWithUnknown = std::set<uint32_t> {};
        for (auto const& each: code)
            if (each.part == StatementPart::Begins && each.column == 0)
                keysWithUnknown.insert(each.key);
        auto columnsOf = std::vector<std::vector<uint32_t>>(runs.size());
        auto runsAt = std::map<std::pair<uint32_t, uint32_t>, std::vector<uint32_t>> {};
        for (auto const& each: code)
        {
            if (each.part != StatementPart::Begins)
                continue;
            auto const column = keysWithUnknown.contains(each.key) ? 0 : each.column;
            columnsOf[each.run].push_back(column);
            runsAt[{ each.key, column }].push_back(each.run);
        }
        auto toFollow = std::vector<uint32_t> {};
        for (auto const index: std::views::iota(std::size_t { 0 }, runs.size()))
            if (runs[index].place != PlaceIn::No)
                toFollow.push_back(static_cast<uint32_t>(index));
        while (!toFollow.empty())
        {
            auto const index = toFollow.back();
            toFollow.pop_back();
            for (auto const column: std::exchange(columnsOf[index], {}))
                for (auto const other: std::exchange(runsAt[{ runs[index].key, column }], {}))
                {
                    if (other == index)
                        continue;
                    placeAtBegin(runs[index]);
                    placeAtBegin(runs[other]);
                    toFollow.push_back(other);
                }
        }
    }

} // namespace

std::optional<std::vector<CoveringPlace>> placesOnEveryWay(binary::Function const& function,
                                                           std::span<CodeToCover const> code,
                                                           uint32_t setUpEnd,
                                                           uint64_t& stepBudget)
{
    auto places = std::vector<CoveringPlace> {};
    if (code.empty())
        return places;
    auto const lastKey = std::ranges::max(code, {}, &CodeToCover::key).key;
    auto runs = std::vector<Run>(std::size_t { code.back().run } + 1);
    for (auto const& each: code)
        runs[each.run].key = each.key;
    for (auto const walk: std::views::iota(0U, (lastKey / KeysPerWalk) + 1))
        if (!Walk { function, code, setUpEnd, walk * KeysPerWalk, runs, places }.run(stepBudget))
            return std::nullopt;
    placeCopies(code, runs, places);
    return places;
}

} // namespace isoline::symbols
