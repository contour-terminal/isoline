// SPDX-License-Identifier: Apache-2.0
#include <isoline/symbols/detail/FrameBaseLocal.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/symbols/detail/LocalWrites.hpp>

namespace isoline::symbols::detail
{

namespace
{

    /// What the ways to a point of the function have done to the local. Where ways meet, the greatest holds.
    enum class Ways : uint8_t
    {
        None,    ///< There is none.
        Intact,  ///< None of them wrote it.
        Written, ///< One of them did.
    };

    /// Whether an instruction gives the local another value: a write of its own value to it does not.
    [[nodiscard]] bool isWrite(binary::Function const& function, std::size_t index, uint32_t local)
    {
        using enum binary::Opcode;
        auto const& instruction = function.body[index];
        if ((instruction.opcode != LocalSet && instruction.opcode != LocalTee) || instruction.a != local)
            return false;
        return index == 0 || function.body[index - 1].opcode != LocalGet
               || function.body[index - 1].a != local;
    }

    /// Whether a prologue has ended before an instruction: it computes the frame's address, and no more.
    [[nodiscard]] bool endsPrologue(binary::Opcode opcode) noexcept
    {
        using enum binary::Opcode;
        switch (opcode)
        {
            case Loop:
            case If:
            case Else:
            case TryTable:
            case End:
            case Br:
            case BrIf:
            case BrTable:
            case Return:
            case Unreachable:
            case Call:
            case CallIndirect:
            case CallRef: return true;
            default: return false;
        }
    }

    /// How far a prologue has come with the address of the stack frame. Each step is taken once at most.
    enum class FrameAddress : uint8_t
    {
        Unknown, ///< The value is another.
        Pointer, ///< The stack pointer, as the function was called with it.
        Lowered, ///< That less the frame's size.
        Aligned, ///< That rounded down for a variable with an alignment of its own.
    };

    /// Follows the stack pointer through the instructions a prologue consists of, up to the first other one.
    /// Behind the one that sets the stack pointer that value is only copied.
    class Prologue
    {
      public:
        /// @param function The function.
        /// @param local The local with the frame base.
        Prologue(binary::Function const& function, uint32_t local) noexcept:
            _function { &function }, _local { local }
        {
        }

        /// The last write that gives the local the frame's address; nothing if there is none.
        [[nodiscard]] std::optional<std::size_t> lastWrite()
        {
            for (auto const index: std::views::iota(std::size_t { 0 }, _function->body.size()))
                if (!follow(index))
                    break;
            return _lastWrite;
        }

      private:
        /// Follows an instruction.
        /// @return Whether it can be one of a prologue.
        [[nodiscard]] bool follow(std::size_t index)
        {
            using enum binary::Opcode;
            auto const& instruction = _function->body[index];
            auto const constant = std::exchange(_constant, Constant::Absent);
            switch (instruction.opcode)
            {
                case I32Sub:
                case I64Sub: return compute(constant, FrameAddress::Lowered);
                case I32And:
                case I64And: return compute(constant, FrameAddress::Aligned);
                default: break;
            }
            if (constant == Constant::Pushed)
                return false;
            switch (instruction.opcode)
            {
                // The code of a block goes on from the code before it.
                case Block: return true;
                case GlobalGet: return begin(StackPointer::Global);
                case GlobalSet: return setStackPointer();
                case Call:
                    return _from == StackPointer::Unknown ? begin(StackPointer::Called) : setStackPointer();
                case I32Const:
                case I64Const: _constant = Constant::Pushed; return true;
                case LocalGet: {
                    auto const found = _locals.find(instruction.a);
                    if (found == _locals.end() || (_progress == Progress::Set && found->second != _reached))
                        return false;
                    _top = found->second;
                    _isCopy = true;
                    return true;
                }
                case LocalSet:
                    write(index);
                    _top = FrameAddress::Unknown;
                    return true;
                case LocalTee:
                    write(index);
                    // What is computed from here on is no longer the value that the local has.
                    return instruction.a != _local;
                default: return false;
            }
        }

        /// Whether the instruction before pushed a constant, which only a step of the computation takes.
        enum class Constant : uint8_t
        {
            Absent,
            Pushed,
        };

        /// Where the function has the stack pointer from.
        enum class StackPointer : uint8_t
        {
            Unknown, ///< It has not asked for it yet.
            Global,
            Called, ///< Where threads take turns, a call gives it. Any function may begin with a call.
        };

        /// Whether the stack pointer has the frame's address.
        enum class Progress : uint8_t
        {
            Computing,
            Set,
        };

        [[nodiscard]] bool begin(StackPointer from) noexcept
        {
            if (_from != StackPointer::Unknown)
                return false;
            _from = from;
            _top = _reached = FrameAddress::Pointer;
            return true;
        }

        /// Follows what gives the value on the operand stack to the stack pointer: the frame's address.
        [[nodiscard]] bool setStackPointer() noexcept
        {
            if (_progress == Progress::Set || _top == FrameAddress::Unknown || _top != _reached)
                return false;
            _progress = Progress::Set;
            _top = FrameAddress::Unknown;
            return true;
        }

        /// Follows the computation of a step from the one before and a constant.
        [[nodiscard]] bool compute(Constant constant, FrameAddress step) noexcept
        {
            if (constant == Constant::Absent || _progress == Progress::Set || _top == FrameAddress::Unknown
                || _top != _reached || _reached >= step)
                return false;
            _top = _reached = step;
            return true;
        }

        void write(std::size_t index)
        {
            auto const written = _function->body[index].a;
            _locals.insert_or_assign(written, _top);
            // The result of a call alone tells nothing: it may be any function's.
            if (written == _local && _top != FrameAddress::Unknown
                && (_from == StackPointer::Global || _isCopy || _top != FrameAddress::Pointer))
                _lastWrite = index;
        }

        binary::Function const* _function;
        uint32_t _local;
        StackPointer _from = StackPointer::Unknown;
        FrameAddress _top = FrameAddress::Unknown;     ///< The value on the operand stack, below a constant.
        FrameAddress _reached = FrameAddress::Unknown; ///< The last step that was taken.
        Progress _progress = Progress::Computing;
        Constant _constant = Constant::Absent;
        bool _isCopy = false; ///< Whether a local was read, which had the address.
        std::map<uint32_t, FrameAddress> _locals {};
        std::optional<std::size_t> _lastWrite {};
    };

    /// The last write by which the prologue gives the local the frame's address; nothing if it has none.
    [[nodiscard]] std::optional<std::size_t> prologueWrite(binary::Function const& function, uint32_t local)
    {
        if (auto const last = Prologue { function, local }.lastWrite(); last.has_value())
            return last;
        // Optimised code may have others of its instructions between those of the prologue. The first write
        // is the prologue's all the same, if no call came before it.
        for (auto const index: std::views::iota(std::size_t { 0 }, function.body.size()))
        {
            if (isWrite(function, index, local))
                return index;
            if (endsPrologue(function.body[index].opcode))
                break;
        }
        return std::nullopt;
    }

    /// Follows the ways from the function's beginning to a place in it.
    class Walk
    {
      public:
        /// @param function The function.
        /// @param local The local.
        /// @param own The prologue's last write, if there is one: up to it none counts.
        /// @param place The number of the instruction at the place.
        Walk(binary::Function const& function,
             uint32_t local,
             std::optional<std::size_t> own,
             std::size_t place) noexcept:
            _function { &function }, _local { local }, _own { own }, _place { place }
        {
        }

        /// Whether a way leads from a write to the place.
        [[nodiscard]] LocalState run()
        {
            // A branch back is seen only behind the code it leads to, which is then gone through again. That
            // is once for each loop around another at most; compilers' functions take two or three.
            constexpr auto MostTurns = 16;
            for ([[maybe_unused]] auto const turn: std::views::iota(0, MostTurns))
            {
                auto const known = _writtenLoops.size();
                if (atPlace() == Ways::Written)
                    return LocalState::MaybeOverwritten;
                if (_writtenLoops.size() == known)
                    return LocalState::Unchanged;
            }
            return LocalState::MaybeOverwritten;
        }

      private:
        /// A block, loop, if or try_table that is open.
        struct Block
        {
            std::size_t index = 0;      ///< The instruction that opened it.
            Ways leaving = Ways::None;  ///< Of the branches to its end.
            Ways skipping = Ways::None; ///< From an if to its else, or to its end without one.
            Ways throwing = Ways::None; ///< To what may throw in it.
        };

        /// Goes through the function once.
        /// @return The ways to the place, as far as the branches back are known.
        [[nodiscard]] Ways atPlace()
        {
            _here = Ways::Intact;
            _blocks.clear();
            _openLoops = 0;
            auto result = Ways::None;
            for (auto const index: std::views::iota(std::size_t { 0 }, _function->body.size()))
            {
                if (index == _place)
                    result = _here;
                // Only a loop around the place leads back to it.
                if (index >= _place && (_openLoops == 0 || result == Ways::Written))
                    break;
                execute(index);
            }
            return result;
        }

        /// Follows the ways from an instruction to those behind it.
        void execute(std::size_t index)
        {
            using enum binary::Opcode;
            auto const& instruction = _function->body[index];
            switch (instruction.opcode)
            {
                case Block: open(index); break;
                case Loop:
                    open(index);
                    ++_openLoops;
                    if (_writtenLoops.contains(index))
                        _here = Ways::Written;
                    break;
                case If:
                    open(index);
                    _blocks.back().skipping = _here;
                    break;
                case TryTable:
                    open(index);
                    // Without this a handler of what never throws would have no way to it.
                    _blocks.back().throwing = _here;
                    break;
                case Else:
                    join(_blocks.back().leaving, _here);
                    _here = std::exchange(_blocks.back().skipping, Ways::None);
                    break;
                case End: close(); break;
                case Br:
                    branch(instruction.a);
                    _here = Ways::None;
                    break;
                case BrTable:
                    for (auto const label: binary::labelsOf(*_function, instruction))
                        branch(label);
                    _here = Ways::None;
                    break;
                case BrIf:
                case BrOnNull:
                case BrOnNonNull:
                case BrOnCast:
                case BrOnCastFail: branch(instruction.a); break;
                case Call:
                case CallIndirect:
                case CallRef: mayThrow(); break;
                case Throw:
                case ThrowRef:
                    mayThrow();
                    _here = Ways::None;
                    break;
                case Return:
                case ReturnCall:
                case ReturnCallIndirect:
                case ReturnCallRef:
                case Unreachable: _here = Ways::None; break;
                default:
                    if (_here != Ways::None && (!_own.has_value() || index > *_own)
                        && isWrite(*_function, index, _local))
                        _here = Ways::Written;
                    break;
            }
        }

        static void join(Ways& ways, Ways more) noexcept { ways = std::max(ways, more); }

        void open(std::size_t index) { _blocks.push_back({ .index = index }); }

        void close()
        {
            // The one that closes the function.
            if (_blocks.empty())
                return;
            auto const block = _blocks.back();
            _blocks.pop_back();
            auto const& opened = _function->body[block.index];
            if (opened.opcode == binary::Opcode::Loop)
                --_openLoops;
            // The labels of the handlers count from outside. What is caught here may be thrown on.
            if (opened.opcode == binary::Opcode::TryTable)
                for (auto const& clause: binary::catchClausesOf(*_function, opened))
                    branch(clause.label, block.throwing);
            if (!_blocks.empty())
                join(_blocks.back().throwing, block.throwing);
            join(_here, block.leaving);
            join(_here, block.skipping);
        }

        void mayThrow()
        {
            if (!_blocks.empty())
                join(_blocks.back().throwing, _here);
        }

        void branch(uint32_t depth) { branch(depth, _here); }

        /// Adds ways to those to the label @p depth.
        void branch(uint32_t depth, Ways ways)
        {
            // Else the label is the function's own: a return.
            if (depth >= _blocks.size())
                return;
            auto& block = _blocks[_blocks.size() - 1 - depth];
            if (_function->body[block.index].opcode != binary::Opcode::Loop)
                join(block.leaving, ways);
            else if (ways == Ways::Written)
                _writtenLoops.insert(block.index);
        }

        binary::Function const* _function;
        uint32_t _local;
        std::optional<std::size_t> _own;
        std::size_t _place;
        std::set<std::size_t> _writtenLoops {}; ///< Those to which a branch leads back behind a write.
        std::vector<Block> _blocks {};
        std::size_t _openLoops = 0; ///< How many of the blocks are loops.
        Ways _here = Ways::Intact;  ///< At the current instruction.
    };

} // namespace

LocalState frameBaseLocalAt(binary::Function const& function,
                            uint32_t codeSectionOffset,
                            uint32_t local,
                            uint64_t pc)
{
    auto const& offsets = function.instructionOffsets;
    auto const place = static_cast<std::size_t>(std::distance(
        offsets.begin(), std::ranges::lower_bound(offsets, pc + codeSectionOffset, std::ranges::less {})));
    auto const own = prologueWrite(function, local);
    if (own.has_value() && place <= *own)
        return LocalState::MaybeOverwritten;
    return Walk { function, local, own, place }.run();
}

} // namespace isoline::symbols::detail
