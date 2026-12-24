// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <tuple>

#include <isoline/text/ModuleWriter.hpp>

namespace isoline::text::testing
{

/// Test-only access to what an InstructionPrinter does not tell its client. Not part of the public API.
struct InstructionPrinterAccess
{
    /// How many pieces of text @p printer offers to its output for one instruction, those the output's limit
    /// refuses included: what writing it costs, which the text or its refusal does not show.
    /// @param printer The printer.
    /// @param function As for InstructionPrinter::textOf().
    /// @param instruction As for InstructionPrinter::textOf().
    /// @return Their number; 0 where there is no such instruction.
    [[nodiscard]] static std::size_t offeredPieces(InstructionPrinter const& printer,
                                                   uint32_t function,
                                                   uint32_t instruction)
    {
        auto pieces = std::size_t { 0 };
        std::ignore = printer.textOf(function, instruction, pieces);
        return pieces;
    }
};

} // namespace isoline::text::testing
