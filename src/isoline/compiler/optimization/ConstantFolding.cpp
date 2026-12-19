// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/KnownBits.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/intermediate/SimdOperations.hpp>
#include <isoline/compiler/optimization/FoldingTable.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/optimization/Rewrite.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/numerics/CanonicalNan.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/numerics/RelaxedResults.hpp>
#include <isoline/numerics/SimdKernels.hpp>
#include <isoline/numerics/SimdShape.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::compiler::optimization
{

using intermediate::BlockId;
using intermediate::Builder;
using intermediate::Function;
using intermediate::ImmediateRange;
using intermediate::Instruction;
using intermediate::OperandRange;
using intermediate::Operation;
using intermediate::Type;
using intermediate::ValueId;

namespace
{
    /// The constant operation of one Type.
    struct ConstantRow
    {
        Type type;          ///< The type; equal to the row's index.
        Operation constant; ///< Its constant operation.
    };

    /// The constant operation of each Type, in Type order: none (Removed) for Ref and Pointer, whose values
    /// no fold makes (isFoldable() admits numeric results only).
    constexpr auto ConstantOperations = std::to_array<ConstantRow>({
        { Type::I32, Operation::I32Const },
        { Type::I64, Operation::I64Const },
        { Type::F32, Operation::F32Const },
        { Type::F64, Operation::F64Const },
        { Type::Ref, Operation::Removed },
        { Type::Pointer, Operation::Removed },
        { Type::V128, Operation::V128Const },
    });

    static_assert(meta::firstMisplacedRow<intermediate::LastType>(ConstantOperations, &ConstantRow::type)
                      == meta::NoMisplacedRow,
                  "ConstantOperations must hold one row per Type, at the index of its enumerator");

    /// The constant operation of each type a folded value may have, by Type.
    [[nodiscard]] constexpr Operation constantOperationOf(Type type) noexcept
    {
        auto const operation = ConstantOperations[std::to_underlying(type)].constant;
        ISOLINE_INVARIANT(operation != Operation::Removed);
        return operation;
    }

    /// The integer operations of two operands whose operands commute (commuteConstant()).
    constexpr auto CommutativeOperations = std::to_array<Operation>({
        Operation::I32Add,
        Operation::I32Mul,
        Operation::I32And,
        Operation::I32Or,
        Operation::I32Xor,
        Operation::I32Eq,
        Operation::I32Ne,
        Operation::I64Add,
        Operation::I64Mul,
        Operation::I64And,
        Operation::I64Or,
        Operation::I64Xor,
        Operation::I64Eq,
        Operation::I64Ne,
    });

    /// How constant folding evaluates a vector operation (P5b Task 18).
    enum class VectorFoldKind : uint8_t
    {
        Kernel,  ///< By its instruction's numerics kernel (SimdKernels.hpp): SimdOperations.def's rows.
        Relaxed, ///< By one choice of a relaxed instruction (RelaxedResults.hpp): the fused multiply-adds.
        CanonicalizeNan, ///< canonicalizeNanVector: each NaN lane of its lane type the canonical NaN.
    };

    /// One fused multiply-add, and the relaxed instruction's choice it computes: choice 0, fused (R_fmadd =
    /// 1).
    struct FusedFoldRow
    {
        Operation operation;   ///< The fused multiply-add.
        binary::Opcode opcode; ///< The relaxed instruction whose choice it is.
    };

    /// Every fused multiply-add, in Operation order.
    constexpr auto FusedFoldTable = std::to_array<FusedFoldRow>({
        { Operation::FusedMultiplyAddF32x4, binary::Opcode::F32x4RelaxedMadd },
        { Operation::FusedNegatedMultiplyAddF32x4, binary::Opcode::F32x4RelaxedNmadd },
        { Operation::FusedMultiplyAddF64x2, binary::Opcode::F64x2RelaxedMadd },
        { Operation::FusedNegatedMultiplyAddF64x2, binary::Opcode::F64x2RelaxedNmadd },
    });

    static_assert(intermediate::isInOperationOrder(FusedFoldTable, &FusedFoldRow::operation),
                  "FusedFoldTable must name each operation once, in Operation order");

    /// How a vector operation folds: what it evaluates of its constant operands.
    struct VectorFold
    {
        VectorFoldKind kind;                         ///< Which evaluation.
        binary::Opcode opcode = binary::Opcode::Nop; ///< Kernel and Relaxed: the instruction.
        Type lanes = Type::F32;                      ///< CanonicalizeNan: the lane type.

        /// The result of the operation of @p vectors and @p scalars, its operands of each kind in order: a
        /// vector's two words, or a test's I32 in the first.
        [[nodiscard]] runtime::V128 evaluate(std::span<runtime::V128 const> vectors,
                                             std::span<uint64_t const> scalars) const noexcept
        {
            switch (kind)
            {
                case VectorFoldKind::Kernel: return evaluateKernel(vectors, scalars);
                case VectorFoldKind::Relaxed: return numerics::evaluateRelaxed(opcode, 0, vectors);
                case VectorFoldKind::CanonicalizeNan: return canonicalized(vectors[0]);
            }
            return vectors[0]; // uncovered(vector-fold-without-case)
        }

      private:
        [[nodiscard]] runtime::V128 evaluateKernel(std::span<runtime::V128 const> vectors,
                                                   std::span<uint64_t const> scalars) const noexcept
        {
            switch (numerics::simdShape(opcode))
            {
                case numerics::SimdShape::Unary: return numerics::simdUnaryKernel(opcode)(vectors[0]);
                case numerics::SimdShape::Binary:
                    return numerics::simdBinaryKernel(opcode)(vectors[0], vectors[1]);
                case numerics::SimdShape::Ternary:
                    return numerics::simdTernaryKernel(opcode)(vectors[0], vectors[1], vectors[2]);
                case numerics::SimdShape::Test:
                    return runtime::V128 { .lanes = { numerics::simdTestKernel(opcode)(vectors[0]).bits,
                                                      0 } };
                case numerics::SimdShape::Shift:
                    return numerics::simdShiftKernel(opcode)(vectors[0], static_cast<uint32_t>(scalars[0]));
                case numerics::SimdShape::None:               // uncovered(vector-fold-of-another-shape)
                case numerics::SimdShape::Splat:              // uncovered(vector-fold-of-another-shape)
                case numerics::SimdShape::ExtractLane:        // uncovered(vector-fold-of-another-shape)
                case numerics::SimdShape::ReplaceLane: break; // uncovered(vector-fold-of-another-shape)
            }
            return vectors[0]; // uncovered(vector-fold-of-another-shape)
        }

        /// @p vector with each NaN lane of the lane type the canonical NaN.
        [[nodiscard]] runtime::V128 canonicalized(runtime::V128 vector) const noexcept
        {
            for (auto& word: vector.lanes)
            {
                if (lanes == Type::F64)
                {
                    word = numerics::isNan(runtime::F64 { .bits = word }) ? numerics::CanonicalNanF64 : word;
                    continue;
                }
                auto canonical = uint64_t { 0 };
                for (auto const shift: { 0U, 32U })
                {
                    auto const lane = static_cast<uint32_t>(word >> shift);
                    auto const kept =
                        numerics::isNan(runtime::F32 { .bits = lane }) ? numerics::CanonicalNanF32 : lane;
                    canonical |= uint64_t { kept } << shift;
                }
                word = canonical;
            }
            return vector;
        }
    };

    /// The shapes of the instructions a kernel folds (evaluateKernel()): a splat's or a lane access's has
    /// none.
    constexpr auto KernelShapes = std::to_array<numerics::SimdShape>({
        numerics::SimdShape::Unary,
        numerics::SimdShape::Binary,
        numerics::SimdShape::Ternary,
        numerics::SimdShape::Test,
        numerics::SimdShape::Shift,
    });

    /// The fold of vector operation @p operation of @p immediates: a row SimdOperations.def generated from an
    /// instruction a kernel computes (simdShape() Unary, Binary, Ternary, Test or Shift; a splat or a lane's
    /// access has none), a fused multiply-add, or canonicalizeNanVector.
    /// @return It; none for an operation that does not fold so (a relaxed production row: its choice is the
    ///         target's).
    [[nodiscard]] std::optional<VectorFold> vectorFoldOf(Operation operation,
                                                         std::span<uint64_t const> immediates) noexcept
    {
        if (operation == Operation::CanonicalizeNanVector)
            return VectorFold { .kind = VectorFoldKind::CanonicalizeNan,
                                .lanes = static_cast<Type>(immediates[0]) };
        auto const fused = std::ranges::find(FusedFoldTable, operation, &FusedFoldRow::operation);
        if (fused != FusedFoldTable.end())
            return VectorFold { .kind = VectorFoldKind::Relaxed, .opcode = fused->opcode };
        auto const opcode = intermediate::generatedFromOf(operation);
        if (!opcode)
            return std::nullopt;
        if (!std::ranges::contains(KernelShapes, numerics::simdShape(*opcode)))
            return std::nullopt;
        return VectorFold { .kind = VectorFoldKind::Kernel, .opcode = *opcode };
    }

    /// Whether a fold ended its block.
    enum class BlockEnd : uint8_t
    {
        Continues, ///< The block goes on after it.
        Ended,     ///< It ended the block with a trap terminator.
    };

    /// Whether the pass took an edge away, which may leave blocks unreachable.
    enum class EdgesRemoved : uint8_t
    {
        None, ///< Every edge stays.
        Some, ///< A branch became a jump, or a block a trap.
    };

    /// A wide fold's high half: the constant that defines it, to be listed right after the instruction it
    /// was split from (Folding::listSplits()).
    struct Split
    {
        std::size_t position = 0; ///< The split instruction's position in its block.
        uint32_t instruction = 0; ///< The high half's constant.
    };

    /// The pass over one function: its definitions and whether it removed an edge.
    class Folding
    {
      public:
        Folding(Function& function, PassContext& context):
            _function { function },
            _context { context },
            _definitions { definitionsOf(function, context.memory) },
            _operands { &context.memory },
            _splits { &context.memory },
            _vectors { &context.memory },
            _scalars { &context.memory },
            _poll { context }
        {
        }

        /// Folds every reachable block, in reverse postorder so that a value is folded before its uses.
        [[nodiscard]] PassOutcome run()
        {
            auto const order = reversePostorderOf(_function, _context.memory);
            for (auto const block: order)
                if (auto folded = foldBlock(block); !folded)
                    return folded;
            if (_edgesRemoved == EdgesRemoved::Some)
                std::ignore = removeUnreachableBlocks(_function, _context.memory);
            return {};
        }

      private:
        /// Folds the instructions of @p block in order, ending it at the first that always traps, polling the
        /// cancellation per instruction.
        /// @return Nothing; or Cancelled.
        [[nodiscard]] PassOutcome foldBlock(BlockId block)
        {
            auto const folded = foldInstructions(block);
            listSplits(block);
            return folded;
        }

        /// foldBlock()'s walk: the instructions as the block lists them on entry, the splits of wide folds
        /// recorded to be listed after it (listSplits()).
        [[nodiscard]] PassOutcome foldInstructions(BlockId block)
        {
            auto const count = _function.block(block).instructions.size();
            for (auto const position: std::views::iota(std::size_t { 0 }, count))
            {
                if (auto polled = _poll.step(1); !polled)
                    return polled;
                auto const index = _function.block(block).instructions[position];
                auto const& instruction = _function.instruction(index);
                switch (instruction.operation)
                {
                    case Operation::Removed: break;
                    case Operation::TrapIf:
                        if (foldTrapIf(block, position, index) == BlockEnd::Ended)
                            return {};
                        break;
                    case Operation::CheckAlignment:
                        if (foldCheckAlignment(block, position, index) == BlockEnd::Ended)
                            return {};
                        break;
                    case Operation::Branch: foldBranch(index); break;
                    case Operation::Switch: foldSwitch(index); break;
                    default:
                        if (foldOperation(block, position, index) == BlockEnd::Ended)
                            return {};
                        commuteConstant(index);
                        foldWide(position, index);
                        foldVector(index);
                        break;
                }
            }
            return {};
        }

        /// The constant @p value is, if it is one.
        [[nodiscard]] std::optional<uint64_t> constant(ValueId value) const noexcept
        {
            return constantOf(_function, _definitions, value);
        }

        /// The bits of index @p value below @p span (a power of two), if they are known: a constant's, or 0
        /// where its known zeros reach the span.
        [[nodiscard]] std::optional<uint64_t> lowBitsOf(ValueId value, uint64_t span) const noexcept
        {
            if (auto const known = constant(value))
                return *known & (span - 1);
            if (intermediate::knownBitsOf(_function, _definitions, value).trailingZeros
                >= std::countr_zero(span))
                return uint64_t { 0 };
            return std::nullopt;
        }

        /// Folds trapIf or trapIfSubject at @p position of @p block on a constant condition: on zero it never
        /// traps and goes; trapIf on another constant always traps and ends the block. trapIfSubject on a
        /// non-zero constant stays: a trap terminator names no subject.
        /// @return Whether it ended the block.
        BlockEnd foldTrapIf(BlockId block, std::size_t position, uint32_t index)
        {
            auto const& instruction = _function.instruction(index);
            auto const condition = constant(_function.operands(instruction.operands)[0]);
            if (!condition)
                return BlockEnd::Continues;
            if (static_cast<uint32_t>(*condition) == 0)
            {
                _function.remove(index);
                return BlockEnd::Continues;
            }
            auto const code = static_cast<runtime::TrapCode>(_function.immediates(instruction.immediates)[0]);
            endWithTrap(block, position, code);
            return BlockEnd::Ended;
        }

        /// Folds checkAlignment at @p position of @p block where the low bits of its effective address are
        /// known: those of a constant index, or of an index whose bits below the span are known 0
        /// (intermediate::knownBitsOf(), (i << 2) & 252 for a 4-byte span), whose sum with the offset has
        /// the offset's. An aligned address needs no check and goes, and a misaligned one always traps
        /// UnalignedAtomic and ends the block. Only the low bits of index + offset decide, as in the emitted
        /// check, so a memory64 sum past 2^64 - 1 folds as it would test. Translation puts the check first
        /// among an atomic's checks (runtime::AtomicTrapOrderTable), so its trap stays the first.
        /// @return Whether it ended the block.
        BlockEnd foldCheckAlignment(BlockId block, std::size_t position, uint32_t index)
        {
            auto const& instruction = _function.instruction(index);
            auto const immediates = _function.immediates(instruction.immediates);
            auto const offset = immediates[1];
            auto const span = immediates[2];
            Require(std::has_single_bit(span));
            auto const address = lowBitsOf(_function.operands(instruction.operands)[0], span);
            if (!address)
                return BlockEnd::Continues;
            if (((*address + offset) & (span - 1)) == 0)
            {
                _function.remove(index);
                return BlockEnd::Continues;
            }
            endWithTrap(block, position, runtime::TrapCode::UnalignedAtomic);
            return BlockEnd::Ended;
        }

        /// Turns a branch on a constant condition into a jump to the target it takes, in place: that target's
        /// immediates and arguments are already a run of the branch's.
        void foldBranch(uint32_t index)
        {
            auto& instruction = _function.instruction(index);
            auto const condition = constant(_function.operands(instruction.operands)[0]);
            if (!condition)
                return;
            auto const targets = _function.targets(instruction);
            Require(targets.size() == 2);
            auto const taken = static_cast<uint32_t>(*condition) != 0 ? std::size_t { 0 } : std::size_t { 1 };
            toJump(instruction, taken, targets[taken].arguments);
        }

        /// Turns a switch on a constant index into a jump to the target it takes: the index's target when it
        /// is below their number, else the fallback, which is the first.
        void foldSwitch(uint32_t index)
        {
            auto& instruction = _function.instruction(index);
            auto const selector = constant(_function.operands(instruction.operands)[0]);
            if (!selector)
                return;
            auto const targets = _function.targets(instruction);
            auto const chosen = static_cast<uint32_t>(*selector);
            auto const taken = uint64_t { chosen } + 1 < targets.size() ? std::size_t { chosen } + 1 : 0;
            toJump(instruction, taken, targets[taken].arguments);
        }

        /// Rewrites @p instruction into a jump to its target @p taken, which passes @p arguments.
        void toJump(Instruction& instruction, std::size_t taken, OperandRange arguments)
        {
            instruction.operation = Operation::Jump;
            instruction.operands = arguments;
            instruction.immediates =
                ImmediateRange { .begin = instruction.immediates.begin + static_cast<uint32_t>(2 * taken),
                                 .count = 2 };
            _edgesRemoved = EdgesRemoved::Some;
        }

        /// Folds the FoldingTable operation at @p position of @p block when all its operands are constants.
        /// @return Whether it trapped, ending the block.
        BlockEnd foldOperation(BlockId block, std::size_t position, uint32_t index)
        {
            auto const row = foldingRowOf(_function.instruction(index).operation);
            if (!row)
                return BlockEnd::Continues;
            auto const operands = constantOperands(index);
            if (!operands)
                return BlockEnd::Continues;
            auto const type = _function.instruction(index).type;
            auto const folded = row->kernel(*operands, type);
            if (!folded)
            {
                endWithTrap(block, position, folded.error());
                return BlockEnd::Ended;
            }
            auto builder = Builder { _function };
            builder.replaceImmediates(index, std::array { *folded });
            auto& rewritten = _function.instruction(index);
            rewritten.operation = constantOperationOf(type);
            rewritten.operands = OperandRange { .begin = rewritten.operands.begin, .count = 0 };
            return BlockEnd::Continues;
        }

        /// Moves the constant first operand of the commutative operation at @p index second, where the other
        /// is not one: every backend's immediate forms (add #imm, cmp #imm, and #mask) read the second.
        void commuteConstant(uint32_t index) noexcept
        {
            auto const& instruction = _function.instruction(index);
            if (!std::ranges::contains(CommutativeOperations, instruction.operation))
                return;
            auto const operands = _function.operands(instruction.operands);
            ISOLINE_INVARIANT(operands.size() == 2);
            if (constant(operands[0]) && !constant(operands[1]))
                std::ranges::swap(operands[0], operands[1]);
        }

        /// The constant values of the operands of the instruction at @p index, when every one is a constant.
        /// @return Them, gathered in _operands and valid until the next call; nothing when one is not.
        [[nodiscard]] std::optional<std::span<uint64_t const>> constantOperands(uint32_t index)
        {
            _operands.clear();
            for (auto const operand: _function.operands(_function.instruction(index).operands))
            {
                auto const value = constant(operand);
                if (!value)
                    return std::nullopt;
                _operands.push_back(*value);
            }
            return std::span<uint64_t const> { _operands };
        }

        /// Folds the WideFoldingTable operation at @p position, instruction @p index, when all its operands
        /// are constants: it becomes the constant of its result's low half, and a new constant, listed right
        /// after it once the block's walk is done (listSplits()), defines its high half. The high half's
        /// value keeps its ID, so the instructions after it in the block fold on with it.
        void foldWide(std::size_t position, uint32_t index)
        {
            auto const row = wideFoldingRowOf(_function.instruction(index).operation);
            if (!row)
                return;
            auto const operands = constantOperands(index);
            if (!operands)
                return;
            auto const halves = row->kernel(*operands);
            auto const results = _function.operands(_function.instruction(index).results);
            Require(results.size() == halves.size());
            auto const high = results[1];
            auto builder = Builder { _function };
            auto const split = builder.splitLastResult(
                index, constantOperationOf(_function.typeOf(high)), std::array { halves[1] });
            _definitions[std::to_underlying(high)] = split;
            _splits.push_back(Split { .position = position, .instruction = split });
            builder.replaceImmediates(index, std::array { halves[0] });
            auto& rewritten = _function.instruction(index);
            rewritten.operation = constantOperationOf(rewritten.type);
            rewritten.operands = OperandRange { .begin = rewritten.operands.begin, .count = 0 };
        }

        /// Folds the vector operation at @p index when all its operands are constants (P5b Task 18): a row of
        /// SimdOperations.def by its instruction's numerics kernel (vectorFoldOf()), the interpreters' result
        /// bit for bit, canonical NaNs included, into v128.const of its two words or an i32.const of a test's
        /// result. A relaxed production row stays: its choice is the target's.
        void foldVector(uint32_t index)
        {
            auto const& instruction = _function.instruction(index);
            auto const fold =
                vectorFoldOf(instruction.operation, _function.immediates(instruction.immediates));
            if (!fold)
                return;
            _vectors.clear();
            _scalars.clear();
            for (auto const operand: _function.operands(instruction.operands))
            {
                if (_function.typeOf(operand) == Type::V128)
                {
                    auto const vector = vectorConstant(operand);
                    if (!vector)
                        return;
                    _vectors.push_back(*vector);
                    continue;
                }
                auto const scalar = constant(operand);
                if (!scalar)
                    return;
                _scalars.push_back(*scalar);
            }
            auto const folded = fold->evaluate(_vectors, _scalars);
            auto const type = instruction.type;
            auto builder = Builder { _function };
            if (type == Type::V128)
                builder.replaceImmediates(index, folded.lanes);
            else
                builder.replaceImmediates(index, std::array { folded.lanes[0] });
            auto& rewritten = _function.instruction(index);
            rewritten.operation = constantOperationOf(type);
            rewritten.operands = OperandRange { .begin = rewritten.operands.begin, .count = 0 };
        }

        /// The vector constant @p value is, if it is one: v128.const's two words.
        [[nodiscard]] std::optional<runtime::V128> vectorConstant(ValueId value) const noexcept
        {
            auto const definition = _definitions[std::to_underlying(value)];
            if (definition == intermediate::Unnumbered)
                return std::nullopt;
            auto const& instruction = _function.instruction(definition);
            if (instruction.operation != Operation::V128Const)
                return std::nullopt;
            auto const words = _function.immediates(instruction.immediates);
            return runtime::V128 { .lanes = { words[0], words[1] } };
        }

        /// Lists the splits of @p block's walk, each right after the instruction it split, in one pass over
        /// its list from the back: each instruction moves on by the splits before it.
        void listSplits(BlockId block)
        {
            if (_splits.empty())
                return;
            auto& listed = _function.block(block).instructions;
            auto const original = listed.size();
            listed.resize(original + _splits.size());
            auto pending = _splits.size();
            for (auto const position: std::views::iota(std::size_t { 0 }, original) | std::views::reverse)
            {
                if (pending != 0 && _splits[pending - 1].position == position)
                {
                    listed[position + pending] = _splits[pending - 1].instruction;
                    --pending;
                }
                listed[position + pending] = listed[position];
            }
            _splits.clear();
        }

        /// Removes the instructions of @p block from @p position on, and ends it with a trap of @p code: what
        /// followed never runs, and the blocks only it reached no longer do.
        void endWithTrap(BlockId block, std::size_t position, runtime::TrapCode code)
        {
            auto const& listed = _function.block(block).instructions;
            for (auto const index: std::span { listed }.subspan(position))
                _function.remove(index);
            auto builder = Builder { _function };
            builder.switchTo(block);
            builder.trap(code);
            _edgesRemoved = EdgesRemoved::Some;
        }

        Function& _function;
        PassContext& _context;
        std::pmr::vector<uint32_t> _definitions;
        std::pmr::vector<uint64_t> _operands;            ///< constantOperands()' storage, reused.
        std::pmr::vector<Split> _splits;                 ///< The block's wide folds' splits, in its order.
        std::pmr::vector<runtime::V128> _vectors;        ///< foldVector()'s vector operands, reused.
        std::pmr::vector<uint64_t> _scalars;             ///< foldVector()'s scalar operands, reused.
        CancellationPoll _poll;                          ///< Polled per instruction.
        EdgesRemoved _edgesRemoved = EdgesRemoved::None; ///< Then unreachable blocks are removed.
    };
} // namespace

PassOutcome foldConstants(Function& function, PassContext& context)
{
    return Folding { function, context }.run();
}

} // namespace isoline::compiler::optimization
