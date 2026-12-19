// SPDX-License-Identifier: Apache-2.0
#pragma once

// An arm64 target that selects by a table of its own: SelectionTable with a row planted wrong, so that a
// test shows what a selection bug looks like where it is compiled, and which rows a set of modules selects.
// Test support, linked into no shipped binary: the shipped Arm64Target selects by SelectionTable alone.

#include <core/Assert.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <memory>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>

namespace isoline::compiler::arm64::testing
{

/// Whether @p table can stand in for SelectionTable: as many rows, each the same row of the same root
/// operation and pattern, needing the same CPU feature at the same cost, so that RowsByOperation and every
/// Pattern's matcher hold for it and no row emits an instruction its CPU feature does not gate; only the
/// emitters may differ.
/// @param table The rows.
/// @return Whether it can.
[[nodiscard]] constexpr bool isSelectionTableShaped(std::span<SelectionRow const> table) noexcept
{
    return std::ranges::equal(
        table, SelectionTable, [](SelectionRow const& row, SelectionRow const& original) {
            return row.row == original.row && row.root == original.root && row.pattern == original.pattern
                   && row.requirement == original.requirement && row.cost == original.cost;
        });
}

/// arm64's target, selecting by a table it owns: every other part of code generation is Arm64Target's.
/// Configured at construction; not shared between threads (its statistics are its own).
class TableTarget final: public machine::ITarget
{
  public:
    /// The target for @p description, selecting by @p table (Require: isSelectionTableShaped()).
    /// @param description What to generate code for, as Arm64Target::create() takes it.
    /// @param table The rows.
    /// @return The target; or Arm64Target::create()'s error.
    [[nodiscard]] static std::expected<std::unique_ptr<TableTarget>, CompileError> create(
        machine::TargetDescription description, std::vector<SelectionRow> table)
    {
        Require(isSelectionTableShaped(table));
        return Arm64Target::create(description).transform([&](Arm64Target inner) {
            return std::unique_ptr<TableTarget> { new TableTarget { std::move(inner), std::move(table) } };
        });
    }

    TableTarget(TableTarget const&) = delete;
    TableTarget(TableTarget&&) = delete;
    TableTarget& operator=(TableTarget const&) = delete;
    TableTarget& operator=(TableTarget&&) = delete;
    ~TableTarget() override = default;

    [[nodiscard]] machine::TargetDescription const& description() const noexcept override
    {
        return _inner.description();
    }
    [[nodiscard]] machine::FrameRule frameRule() const noexcept override { return _inner.frameRule(); }
    [[nodiscard]] machine::StackRule stackRule() const noexcept override { return _inner.stackRule(); }
    [[nodiscard]] uint64_t codeLimit() const noexcept override { return _inner.codeLimit(); }
    [[nodiscard]] BranchTargetEnforcement branchTargets() const noexcept override
    {
        return _inner.branchTargets();
    }
    [[nodiscard]] FeatureSet loweredFeatures() const noexcept override { return _inner.loweredFeatures(); }
    [[nodiscard]] machine::ConventionRow const& conventionRow(machine::Convention convention) const override
    {
        return _inner.conventionRow(convention);
    }
    [[nodiscard]] machine::ConventionRow const& internalConventionRow(
        machine::ContextReload reload) const noexcept override
    {
        return _inner.internalConventionRow(reload);
    }
    [[nodiscard]] std::span<machine::PhysicalRegister const> allocatable(
        machine::RegisterClass registerClass) const noexcept override
    {
        return _inner.allocatable(registerClass);
    }
    [[nodiscard]] machine::RegisterSet discardedRegisters() const noexcept override
    {
        return _inner.discardedRegisters();
    }
    [[nodiscard]] machine::RegisterSet unallocatedClobbers() const noexcept override
    {
        return _inner.unallocatedClobbers();
    }
    [[nodiscard]] bool copiesRegister(uint16_t machineOpcode) const noexcept override
    {
        return _inner.copiesRegister(machineOpcode);
    }
    [[nodiscard]] std::span<machine::OperandConstraint const> constraints(
        uint16_t machineOpcode) const override
    {
        return _inner.constraints(machineOpcode);
    }

    /// Selects @p function by the table, and adds the rows it selected to statistics().
    [[nodiscard]] std::expected<machine::MachineFunction, CompileError> select(
        intermediate::Function const& function, machine::SelectionContext const& context) const override
    {
        Require(context.config.target == _inner.description());
        auto selector = Selector { _inner.description().features, pseudoRows::Internal, _table };
        auto selected = selector.select(function, context);
        for (auto const index: std::views::iota(std::size_t { 0 }, SelectionRowCount))
            _statistics.hits[index] += selector.statistics().hits[index];
        return selected;
    }

    [[nodiscard]] std::expected<void, CompileError> encode(
        machine::MachineFunction const& function,
        machine::FrameLayout const& frame,
        machine::ModuleLabels const& labels,
        machine::CodeBuffer& buffer,
        intermediate::IInterruption const& interruption) const override
    {
        return _inner.encode(function, frame, labels, buffer, interruption);
    }
    [[nodiscard]] std::expected<void, CompileError> emitEntryAdapter(
        binary::FuncType const& type, machine::CodeBuffer& buffer) const override
    {
        return _inner.emitEntryAdapter(type, buffer);
    }
    [[nodiscard]] uint64_t entryAdapterAreaBytes(binary::FuncType const& type) const override
    {
        return _inner.entryAdapterAreaBytes(type);
    }
    void emitEntryTrampoline(machine::CodeBuffer& buffer, machine::CodeLabel trapExit) const override
    {
        _inner.emitEntryTrampoline(buffer, trapExit);
    }

    void emitTypedEntry(binary::FuncType const& type,
                        machine::CodeBuffer& buffer,
                        machine::CodeLabel trapExit) const override
    {
        _inner.emitTypedEntry(type, buffer, trapExit);
    }

    [[nodiscard]] bool hasTypedEntry(binary::FuncType const& type) const override
    {
        return _inner.hasTypedEntry(type);
    }

    void emitHostAdapter(std::span<intermediate::Type const> parameters,
                         std::span<intermediate::Type const> results,
                         machine::CodeBuffer& buffer,
                         machine::CodeLabel label) const override
    {
        _inner.emitHostAdapter(parameters, results, buffer, label);
    }

    /// The rows every select() so far selected.
    [[nodiscard]] SelectionStatistics const& statistics() const noexcept { return _statistics; }

  private:
    TableTarget(Arm64Target inner, std::vector<SelectionRow> table) noexcept:
        _inner { std::move(inner) }, _table { std::move(table) }
    {
    }

    Arm64Target _inner;
    std::vector<SelectionRow> _table;
    /// What select() counted: a test's record, which a const select() adds to.
    mutable SelectionStatistics _statistics {};
};

} // namespace isoline::compiler::arm64::testing
