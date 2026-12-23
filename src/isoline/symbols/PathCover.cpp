// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/PathCover.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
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

    /// One walk over a function's body.
    class Walk
    {
      public:
        /// Looks at the keys from @p firstKey on.
        Walk(binary::Function const& function,
             std::span<CodeToCover const> code,
             uint32_t setUpEnd,
             uint32_t firstKey,
             std::vector<CoveringPlace>& places) noexcept:
            _function { &function },
            _code { code },
            _setUpEnd { setUpEnd },
            _firstKey { firstKey },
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
                arrive(offset);
                execute(_function->body[index], offset);
            }
            // Code that only the validator takes for reachable: nothing will stop there, but it has a place.
            for (auto const& place: _unsure)
                if ((_placed & bitOf(place.key)) == 0)
                    _places->push_back(place);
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
        void arrive(uint32_t offset)
        {
            // Code that has no instruction, such as the locals before the first one, only matters in the
            // prologue.
            while (!_code.empty() && _code.front().range.end <= offset)
            {
                if (_code.front().range.begin < _setUpEnd)
                    _waiting |= _here & bitOf(_code.front().key);
                _code = _code.subspan(1);
            }
            if (!_code.empty() && _code.front().range.begin <= offset)
            {
                auto const key = bitOf(_code.front().key);
                if (offset < _setUpEnd)
                    _waiting |= _here & key;
                else
                    take(key, offset);
                if (_here != 0 && key != 0 && ((_placed | _seen) & key) == 0)
                {
                    _seen |= key;
                    _unsure.push_back(CoveringPlace { .key = _code.front().key, .offset = offset });
                }
            }
            if (offset >= _setUpEnd)
                takeWaiting(offset);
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
            _placed |= missing;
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
        std::vector<CoveringPlace>* _places;
        std::vector<Frame> _frames;
        Ways _here = AllWays; ///< At the current instruction.
        Ways _waiting = 0;    ///< Keys with code in the prologue, whose place is to come.
        Ways _placed = 0;     ///< Keys with a place.
        Ways _seen = 0;       ///< Keys in _unsure.
        /// The first code of keys that had no place there, though it counts as reachable.
        std::vector<CoveringPlace> _unsure;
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
    for (auto const walk: std::views::iota(0U, (lastKey / KeysPerWalk) + 1))
        if (!Walk { function, code, setUpEnd, walk * KeysPerWalk, places }.run(stepBudget))
            return std::nullopt;
    return places;
}

} // namespace isoline::symbols
