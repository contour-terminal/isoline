// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/PathCover.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/debug/CodeLocation.hpp>

namespace isoline::symbols::detail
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

    /// An instruction that is no work, so that finding it again tells nothing.
    struct IdleInstruction
    {
        binary::Opcode opcode;
        std::string_view reason;
    };

    /// The instructions that a line's code may have again without being a copy: a compiler that does not
    /// optimise puts them wherever a statement is left or gone on with.
    constexpr auto IdleInstructions = std::to_array<IdleInstruction>({
        { .opcode = binary::Opcode::Unreachable, .reason = "marks what is not reached" },
        { .opcode = binary::Opcode::Nop, .reason = "does nothing" },
        { .opcode = binary::Opcode::Block, .reason = "structure" },
        { .opcode = binary::Opcode::Loop, .reason = "structure" },
        { .opcode = binary::Opcode::If, .reason = "structure, and a branch" },
        { .opcode = binary::Opcode::Else, .reason = "structure" },
        { .opcode = binary::Opcode::TryTable, .reason = "structure" },
        { .opcode = binary::Opcode::End, .reason = "structure" },
        { .opcode = binary::Opcode::Br, .reason = "a branch: each part of a statement may end in one" },
        { .opcode = binary::Opcode::BrIf, .reason = "a branch; what it asks for is computed before" },
        { .opcode = binary::Opcode::BrTable, .reason = "a branch; what it asks for is computed before" },
        { .opcode = binary::Opcode::BrOnNull, .reason = "a branch" },
        { .opcode = binary::Opcode::BrOnNonNull, .reason = "a branch" },
        { .opcode = binary::Opcode::BrOnCast, .reason = "a branch" },
        { .opcode = binary::Opcode::BrOnCastFail, .reason = "a branch" },
        { .opcode = binary::Opcode::Return, .reason = "a branch out of the function" },
        { .opcode = binary::Opcode::Drop, .reason = "moves a value" },
        { .opcode = binary::Opcode::LocalGet, .reason = "moves a value" },
        { .opcode = binary::Opcode::LocalSet, .reason = "moves a value" },
        { .opcode = binary::Opcode::LocalTee, .reason = "moves a value" },
        { .opcode = binary::Opcode::GlobalGet, .reason = "moves a value, mostly the stack pointer" },
        { .opcode = binary::Opcode::GlobalSet, .reason = "moves a value, mostly the stack pointer" },
        { .opcode = binary::Opcode::I32Const,
          .reason = "a value, such as an address or the operand of a branch" },
        { .opcode = binary::Opcode::I64Const, .reason = "a value" },
        { .opcode = binary::Opcode::F32Const, .reason = "a value" },
        { .opcode = binary::Opcode::F64Const, .reason = "a value" },
        { .opcode = binary::Opcode::V128Const, .reason = "a value" },
        { .opcode = binary::Opcode::RefNull, .reason = "a value" },
        { .opcode = binary::Opcode::RefFunc, .reason = "a value" },
    });

    /// Whether an instruction does work: loads, stores, computes, compares, calls.
    [[nodiscard]] constexpr bool doesWork(binary::Opcode opcode) noexcept
    {
        return !std::ranges::contains(IdleInstructions, opcode, &IdleInstruction::opcode);
    }

    /// What two runs of a key may have in common.
    struct Trait
    {
        uint32_t key = 0;
        uint32_t column = 0;
        std::optional<binary::Opcode>
            work; ///< Work that is done at the column; or nothing: a statement begins there.

        [[nodiscard]] auto operator<=>(Trait const&) const noexcept = default;
    };

    /// What tells whether a run is a copy.
    struct RunFacts
    {
        std::set<Trait> traits {};
        /// The inside of the innermost loop around its beginning, which is run again at each turn; empty if
        /// it is in none.
        debug::OffsetRange loop {};
    };

    /// Reads the facts of the runs from the function's body, once over it.
    /// @param runs The runs, by rising offset.
    /// @param stepBudget How many instructions may be looked at; afterwards what is left.
    /// @return The facts of each run; nothing if @p stepBudget did not suffice.
    [[nodiscard]] std::optional<std::vector<RunFacts>> factsOf(binary::Function const& function,
                                                               std::span<CodeToCover const> code,
                                                               std::span<Run const> runs,
                                                               uint64_t& stepBudget)
    {
        if (stepBudget < function.body.size())
        {
            stepBudget = 0;
            return std::nullopt;
        }
        stepBudget -= function.body.size();

        auto facts = std::vector<RunFacts>(runs.size());
        for (auto const& each: code)
            if (each.part == StatementPart::Begins && each.column != 0)
                facts[each.run].traits.insert(
                    { .key = each.key, .column = each.column, .work = std::nullopt });

        auto loops = std::vector<debug::OffsetRange> { {} }; // The first is none.
        auto around = std::vector<std::size_t> { 0 };        // For each open block, the innermost loop there.
        auto loopOfRun = std::vector<std::size_t>(runs.size()); // As an index of loops.
        auto run = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, function.body.size()))
        {
            auto const offset = function.instructionOffsets[index];
            auto const opcode = function.body[index].opcode;
            if (opcode == binary::Opcode::End && around.size() > 1)
            {
                auto const closed = around.back();
                around.pop_back();
                if (closed != around.back())
                    loops[closed].end = offset;
            }
            while (run != runs.size() && (!runs[run].first.has_value() || *runs[run].first <= offset))
                loopOfRun[run++] = around.back();
            if (opcode == binary::Opcode::Loop)
            {
                around.push_back(loops.size());
                loops.push_back({ .begin = offset + 1, .end = offset + 1 });
            }
            else if (opensBlock(opcode) || opcode == binary::Opcode::If)
                around.push_back(around.back());

            while (!code.empty() && code.front().range.end <= offset)
                code = code.subspan(1);
            if (!code.empty() && code.front().range.begin <= offset && code.front().column != 0
                && doesWork(opcode))
                facts[code.front().run].traits.insert(
                    { .key = code.front().key, .column = code.front().column, .work = opcode });
        }
        for (auto const index: std::views::iota(std::size_t { 0 }, runs.size()))
            facts[index].loop = loops[loopOfRun[index]];
        return facts;
    }

    /// Gives places to runs that are copies of one that has a place, as placesOnEveryWay() says.
    class Copies
    {
      private:
        [[nodiscard]] auto indices() const noexcept
        {
            return std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_runs.size()));
        }

      public:
        /// Looks at runs.
        /// @param code Their code.
        /// @param facts What is known of each.
        /// @param runs The runs, which must outlive this, as @p places must.
        /// @param places The places so far, of which each key with a run that can be reached has one.
        Copies(std::span<CodeToCover const> code,
               std::vector<RunFacts> facts,
               std::span<Run> runs,
               std::vector<CoveringPlace>& places):
            _facts { std::move(facts) },
            _runs { runs },
            _places { &places },
            _common(runs.size(), Common::Nothing)
        {
            for (auto const& each: code)
                if (each.part == StatementPart::Begins && each.column == 0)
                    _keysWithUnknown.insert(each.key);
            for (auto const index: indices())
                for (auto const& trait: _facts[index].traits)
                    _holders[trait].push_back(index);
            for (auto const& place: places)
                _offsets[place.key].insert(place.offset);
        }

        /// Adds the places. A place may make copies of further runs, which are looked at by rising offset.
        /// @param stepBudget How often two runs may be found to have a trait in common; afterwards what is
        /// left.
        /// @return Whether that sufficed.
        [[nodiscard]] bool place(uint64_t& stepBudget)
        {
            for (auto const index: indices())
            {
                // A column that is not known may be that of any run.
                if (_keysWithUnknown.contains(_runs[index].key))
                    share(index, Common::Column);
                if (_runs[index].place != PlaceIn::No && !spread(index, stepBudget))
                    return false;
            }
            while (!_candidates.empty())
            {
                auto const index = *_candidates.begin();
                _candidates.erase(_candidates.begin());
                auto& run = _runs[index];
                if (run.place == PlaceIn::AtBegin || !run.first.has_value() || !isCopy(index))
                    continue;
                _places->push_back(CoveringPlace { .key = run.key, .offset = *run.first });
                _offsets[run.key].insert(*run.first);
                run.place = PlaceIn::AtBegin;
                if (!spread(index, stepBudget))
                    return false;
            }
            return true;
        }

      private:
        /// The most that a run has in common with another one that has a place.
        enum class Common : uint8_t
        {
            Nothing,
            Column, ///< Statements of both begin at one column.
            Work,   ///< It does enough of the other one's work at the same columns: spread().
        };

        [[nodiscard]] bool isCopy(uint32_t index) const
        {
            if (_common[index] == Common::Work)
                return true;
            // A line that is only come back to within one run begins at a column again too. But where the
            // loop has no place yet, no turn of it would stop.
            auto const& loop = _facts[index].loop;
            if (loop.begin == loop.end)
                return false;
            auto const& offsets = _offsets.at(_runs[index].key);
            auto const inLoop = offsets.lower_bound(loop.begin);
            return inLoop == offsets.end() || *inLoop >= loop.end;
        }

        /// Tells the others with a trait of a run that it has a place.
        /// @return Whether @p stepBudget sufficed.
        [[nodiscard]] bool spread(uint32_t index, uint64_t& stepBudget)
        {
            auto const isWork = [](Trait const& trait) {
                return trait.work.has_value();
            };
            auto const& traits = _facts[index].traits;
            auto const work = std::ranges::count_if(traits, isWork);
            // A run that is a copy itself tells that the line has copies, so that half of its work is enough.
            auto const needed = _common[index] == Common::Work ? work : work + 1;
            // How much of the work each of the others does.
            auto sharedWork = std::map<uint32_t, std::ptrdiff_t> {};
            for (auto const& trait: traits)
            {
                auto const& holders = _holders.at(trait);
                if (stepBudget < holders.size())
                {
                    stepBudget = 0;
                    return false;
                }
                stepBudget -= holders.size();
                for (auto const other: holders)
                    if (other != index && (!isWork(trait) || 2 * ++sharedWork[other] >= needed))
                        share(other, isWork(trait) ? Common::Work : Common::Column);
            }
            return true;
        }

        void share(uint32_t index, Common common)
        {
            if (common <= _common[index])
                return;
            _common[index] = common;
            _candidates.insert(index);
        }

        std::vector<RunFacts> _facts;
        std::span<Run> _runs;
        std::vector<CoveringPlace>* _places;
        std::vector<Common> _common; ///< Of each run.
        std::set<uint32_t> _keysWithUnknown;
        std::map<Trait, std::vector<uint32_t>> _holders; ///< The runs with each trait.
        std::map<uint32_t, std::set<uint32_t>> _offsets; ///< Those of the places, by key.
        std::set<uint32_t> _candidates;                  ///< Runs that may have become copies.
    };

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
    // A key without a place has code that only the validator takes for reachable.
    auto runsOfKey = std::vector<uint32_t>(std::size_t { lastKey } + 1);
    auto isPlaced = std::set<uint32_t> {};
    for (auto const& place: places)
        isPlaced.insert(place.key);
    for (auto& run: runs)
    {
        ++runsOfKey[run.key];
        if (!run.first.has_value() || !isPlaced.insert(run.key).second)
            continue;
        places.push_back(CoveringPlace { .key = run.key, .offset = *run.first });
        run.place = PlaceIn::AtBegin;
    }
    if (std::ranges::max(runsOfKey) < 2)
        return places;
    auto facts = factsOf(function, code, runs, stepBudget);
    if (!facts.has_value())
        return std::nullopt;
    if (!Copies { code, *std::move(facts), runs, places }.place(stepBudget))
        return std::nullopt;
    return places;
}

} // namespace isoline::symbols::detail
