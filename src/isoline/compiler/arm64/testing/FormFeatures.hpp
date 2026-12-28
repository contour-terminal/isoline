// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which CPU features an arm64 instruction form needs, read from the selection table: the only code that
// selects a form of an extension is a row whose Requires column names it (Selection.def). A test that runs
// the forms one by one (machine/testing/ExecuteOne.hpp) leaves out those the running CPU lacks, which would
// end the process with SIGILL.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/binary/MemoryAccess.hpp>
#include <isoline/compiler/arm64/Encoder.hpp>
#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/Selector.hpp>
#include <isoline/compiler/arm64/StepInterpreter.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/FormFeatures.hpp>

namespace isoline::compiler::arm64::testing
{

/// Every emission a steps selection row @p selection takes, in each form its form table gives it: an atomic's
/// every width and operation, a global's every type, a load's or a store's every form in each column, a
/// field's every form, a branch test's every form; not a VectorLoad's, whose steps are its shape's.
/// @return Its emissions.
[[nodiscard]] inline std::vector<Emission> emissionsOf(SelectionRow const& selection)
{
    auto const forms = selection.emitter.forms;
    auto emitters = std::vector { selection.emitter };
    if (forms == FormTable::GlobalLoad || forms == FormTable::GlobalStore)
    {
        emitters.clear();
        for (auto const type: { intermediate::Type::I32,
                                intermediate::Type::I64,
                                intermediate::Type::F32,
                                intermediate::Type::F64,
                                intermediate::Type::V128 })
        {
            auto const formsOfType = tableFormsOf(forms, {}, type);
            emitters.push_back(Emission { .form = formsOfType.form, .alternate = formsOfType.alternate });
        }
    }
    else if (forms == FormTable::Load || forms == FormTable::LoadRegisterOffset || forms == FormTable::Store
             || forms == FormTable::StoreRegisterOffset)
    {
        // A load's or a store's every form of its table, in each column an address takes.
        emitters.clear();
        for (auto const column: { AccessForm::Unscaled, AccessForm::Scaled, AccessForm::RegisterOffset })
        {
            for (auto const& entry: LoadFormTable)
                if (forms == FormTable::Load || forms == FormTable::LoadRegisterOffset)
                    emitters.push_back(Emission { .form = mnemonicOf(entry, column) });
            for (auto const& entry: StoreFormTable)
                if (forms == FormTable::Store || forms == FormTable::StoreRegisterOffset)
                    emitters.push_back(Emission { .form = mnemonicOf(entry, column) });
        }
    }
    else if (forms == FormTable::FieldLoad || forms == FormTable::FieldStore)
    {
        // A field's every form, unscaled and scaled; a V128 field's ldur q and ldr q.
        emitters.clear();
        for (auto const column: { AccessForm::Unscaled, AccessForm::Scaled })
        {
            if (forms == FormTable::FieldLoad)
                for (auto const& entry: LoadFormTable)
                    emitters.push_back(Emission { .form = mnemonicOf(entry, column) });
            else
                for (auto const& entry: StoreFormTable)
                    emitters.push_back(Emission { .form = mnemonicOf(entry, column) });
        }
        if (forms == FormTable::FieldLoad)
            for (auto const form: { Mnemonic::LdurQ, Mnemonic::LdrQ })
                emitters.push_back(Emission { .form = form });
    }
    else if (forms == FormTable::BitTestBranch || forms == FormTable::ZeroTestBranch)
    {
        // A branch test's every form the selector gives it (#541's L1): tbz and tbnz; cbz and cbnz at
        // either width.
        emitters.clear();
        auto const branchForms =
            forms == FormTable::BitTestBranch
                ? std::vector { Mnemonic::Tbz, Mnemonic::Tbnz }
                : std::vector { Mnemonic::CbzW, Mnemonic::CbzX, Mnemonic::CbnzW, Mnemonic::CbnzX };
        for (auto const form: branchForms)
            emitters.push_back(Emission { .form = form });
    }
    else if (forms != FormTable::None)
    {
        emitters.clear();
        for (auto const bytes: { 1U, 2U, 4U, 8U })
            for (auto const operation:
                 std::views::iota(uint64_t { std::to_underlying(binary::AtomicOperation::Add) },
                                  uint64_t { std::to_underlying(binary::AtomicOperation::Exchange) } + 1))
            {
                auto const immediates = std::to_array<uint64_t>({ 0, bytes, operation });
                auto const formsOfWidth = tableFormsOf(forms, immediates, intermediate::Type::I32);
                emitters.push_back(
                    Emission { .form = formsOfWidth.form, .alternate = formsOfWidth.alternate });
            }
    }
    return emitters;
}

/// The CPU features @p form needs: those every selection row it stands for requires. A row that names a main
/// form, or a table of them, requires its features for that form, not for the baseline instructions beside it
/// (the LSE rows' orn of an operand); a row that names none for each instruction of its steps (cnt).
/// @param form The instruction form.
/// @return Its features; none for a form a baseline row emits, or that no selection row does (a frame's).
[[nodiscard]] inline machine::CpuFeatures featuresNeededBy(Mnemonic form)
{
    static auto const features = [] {
        auto common = machine::testing::CommonRequirements<Mnemonic, MnemonicCount> {};
        for (auto const& row: SelectionTable)
        {
            if (row.emitter.kind != EmitterKind::Steps)
                continue;
            auto const isBaseline = row.requirement == machine::CpuFeatures {};
            for (auto const& emission: emissionsOf(row))
                for (auto const& step: stepRow(static_cast<StepRowId>(row.emitter.parameter)).used())
                    if (step.kind == machine::StepKind::Instruction
                        && (isBaseline || emission.form == Mnemonic::Brk
                            || step.form == machine::RowFormValue))
                        common.add(formOf(step, emission), row.requirement);
        }
        return common;
    }();
    return features.of(form);
}

} // namespace isoline::compiler::arm64::testing
