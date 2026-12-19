// SPDX-License-Identifier: Apache-2.0
#pragma once

// A target that answers every question as another does: the base of a test target that changes one answer
// of a real or fake one, and forwards the rest.

#include <cstdint>
#include <expected>
#include <span>

#include <isoline/Features.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>

namespace isoline::compiler::machine::testing
{

/// Forwards every question to the target it is given; a test target overrides the answers it changes.
class ForwardingTarget: public ITarget
{
  public:
    /// A target answering as @p target, which must outlive it.
    explicit ForwardingTarget(ITarget const& target) noexcept: _target { &target } {}

    [[nodiscard]] TargetDescription const& description() const noexcept override
    {
        return _target->description();
    }
    [[nodiscard]] FrameRule frameRule() const noexcept override { return _target->frameRule(); }
    [[nodiscard]] StackRule stackRule() const noexcept override { return _target->stackRule(); }
    [[nodiscard]] uint64_t codeLimit() const noexcept override { return _target->codeLimit(); }
    [[nodiscard]] BranchTargetEnforcement branchTargets() const noexcept override
    {
        return _target->branchTargets();
    }
    [[nodiscard]] FeatureSet loweredFeatures() const noexcept override { return _target->loweredFeatures(); }
    [[nodiscard]] ConventionRow const& conventionRow(Convention convention) const override
    {
        return _target->conventionRow(convention);
    }
    [[nodiscard]] ConventionRow const& internalConventionRow(ContextReload reload) const noexcept override
    {
        return _target->internalConventionRow(reload);
    }
    [[nodiscard]] std::span<PhysicalRegister const> allocatable(
        RegisterClass registerClass) const noexcept override
    {
        return _target->allocatable(registerClass);
    }
    [[nodiscard]] RegisterSet discardedRegisters() const noexcept override
    {
        return _target->discardedRegisters();
    }
    [[nodiscard]] RegisterSet unallocatedClobbers() const noexcept override
    {
        return _target->unallocatedClobbers();
    }
    [[nodiscard]] std::span<OperandConstraint const> constraints(uint16_t machineOpcode) const override
    {
        return _target->constraints(machineOpcode);
    }
    [[nodiscard]] bool copiesRegister(uint16_t machineOpcode) const noexcept override
    {
        return _target->copiesRegister(machineOpcode);
    }
    [[nodiscard]] std::expected<MachineFunction, CompileError> select(
        intermediate::Function const& function, SelectionContext const& context) const override
    {
        return _target->select(function, context);
    }
    [[nodiscard]] std::expected<void, CompileError> encode(
        MachineFunction const& function,
        FrameLayout const& frame,
        ModuleLabels const& labels,
        CodeBuffer& buffer,
        intermediate::IInterruption const& interruption) const override
    {
        return _target->encode(function, frame, labels, buffer, interruption);
    }
    [[nodiscard]] std::expected<void, CompileError> emitEntryAdapter(binary::FuncType const& type,
                                                                     CodeBuffer& buffer) const override
    {
        return _target->emitEntryAdapter(type, buffer);
    }
    [[nodiscard]] uint64_t entryAdapterAreaBytes(binary::FuncType const& type) const override
    {
        return _target->entryAdapterAreaBytes(type);
    }
    void emitEntryTrampoline(CodeBuffer& buffer, CodeLabel trapExit) const override
    {
        _target->emitEntryTrampoline(buffer, trapExit);
    }

    void emitTypedEntry(binary::FuncType const& type, CodeBuffer& buffer, CodeLabel trapExit) const override
    {
        _target->emitTypedEntry(type, buffer, trapExit);
    }

    void emitHostAdapter(std::span<intermediate::Type const> parameters,
                         std::span<intermediate::Type const> results,
                         CodeBuffer& buffer,
                         CodeLabel label) const override
    {
        _target->emitHostAdapter(parameters, results, buffer, label);
    }

    [[nodiscard]] bool hasTypedEntry(binary::FuncType const& type) const override
    {
        return _target->hasTypedEntry(type);
    }

  private:
    ITarget const* _target;
};

} // namespace isoline::compiler::machine::testing
