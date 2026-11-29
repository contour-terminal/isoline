// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/BranchLayout.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Expansion.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    /// One relaxable branch of a pass: its instruction, its block, where it stands.
    struct BranchSite
    {
        uint32_t instruction;
        machine::BlockId target;
        uint64_t offset;
    };

    /// What a pass sees: every block's offset and every relaxable branch.
    class PassObserver final: public IBodyObserver
    {
      public:
        PassObserver(uint32_t blockCount, std::pmr::memory_resource& memory):
            blockOffsets(blockCount, uint64_t { 0 }, &memory), branches(&memory)
        {
        }

        void blockAt(machine::BlockId block, uint64_t offset) override
        {
            blockOffsets[std::to_underlying(block)] = offset;
        }

        void branchAt(uint32_t instruction, machine::BlockId target, uint64_t offset) override
        {
            branches.push_back({ .instruction = instruction, .target = target, .offset = offset });
        }

        /// Forgets the previous pass, keeping the capacity for the next.
        void clear() noexcept
        {
            std::ranges::fill(blockOffsets, uint64_t { 0 });
            branches.clear();
        }

        std::pmr::vector<uint64_t> blockOffsets;
        std::pmr::vector<BranchSite> branches;
    };

    /// Whether a short branch of @p mnemonic reaches @p displacement bytes: within its label field's fixup
    /// row, minimumDisplacement() up to the exclusive limit one step past maximumDisplacement().
    bool reaches(Mnemonic mnemonic, int64_t displacement)
    {
        auto const field = labelFieldOf(encodingRow(mnemonic));
        Require(field.has_value());
        auto const& row = machine::fixupKindRow(labelFieldRow(*field)->kind);
        auto const exclusiveLimit =
            machine::maximumDisplacement(row) + (int64_t { 1 } << machine::lowestDisplacementBit(row));
        return displacement >= machine::minimumDisplacement(row) && displacement < exclusiveLimit;
    }

    /// Whether @p function has a relaxable b.al or b.nv. Requires that every b.cond's condition is an
    /// Immediate.
    bool hasUnconditionalBCond(machine::MachineFunction const& function)
    {
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            if (mnemonicOf(function.instruction(index).opcode) != Mnemonic::BCond)
                continue;
            auto const* condition = std::get_if<machine::Immediate>(function.operands(index).data());
            Require(condition != nullptr);
            if (!inverse(static_cast<ConditionCode>(condition->value)).has_value())
                return true;
        }
        return false;
    }

    /// One pass: the body sized with @p forms, into @p observer (cleared first).
    /// @return The body's bytes.
    uint64_t sizeBody(machine::MachineFunction const& function,
                      machine::BlockOrder const& order,
                      std::span<BranchForm const> forms,
                      PassObserver& observer,
                      std::pmr::memory_resource& memory,
                      IPseudoExpander* lowering)
    {
        observer.clear();
        auto sizing = SizingAssembler {};
        emitBody(function, order, forms, sizing, &observer, memory, lowering);
        return sizing.offset();
    }

    BranchLayout layoutOf(PassObserver const& observer,
                          uint64_t bytes,
                          std::pmr::vector<BranchForm> forms,
                          uint8_t passes,
                          std::pmr::memory_resource& memory)
    {
        Require(bytes <= UINT32_MAX); // ITarget::codeLimit() bounds a module far below
        auto blockOffsets = std::pmr::vector<uint32_t>(observer.blockOffsets.size(), uint32_t { 0 }, &memory);
        std::ranges::transform(observer.blockOffsets, blockOffsets.begin(), [](uint64_t offset) {
            return static_cast<uint32_t>(offset);
        });
        return BranchLayout { .forms = std::move(forms),
                              .blockOffsets = std::move(blockOffsets),
                              .codeBytes = static_cast<uint32_t>(bytes),
                              .passes = passes };
    }
} // namespace

std::expected<BranchLayout, CompileError> layoutBranches(machine::MachineFunction const& function,
                                                         machine::BlockOrder const& order,
                                                         std::pmr::memory_resource& memory,
                                                         IPseudoExpander* lowering)
{
    if (hasUnconditionalBCond(function))
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "branch-layout" } };
    auto forms = std::pmr::vector<BranchForm>(function.instructionCount(), BranchForm::Short, &memory);
    // One observer for every pass: each clears it, so the passes share one set of scratch.
    auto observer = PassObserver { function.blockCount(), memory };
    for (auto const pass: std::views::iota(uint8_t { 1 }, uint8_t { MaximumRelaxationPasses + 1 }))
    {
        auto const bytes = sizeBody(function, order, forms, observer, memory, lowering);
        auto relaxed = false;
        for (auto const& site: observer.branches)
        {
            Require(order.position(site.target).has_value()); // a branch to a block left out of the layout
            if (forms[site.instruction] != BranchForm::Short)
                continue;
            auto const displacement =
                static_cast<int64_t>(observer.blockOffsets[std::to_underlying(site.target)])
                - static_cast<int64_t>(site.offset);
            if (!reaches(*mnemonicOf(function.instruction(site.instruction).opcode), displacement))
            {
                forms[site.instruction] = BranchForm::Relaxed;
                relaxed = true;
            }
        }
        if (!relaxed)
            return layoutOf(observer, bytes, std::move(forms), pass, memory);
    }
    // No fixed point within the cap: every relaxable branch relaxed reaches (b's ±128 MiB covers the
    // module, ITarget::codeLimit()). Sizing that is one pass more.
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (auto const mnemonic = mnemonicOf(function.instruction(index).opcode);
            mnemonic && relaxationOf(*mnemonic).has_value())
            forms[index] = BranchForm::Relaxed;
    auto const bytes = sizeBody(function, order, forms, observer, memory, lowering);
    return layoutOf(observer, bytes, std::move(forms), FallbackPasses, memory);
}

} // namespace isoline::compiler::arm64
