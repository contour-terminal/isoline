// SPDX-License-Identifier: Apache-2.0
#include <isoline/runtime/Forwarders.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::runtime
{

namespace
{
    using binary::Opcode;

    /// The immediate of an Instruction that holds a table index.
    enum class TableOperand : uint8_t
    {
        A, ///< Instruction::a.
        B, ///< Instruction::b.
    };

    /// One row of TableWrites: an instruction that changes a table, and where it names the table.
    struct TableWriteRow
    {
        Opcode opcode;
        TableOperand operand;
    };

    /// Every instruction that changes a table once its module is instantiated (binary::Instruction's
    /// immediates: table.copy names its destination in a, table.init its table in b).
    constexpr auto TableWrites = std::to_array<TableWriteRow>({
        { .opcode = Opcode::TableSet, .operand = TableOperand::A },
        { .opcode = Opcode::TableGrow, .operand = TableOperand::A },
        { .opcode = Opcode::TableFill, .operand = TableOperand::A },
        { .opcode = Opcode::TableCopy, .operand = TableOperand::A },
        { .opcode = Opcode::TableInit, .operand = TableOperand::B },
    });

    /// The constants a forwarder names its element by: i32.const for a table of i32 addresses, i64.const
    /// for one of i64 addresses (validation checks which).
    constexpr auto ElementConstants = std::to_array<Opcode>({ Opcode::I32Const, Opcode::I64Const });

    /// The table @p instruction changes; none when it changes no table.
    [[nodiscard]] std::optional<uint32_t> writtenTable(binary::Instruction const& instruction) noexcept
    {
        auto const row = std::ranges::find(TableWrites, instruction.opcode, &TableWriteRow::opcode);
        if (row == TableWrites.end())
            return std::nullopt;
        return row->operand == TableOperand::A ? instruction.a : instruction.b;
    }
} // namespace

std::optional<Forwarder> forwarderOf(binary::Module const& module, uint32_t codeIndex) noexcept
{
    ISOLINE_PRECONDITION(codeIndex < module.code.size() && codeIndex < module.functions.size());
    auto const& function = module.code[codeIndex];
    auto const& body = function.body;
    auto const parameters = module.funcType(module.functions[codeIndex]).params.size();
    // local.get per parameter, the element's constant, call_indirect, end.
    if (function.localCount != 0 || body.size() != parameters + 3)
        return std::nullopt;
    auto const passesParameters =
        std::ranges::all_of(std::views::iota(std::size_t { 0 }, parameters), [&](std::size_t index) {
            return body[index].opcode == Opcode::LocalGet && body[index].a == index;
        });
    auto const& constant = body[parameters];
    auto const& call = body[parameters + 1];
    if (!passesParameters || !std::ranges::contains(ElementConstants, constant.opcode)
        || call.opcode != Opcode::CallIndirect || body[parameters + 2].opcode != Opcode::End)
        return std::nullopt;
    return Forwarder { .table = call.b, .element = constant.c, .typeIndex = call.a };
}

std::vector<uint32_t> writtenTables(binary::Module const& module)
{
    auto tables = std::vector<uint32_t> {};
    for (auto const& function: module.code)
        for (auto const& instruction: function.body)
            if (auto const table = writtenTable(instruction))
                tables.push_back(*table);
    std::ranges::sort(tables);
    auto const [first, last] = std::ranges::unique(tables);
    tables.erase(first, last);
    return tables;
}

} // namespace isoline::runtime
