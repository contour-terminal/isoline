// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/translation/VectorTranslation.hpp>

#include <core/Assert.hpp>

#include <isoline/compiler/translation/RelaxedTranslation.hpp>

namespace isoline::compiler::translation
{

namespace
{
    using intermediate::Operation;

    /// One hand-written vector operation and the form that emits it.
    struct VectorFormRow
    {
        Operation operation; ///< The operation of intermediate::vectorOperationOf().
        VectorForm form;     ///< How translation emits it.
    };

    /// The vector operations of an instruction with an immediate, each with its form; every other vector
    /// operation is VectorForm::Operation.
    constexpr auto VectorFormTable = std::to_array<VectorFormRow>({
        { Operation::Store, VectorForm::Store },
        { Operation::V128Const, VectorForm::Constant },
        { Operation::Shuffle, VectorForm::Shuffle },
        { Operation::ExtractLane, VectorForm::ExtractLane },
        { Operation::ReplaceLane, VectorForm::ReplaceLane },
        { Operation::LoadVector, VectorForm::Load },
        { Operation::LoadLane, VectorForm::LoadLane },
        { Operation::StoreLane, VectorForm::StoreLane },
    });

    static_assert(intermediate::isInOperationOrder(VectorFormTable, &VectorFormRow::operation),
                  "VectorFormTable must name each operation once, in Operation order");

    /// The form of vector operation @p operation.
    [[nodiscard]] VectorForm formOf(Operation operation) noexcept
    {
        auto const found = std::ranges::find(VectorFormTable, operation, &VectorFormRow::operation);
        return found == VectorFormTable.end() ? VectorForm::Operation : found->form;
    }
} // namespace

std::optional<VectorInstruction> vectorInstructionOf(binary::Opcode opcode,
                                                     runtime::ExecutionMode mode) noexcept
{
    auto const own = intermediate::vectorOperationOf(opcode);
    if (!own)
        return std::nullopt;
    auto instruction = VectorInstruction { .form = formOf(*own),
                                           .operation = relaxedOperationOf(opcode, mode).value_or(*own),
                                           .canonicalized = std::nullopt };
    if (mode == runtime::ExecutionMode::Deterministic)
        instruction.canonicalized = vectorNanLanesOf(instruction.operation);
    if (auto const lane = laneInstructionOf(opcode))
    {
        instruction.size = lane->size;
        instruction.extension = lane->extension;
    }
    if (auto const* access = binary::memoryAccessOf(opcode))
    {
        instruction.size = access->width;
        instruction.load = vectorLoadOf(*access).value_or(intermediate::VectorLoad::Plain);
    }
    return instruction;
}

} // namespace isoline::compiler::translation
