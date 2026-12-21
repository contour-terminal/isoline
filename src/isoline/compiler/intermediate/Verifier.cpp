// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/intermediate/Verifier.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/HeapAddresses.hpp>
#include <isoline/compiler/intermediate/MemoryStretches.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

namespace isoline::compiler::intermediate
{

namespace
{
    /// A value's definition: where it is, by block and by position in the block's list, a parameter at
    /// position 0 and the instruction listed at i at position i + 1, so that a definition dominates a use
    /// in its own block exactly when its position is the smaller.
    struct Definition
    {
        uint32_t block = std::numeric_limits<uint32_t>::max(); ///< Its block; the maximum while undefined.
        uint32_t position = 0;                                 ///< Its position in the block.
        /// The operation whose result it is; Removed for a block parameter.
        Operation operation = Operation::Removed;
        uint32_t instruction = 0; ///< The instruction whose result it is; 0 for a block parameter.

        /// Whether the value has a definition.
        [[nodiscard]] bool isDefined() const noexcept
        {
            return block != std::numeric_limits<uint32_t>::max();
        }
    };

    /// How far guardSpanOf() has worked a value out.
    enum class SpanState : uint8_t
    {
        Unknown,   ///< Not yet.
        Resolving, ///< On the current chain: meeting it again is a loop.
        Resolved,  ///< It leads to a guard.
        Refused,   ///< It leads to none, loops, or its offsets overflow.
    };

    /// Where a pointer's guardAddress chain leads.
    struct GuardSpan
    {
        SpanState state = SpanState::Unknown; ///< How far it is worked out.
        uint32_t root = 0;                    ///< The guard's instruction, once Resolved.
        uint64_t offset = 0;                  ///< The chain's offsets, summed, once Resolved.
    };

    /// The types an OperandType admits.
    struct OperandTypeRow
    {
        OperandType type; ///< The operand type; equal to the row's index.
        TypeMask admits;  ///< The types it admits; none for SameAsOperand0, which is no set.
    };

    /// Every OperandType, in order.
    constexpr auto OperandTypeTable = std::to_array<OperandTypeRow>({
        { .type = OperandType::I32, .admits = maskOf(Type::I32) },
        { .type = OperandType::I64, .admits = maskOf(Type::I64) },
        { .type = OperandType::F32, .admits = maskOf(Type::F32) },
        { .type = OperandType::F64, .admits = maskOf(Type::F64) },
        { .type = OperandType::Ref, .admits = maskOf(Type::Ref) },
        { .type = OperandType::Pointer, .admits = maskOf(Type::Pointer) },
        { .type = OperandType::V128, .admits = maskOf(Type::V128) },
        { .type = OperandType::Integer, .admits = IndexTypes },
        { .type = OperandType::Float, .admits = FloatTypes },
        { .type = OperandType::Number, .admits = LaneTypes },
        { .type = OperandType::Any, .admits = AnyType },
        { .type = OperandType::Wasm, .admits = WasmTypes },
        { .type = OperandType::SameAsOperand0, .admits = 0 },
    });
    static_assert(detail::isInEnumeratorOrder(OperandTypeTable,
                                              [](OperandTypeRow const& row) { return row.type; })
                      && OperandTypeTable.back().type == OperandType::SameAsOperand0,
                  "OperandTypeTable must hold one row per OperandType, at the index of its enumerator");

    /// Whether @p begin + @p count stays within a pool of @p size, computed without wrapping.
    [[nodiscard]] constexpr bool fits(uint32_t begin, uint32_t count, std::size_t size) noexcept
    {
        return uint64_t { begin } + count <= size;
    }

    /// Whether @p value is one of @p field's values.
    [[nodiscard]] constexpr bool admits(ImmediateFieldRow const& field, uint64_t value) noexcept
    {
        switch (field.values)
        {
            case ImmediateValues::UpTo: return value <= field.maximum;
            case ImmediateValues::PowerOfTwo: return std::has_single_bit(value) && value <= field.maximum;
        }
        return false; // uncovered(immediate-values-without-case)
    }

    /// Every block's ID of @p function, in order.
    [[nodiscard]] auto blocksOf(Function const& function) noexcept
    {
        return std::views::iota(uint32_t { 0 }, function.blockCount())
               | std::views::transform([](uint32_t index) { return BlockId { index }; });
    }

    /// No entry: a value that is not traced, or a use that is no safepoint's edge argument.
    constexpr auto NoSite = std::numeric_limits<uint32_t>::max();

    /// Whether every value translation recorded as traced (Function::tracedValues()) is a root of every
    /// safepoint it is live past: used after it in its block, live out of the block, or passed along one of
    /// its exception edges. Only the roots a safepoint lists are spilled to their cells and reloaded, so a
    /// traced value live past one unlisted would keep a reference a collection moved, or an exnref the store
    /// swept (ReferenceNotRooted). The roots are no uses: a safepoint lists dead roots too
    /// (RootPolicy::AbstractStack). Liveness is worked out per traced value, by a backward walk from its uses
    /// to its definition, so a function without traced values costs nothing and one without safepoints one
    /// walk of its instructions.
    class TracedRoots
    {
      public:
        /// The check of @p function, whose values' @p definitions the structure phase recorded, counting its
        /// work on @p poll.
        TracedRoots(Function const& function,
                    std::span<Definition const> definitions,
                    InterruptionPoll& poll):
            _function { function },
            _definitions { definitions },
            _poll { poll },
            _sites { &function.memory() },
            _siteBegins(function.blockCount() + 1, 0, &function.memory()),
            _siteOf(function.instructionCount(), NoSite, &function.memory()),
            _rootPool { &function.memory() },
            _tracedIndex(function.valueCount(), NoSite, &function.memory()),
            _useBegins(function.tracedValues().size() + 1, 0, &function.memory()),
            _uses { &function.memory() },
            _liveIn(function.blockCount(), 0, &function.memory()),
            _liveOut(function.blockCount(), 0, &function.memory()),
            _used(function.blockCount(), 0, &function.memory()),
            _lastUse(function.blockCount(), 0, &function.memory()),
            _checked(function.blockCount(), 0, &function.memory()),
            _worklist { &function.memory() },
            _touched { &function.memory() }
        {
        }

        /// The check: nothing where every traced value is rooted, or where the poll stopped it; the first
        /// safepoint found to leave one unrooted otherwise.
        [[nodiscard]] std::expected<void, VerifierError> check()
        {
            auto const traced = _function.tracedValues();
            if (traced.empty() || !readSites() || _sites.empty() || !readUses())
                return {};
            auto const graph = controlFlowGraphOf(_function, _function.memory());
            for (auto const [listed, value]: core::views::enumerate(traced))
            {
                auto const at = static_cast<uint32_t>(listed);
                if (_tracedIndex[std::to_underlying(value)] != at)
                    continue; // undefined, or listed again later
                if (auto checked = checkValue(value, at, graph); !checked)
                    return checked;
                if (_poll.control() == WalkControl::Stop)
                    return {};
            }
            return {};
        }

      private:
        /// One use of a traced value: where, and whether it is an exception edge's argument of a safepoint,
        /// which the landing pad reads after whatever the safepoint collected.
        struct Use
        {
            uint32_t block = 0;    ///< The using instruction's block.
            uint32_t position = 0; ///< Its position there, as a Definition's.
            /// The safepoint whose edge passes the value, by its index among the sites; NoSite for another
            /// use.
            uint32_t safepoint = NoSite;
        };

        /// One safepoint: where it is, and its roots, sorted, in the shared pool.
        struct Site
        {
            uint32_t block = 0;       ///< Its block.
            uint32_t position = 0;    ///< Its position there, as a Definition's.
            uint32_t instruction = 0; ///< Its instruction.
            uint32_t rootsBegin = 0;  ///< Its first root in the pool.
            uint32_t rootsCount = 0;  ///< Its roots.
        };

        /// Reads the safepoints, block by block in order, each with its roots sorted.
        /// @return Whether it read them all; false where the poll stopped it.
        [[nodiscard]] bool readSites()
        {
            for (auto const block: blocksOf(_function))
            {
                for (auto const [listed, index]: core::views::enumerate(_function.block(block).instructions))
                {
                    if (_poll.take(1) == WalkControl::Stop)
                        return false;
                    auto const& instruction = _function.instruction(index);
                    auto const safepoint = instruction.operation == Operation::Removed
                                               ? std::nullopt
                                               : _function.safepointOf(instruction);
                    if (!safepoint)
                        continue;
                    auto const roots = _function.operands(safepoint->roots);
                    auto const begin = static_cast<uint32_t>(_rootPool.size());
                    _rootPool.insert(_rootPool.end(), roots.begin(), roots.end());
                    std::ranges::sort(std::span { _rootPool }.subspan(begin));
                    _siteOf[index] = static_cast<uint32_t>(_sites.size());
                    _sites.push_back(Site { .block = std::to_underlying(block),
                                            .position = static_cast<uint32_t>(listed + 1),
                                            .instruction = index,
                                            .rootsBegin = begin,
                                            .rootsCount = static_cast<uint32_t>(roots.size()) });
                }
                _siteBegins[std::to_underlying(block) + 1] = static_cast<uint32_t>(_sites.size());
            }
            return true;
        }

        /// Calls @p visit with every use of a value: each operand of each instruction but a safepoint's
        /// roots.
        template <typename Visit>
        void forEachUse(Visit const& visit)
        {
            for (auto const block: blocksOf(_function))
                for (auto const [listed, index]: core::views::enumerate(_function.block(block).instructions))
                {
                    if (_poll.take(1) == WalkControl::Stop)
                        return;
                    auto const& instruction = _function.instruction(index);
                    if (instruction.operation == Operation::Removed)
                        continue;
                    auto const use = Use { .block = std::to_underlying(block),
                                           .position = static_cast<uint32_t>(listed + 1) };
                    auto const operands = _function.operands(instruction.operands);
                    auto const safepoint = _siteOf[index];
                    if (safepoint == NoSite)
                    {
                        for (auto const operand: operands)
                            visit(operand, use);
                        continue;
                    }
                    // A safepoint's own operands, then its roots, then its edges' arguments.
                    auto const own =
                        _function.safepointOf(instruction)->roots.begin - instruction.operands.begin;
                    for (auto const operand: operands.first(own))
                        visit(operand, use);
                    auto const edge =
                        Use { .block = use.block, .position = use.position, .safepoint = safepoint };
                    for (auto const operand: operands.subspan(own + _sites[safepoint].rootsCount))
                        visit(operand, edge);
                }
        }

        /// Numbers the traced values that have a definition, and lays out their uses value by value.
        /// @return Whether it read them all; false where the poll stopped it.
        [[nodiscard]] bool readUses()
        {
            for (auto const [listed, value]: core::views::enumerate(_function.tracedValues()))
                if (_definitions[std::to_underlying(value)].isDefined())
                    _tracedIndex[std::to_underlying(value)] = static_cast<uint32_t>(listed);
            forEachUse([this](ValueId value, Use const&) {
                if (auto const at = _tracedIndex[std::to_underlying(value)]; at != NoSite)
                    ++_useBegins[at + 1];
            });
            for (auto const at: std::views::iota(std::size_t { 1 }, _useBegins.size()))
                _useBegins[at] += _useBegins[at - 1];
            _uses.assign(_useBegins.back(), Use {});
            auto filled =
                std::pmr::vector<uint32_t>(_useBegins.begin(), _useBegins.end() - 1, &_function.memory());
            forEachUse([&](ValueId value, Use const& use) {
                if (auto const at = _tracedIndex[std::to_underlying(value)]; at != NoSite)
                    _uses[filled[at]++] = use;
            });
            return _poll.control() == WalkControl::Continue;
        }

        /// Whether @p site leaves @p value out of its roots.
        [[nodiscard]] bool isUnrooted(Site const& site, ValueId value) const
        {
            return !std::ranges::binary_search(
                std::span { _rootPool }.subspan(site.rootsBegin, site.rootsCount), value);
        }

        /// The refusal of @p site.
        [[nodiscard]] static std::unexpected<VerifierError> unrooted(Site const& site) noexcept
        {
            return std::unexpected { VerifierError { .code = VerifierErrorCode::ReferenceNotRooted,
                                                     .block = BlockId { site.block },
                                                     .instruction = site.instruction } };
        }

        /// Marks @p from live in, and every block on a path from its predecessors back to @p definition's
        /// block live out, and those before it live in, stamped @p stamp.
        void walkBack(uint32_t from, uint32_t definition, uint32_t stamp, ControlFlowGraph const& graph)
        {
            _liveIn[from] = stamp;
            _worklist.assign(1, from);
            while (!_worklist.empty() && _poll.take(1) == WalkControl::Continue)
            {
                auto const block = _worklist.back();
                _worklist.pop_back();
                _touched.push_back(block);
                for (auto const predecessor: graph.predecessors(BlockId { block }))
                {
                    auto const into = std::to_underlying(predecessor);
                    _liveOut[into] = stamp;
                    _touched.push_back(into);
                    if (into == definition || _liveIn[into] == stamp)
                        continue;
                    _liveIn[into] = stamp;
                    _worklist.push_back(into);
                }
            }
        }

        /// The safepoints of @p block that @p value, defined at @p start there (0 where it is live in) and
        /// stamped @p stamp, is live past: after its definition and before its last use, or the block's end
        /// where it is live out.
        [[nodiscard]] std::expected<void, VerifierError> checkBlock(ValueId value,
                                                                    uint32_t block,
                                                                    uint32_t start,
                                                                    uint32_t stamp)
        {
            auto end = start;
            if (_liveOut[block] == stamp)
                end = std::numeric_limits<uint32_t>::max();
            else if (_used[block] == stamp)
                end = _lastUse[block];
            auto const sites =
                std::span { _sites }.subspan(_siteBegins[block], _siteBegins[block + 1] - _siteBegins[block]);
            for (auto const& site: sites)
                if (start < site.position && site.position < end && isUnrooted(site, value))
                    return unrooted(site);
            return {};
        }

        /// Whether @p value, the traced value numbered @p at, is a root of every safepoint it is live past.
        [[nodiscard]] std::expected<void, VerifierError> checkValue(ValueId value,
                                                                    uint32_t at,
                                                                    ControlFlowGraph const& graph)
        {
            auto const stamp = at + 1;
            auto const& definition = _definitions[std::to_underlying(value)];
            _touched.assign(1, definition.block);
            for (auto const& use:
                 std::span { _uses }.subspan(_useBegins[at], _useBegins[at + 1] - _useBegins[at]))
            {
                if (_poll.take(1) == WalkControl::Stop)
                    return {};
                if (use.safepoint != NoSite)
                {
                    // An edge's argument: live past its safepoint, into the landing pad.
                    if (isUnrooted(_sites[use.safepoint], value))
                        return unrooted(_sites[use.safepoint]);
                    continue;
                }
                _lastUse[use.block] =
                    _used[use.block] == stamp ? std::max(_lastUse[use.block], use.position) : use.position;
                _used[use.block] = stamp;
                _touched.push_back(use.block);
                if (use.block != definition.block && _liveIn[use.block] != stamp)
                    walkBack(use.block, definition.block, stamp, graph);
            }
            for (auto const block: _touched)
            {
                if (std::exchange(_checked[block], stamp) == stamp)
                    continue;
                auto const start = block == definition.block ? definition.position : 0;
                if (auto checked = checkBlock(value, block, start, stamp); !checked)
                    return checked;
            }
            return {};
        }

        Function const& _function;
        std::span<Definition const> _definitions; ///< Per value, its definition.
        InterruptionPoll& _poll;                  ///< The verification's count of its work.
        std::pmr::vector<Site> _sites;            ///< The safepoints, block by block in order.
        std::pmr::vector<uint32_t> _siteBegins;   ///< Per block and one past the last, its first site.
        std::pmr::vector<uint32_t> _siteOf;       ///< Per instruction, its site; NoSite for no safepoint.
        std::pmr::vector<ValueId> _rootPool;      ///< Every site's roots, each site's sorted.
        std::pmr::vector<uint32_t> _tracedIndex;  ///< Per value, its index among the traced; NoSite if none.
        std::pmr::vector<uint32_t> _useBegins;    ///< Per traced value and one past the last, its first use.
        std::pmr::vector<Use> _uses;              ///< Every traced value's uses, value by value.
        // Per block, stamped with the traced value's index + 1: where it is live in, live out, used (its
        // last use there in _lastUse), and checked.
        std::pmr::vector<uint32_t> _liveIn;
        std::pmr::vector<uint32_t> _liveOut;
        std::pmr::vector<uint32_t> _used;
        std::pmr::vector<uint32_t> _lastUse;
        std::pmr::vector<uint32_t> _checked;
        std::pmr::vector<uint32_t> _worklist; ///< walkBack()'s blocks to visit.
        std::pmr::vector<uint32_t> _touched;  ///< The blocks the value at hand is defined, used or live in.
    };

    /// The checks of one function, sharing what they learn: the definitions of its values.
    class Verification
    {
      public:
        Verification(Function const& function,
                     std::span<uint64_t const> memoryMinimumBytes,
                     std::span<uint8_t const> memoryPageSizeLog2s,
                     IInterruption const* interruption):
            _function { function },
            _interruption { interruption },
            _poll { interruption },
            _memoryMinimumBytes { memoryMinimumBytes },
            _memoryPageSizeLog2s { memoryPageSizeLog2s },
            _definitions(function.valueCount(), Definition {}, &function.memory()),
            _isListed(function.instructionCount(), false, &function.memory()),
            _spans(function.valueCount(), GuardSpan {}, &function.memory()),
            _chain(&function.memory())
        {
        }

        /// Every check, in VerifierErrorCode's order of phases: the structure, then each instruction
        /// against its row, then dominance. Stopped by the interruption (stopped()), it ends early, having
        /// found no fault so far.
        [[nodiscard]] std::expected<void, VerifierError> run()
        {
            if (_function.blockCount() == 0)
                return fault(VerifierErrorCode::NoBlocks, std::nullopt, std::nullopt);
            for (auto const value: std::views::iota(uint32_t { 0 }, _function.valueCount()))
                if (!isType(_function.typeOf(ValueId { value })))
                    return fault(VerifierErrorCode::UnknownType, std::nullopt, std::nullopt);
            for (auto const block: blocksOf(_function))
            {
                if (auto checked = checkStructure(block); !checked)
                    return checked;
                if (_poll.control() == WalkControl::Stop || _poll.take(1) == WalkControl::Stop)
                    return {};
            }
            for (auto const block: blocksOf(_function))
                for (auto const index: _function.block(block).instructions)
                {
                    if (_function.instruction(index).operation != Operation::Removed)
                        if (auto checked = checkRow(index); !checked)
                            return fault(checked.error(), block, index);
                    if (_poll.take(workOf(index)) == WalkControl::Stop)
                        return {};
                }
            if (auto agreed = checkReturns(); !agreed)
                return agreed;
            if (auto followed = checkEdgeCalls(); !followed)
                return followed;
            if (auto handled = checkHandlers(); !handled)
                return handled;
            // The later phases each walk the function once, counting their work on the same poll: a phase the
            // poll stops reports nothing.
            auto const phase = [this](auto check) -> std::expected<void, VerifierError> {
                if (_poll.control() == WalkControl::Stop)
                    return {};
                return (this->*check)();
            };
            return phase(&Verification::checkDominance)
                .and_then([&] { return phase(&Verification::checkCountdown); })
                .and_then([&] { return phase(&Verification::checkGuardedStorage); })
                .and_then([&] { return phase(&Verification::checkHeapAddresses); })
                .and_then([&] { return phase(&Verification::checkWriteBarriers); })
                .and_then([&] { return phase(&Verification::checkTracedRoots); });
        }

        /// Whether the interruption stopped the run before it was done.
        [[nodiscard]] WalkControl control() const noexcept { return _poll.control(); }

      private:
        /// The fault @p code at @p block and @p instruction.
        [[nodiscard]] static std::unexpected<VerifierError> fault(
            VerifierErrorCode code,
            std::optional<BlockId> block,
            std::optional<uint32_t> instruction) noexcept
        {
            return std::unexpected { VerifierError {
                .code = code, .block = block, .instruction = instruction } };
        }

        /// Records @p value's definition at @p block and @p position.
        [[nodiscard]] std::expected<void, VerifierErrorCode> define(ValueId value,
                                                                    uint32_t block,
                                                                    uint32_t position,
                                                                    Operation operation = Operation::Removed,
                                                                    uint32_t instruction = 0)
        {
            if (std::to_underlying(value) >= _definitions.size())
                return std::unexpected { VerifierErrorCode::UndefinedValue };
            auto& definition = _definitions[std::to_underlying(value)];
            if (definition.isDefined())
                return std::unexpected { VerifierErrorCode::RedefinedValue };
            definition = Definition {
                .block = block, .position = position, .operation = operation, .instruction = instruction
            };
            return {};
        }

        /// What one block's structure must be: its ranges within their pools, its instructions listed
        /// once each and known, every value it defines defined once, one terminator and that last.
        [[nodiscard]] std::expected<void, VerifierError> checkStructure(BlockId blockId)
        {
            auto const blockIndex = std::to_underlying(blockId);
            auto const& block = _function.block(blockId);
            if (!fits(block.parameters.begin, block.parameters.count, _function.operandPoolSize()))
                return fault(VerifierErrorCode::RangeOutOfBounds, blockId, std::nullopt);
            if (std::to_underlying(block.hotness) > std::to_underlying(Hotness::Cold))
                return fault(VerifierErrorCode::UnknownHotness, blockId, std::nullopt);
            for (auto const parameter: _function.operands(block.parameters))
                if (auto defined = define(parameter, blockIndex, 0); !defined)
                    return fault(defined.error(), blockId, std::nullopt);

            // Every index within the function and listed once, before anything is read through one.
            // Each walk of the block counted per instruction, not per block: one block may hold millions (P5
            // Task 19). A Stop ends the check early; the caller sees it in _poll.control().
            for (auto const index: block.instructions)
            {
                if (_poll.take(1) == WalkControl::Stop)
                    return {};
                if (index >= _function.instructionCount())
                    return fault(VerifierErrorCode::InstructionOutOfBounds, blockId, index);
                if (_isListed[index])
                    return fault(VerifierErrorCode::InstructionListedTwice, blockId, index);
                _isListed[index] = true;
            }

            // The last instruction that is not removed, which must be the one terminator.
            auto lastLive = std::optional<std::size_t> {};
            for (auto const [position, index]: core::views::enumerate(block.instructions))
            {
                if (_poll.take(1) == WalkControl::Stop)
                    return {};
                if (_function.instruction(index).operation != Operation::Removed)
                    lastLive = position;
            }

            for (auto const [position, index]: core::views::enumerate(block.instructions))
            {
                if (_poll.take(1) == WalkControl::Stop)
                    return {};
                auto const& instruction = _function.instruction(index);
                if (instruction.operation == Operation::Removed)
                    continue;
                if (!isOperation(instruction.operation))
                    return fault(VerifierErrorCode::UnknownOperation, blockId, index);
                if (!fits(instruction.operands.begin, instruction.operands.count, _function.operandPoolSize())
                    || !fits(
                        instruction.results.begin, instruction.results.count, _function.operandPoolSize())
                    || !fits(instruction.immediates.begin,
                             instruction.immediates.count,
                             _function.immediatePoolSize()))
                    return fault(VerifierErrorCode::RangeOutOfBounds, blockId, index);
                for (auto const result: _function.operands(instruction.results))
                    if (auto defined = define(result,
                                              blockIndex,
                                              static_cast<uint32_t>(position + 1),
                                              instruction.operation,
                                              index);
                        !defined)
                        return fault(defined.error(), blockId, index);
                if (isTerminator(instruction.operation) && position != lastLive)
                    return fault(VerifierErrorCode::TerminatorNotLast, blockId, index);
            }
            if (!lastLive || !isTerminator(_function.instruction(block.instructions[*lastLive]).operation))
                return fault(VerifierErrorCode::MissingTerminator, blockId, std::nullopt);
            return checkFrameRelease(blockId, *lastLive);
        }

        /// What a block ending in a tail call must be: its terminator, at @p last of its instructions, right
        /// after leaveFrame (FrameReleasingTerminators), with nothing but removed instructions between.
        [[nodiscard]] std::expected<void, VerifierError> checkFrameRelease(BlockId blockId,
                                                                           std::size_t last) const
        {
            auto const& instructions = _function.block(blockId).instructions;
            auto const terminator = instructions[last];
            if (!releasesFrameFirst(_function.instruction(terminator).operation))
                return {};
            auto before = std::span { instructions }.first(last) | std::views::reverse
                          | std::views::filter([this](uint32_t index) {
                                return _function.instruction(index).operation != Operation::Removed;
                            });
            if (before.empty() || _function.instruction(before.front()).operation != Operation::LeaveFrame)
                return fault(VerifierErrorCode::FrameNotReleased, blockId, terminator);
            return {};
        }

        /// What one instruction must be against its row: its operands defined, its immediates as its
        /// schema lays them out and each within its field, its targets within the function, its operands
        /// and results as many and of the types its row says, and each target's arguments its parameters'.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkRow(uint32_t index) const
        {
            auto const& instruction = _function.instruction(index);
            for (auto const operand: _function.operands(instruction.operands))
                if (std::to_underlying(operand) >= _definitions.size()
                    || !_definitions[std::to_underlying(operand)].isDefined())
                    return std::unexpected { VerifierErrorCode::UndefinedValue };
            return checkImmediates(instruction).and_then([&](uint64_t arguments) {
                return checkOperands(instruction, arguments)
                    .and_then([&] { return checkTypedImmediates(instruction); })
                    .and_then([&] { return checkResults(instruction); })
                    .and_then([&] { return checkArguments(instruction); })
                    .and_then([&] { return checkGuard(instruction); })
                    .and_then([&] { return checkGuardedUse(instruction); });
            });
        }

        /// The immediate of @p field of the instruction at @p index, if its immediates are long enough to
        /// hold its schema's fixed fields: how a guard's row is read before that row's own check.
        [[nodiscard]] std::optional<uint64_t> fixedImmediateOf(uint32_t index, ImmediateField field) const
        {
            auto const& instruction = _function.instruction(index);
            auto const& schema = immediateSchemaRow(operationRow(instruction.operation).immediates);
            if (instruction.immediates.count < schema.fixed.size())
                return std::nullopt;
            return immediateOf(instruction, field);
        }

        /// Where @p pointer's guardAddress chain leads: the guard at its root, and the chain's offsets
        /// summed; none when it leads to no guard or loops. Each value is worked out once, iteratively.
        [[nodiscard]] std::optional<GuardSpan> guardSpanOf(ValueId pointer) const
        {
            _chain.clear();
            auto value = pointer;
            while (_spans[std::to_underlying(value)].state == SpanState::Unknown)
            {
                auto const& definition = _definitions[std::to_underlying(value)];
                if (definition.operation != Operation::GuardAddress)
                    break;
                auto const operands =
                    _function.operands(_function.instruction(definition.instruction).operands);
                if (operands.empty() || std::to_underlying(operands[0]) >= _spans.size())
                    break;
                _spans[std::to_underlying(value)].state = SpanState::Resolving;
                _chain.push_back(value);
                value = operands[0];
            }
            // The chain's start: a span already worked out, a guard, or what leads to none (a loop back
            // into the chain, which is Resolving, among them).
            auto& start = _spans[std::to_underlying(value)];
            auto const& definition = _definitions[std::to_underlying(value)];
            if (start.state == SpanState::Unknown && definition.operation != Operation::GuardAddress
                && guardRowOf(definition.operation).has_value())
                start =
                    GuardSpan { .state = SpanState::Resolved, .root = definition.instruction, .offset = 0 };
            auto base = start.state == SpanState::Resolved || start.state == SpanState::Refused
                            ? start
                            : GuardSpan { .state = SpanState::Refused };
            for (auto const link: _chain | std::views::reverse)
            {
                auto const delta = fixedImmediateOf(_definitions[std::to_underlying(link)].instruction,
                                                    ImmediateField::Offset);
                // Each link's own use checks its offset against the root's size, overflow refused, so
                // a sum past 2^64 - 1 is a function the verifier refuses at that link anyway.
                if (base.state != SpanState::Resolved || !delta)
                    base = GuardSpan { .state = SpanState::Refused };
                else
                    base.offset += *delta;
                _spans[std::to_underlying(link)] = base;
            }
            if (base.state != SpanState::Resolved)
                return std::nullopt;
            return base;
        }

        /// The immediate a use of @p scope must share with its guard; none for GuardScope::None.
        [[nodiscard]] static std::optional<ImmediateField> scopeFieldOf(GuardScope scope) noexcept
        {
            switch (scope)
            {
                case GuardScope::None: return std::nullopt;
                case GuardScope::Memory: return ImmediateField::Memory;
                case GuardScope::Table: return ImmediateField::Table;
            }
            return std::nullopt; // uncovered(guard-scope-without-case)
        }

        /// A guard whose bound is static (GuardBound::MemoryMinimum: inBoundsAddress) reaches no further
        /// than its memory's declared minimum: offset + size within it, computed without wrapping. A memory
        /// whose minimum the verifier was not given admits none.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkGuard(Instruction const& instruction) const
        {
            auto const row = guardRowOf(instruction.operation);
            if (row
                && (row->faultMode == FaultMode::MayFault || row->clamp == PointerClamp::WithinReservation))
                return checkFaultingGuard(instruction, *row);
            if (!row || row->bound != GuardBound::MemoryMinimum)
                return {};
            auto const memory = immediateOf(instruction, ImmediateField::Memory).value_or(0);
            auto const offset = immediateOf(instruction, ImmediateField::Offset).value_or(0);
            auto const size = immediateOf(instruction, ImmediateField::Span).value_or(0);
            if (memory >= _memoryMinimumBytes.size()
                || !liesWithin(offset, size, _memoryMinimumBytes[memory]))
                return std::unexpected { VerifierErrorCode::UnguardedAddress };
            return {};
        }

        /// A guard whose access faults in the guard pages (GuardRow::faultMode MayFault), or whose pointer
        /// the layout's reservation contains (PointerClamp::WithinReservation), guards a 32-bit
        /// memory of 64 KiB pages by its I32 index (a memory whose page size the verifier was not given
        /// admits none), and its offset + span lies within the largest guard a layout has
        /// (runtime::MaximumGuardBytes), so every folded offset fits a signed 32-bit displacement. One whose
        /// index a dominating guard selected (IndexSelect::Dominating) names a guard that selects one, of its
        /// own memory and index.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkFaultingGuard(
            Instruction const& instruction, GuardRow const& row) const
        {
            auto const operands = _function.operands(instruction.operands);
            auto const offset = immediateOf(instruction, ImmediateField::Offset).value_or(0);
            auto const span = immediateOf(instruction, ImmediateField::Span).value_or(0);
            auto const memory = immediateOf(instruction, ImmediateField::Memory).value_or(0);
            // checkOperands() ran first: the instruction has its row's operands, the index among them.
            if (_function.typeOf(operands[row.indexOperand]) != Type::I32
                || !liesWithin(offset, span, runtime::MaximumGuardBytes)
                || memory >= _memoryPageSizeLog2s.size()
                || _memoryPageSizeLog2s[memory] != binary::DefaultPageSizeLog2)
                return std::unexpected { VerifierErrorCode::UnguardedAddress };
            if (row.select != IndexSelect::Dominating)
                return {};
            // Its index is a dominating guard's, compared and selected there (clampAddress): a guard that
            // selects an index, of the same memory and the same index. Its definition dominates this use, so
            // that guard compared first, and trapped where the index was past the end. Operands are checked
            // in block order, so a dominating guard in a later block may not have its row's operands yet.
            auto const& dominating = _definitions[std::to_underlying(operands[DominatingGuardOperand])];
            auto const dominatingRow = guardRowOf(dominating.operation);
            if (!dominatingRow || dominatingRow->select == IndexSelect::None)
                return std::unexpected { VerifierErrorCode::UnguardedAddress };
            auto const dominatingOperands =
                _function.operands(_function.instruction(dominating.instruction).operands);
            if (dominatingOperands.size() <= dominatingRow->indexOperand
                || dominatingOperands[dominatingRow->indexOperand] != operands[row.indexOperand]
                || fixedImmediateOf(dominating.instruction, ImmediateField::Memory) != memory)
                return std::unexpected { VerifierErrorCode::UnguardedAddress };
            return {};
        }

        /// A use of a guarded pointer takes it from its GuardedUseTable row's guard, directly or through
        /// guardAddress: of the same memory or table, and reaching no further than the guard checked.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkGuardedUse(
            Instruction const& instruction) const
        {
            auto const use = guardedUseOf(instruction.operation);
            if (!use)
                return {};
            auto const unguarded = std::unexpected { VerifierErrorCode::UnguardedAddress };
            auto const span = guardSpanOf(_function.operands(instruction.operands)[use->operand]);
            auto const rootOperation =
                span ? _function.instruction(span->root).operation : Operation::Removed;
            if (!span || rootGuardOf(rootOperation) != use->guard)
                return unguarded;
            // A pointer the guard pages guard reaches a load or a store only (FaultingRoot).
            if (guardRowOf(rootOperation)->faultMode == FaultMode::MayFault
                && use->faultingRoot == FaultingRoot::Refused)
                return unguarded;
            if (auto const field = scopeFieldOf(use->scope))
            {
                auto const guarded = fixedImmediateOf(span->root, *field);
                if (!guarded || immediateOf(instruction, *field) != guarded)
                    return unguarded;
            }
            auto reach = uint64_t { 0 };
            switch (use->extent)
            {
                // guardAddress's own row takes only a checkMemory's chain, so an element or a row is
                // never reached through a move.
                case UseExtent::Element: return {};
                case UseExtent::Size:
                    reach = immediateOf(instruction, ImmediateField::Size).value_or(0);
                    break;
                case UseExtent::Offset:
                    reach = immediateOf(instruction, ImmediateField::Offset).value_or(0);
                    break;
            }
            // What the root checkMemory covered: its `span` bytes past the address it returned.
            auto const covered = fixedImmediateOf(span->root, ImmediateField::Span);
            if (!covered || span->offset > std::numeric_limits<uint64_t>::max() - reach
                || span->offset + reach > *covered)
                return unguarded;
            return {};
        }

        /// The fixed fields, then whole repeated groups only, each value within its field, each target
        /// within the function.
        /// @return The arguments the targets take, summed; or the fault.
        [[nodiscard]] std::expected<uint64_t, VerifierErrorCode> checkImmediates(
            Instruction const& instruction) const
        {
            auto const immediates = _function.immediates(instruction.immediates);
            auto const layout = immediateLayoutOf(instruction.operation, immediates.size());
            if (immediates.size() < layout.fixedCount())
                return std::unexpected { VerifierErrorCode::ImmediateCount };
            // An allocation is always a safepoint (P20b, D5): its site's fields follow its own.
            if (isAllocation(instruction.operation) && layout.site == nullptr)
                return std::unexpected { VerifierErrorCode::ImmediateCount };
            auto const rest = immediates.size() - layout.fixedCount();
            auto const repeated = layout.repeated();
            auto const wholeGroups = repeated.empty() ? rest == 0 : rest % repeated.size() == 0;
            if (!wholeGroups)
                return std::unexpected { VerifierErrorCode::ImmediateCount };
            auto arguments = uint64_t { 0 };
            for (auto const [position, value]: core::views::enumerate(immediates))
            {
                auto const field = layout.fieldAt(position);
                if (!admits(immediateFieldRow(field), value))
                    return std::unexpected { VerifierErrorCode::ImmediateValue };
                // A safepoint's innermost try_table is one of the function's handler records, or none.
                if (field == ImmediateField::Handler && value != NoHandler
                    && value >= _function.handlers().size())
                    return std::unexpected { VerifierErrorCode::ImmediateValue };
                if (field == ImmediateField::Target && value >= _function.blockCount())
                    return std::unexpected { VerifierErrorCode::TargetOutOfBounds };
                if (field == ImmediateField::Target && value == 0)
                    return std::unexpected { VerifierErrorCode::TargetIsEntry };
                if (field == ImmediateField::ArgumentCount)
                    arguments += value;
            }
            return arguments;
        }

        /// The fixed operands, of their types, then as many as the targets take, or any number for a
        /// variadic row without targets.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkOperands(Instruction const& instruction,
                                                                           uint64_t arguments) const
        {
            auto const& row = operationRow(instruction.operation);
            auto const& signature = operandSignatureRow(row.operands);
            auto const immediates = _function.immediates(instruction.immediates);
            auto const layout = immediateLayoutOf(instruction.operation, immediates.size());
            auto const all = _function.operands(instruction.operands);
            // A safepoint's roots, then its targets' arguments, are its last operands (P5b Decision D16); its
            // own come first.
            auto const safepoint = layout.safepointAt();
            auto const roots = safepoint ? immediates[*safepoint] : 0;
            if (roots + arguments > all.size())
                return std::unexpected { VerifierErrorCode::OperandCount };
            auto const operands = all.first(all.size() - static_cast<std::size_t>(roots + arguments));
            for (auto const root: all.subspan(operands.size(), static_cast<std::size_t>(roots)))
                if (_function.typeOf(root) != Type::Ref)
                    return std::unexpected { VerifierErrorCode::OperandType };
            if (auto const count = formOperandCount(instruction); count && operands.size() != *count)
                return std::unexpected { VerifierErrorCode::OperandCount };
            auto const fixed = signature.fixed();
            // A variadic row's own operands number any count, but a branch's: its are its targets' arguments.
            auto const exact = signature.tail == OperandTail::Fixed || (layout.hasTargets() && !safepoint);
            if (exact ? operands.size() != fixed.size() : operands.size() < fixed.size())
                return std::unexpected { VerifierErrorCode::OperandCount };
            for (auto const [position, expected]: core::views::enumerate(fixed))
            {
                auto const type = _function.typeOf(operands[position]);
                if (expected == OperandType::SameAsOperand0)
                {
                    if (type != _function.typeOf(operands[0]))
                        return std::unexpected { VerifierErrorCode::OperandType };
                }
                else if (!holds(OperandTypeTable[std::to_underlying(expected)].admits, type))
                    return std::unexpected { VerifierErrorCode::OperandType };
            }
            return {};
        }

        /// How many own operands the form its immediates name takes (P20b): an allocateArray's
        /// ArraySourceTable row's, a bulkArray's BulkArrayTable row's; none for every other instruction, or a
        /// form of any count. Its immediates were checked first: each within its field.
        [[nodiscard]] std::optional<std::size_t> formOperandCount(Instruction const& instruction) const
        {
            if (auto const source = instruction.operation == Operation::AllocateArray
                                        ? immediateOf(instruction, ImmediateField::ArraySource)
                                        : std::nullopt)
            {
                auto const& row = ArraySourceTable[*source];
                if (row.arity == OperandArity::Any)
                    return std::nullopt;
                return row.operands;
            }
            if (auto const kind = immediateOf(instruction, ImmediateField::BulkArray))
                return BulkArrayTable[*kind].operands;
            return std::nullopt;
        }

        /// The immediate of @p field in @p instruction, which its schema holds among its fixed fields.
        /// @return Its value; none when the schema has no such fixed field.
        [[nodiscard]] std::optional<uint64_t> immediateOf(Instruction const& instruction,
                                                          ImmediateField field) const
        {
            auto const& fields = immediateSchemaRow(operationRow(instruction.operation).immediates).fixed;
            auto const found = std::ranges::find(fields, field);
            if (found == fields.end())
                return std::nullopt;
            return _function.immediates(
                instruction.immediates)[static_cast<std::size_t>(found - fields.begin())];
        }

        /// What the immediates must agree on with the instruction's types: a `type` immediate within the
        /// schema's types; a `field` immediate's ContextValue as the `type` immediate, or, without one, as
        /// the stored operand, which must be a ContextValue generated code writes; an access's `size` at
        /// most its type's width, exactly it for a float, and a sign extension only when narrower.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkTypedImmediates(
            Instruction const& instruction) const
        {
            auto const& schema = immediateSchemaRow(operationRow(instruction.operation).immediates);
            auto const operands = _function.operands(instruction.operands);
            auto const type = immediateOf(instruction, ImmediateField::Type).transform([](uint64_t value) {
                return static_cast<Type>(value);
            });
            if (type && !holds(schema.types, *type))
                return std::unexpected { VerifierErrorCode::ImmediateValue };
            if (auto const field = immediateOf(instruction, ImmediateField::Field))
            {
                auto const& context = contextValueRow(static_cast<ContextValue>(*field));
                if (type && *type != context.type)
                    return std::unexpected { VerifierErrorCode::ImmediateValue };
                if (!type && context.access != ContextAccess::ReadWrite)
                    return std::unexpected { VerifierErrorCode::ImmediateValue };
                if (!type && _function.typeOf(operands[0]) != context.type)
                    return std::unexpected { VerifierErrorCode::OperandType };
            }
            // A vector's float lanes are F32 or F64.
            if (auto const lanes = immediateOf(instruction, ImmediateField::Lanes);
                lanes && !holds(FloatTypes, static_cast<Type>(*lanes)))
                return std::unexpected { VerifierErrorCode::ImmediateValue };
            auto const size = immediateOf(instruction, ImmediateField::Size).value_or(0);
            // A lane lies within the vector: its index counts lanes of its width, at most a word.
            if (auto const lane = immediateOf(instruction, ImmediateField::Lane))
                if (size > typeRow(Type::I64).bytes || (*lane + 1) * size > VectorBytes)
                    return std::unexpected { VerifierErrorCode::ImmediateValue };
            switch (schema.width)
            {
                case AccessWidth::None:
                case AccessWidth::OfLane: return {};
                case AccessWidth::OfVectorLoad: {
                    auto const load = immediateOf(instruction, ImmediateField::VectorLoad).value_or(0);
                    if (size != vectorLoadRow(static_cast<VectorLoad>(load)).bytes)
                        return std::unexpected { VerifierErrorCode::ImmediateValue };
                    return {};
                }
                case AccessWidth::OfType:
                case AccessWidth::OfValue: break;
                case AccessWidth::OfFieldType:
                case AccessWidth::OfFieldValue: return checkFieldWidth(instruction, schema.width, type);
            }
            auto const accessType =
                schema.width == AccessWidth::OfType ? *type : _function.typeOf(operands[1]);
            if (!holds(StoredTypes, accessType))
                return std::unexpected { VerifierErrorCode::OperandType };
            auto const bytes = typeRow(accessType).bytes;
            auto const isSignExtended = immediateOf(instruction, ImmediateField::Extension)
                                        == std::optional { uint64_t { std::to_underlying(Extension::Sign) } };
            if (size > bytes || (isFloat(accessType) && size != bytes) || (isSignExtended && size == bytes))
                return std::unexpected { VerifierErrorCode::ImmediateValue };
            return {};
        }

        /// A field's access (P20b, D3): its `size` exactly its type's width, but for a packed field's I32 (1
        /// or 2 bytes), and a sign extension only where it is narrower.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkFieldWidth(Instruction const& instruction,
                                                                             AccessWidth width,
                                                                             std::optional<Type> type) const
        {
            auto const operands = _function.operands(instruction.operands);
            auto const accessType = width == AccessWidth::OfFieldType ? *type : _function.typeOf(operands[2]);
            auto const bytes = typeRow(accessType).bytes;
            auto const size = immediateOf(instruction, ImmediateField::Size).value_or(0);
            auto const isSignExtended = immediateOf(instruction, ImmediateField::Extension)
                                        == std::optional { uint64_t { std::to_underlying(Extension::Sign) } };
            auto const isPacked = accessType == Type::I32 && size < bytes;
            if ((size != bytes && !isPacked) || (isSignExtended && !isPacked))
                return std::unexpected { VerifierErrorCode::ImmediateValue };
            return {};
        }

        /// None, one or any number of results, of the type the rule gives; the instruction's own type
        /// its first result's.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkResults(
            Instruction const& instruction) const
        {
            auto const& row = operationRow(instruction.operation);
            auto const results = _function.operands(instruction.results);
            auto const isSingle = row.result != ResultRule::None && row.result != ResultRule::Multiple;
            if ((row.result == ResultRule::None && !results.empty()) || (isSingle && results.size() != 1))
                return std::unexpected { VerifierErrorCode::ResultCount };
            if (isSingle && _function.typeOf(results[0]) != singleResultType(instruction))
                return std::unexpected { VerifierErrorCode::ResultType };
            auto const firstResultType = results.empty() ? Type::I32 : _function.typeOf(results[0]);
            if (instruction.type != firstResultType)
                return std::unexpected { VerifierErrorCode::ResultType };
            return {};
        }

        /// The type the row of @p instruction, which has a single result, gives it.
        [[nodiscard]] Type singleResultType(Instruction const& instruction) const
        {
            auto const& row = operationRow(instruction.operation);
            if (row.result == ResultRule::SameAsOperand0)
                return _function.typeOf(_function.operands(instruction.operands)[0]);
            if (row.result == ResultRule::FromImmediate)
            {
                auto const& fields = immediateSchemaRow(row.immediates).fixed;
                auto const position = std::ranges::find(fields, ImmediateField::Type) - fields.begin();
                return static_cast<Type>(
                    _function.immediates(instruction.immediates)[static_cast<std::size_t>(position)]);
            }
            auto const fixed = fixedTypeOf(row.result);
            Require(fixed.has_value());
            return *fixed;
        }

        /// Each target passed as many arguments as it has parameters, each of its parameter's type.
        [[nodiscard]] std::expected<void, VerifierErrorCode> checkArguments(
            Instruction const& instruction) const
        {
            auto argumentFault = std::optional<VerifierErrorCode> {};
            _function.forEachTarget(instruction, [&](BranchTarget const& target) {
                if (argumentFault)
                    return;
                auto const parameters = _function.operands(_function.block(target.block).parameters);
                auto const passed = _function.operands(target.arguments);
                if (passed.size() != parameters.size())
                {
                    argumentFault = VerifierErrorCode::ArgumentCount;
                    return;
                }
                for (auto const [position, argument]: core::views::enumerate(passed))
                    if (_function.typeOf(argument) != _function.typeOf(parameters[position]))
                    {
                        argumentFault = VerifierErrorCode::ArgumentType;
                        return;
                    }
            });
            if (argumentFault)
                return std::unexpected { *argumentFault };
            return {};
        }

        /// Whether every call with exception edges is followed only by its block's jump (P5b Decision D15):
        /// its edges and the jump are then the block's successors, and its landing pads see what the call
        /// saw.
        [[nodiscard]] std::expected<void, VerifierError> checkEdgeCalls() const
        {
            for (auto const block: blocksOf(_function))
            {
                auto const& instructions = _function.block(block).instructions;
                auto pending = std::optional<uint32_t> {};
                for (auto const index: instructions)
                {
                    if (_poll.take(1) == WalkControl::Stop)
                        return {};
                    auto const& instruction = _function.instruction(index);
                    if (instruction.operation == Operation::Removed)
                        continue;
                    if (pending)
                    {
                        if (instruction.operation != Operation::Jump)
                            return fault(VerifierErrorCode::EdgesNotBeforeJump, block, pending);
                        pending.reset();
                    }
                    if (isTerminator(instruction.operation) || !mayCarrySafepoint(instruction.operation))
                        continue;
                    if (auto const safepoint = _function.safepointOf(instruction);
                        safepoint && safepoint->edgeCount > 0)
                        pending = index;
                }
                // No call is left pending: the block's last live instruction is its terminator
                // (checkStructure()), which the call met above.
            }
            return {};
        }

        /// Per block, how many edges enter it: its predecessors in the control-flow graph, a call's exception
        /// edges included (Function::successors()).
        [[nodiscard]] std::pmr::vector<uint32_t> predecessorCounts() const
        {
            auto counts = std::pmr::vector<uint32_t>(_function.blockCount(), 0, &_function.memory());
            for (auto const block: blocksOf(_function))
                for (auto const successor: _function.successors(block))
                    ++counts[std::to_underlying(successor)];
            return counts;
        }

        /// What exception handling's records must be (P5b Decisions D15, D16): each handler's parent below
        /// its own index and its clauses within the catch records; each safepoint's edges as many as the
        /// clauses of its handler and of every handler around it; each landing pad entered by its edge alone;
        /// and a caughtValue only at the start of a landing pad, with nothing but other caughtValues before
        /// it.
        [[nodiscard]] std::expected<void, VerifierError> checkHandlers() const
        {
            auto const handlers = _function.handlers();
            for (auto const [index, handler]: core::views::enumerate(handlers))
                if ((handler.parent != NoHandler && handler.parent >= static_cast<uint32_t>(index))
                    || uint64_t { handler.clausesBegin } + handler.clausesCount > _function.catches().size())
                    return fault(VerifierErrorCode::HandlerOutOfOrder, std::nullopt, std::nullopt);
            auto pads = std::pmr::vector<uint8_t>(_function.blockCount(), 0, &_function.memory());
            for (auto const block: blocksOf(_function))
                for (auto const index: _function.block(block).instructions)
                {
                    if (_poll.take(1) == WalkControl::Stop)
                        return {};
                    auto const& instruction = _function.instruction(index);
                    if (instruction.operation == Operation::Removed)
                        continue;
                    auto const safepoint = _function.safepointOf(instruction);
                    if (!safepoint)
                        continue;
                    // The parents lie below their children, so the walk ends.
                    auto clauses = uint64_t { 0 };
                    for (auto handler = safepoint->site.handler; handler != NoHandler;
                         handler = handlers[handler].parent)
                        clauses += handlers[handler].clausesCount;
                    if (clauses != safepoint->edgeCount)
                        return fault(VerifierErrorCode::EdgeCountMismatch, block, index);
                    _function.forEachTarget(instruction, [&](BranchTarget const& target) {
                        pads[std::to_underlying(target.block)] = 1;
                    });
                }
            // Each exception edge enters a landing pad of its own: one predecessor, the safepoint's block.
            auto const predecessors = predecessorCounts();
            for (auto const block: blocksOf(_function))
                if (pads[std::to_underlying(block)] != 0 && predecessors[std::to_underlying(block)] != 1)
                    return fault(VerifierErrorCode::PadNotAlone, block, std::nullopt);
            for (auto const block: blocksOf(_function))
            {
                auto atStart = pads[std::to_underlying(block)] != 0;
                for (auto const index: _function.block(block).instructions)
                {
                    auto const operation = _function.instruction(index).operation;
                    if (operation == Operation::Removed)
                        continue;
                    if (operation != Operation::CaughtValue)
                        atStart = false;
                    else if (!atStart)
                        return fault(VerifierErrorCode::CaughtValueOutsidePad, block, index);
                }
            }
            return {};
        }

        /// Whether every return returns as many values as the first, in block order, of the same types.
        [[nodiscard]] std::expected<void, VerifierError> checkReturns() const
        {
            auto first = std::optional<std::span<ValueId const>> {};
            for (auto const block: blocksOf(_function))
                for (auto const index: _function.block(block).instructions)
                {
                    auto const& instruction = _function.instruction(index);
                    if (instruction.operation != Operation::Return)
                        continue;
                    auto const values = _function.operands(instruction.operands);
                    if (!first)
                    {
                        first = values;
                        continue;
                    }
                    auto const sameType = [this](ValueId lhs, ValueId rhs) {
                        return _function.typeOf(lhs) == _function.typeOf(rhs);
                    };
                    if (!std::ranges::equal(*first, values, sameType))
                        return fault(VerifierErrorCode::ReturnsDisagree, block, index);
                }
            return {};
        }

        /// The block whose dominance a use of a value of @p definition needs: its own; for a result of a call
        /// with exception edges, its block's jump's target, which the landing pads are not.
        /// @param predecessors Per block, how many edges enter it (successors(), exception edges included).
        /// @return It; none where no block outside the call's may use them: the jump's target has another
        ///         predecessor (a landing pad may reach it) or is one of the call's own edge targets.
        [[nodiscard]] std::optional<BlockId> definedOnNormalPath(Definition const& definition,
                                                                 std::span<uint32_t const> predecessors) const
        {
            auto const block = BlockId { definition.block };
            if (definition.position == 0 || !mayCarrySafepoint(definition.operation)
                || _function.edgeCall(block) != std::optional { definition.instruction })
                return block;
            auto const terminator = _function.terminator(block);
            auto normal = block;
            _function.forEachTarget(_function.instruction(*terminator),
                                    [&normal](BranchTarget const& target) { normal = target.block; });
            auto isEdgeTarget = false;
            _function.forEachTarget(
                _function.instruction(definition.instruction),
                [&](BranchTarget const& target) { isEdgeTarget = isEdgeTarget || target.block == normal; });
            if (predecessors[std::to_underlying(normal)] != 1 || isEdgeTarget)
                return std::nullopt;
            return normal;
        }

        /// Whether every use is dominated by its value's definition.
        [[nodiscard]] std::expected<void, VerifierError> checkDominance() const
        {
            auto& memory = _function.memory();
            auto const graph = controlFlowGraphOf(_function, memory);
            auto const built = _interruption != nullptr ? DominatorTree::of(graph, memory, *_interruption)
                                                        : std::optional { DominatorTree { graph, memory } };
            if (!built)
            {
                std::ignore = _poll.take(InterruptionPoll::Interval); // so the phases after it stop too
                return {};
            }
            auto const& tree = *built;
            auto const predecessors = predecessorCounts();
            for (auto const block: blocksOf(_function))
                for (auto const [position, index]:
                     core::views::enumerate(_function.block(block).instructions))
                {
                    if (_poll.take(workOf(index)) == WalkControl::Stop)
                        return {};
                    auto const& instruction = _function.instruction(index);
                    if (instruction.operation == Operation::Removed)
                        continue;
                    for (auto const operand: _function.operands(instruction.operands))
                    {
                        auto const& definition = _definitions[std::to_underlying(operand)];
                        // A call with exception edges defines its results on its normal path only: its
                        // block's jump and what that jump's target dominates, never a landing pad (P5b
                        // Decision D15).
                        auto const from = definedOnNormalPath(definition, predecessors);
                        auto const isDominated = definition.block == std::to_underlying(block)
                                                     ? definition.position < position + 1
                                                     : from && tree.dominates(*from, block);
                        if (!isDominated)
                            return fault(VerifierErrorCode::UseNotDominated, block, index);
                    }
                }
            return {};
        }

        /// Whether the live step countdown is the one the execution state holds.
        enum class Countdown : uint8_t
        {
            Stored, ///< It is: a trap here exits with the right countdown.
            /// Not, but the block's trap sites here store it as they trap (trapCountdown): a trap here exits
            /// with the right countdown, a call or a read of the state would not. It ends with the block.
            StoredByTraps,
            Unstored, ///< A poll changed it since it was stored.
        };

        /// Whether a LiveCountdowns names the values the live countdown is.
        enum class LiveExtent : uint8_t
        {
            Unconstrained, ///< Not known: any value may be stored (the entry, before a poll, reload or call).
            Known,         ///< Exactly its values are: a store of any other is of a superseded countdown.
        };

        /// The most values a Known LiveCountdowns holds: the one a poll or reload defined, and the block
        /// parameters it was passed to. An edge that would pass more leaves its target Unconstrained.
        static constexpr auto MaxLiveCountdowns = std::size_t { 4 };

        /// The SSA values that are the live countdown at a point, on every path to it: a must-set that only
        /// ever shrinks as the analysis learns of more paths, from Unconstrained (every value) down to none
        /// (after a call, before a reload: only the execution state holds it).
        struct LiveCountdowns
        {
            LiveExtent extent = LiveExtent::Unconstrained;    ///< Whether values names them.
            std::array<ValueId, MaxLiveCountdowns> values {}; ///< Them, the first count, when Known.
            uint8_t count = 0;                                ///< How many of values are them.

            /// The live countdown is @p value, and only it.
            [[nodiscard]] static LiveCountdowns only(ValueId value) noexcept
            {
                return { .extent = LiveExtent::Known, .values = { value }, .count = 1 };
            }

            /// Whether @p value is the live countdown, as far as is known.
            [[nodiscard]] bool admits(ValueId value) const noexcept
            {
                auto const known = std::span { values }.first(count);
                return extent == LiveExtent::Unconstrained || std::ranges::find(known, value) != known.end();
            }

            /// The values both hold: what is the live countdown on the paths of either.
            [[nodiscard]] LiveCountdowns intersect(LiveCountdowns const& other) const noexcept
            {
                if (extent == LiveExtent::Unconstrained)
                    return other;
                auto result = LiveCountdowns { .extent = LiveExtent::Known };
                for (auto const value: std::span { values }.first(count))
                    if (other.admits(value))
                        result.values[result.count++] = value;
                return result;
            }

            /// Whether both say the same of the same values, in the same order.
            [[nodiscard]] bool operator==(LiveCountdowns const& other) const noexcept
            {
                return extent == other.extent
                       && std::ranges::equal(std::span { values }.first(count),
                                             std::span { other.values }.first(other.count));
            }
        };

        /// What a block's entry or exit knows of the countdown.
        struct CountdownState
        {
            Countdown stored = Countdown::Stored; ///< Whether the state holds the live countdown.
            LiveCountdowns live {};               ///< Which values the live countdown is.

            /// Whether both say the same.
            [[nodiscard]] bool operator==(CountdownState const&) const = default;
        };

        /// Whether countdownThrough() reports the faults it meets.
        enum class Report : uint8_t
        {
            No,  ///< Only the state at the end.
            Yes, ///< Faults too.
        };

        /// The countdown's state after @p block entered as @p entry, and, when @p report is Yes, the first
        /// trap site of it that finds the countdown unstored, or a store of a countdown that is not the live
        /// one: one a poll or reload since superseded, or any from before a call not followed by a reload.
        [[nodiscard]] std::expected<CountdownState, VerifierError> countdownThrough(BlockId block,
                                                                                    CountdownState entry,
                                                                                    Report report) const
        {
            auto state = entry;
            auto const isCountdownField = [this](Instruction const& instruction) {
                return _function.immediates(instruction.immediates)[0]
                       == std::to_underlying(ContextValue::StepCountdown);
            };
            for (auto const index: _function.block(block).instructions)
            {
                // Counted per instruction (P5 Task 19); a Stop ends the walk, its caller sees it in
                // _poll.control().
                if (_poll.take(1) == WalkControl::Stop)
                    return state;
                auto const& instruction = _function.instruction(index);
                if (instruction.operation == Operation::Removed)
                    continue;
                switch (countdownRuleAt(instruction))
                {
                    case CountdownRule::Neutral: break;
                    case CountdownRule::TrapSite:
                        if (state.stored == Countdown::Unstored && report == Report::Yes)
                            return fault(VerifierErrorCode::CountdownNotStored, block, index);
                        break;
                    case CountdownRule::Call:
                        if (state.stored != Countdown::Stored && report == Report::Yes)
                            return fault(VerifierErrorCode::CountdownNotStored, block, index);
                        state.live = LiveCountdowns { .extent = LiveExtent::Known };
                        break;
                    case CountdownRule::Changes:
                        state.stored = Countdown::Unstored;
                        state.live = LiveCountdowns::only(_function.operands(instruction.results)[0]);
                        break;
                    case CountdownRule::Stores:
                        // Another context value's store leaves the countdown be (none is writable yet:
                        // checkRow() refuses a store of a read-only one).
                        if (isCountdownField(instruction))
                        {
                            if (!state.live.admits(_function.operands(instruction.operands)[0])
                                && report == Report::Yes)
                                return fault(VerifierErrorCode::CountdownNotStored, block, index);
                            state.stored = Countdown::Stored;
                        }
                        break;
                    case CountdownRule::Reloads:
                        if (!isCountdownField(instruction))
                            break;
                        state.stored = Countdown::Stored;
                        state.live = LiveCountdowns::only(_function.operands(instruction.results)[0]);
                        break;
                    case CountdownRule::TrapsStore:
                        if (!state.live.admits(_function.operands(instruction.operands)[0])
                            && report == Report::Yes)
                            return fault(VerifierErrorCode::CountdownNotStored, block, index);
                        if (state.stored == Countdown::Unstored)
                            state.stored = Countdown::StoredByTraps;
                        break;
                    case CountdownRule::ReadsStored:
                        if (state.stored != Countdown::Stored && report == Report::Yes)
                            return fault(VerifierErrorCode::CountdownNotStored, block, index);
                        break;
                    case CountdownRule::FollowsStored:
                        if (state.stored != Countdown::Stored && report == Report::Yes)
                            return fault(VerifierErrorCode::CountdownNotStored, block, index);
                        state.live = LiveCountdowns::only(_function.operands(instruction.results)[0]);
                        break;
                }
            }
            return state;
        }

        /// The countdown rule of @p instruction: its operation's, except that an access through a pointer the
        /// guard pages guard (GuardRow::faultMode MayFault) is a trap site: it may fault, and the fault
        /// handler reads the countdown where its site records it (FaultSite::stepCountdown), the register of
        /// the one named to the block's trap sites (trapCountdown), or the execution state where none is
        /// named.
        [[nodiscard]] CountdownRule countdownRuleAt(Instruction const& instruction) const noexcept
        {
            if (auto const use = guardedUseOf(instruction.operation);
                use && use->faultingRoot == FaultingRoot::Admitted)
            {
                // The rows were checked before the countdown: the access has its operands, and each operand
                // a definition (a block parameter's is Removed, no guard's).
                auto const address = _function.operands(instruction.operands)[use->operand];
                if (auto const row = guardRowOf(_definitions[std::to_underlying(address)].operation);
                    row && row->faultMode == FaultMode::MayFault)
                    return CountdownRule::TrapSite;
            }
            return countdownRuleOf(instruction.operation);
        }

        /// What @p exit knows of the live countdown on the edge to @p target: its values, and each of the
        /// target's parameters that the edge passes one of them to.
        [[nodiscard]] LiveCountdowns liveAlong(LiveCountdowns const& exit, BranchTarget const& target) const
        {
            if (exit.extent == LiveExtent::Unconstrained)
                return exit;
            auto result = exit;
            auto const parameters = _function.operands(_function.block(target.block).parameters);
            auto const arguments = _function.operands(target.arguments);
            for (auto const position: std::views::iota(std::size_t { 0 }, parameters.size()))
            {
                auto const parameter = parameters[position];
                if (!exit.admits(arguments[position]) || result.admits(parameter))
                    continue;
                if (result.count == MaxLiveCountdowns)
                    return LiveCountdowns {};
                result.values[result.count++] = parameter;
            }
            return result;
        }

        /// Whether every trap site finds the live countdown stored, and every store of it stores the live
        /// one, on every path: a forward must-analysis per block entry of the stored bit and of the values
        /// the live countdown is, followed through block parameters. Both only ever fall (Stored to
        /// Unstored; the set of values shrinks), and a block is walked again only when its entry fell, so
        /// each block is walked at most MaxLiveCountdowns + 3 times before the final walk that reports.
        [[nodiscard]] std::expected<void, VerifierError> checkCountdown() const
        {
            auto& memory = _function.memory();
            auto entries =
                std::pmr::vector<CountdownState>(_function.blockCount(), CountdownState {}, &memory);
            auto worklist = std::pmr::vector<BlockId> { &memory };
            for (auto const block: blocksOf(_function) | std::views::reverse)
                worklist.push_back(block);
            while (!worklist.empty())
            {
                auto const block = worklist.back();
                worklist.pop_back();
                if (_poll.take(1) == WalkControl::Stop)
                    return {};
                auto const exit = *countdownThrough(block, entries[std::to_underlying(block)], Report::No);
                if (_poll.control() == WalkControl::Stop)
                    return {};
                // The structure was checked first: every block ends in a terminator, and none targets the
                // entry.
                auto const terminator = _function.terminator(block);
                Require(terminator.has_value());
                auto const follow = [&](BranchTarget const& target) {
                    Require(std::to_underlying(target.block) != 0);
                    auto& entry = entries[std::to_underlying(target.block)];
                    // What the trap sites store ends with the block: its successors find it unstored.
                    auto const fallen = CountdownState {
                        .stored = exit.stored != Countdown::Stored ? Countdown::Unstored : entry.stored,
                        .live = entry.live.intersect(liveAlong(exit.live, target)),
                    };
                    if (fallen == entry)
                        return;
                    entry = fallen;
                    worklist.push_back(target.block);
                };
                _function.forEachTarget(_function.instruction(*terminator), follow);
                // A call's exception edges leave from it, which only the block's jump follows: the block's
                // exit.
                if (auto const call = _function.edgeCall(block))
                    _function.forEachTarget(_function.instruction(*call), follow);
            }
            for (auto const block: blocksOf(_function))
            {
                if (_poll.take(1) == WalkControl::Stop)
                    return {};
                if (auto walked = countdownThrough(block, entries[std::to_underlying(block)], Report::Yes);
                    !walked)
                    return std::unexpected { walked.error() };
                if (_poll.control() == WalkControl::Stop)
                    return {};
            }
            return {};
        }

        /// A value's memory, when it is a memory's base: BaseOfNothing when it is none, BaseOfAnything while
        /// a parameter's incoming edges are not yet known (and for one no edge enters).
        static constexpr auto BaseOfNothing = std::numeric_limits<uint64_t>::max() - 1;
        static constexpr auto BaseOfAnything = std::numeric_limits<uint64_t>::max();

        /// What two edges agree a parameter is the base of.
        [[nodiscard]] static uint64_t meetBases(uint64_t first, uint64_t second) noexcept
        {
            if (first == BaseOfAnything)
                return second;
            if (second == BaseOfAnything || first == second)
                return first;
            return BaseOfNothing;
        }

        /// Whether @p value is a block parameter.
        [[nodiscard]] bool isParameter(ValueId value) const noexcept
        {
            auto const& definition = _definitions[std::to_underlying(value)];
            return definition.operation == Operation::Removed && definition.position == 0;
        }

        /// Per value, the memory whose base it is: memory 0's context value, memoryBase(m), or a block
        /// parameter every edge passes the same memory's base to (a forward must-analysis: each parameter
        /// falls from anything to one memory to nothing at most, and each edge is met once per fall of its
        /// argument); BaseOfNothing for every other value, and for a parameter no edge enters.
        [[nodiscard]] std::pmr::vector<uint64_t> baseMemoriesOf() const
        {
            auto& memory = _function.memory();
            auto bases = std::pmr::vector<uint64_t>(_function.valueCount(), BaseOfNothing, &memory);
            for (auto const block: blocksOf(_function))
            {
                if (std::to_underlying(block) != 0)
                    for (auto const parameter: _function.operands(_function.block(block).parameters))
                        bases[std::to_underlying(parameter)] = BaseOfAnything;
                for (auto const index: _function.block(block).instructions)
                {
                    auto const& instruction = _function.instruction(index);
                    auto const isMemory0Base = instruction.operation == Operation::LoadContext
                                               && _function.immediates(instruction.immediates)[0]
                                                      == std::to_underlying(ContextValue::Memory0Base);
                    if (isMemory0Base)
                        bases[std::to_underlying(_function.operands(instruction.results)[0])] = 0;
                    if (instruction.operation == Operation::MemoryBase)
                        bases[std::to_underlying(_function.operands(instruction.results)[0])] =
                            _function.immediates(instruction.immediates)[0];
                }
            }
            // Every edge as (argument, parameter); those whose argument is a parameter by argument, to pass
            // on its falls.
            auto edges = std::pmr::vector<std::pair<ValueId, ValueId>> { &memory };
            for (auto const block: blocksOf(_function))
            {
                auto const terminator = _function.terminator(block);
                Require(terminator.has_value()); // the structure was checked first
                auto const pair = [&](BranchTarget const& target) {
                    auto const parameters = _function.operands(_function.block(target.block).parameters);
                    auto const arguments = _function.operands(target.arguments);
                    for (auto const position: std::views::iota(std::size_t { 0 }, parameters.size()))
                        edges.emplace_back(arguments[position], parameters[position]);
                };
                _function.forEachTarget(_function.instruction(*terminator), pair);
                if (auto const call = _function.edgeCall(block))
                    _function.forEachTarget(_function.instruction(*call), pair);
            }
            auto begins = std::pmr::vector<uint32_t>(_function.valueCount() + 1, 0, &memory);
            for (auto const& [argument, parameter]: edges)
                if (isParameter(argument))
                    ++begins[std::to_underlying(argument) + 1];
            for (auto const index:
                 std::views::iota(std::size_t { 0 }, std::size_t { _function.valueCount() }))
                begins[index + 1] += begins[index];
            auto users = std::pmr::vector<ValueId>(begins.back(), ValueId {}, &memory);
            auto cursors = std::pmr::vector<uint32_t>(begins.begin(), begins.end() - 1, &memory);
            auto worklist = std::pmr::vector<ValueId> { &memory };
            auto const fall = [&](ValueId parameter, uint64_t argumentBase) {
                auto& base = bases[std::to_underlying(parameter)];
                auto const met = meetBases(base, argumentBase);
                if (met == base)
                    return;
                base = met;
                worklist.push_back(parameter);
            };
            for (auto const& [argument, parameter]: edges)
            {
                if (isParameter(argument))
                    users[cursors[std::to_underlying(argument)]++] = parameter;
                else
                    fall(parameter, bases[std::to_underlying(argument)]);
            }
            while (!worklist.empty())
            {
                auto const changed = worklist.back();
                worklist.pop_back();
                auto const key = std::to_underlying(changed);
                for (auto const user: std::span { users }.subspan(begins[key], begins[key + 1] - begins[key]))
                    fall(user, bases[key]);
            }
            return bases;
        }

        /// In every block the entry reaches: each memory guard's base is its memory's (GuardRow::baseOperand,
        /// UnguardedAddress), and every use of a guarded pointer runs in the stretch its root guard ran in
        /// (MemoryStretches, AddressAcrossMemoryMotion). Code no path reaches never runs.
        [[nodiscard]] std::expected<void, VerifierError> checkGuardedStorage() const
        {
            auto const hasGuard = std::ranges::any_of(
                std::views::iota(uint32_t { 0 }, _function.instructionCount()), [this](uint32_t index) {
                    return _poll.take(1) == WalkControl::Stop
                           || guardRowOf(_function.instruction(index).operation).has_value();
                });
            if (!hasGuard || _poll.control() == WalkControl::Stop)
                return {}; // no guard, so no use of a guarded pointer either (checkGuardedUse()); or stopped
            auto& memory = _function.memory();
            auto const graph = controlFlowGraphOf(_function, memory);
            auto const stretches = MemoryStretches { _function, graph, _poll, memory };
            if (_poll.control() == WalkControl::Stop)
                return {};
            auto const bases = baseMemoriesOf();
            auto at = std::pmr::vector<Stretch>(_function.instructionCount(), UnreachedStretch, &memory);
            for (auto const block: blocksOf(_function))
            {
                auto stretch = stretches.entryOf(block);
                if (stretch == UnreachedStretch)
                    continue;
                for (auto const index: _function.block(block).instructions)
                {
                    if (_poll.take(1) == WalkControl::Stop)
                        return {};
                    at[index] = stretch;
                    stretch = MemoryStretches::after(_function, index, stretch);
                }
            }
            for (auto const block: blocksOf(_function))
            {
                if (stretches.entryOf(block) == UnreachedStretch)
                    continue;
                for (auto const index: _function.block(block).instructions)
                {
                    if (_poll.take(workOf(index)) == WalkControl::Stop)
                        return {};
                    auto const& instruction = _function.instruction(index);
                    if (instruction.operation == Operation::Removed)
                        continue;
                    auto const operands = _function.operands(instruction.operands);
                    if (auto const row = guardRowOf(instruction.operation);
                        row && row->baseOperand != NoBaseOperand
                        && bases[std::to_underlying(operands[row->baseOperand])]
                               != immediateOf(instruction, ImmediateField::Memory))
                        return fault(VerifierErrorCode::UnguardedAddress, block, index);
                    auto const use = guardedUseOf(instruction.operation);
                    if (!use)
                        continue;
                    auto const span = guardSpanOf(operands[use->operand]);
                    if (span && at[span->root] != at[index])
                        return fault(VerifierErrorCode::AddressAcrossMemoryMotion, block, index);
                }
            }
            return {};
        }

        /// The fault a use of a heap address of @p address across a collection site is.
        [[nodiscard]] static VerifierErrorCode acrossSafepointFaultOf(HeapAddress address) noexcept
        {
            return address == HeapAddress::Base ? VerifierErrorCode::HeapBaseAcrossSafepoint
                                                : VerifierErrorCode::DerivedAddressAcrossSafepoint;
        }

        /// What the GC heap's addresses must be (P20b; HeapAddresses.hpp), in every block the entry reaches:
        /// each heap access's pointer a heap address of the kinds its HeapAccessTable row admits
        /// (UnguardedAddress); no heap address passed to a block parameter, which would carry it past what
        /// the stretches see; and every use of one in the stretch of collection sites its definition ran in
        /// (StretchBoundary::Collection): no call, allocation or throw on any path between, after which
        /// heapBase is loaded again (HeapBaseAcrossSafepoint, DerivedAddressAcrossSafepoint).
        [[nodiscard]] std::expected<void, VerifierError> checkHeapAddresses() const
        {
            auto const addressOf = [this](ValueId value) {
                return heapAddressOf(_definitions[std::to_underlying(value)].operation);
            };
            auto const hasHeapAddress = std::ranges::any_of(
                std::views::iota(uint32_t { 0 }, _function.instructionCount()), [this](uint32_t index) {
                    return _poll.take(1) == WalkControl::Stop
                           || heapAddressOf(_function.instruction(index).operation) != HeapAddress::None
                           || heapAccessOf(_function.instruction(index).operation).has_value();
                });
            if (!hasHeapAddress || _poll.control() == WalkControl::Stop)
                return {};
            auto& memory = _function.memory();
            auto const graph = controlFlowGraphOf(_function, memory);
            auto const stretches =
                MemoryStretches { _function, graph, _poll, memory, StretchBoundary::Collection };
            if (_poll.control() == WalkControl::Stop)
                return {};
            auto at = std::pmr::vector<Stretch>(_function.instructionCount(), UnreachedStretch, &memory);
            for (auto const block: blocksOf(_function))
            {
                auto stretch = stretches.entryOf(block);
                if (stretch == UnreachedStretch)
                    continue;
                for (auto const index: _function.block(block).instructions)
                {
                    if (_poll.take(1) == WalkControl::Stop)
                        return {};
                    at[index] = stretch;
                    stretch = MemoryStretches::after(_function, index, stretch, StretchBoundary::Collection);
                }
            }
            for (auto const block: blocksOf(_function))
            {
                if (stretches.entryOf(block) == UnreachedStretch)
                    continue;
                for (auto const index: _function.block(block).instructions)
                {
                    if (_poll.take(workOf(index)) == WalkControl::Stop)
                        return {};
                    auto const& instruction = _function.instruction(index);
                    if (instruction.operation == Operation::Removed)
                        continue;
                    auto const operands = _function.operands(instruction.operands);
                    if (auto const access = heapAccessOf(instruction.operation);
                        access && !admitsPointer(*access, addressOf(operands[access->operand])))
                        return fault(VerifierErrorCode::UnguardedAddress, block, index);
                    for (auto const operand: operands)
                        if (auto const address = addressOf(operand);
                            address != HeapAddress::None
                            && at[_definitions[std::to_underlying(operand)].instruction] != at[index])
                            return fault(acrossSafepointFaultOf(address), block, index);
                    auto passed = std::optional<HeapAddress> {};
                    _function.forEachTarget(instruction, [&](BranchTarget const& target) {
                        for (auto const argument: _function.operands(target.arguments))
                            if (auto const address = addressOf(argument);
                                address != HeapAddress::None && !passed)
                                passed = address;
                    });
                    if (passed)
                        return fault(acrossSafepointFaultOf(*passed), block, index);
                }
            }
            return {};
        }

        /// Whether every storeField of a Ref has a writeBarrier of its object before it in its block, with no
        /// collection site between (P20b, D4): a forward walk per block, each barrier stamped with the walk's
        /// current epoch, which every block's start and every collection site advance.
        [[nodiscard]] std::expected<void, VerifierError> checkWriteBarriers() const
        {
            auto& memory = _function.memory();
            auto stamps = std::pmr::vector<uint64_t>(_function.valueCount(), 0, &memory);
            auto epoch = uint64_t { 0 };
            for (auto const block: blocksOf(_function))
            {
                ++epoch;
                for (auto const index: _function.block(block).instructions)
                {
                    if (_poll.take(1) == WalkControl::Stop)
                        return {};
                    auto const& instruction = _function.instruction(index);
                    auto const operands = _function.operands(instruction.operands);
                    switch (instruction.operation)
                    {
                        case Operation::WriteBarrier: stamps[std::to_underlying(operands[0])] = epoch; break;
                        case Operation::StoreField:
                            if (_function.typeOf(operands[2]) == Type::Ref
                                && stamps[std::to_underlying(operands[1])] != epoch)
                                return fault(VerifierErrorCode::StoreWithoutBarrier, block, index);
                            break;
                        default:
                            if (mayCollect(instruction.operation))
                                ++epoch;
                            break;
                    }
                }
            }
            return {};
        }

        /// Whether every value translation recorded as traced is a root of every safepoint it is live past
        /// (TracedRoots).
        [[nodiscard]] std::expected<void, VerifierError> checkTracedRoots() const
        {
            return TracedRoots { _function, _definitions, _poll }.check();
        }

        /// The work of checking the instruction at @p index: itself, its operands and its immediates (a
        /// switch's targets among them).
        [[nodiscard]] uint64_t workOf(uint32_t index) const noexcept
        {
            auto const& instruction = _function.instruction(index);
            return 1 + uint64_t { instruction.operands.count } + instruction.immediates.count;
        }

        Function const& _function;
        IInterruption const* _interruption; ///< What may stop the run early; none for a run to the end.
        /// The count of the run's work, which the phases advance as they walk (so mutable: counting the work
        /// changes nothing a phase checks).
        mutable InterruptionPoll _poll;
        std::span<uint64_t const> _memoryMinimumBytes; ///< Per memory, its declared minimum in bytes.
        std::span<uint8_t const> _memoryPageSizeLog2s; ///< Per memory, its page size's log2.
        std::pmr::vector<Definition> _definitions;
        std::pmr::vector<bool> _isListed;
        /// Per value, where its guardAddress chain leads, worked out once by guardSpanOf(): what keeps the
        /// guarded-use checks linear however long a chain is or however often its end is used.
        mutable std::pmr::vector<GuardSpan> _spans;
        mutable std::pmr::vector<ValueId> _chain; ///< guardSpanOf()'s worklist.
    };
} // namespace

std::string describe(VerifierError const& error)
{
    auto text = std::string { VerifierErrorTable[std::to_underlying(error.code)].text };
    if (error.block)
        std::format_to(std::back_inserter(text), " in block {}", std::to_underlying(*error.block));
    if (error.instruction)
        std::format_to(std::back_inserter(text), " at instruction {}", *error.instruction);
    return text;
}

std::expected<void, VerifierError> verify(Function const& function)
{
    return verify(function, {});
}

std::expected<void, VerifierError> verify(Function const& function,
                                          std::span<uint64_t const> memoryMinimumBytes)
{
    return verify(function, memoryMinimumBytes, std::span<uint8_t const> {});
}

std::expected<void, VerifierError> verify(Function const& function,
                                          std::span<uint64_t const> memoryMinimumBytes,
                                          std::span<uint8_t const> memoryPageSizeLog2s)
{
    return Verification { function, memoryMinimumBytes, memoryPageSizeLog2s, nullptr }.run();
}

std::expected<WalkControl, VerifierError> verify(Function const& function,
                                                 std::span<uint64_t const> memoryMinimumBytes,
                                                 IInterruption const& interruption)
{
    return verify(function, memoryMinimumBytes, {}, interruption);
}

std::expected<WalkControl, VerifierError> verify(Function const& function,
                                                 std::span<uint64_t const> memoryMinimumBytes,
                                                 std::span<uint8_t const> memoryPageSizeLog2s,
                                                 IInterruption const& interruption)
{
    auto verification = Verification { function, memoryMinimumBytes, memoryPageSizeLog2s, &interruption };
    return verification.run().transform([&] { return verification.control(); });
}

} // namespace isoline::compiler::intermediate
