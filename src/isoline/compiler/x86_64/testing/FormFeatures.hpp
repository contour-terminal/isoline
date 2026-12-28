// SPDX-License-Identifier: Apache-2.0
#pragma once

// Which CPU features an x86-64 instruction form needs, read from the tables that select it: the selection
// table's rows (Selection.def) and the shuffle patterns (ShufflePatterns.def), each with its Requires column.
// A test that runs the forms one by one (machine/testing/ExecuteOne.hpp) leaves out those the running CPU
// lacks: they would end the process with SIGILL, or run as another instruction (lzcnt as bsr).

#include <cstddef>
#include <cstdint>
#include <span>

#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/testing/FormFeatures.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>

namespace isoline::compiler::x86_64::testing
{

/// The CPU features @p form needs, as far as the tables name it: those every row that names it requires, a
/// selection row by its main or alternate form or by a step of its vector sequence, a shuffle pattern by its
/// form. A vector form's prefix may need more (VEX AVX, EVEX AVX-512): a row of steps names its forms under
/// facts of the encoding, which are not read here.
/// @param form The instruction form.
/// @return Its features; none for a form a baseline row names, or that no row does.
[[nodiscard]] inline machine::CpuFeatures featuresNeededBy(Mnemonic form)
{
    static auto const features = [] {
        auto common = machine::testing::CommonRequirements<Mnemonic, MnemonicCount> {};
        for (auto const& row: SelectionTable)
        {
            if (row.emitter.kind == EmitterKind::Steps)
            {
                common.add(row.emitter.form, row.requirement);
                common.add(row.emitter.alternate, row.requirement);
            }
            if (row.emitter.kind != EmitterKind::VectorSequence)
                continue;
            auto const& sequence = vectorSequenceRow(static_cast<VectorSequence>(row.emitter.parameter));
            for (auto const& step: std::span { sequence.steps }.first(sequence.count))
                if (step.kind == SequenceStepKind::Instruction)
                    if (auto const emitted = stepFormOf(step, row.emitter.encoding))
                        common.add(*emitted, row.requirement);
        }
        for (auto const& pattern: ShufflePatternTable)
            common.add(pattern.form, pattern.requirement);
        return common;
    }();
    return features.of(form);
}

} // namespace isoline::compiler::x86_64::testing
