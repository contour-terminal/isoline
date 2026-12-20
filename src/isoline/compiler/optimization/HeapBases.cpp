// SPDX-License-Identifier: Apache-2.0
// ShareHeapBases (P20b): a heapBase that one before it makes redundant takes that one's value. A heapBase
// stays good until a collection site (intermediate/HeapAddresses.hpp: a call, an allocation, a throw; never a
// poll, whose observer must not change the store), so where every path from the entry to it passes one
// heapBase and no collection site after it, it is that heapBase: a forward must-availability, solved over
// reverse postorder until it holds, then one rewrite. A heapBase is replaced only where it lies in the
// stretch the one reaching it was loaded in, as MemoryStretches numbers them with
// StretchBoundary::Collection: what the verifier's heap-address rule
// (VerifierErrorCode::HeapBaseAcrossSafepoint) checks of every use, so every rewrite is one the verifier
// accepts. The numbering is conservative past some merges no collection site reaches; a heapBase there stays,
// and becomes what reaches the code after it. A loop free of collection sites thus keeps the heapBase from
// before it, which translation loads ahead of every loop of a function that reaches the heap, and the back
// edge's poll does not end it.

#include <cstdint>
#include <expected>
#include <memory_resource>
#include <utility>
#include <vector>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/HeapAddresses.hpp>
#include <isoline/compiler/intermediate/MemoryStretches.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/optimization/Rewrite.hpp>

namespace isoline::compiler::optimization
{

using intermediate::BlockId;
using intermediate::Function;
using intermediate::Operation;
using intermediate::ValueId;

namespace
{
    /// What reaches a point of the function: the heapBase every path brings, none, or not yet known.
    struct Available
    {
        /// Not yet known: a block no walk has left yet, which the meet ignores.
        static constexpr auto Unknown = uint32_t { 0xFFFF'FFFE };
        /// None: a path brings none, or a collection site after it, or two paths bring two.
        static constexpr auto None = intermediate::Unnumbered;
    };

    /// The pass over one function.
    class HeapBases
    {
      public:
        HeapBases(Function& function, PassContext& context):
            _function { function },
            _context { context },
            _graph { intermediate::controlFlowGraphOf(function, context.memory) },
            _order { reversePostorderOf(function, context.memory) },
            _walkPoll { &context.interruption },
            _stretches {
                function, _graph, _walkPoll, context.memory, intermediate::StretchBoundary::Collection
            },
            _exits(function.blockCount(), Available::Unknown, &context.memory),
            _definedIn(function.valueCount(), intermediate::UnreachedStretch, &context.memory),
            _substitution { function.valueCount(), context.memory }
        {
        }

        [[nodiscard]] PassOutcome run()
        {
            auto poll = CancellationPoll { _context };
            if (_walkPoll.control() == intermediate::WalkControl::Stop)
                return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled,
                                                        .function = _context.codeIndex } };
            // The exits until no block's changes: each heapBase or collection site lowers what follows it
            // at most twice (a value, then none), so the walks are few.
            for (auto changed = true; changed;)
            {
                changed = false;
                for (auto const block: _order)
                {
                    auto const exit = walk(block, poll, Rewrite::No);
                    if (!exit)
                        return std::unexpected { exit.error() };
                    auto& known = _exits[std::to_underlying(block)];
                    changed = changed || known != *exit;
                    known = *exit;
                }
            }
            for (auto const block: _order)
                if (auto const walked = walk(block, poll, Rewrite::Yes); !walked)
                    return std::unexpected { walked.error() };
            _substitution.applyTo(_function);
            return {};
        }

      private:
        /// Whether a walk rewrites what it finds redundant.
        enum class Rewrite : uint8_t
        {
            No,  ///< It only computes the block's exit.
            Yes, ///< It replaces each redundant heapBase by the one that reaches it, and removes it.
        };

        /// What reaches @p block's entry: the meet of its predecessors' exits, none at the entry.
        [[nodiscard]] uint32_t entryOf(BlockId block) const
        {
            if (std::to_underlying(block) == 0)
                return Available::None;
            auto met = Available::Unknown;
            for (auto const predecessor: _graph.predecessors(block))
            {
                auto const exit = _exits[std::to_underlying(predecessor)];
                if (exit == Available::Unknown)
                    continue;
                met = met == Available::Unknown || met == exit ? exit : Available::None;
            }
            return met == Available::Unknown ? Available::None : met;
        }

        /// What leaves @p block, walking its instructions from what enters it; under Rewrite::Yes each
        /// heapBase something reaches is replaced by it.
        [[nodiscard]] std::expected<uint32_t, CompileError> walk(BlockId block,
                                                                 CancellationPoll& poll,
                                                                 Rewrite rewrite)
        {
            auto current = entryOf(block);
            auto stretch = _stretches.entryOf(block);
            for (auto const index: _function.block(block).instructions)
            {
                if (auto polled = poll.step(1); !polled)
                    return std::unexpected { polled.error() };
                auto const& instruction = _function.instruction(index);
                if (instruction.operation == Operation::HeapBase)
                {
                    // Taken only within the stretch it was loaded in, as the verifier numbers them, which may
                    // end at a merge that no collection site reaches (MemoryStretches is conservative there).
                    auto const result = _function.operands(instruction.results)[0];
                    if (current == Available::None || _definedIn[current] != stretch)
                    {
                        current = std::to_underlying(result);
                        _definedIn[current] = stretch;
                    }
                    else if (rewrite == Rewrite::Yes)
                    {
                        _substitution.replace(result, ValueId { current });
                        _function.remove(index);
                    }
                }
                else if (intermediate::mayCollect(instruction.operation))
                    current = Available::None;
                stretch = intermediate::MemoryStretches::after(
                    _function, index, stretch, intermediate::StretchBoundary::Collection);
            }
            return current;
        }

        Function& _function;
        PassContext& _context;
        intermediate::ControlFlowGraph _graph;
        std::pmr::vector<BlockId> _order;
        intermediate::InterruptionPoll
            _walkPoll; ///< The stretches' walk's poll of the compile's cancellation.
        intermediate::MemoryStretches _stretches; ///< The stretches no collection site interrupts.
        std::pmr::vector<uint32_t> _exits;        ///< Per block, what leaves it (Available).
        /// Per heapBase's value, the stretch it was loaded in.
        std::pmr::vector<intermediate::Stretch> _definedIn;
        Substitution _substitution;
    };
} // namespace

PassOutcome shareHeapBases(Function& function, PassContext& context)
{
    return HeapBases { function, context }.run();
}

} // namespace isoline::compiler::optimization
