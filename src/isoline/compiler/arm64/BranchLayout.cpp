// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/arm64/BranchLayout.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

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

    /// One far branch of a pass: its row, its label, where it stands. Its index is its position in the pass.
    struct FarBranchSite
    {
        Mnemonic mnemonic;
        LocalLabel target;
        uint64_t offset;
    };

    /// The offset of a label no pass has bound.
    constexpr auto Unbound = UINT64_MAX;

    /// What a pass sees: every block's offset, every relaxable branch, every far branch and every label.
    class PassObserver final: public IBodyObserver
    {
      public:
        /// An observer for @p blockCount blocks, room made for @p branchCount relaxable branches and as many
        /// labels (a relaxed branch binds one label of its own): the most a pass observes of the first, so
        /// that no pass grows them by a growth policy of its standard library.
        PassObserver(uint32_t blockCount, uint32_t branchCount, std::pmr::memory_resource& memory):
            blockOffsets(blockCount, uint64_t { 0 }, &memory),
            branches(&memory),
            farBranches(&memory),
            labelOffsets(&memory)
        {
            branches.reserve(branchCount);
            labelOffsets.reserve(branchCount);
        }

        void blockAt(machine::BlockId block, uint64_t offset) override
        {
            blockOffsets[std::to_underlying(block)] = offset;
        }

        void branchAt(uint32_t instruction, machine::BlockId target, uint64_t offset) override
        {
            branches.push_back({ .instruction = instruction, .target = target, .offset = offset });
        }

        void farBranchAt(Mnemonic mnemonic, LocalLabel target, uint64_t offset) override
        {
            farBranches.push_back({ .mnemonic = mnemonic, .target = target, .offset = offset });
        }

        void labelAt(LocalLabel label, uint64_t offset) override
        {
            auto const index = static_cast<std::size_t>(std::to_underlying(label));
            if (index >= labelOffsets.size())
                labelOffsets.resize(index + 1, Unbound);
            labelOffsets[index] = offset;
        }

        /// Where @p label was bound (Require: it was).
        [[nodiscard]] uint64_t offsetOf(LocalLabel label) const
        {
            auto const index = static_cast<std::size_t>(std::to_underlying(label));
            Require(index < labelOffsets.size() && labelOffsets[index] != Unbound);
            return labelOffsets[index];
        }

        /// Forgets the previous pass, keeping the capacity for the next.
        void clear() noexcept
        {
            std::ranges::fill(blockOffsets, uint64_t { 0 });
            branches.clear();
            farBranches.clear();
            labelOffsets.clear();
        }

        std::pmr::vector<uint64_t> blockOffsets;
        std::pmr::vector<BranchSite> branches;
        std::pmr::vector<FarBranchSite> farBranches;
        std::pmr::vector<uint64_t> labelOffsets; ///< Per local label, by its value: where it was bound.
    };

    /// Relaxes the short form of @p form if a branch of @p mnemonic does not reach @p displacement.
    /// @return Whether it relaxed it.
    bool relaxIfOutOfReach(BranchForm& form, Mnemonic mnemonic, int64_t displacement);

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

    bool relaxIfOutOfReach(BranchForm& form, Mnemonic mnemonic, int64_t displacement)
    {
        if (form != BranchForm::Short || reaches(mnemonic, displacement))
            return false;
        form = BranchForm::Relaxed;
        return true;
    }

    /// Whether instruction @p index of @p function is a relaxable branch.
    bool isRelaxable(machine::MachineFunction const& function, uint32_t index)
    {
        auto const mnemonic = mnemonicOf(function.instruction(index).opcode);
        return mnemonic && relaxationOf(*mnemonic).has_value();
    }

    /// How many of @p function's instructions are relaxable branches.
    uint32_t relaxableBranchCountOf(machine::MachineFunction const& function)
    {
        return static_cast<uint32_t>(
            std::ranges::count_if(std::views::iota(uint32_t { 0 }, function.instructionCount()),
                                  [&](uint32_t index) { return isRelaxable(function, index); }));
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

    /// One pass: the function sized whole with @p forms and @p farForms, into @p observer (cleared first);
    /// @p farForms grown, Short, to as many far branches as the pass counted; @p poll stepped by the
    /// function's instructions.
    /// @return Where its body lies; or Cancelled.
    std::expected<BodyExtent, CompileError> sizeFunction(machine::MachineFunction const& function,
                                                         machine::BlockOrder const& order,
                                                         std::span<BranchForm const> forms,
                                                         std::pmr::vector<BranchForm>& farForms,
                                                         PassObserver& observer,
                                                         std::pmr::memory_resource& memory,
                                                         CancellationPoll& poll,
                                                         IPseudoExpander* lowering)
    {
        observer.clear();
        auto sizing = SizingAssembler {};
        auto const extent =
            emitFunctionWith(function, order, forms, farForms, sizing, &observer, memory, lowering);
        // A pass counts the same far branches whatever their forms: a relaxed one emits through the inner
        // assembler.
        Require(farForms.empty() || farForms.size() == observer.farBranches.size());
        farForms.resize(observer.farBranches.size(), BranchForm::Short);
        return poll.step(function.instructionCount()).transform([&] { return extent; });
    }

    BranchLayout layoutOf(PassObserver const& observer,
                          BodyExtent extent,
                          std::pmr::vector<BranchForm> forms,
                          std::pmr::vector<BranchForm> farForms,
                          uint8_t passes,
                          std::pmr::memory_resource& memory)
    {
        Require(extent.bytes <= UINT32_MAX); // ITarget::codeLimit() bounds a module far below
        auto blockOffsets = std::pmr::vector<uint32_t>(observer.blockOffsets.size(), uint32_t { 0 }, &memory);
        std::ranges::transform(observer.blockOffsets, blockOffsets.begin(), [&](uint64_t offset) {
            // From the body's start; a block the order leaves out stays 0.
            return static_cast<uint32_t>(offset >= extent.start ? offset - extent.start : 0);
        });
        return BranchLayout { .forms = std::move(forms),
                              .blockOffsets = std::move(blockOffsets),
                              .farForms = std::move(farForms),
                              .codeBytes = static_cast<uint32_t>(extent.bytes),
                              .passes = passes };
    }
} // namespace

std::expected<BranchLayout, CompileError> layoutBranches(machine::MachineFunction const& function,
                                                         machine::BlockOrder const& order,
                                                         std::pmr::memory_resource& memory,
                                                         CancellationPoll& poll,
                                                         IPseudoExpander* lowering)
{
    if (hasUnconditionalBCond(function))
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "branch-layout" } };
    auto forms = std::pmr::vector<BranchForm>(function.instructionCount(), BranchForm::Short, &memory);
    auto farForms = std::pmr::vector<BranchForm> { &memory };
    // One observer for every pass: each clears it, so the passes share one set of scratch.
    auto observer = PassObserver { function.blockCount(), relaxableBranchCountOf(function), memory };
    for (auto const pass: std::views::iota(uint8_t { 1 }, uint8_t { MaximumRelaxationPasses + 1 }))
    {
        auto const extent = sizeFunction(function, order, forms, farForms, observer, memory, poll, lowering);
        if (!extent)
            return std::unexpected { extent.error() };
        auto relaxed = false;
        for (auto const& site: observer.branches)
        {
            Require(order.position(site.target).has_value()); // a branch to a block left out of the layout
            auto const displacement =
                static_cast<int64_t>(observer.blockOffsets[std::to_underlying(site.target)])
                - static_cast<int64_t>(site.offset);
            relaxed |= relaxIfOutOfReach(forms[site.instruction],
                                         *mnemonicOf(function.instruction(site.instruction).opcode),
                                         displacement);
        }
        for (auto const [index, site]: core::views::enumerate(observer.farBranches))
        {
            auto const displacement =
                static_cast<int64_t>(observer.offsetOf(site.target)) - static_cast<int64_t>(site.offset);
            relaxed |= relaxIfOutOfReach(farForms[index], site.mnemonic, displacement);
        }
        if (!relaxed)
            return layoutOf(observer, *extent, std::move(forms), std::move(farForms), pass, memory);
    }
    // No fixed point within the cap: every relaxable branch relaxed reaches (b's ±128 MiB covers the
    // module, ITarget::codeLimit()). Sizing that is one pass more.
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (isRelaxable(function, index))
            forms[index] = BranchForm::Relaxed;
    std::ranges::fill(farForms, BranchForm::Relaxed);
    return sizeFunction(function, order, forms, farForms, observer, memory, poll, lowering)
        .transform([&](BodyExtent extent) {
            return layoutOf(observer, extent, std::move(forms), std::move(farForms), FallbackPasses, memory);
        });
}

std::pmr::vector<BranchForm> layoutStubBranches(StubEmitter const& emit, std::pmr::memory_resource& memory)
{
    auto farForms = std::pmr::vector<BranchForm> { &memory };
    // A stub has no blocks and no relaxable branch but its far ones.
    auto observer = PassObserver { 0, 0, memory };
    for ([[maybe_unused]] auto const pass: std::views::iota(uint8_t { 0 }, MaximumRelaxationPasses))
    {
        observer.clear();
        auto sizing = SizingAssembler {};
        auto far = FarBranchAssembler { sizing, farForms, &observer };
        emit(far, far.label());
        // A pass counts the same far branches whatever their forms.
        Require(farForms.empty() || farForms.size() == observer.farBranches.size());
        farForms.resize(observer.farBranches.size(), BranchForm::Short);
        auto relaxed = false;
        for (auto const [index, site]: core::views::enumerate(observer.farBranches))
        {
            auto const displacement =
                static_cast<int64_t>(observer.offsetOf(site.target)) - static_cast<int64_t>(site.offset);
            relaxed |= relaxIfOutOfReach(farForms[index], site.mnemonic, displacement);
        }
        if (!relaxed)
            return farForms;
    }
    // No fixed point within the cap: every far branch relaxed reaches (b's ±128 MiB).
    std::ranges::fill(farForms, BranchForm::Relaxed);
    return farForms;
}

} // namespace isoline::compiler::arm64
