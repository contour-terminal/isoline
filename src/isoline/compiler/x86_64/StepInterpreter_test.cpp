// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/OperationMeanings.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Meanings.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/StepInterpreter.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace
{

using isoline::binary::FuncType;
using isoline::binary::Limits;
using isoline::binary::MemoryType;
using isoline::binary::testing::code;
using isoline::binary::testing::localGet;
using isoline::binary::testing::memoryAccess;
using isoline::compiler::SpectreGuard;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::WellFormedness;
using isoline::compiler::translation::testing::Bytes;
using isoline::compiler::translation::testing::ModuleBuilder;
using isoline::compiler::x86_64::SelectionRowId;
using isoline::compiler::x86_64::testing::MemoryMinimums;
using isoline::compiler::x86_64::testing::opcodeName;
using isoline::compiler::x86_64::testing::SelectionOptions;
using isoline::compiler::x86_64::testing::selectOf;

/// The text of @p name: v<number> for a virtual register, p<class>.<number> for a physical one.
std::string textOf(isoline::compiler::machine::RegisterName const& name)
{
    using isoline::compiler::machine::RegisterKind;
    switch (name.kind)
    {
        case RegisterKind::None: return "-";
        case RegisterKind::Virtual: return std::format("v{}", name.number);
        default: return std::format("p{}.{}", static_cast<int>(name.registerClass), name.number);
    }
}

/// The text of @p operand: a register with its role, an immediate, a memory operand with every field.
std::string textOf(MachineOperand const& operand)
{
    using namespace isoline::compiler::machine;
    if (auto const* reg = std::get_if<RegisterOperand>(&operand))
    {
        static constexpr auto Roles =
            std::to_array<std::string_view>({ "use", "def", "usedef", "early", "clobber" });
        return std::format("{}:{}", textOf(reg->name), Roles[static_cast<std::size_t>(reg->role)]);
    }
    if (auto const* value = std::get_if<Immediate>(&operand))
        return std::format("#{}", value->value);
    if (auto const* memory = std::get_if<MemoryOperand>(&operand))
        return std::format("[{}+{}*{}+{} x{} f{} m{} c{}]",
                           textOf(memory->base),
                           textOf(memory->index),
                           memory->scale,
                           memory->displacement,
                           static_cast<int>(memory->extension),
                           static_cast<int>(memory->faultMode),
                           memory->memory,
                           textOf(memory->countdown));
    if (auto const* constant = std::get_if<ConstantOperand>(&operand))
        return std::format("k{}.{}", static_cast<int>(constant->pool), constant->slot);
    if (auto const* label = std::get_if<LabelOperand>(&operand))
        return std::format("L{}", std::to_underlying(label->block));
    return "?";
}

/// Every instruction of @p function, block by block, one line each with its operands; then its constants
/// and its registers' constants.
std::string textOf(MachineFunction const& function)
{
    auto text = std::string {};
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
    {
        text += std::format("B{}:\n", block);
        for (auto const index: function.instructions(isoline::compiler::machine::BlockId { block }))
        {
            text += std::format("  {}", opcodeName(function.instruction(index).opcode));
            for (auto const& operand: function.operands(index))
                text += " " + textOf(operand);
            text += '\n';
        }
    }
    text += "constants:";
    for (auto const constant: function.constants())
        text += std::format(" {:#x}", constant);
    text += "\nregister constants:";
    for (auto const constant: function.registerConstants())
        text += std::format(" {:#x}", constant);
    text += '\n';
    return text;
}

/// Where an access's index comes from.
enum class IndexSource : uint8_t
{
    Parameter, ///< Parameter 0: its high half unknown.
    Sum,       ///< i32.add of parameters 0 and 1: a lea r32, its high half zero.
};

/// How a case's access is placed.
enum class Placement : uint8_t
{
    Straight, ///< In the function's body.
    InLoop,   ///< In a loop, after a br_if back to it: its trap sites store the step countdown.
};

/// How a case's memory is bounded.
enum class Bounds : uint8_t
{
    Explicit,   ///< Every access checked explicitly (checkMemory).
    GuardPages, ///< Guard pages past a 1 MiB reservation: the index alone checked (checkMemoryIndex).
};

/// One access whose guard a case selects.
struct AccessCase
{
    std::string_view name;   ///< What it is.
    SelectionRowId row;      ///< The guard row it selects.
    SpectreGuard spectre;    ///< The guard.
    IndexSource index;       ///< Where its index comes from.
    uint32_t offset;         ///< The access's static offset.
    Bounds bounds;           ///< How its memory is bounded.
    uint64_t minimumPages;   ///< The memory's declared minimum.
    MemoryMinimums minimums; ///< Whether selection is told it.
    Placement placement;     ///< Where the access sits.
};

/// The module of @p access: one function (param i32 i32) (result i32) loading at its index.
ModuleBuilder moduleOf(AccessCase const& access)
{
    auto const i32 = isoline::binary::I32;
    auto const index = access.index == IndexSource::Parameter
                           ? localGet(0)
                           : code({ localGet(0), localGet(1), { 0x6A } }); // i32.add
    auto const load = code({ index, memoryAccess(0x28, 2, access.offset) });
    auto const body =
        access.placement == Placement::Straight
            ? load
            : code({ { 0x03, 0x40 }, localGet(0), { 0x0D, 0x00 }, load, { 0x1A, 0x0B }, localGet(1) });
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { i32, i32 }, .results = { i32 } });
    builder.function(0, {}, body);
    builder.memory(MemoryType { .limits = Limits { .min = access.minimumPages,
                                                   .max = std::nullopt,
                                                   .addressType = isoline::binary::AddressType::I32 } });
    return builder;
}

/// The selection options of @p access.
SelectionOptions optionsOf(AccessCase const& access)
{
    auto options = SelectionOptions { .spectre = access.spectre, .minimums = access.minimums };
    if (access.bounds == Bounds::GuardPages)
        options.translation.guardLayout =
            isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20U,
                                             .guardBytes = uint64_t { 32 } << 20U };
    return options;
}

constexpr auto Big = uint64_t { 0x1'0000 }; ///< A minimum of 4 GiB: every offset's access within it.

/// Every access case.
std::vector<AccessCase> accessCases()
{
    using enum SelectionRowId;
    using enum IndexSource;
    using enum Placement;
    auto const on = SpectreGuard::Enabled;
    auto const off = SpectreGuard::Disabled;
    auto const declared = MemoryMinimums::Declared;
    auto const unknown = MemoryMinimums::Unknown;
    auto const guard = Bounds::GuardPages;
    auto const checked = Bounds::Explicit;
    return {
        // clang-format off
        { "index on unknown 0",        CheckMemoryIndex, on,  Parameter, 0, guard, 1, declared, Straight },
        { "index on unknown 16",       CheckMemoryIndex, on,  Parameter, 16, guard, 1, declared, Straight },
        { "index on zero 0",           CheckMemoryIndex, on,  Sum,       0, guard, 1, declared, Straight },
        { "index on zero 16",          CheckMemoryIndex, on,  Sum,       16, guard, 1, declared, Straight },
        { "index off unknown 0",       CheckMemoryIndex, off, Parameter, 0, guard, 1, declared, Straight },
        { "index off unknown 16",      CheckMemoryIndex, off, Parameter, 16, guard, 1, declared, Straight },
        { "index off zero 0",          CheckMemoryIndex, off, Sum,       0, guard, 1, declared, Straight },
        { "index off zero 16",         CheckMemoryIndex, off, Sum,       16, guard, 1, declared, Straight },
        { "index on in loop",          CheckMemoryIndex, on,  Parameter, 16, guard, 1, declared, InLoop },
        { "clamp on 0",                CheckMemory,      on,  Parameter, 0,           checked, Big, declared, Straight },
        { "clamp on 16",               CheckMemory,      on,  Parameter, 16,          checked, Big, declared, Straight },
        { "clamp on 7fffffff",         CheckMemory,      on,  Parameter, 0x7FFF'FFFF, checked, Big, declared, Straight },
        { "clamp on 80000000",         CheckMemory,      on,  Parameter, 0x8000'0000, checked, Big, declared, Straight },
        { "clamp off 0",               CheckMemory,      off, Parameter, 0,           checked, Big, declared, Straight },
        { "clamp off 16",              CheckMemory,      off, Parameter, 16,          checked, Big, declared, Straight },
        { "clamp off 7fffffff",        CheckMemory,      off, Parameter, 0x7FFF'FFFF, checked, Big, declared, Straight },
        { "clamp off 80000000",        CheckMemory,      off, Parameter, 0x8000'0000, checked, Big, declared, Straight },
        { "clamp on zero 16",          CheckMemory,      on,  Sum,       16,          checked, Big, declared, Straight },
        { "clamp on in loop",          CheckMemory,      on,  Parameter, 16,          checked, Big, declared, InLoop },
        { "pointer on 0",              CheckMemory,      on,  Parameter, 0,           checked, 1, unknown, Straight },
        { "pointer on 16",             CheckMemory,      on,  Parameter, 16,          checked, 1, unknown, Straight },
        { "pointer on 7fffffff",       CheckMemory,      on,  Parameter, 0x7FFF'FFFF, checked, 1, unknown, Straight },
        { "pointer on 80000000",       CheckMemory,      on,  Parameter, 0x8000'0000, checked, 1, unknown, Straight },
        { "pointer off 0",             CheckMemory,      off, Parameter, 0,           checked, 1, unknown, Straight },
        { "pointer off 16",            CheckMemory,      off, Parameter, 16,          checked, 1, unknown, Straight },
        { "pointer off 7fffffff",      CheckMemory,      off, Parameter, 0x7FFF'FFFF, checked, 1, unknown, Straight },
        { "pointer off 80000000",      CheckMemory,      off, Parameter, 0x8000'0000, checked, 1, unknown, Straight },
        { "pointer on zero 16",        CheckMemory,      on,  Sum,       16,          checked, 1, unknown, Straight },
        { "pointer on in loop",        CheckMemory,      on,  Parameter, 16,          checked, 1, unknown, InLoop },
        // clang-format on
    };
}

/// One case's function as the C++ emitters the steps replaced selected it: captured from the tree before
/// the change (b8658a083's emitters, Tasks 1 to 3 on top), by textOf().
struct OldEmission
{
    std::string_view name; ///< The case's.
    std::string_view text; ///< textOf() of its selected function.
};

/// What the old emitters selected for every case (accessCases(), and i32.add and i64.add of two parameters).
constexpr auto OldEmissions = std::to_array<OldEmission>({
    { "index on unknown 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Cmp64RR v6:use v5:use
  trap-if #3 #4
  Cmovcc64RM #3 v6:usedef k0.0
  Mov32RM v7:def [v4+v6*1+0 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "index on unknown 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Cmp64RR v6:use v5:use
  trap-if #3 #4
  Cmovcc64RM #3 v6:usedef k0.0
  Mov32RM v7:def [v4+v6*1+16 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "index on zero 0",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea32RM v6:def [v0+v1*1+0 x0 f0 m0 c-]
  Mov64RR v7:def v6:use
  Cmp64RR v7:use v5:use
  trap-if #3 #4
  Cmovcc64RM #3 v7:usedef k0.0
  Mov32RM v8:def [v4+v7*1+0 x0 f1 m0 c-]
  return v8:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "index on zero 16",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea32RM v6:def [v0+v1*1+0 x0 f0 m0 c-]
  Mov64RR v7:def v6:use
  Cmp64RR v7:use v5:use
  trap-if #3 #4
  Cmovcc64RM #3 v7:usedef k0.0
  Mov32RM v8:def [v4+v7*1+16 x0 f1 m0 c-]
  return v8:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "index off unknown 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Cmp64RR v6:use v5:use
  trap-if #3 #4
  Mov32RM v7:def [v4+v6*1+0 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "index off unknown 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Cmp64RR v6:use v5:use
  trap-if #3 #4
  Mov32RM v7:def [v4+v6*1+16 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "index off zero 0",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea32RM v6:def [v0+v1*1+0 x0 f0 m0 c-]
  Cmp64RR v6:use v5:use
  trap-if #3 #4
  Mov32RM v7:def [v4+v6*1+0 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "index off zero 16",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea32RM v6:def [v0+v1*1+0 x0 f0 m0 c-]
  Cmp64RR v6:use v5:use
  trap-if #3 #4
  Mov32RM v7:def [v4+v6*1+16 x0 f1 m0 c-]
  return v7:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "index on in loop",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  branch v0:use L3 L4
B3:
  Mov64RM v11:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v12:def v6:use
  poll v12:usedef v11:use #1 ?
  Jmp L2
B4:
  Mov32RR v9:def v0:use
  Cmp64RR v9:use v8:use
  trap-if #3 #4 v6:use
  Cmovcc64RM #3 v9:usedef k0.0
  Mov32RM v10:def [v7+v9*1+16 x0 f1 m0 cv6]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v6:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v1:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "clamp on 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "clamp on 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v0:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "clamp on 7fffffff",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v0:use
  Lea64RM v8:def [v7+-*1+2147483647 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "clamp on 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Mov32RI v9:def #2147483648
  Add64RR v8:usedef v9:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v10:def [v4+v8*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants: 0x80000000
)text" },
    { "clamp off 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "clamp off 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v0:use
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "clamp off 7fffffff",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v0:use
  Lea64RM v8:def [v7+-*1+2147483647 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "clamp off 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Mov32RR v7:def v0:use
  Mov64RR v8:def v7:use
  Mov32RI v9:def #2147483648
  Add64RR v8:usedef v9:use
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Mov32RM v10:def [v4+v8*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants:
register constants: 0x80000000
)text" },
    { "clamp on zero 16",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea64RM v6:def [v5+-*1+-4 x0 f0 m0 c-]
  Lea32RM v7:def [v0+v1*1+0 x0 f0 m0 c-]
  Lea64RM v8:def [v7+-*1+16 x0 f0 m0 c-]
  Cmp64RR v8:use v6:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v4+v8*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "clamp on in loop",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  branch v0:use L3 L4
B3:
  Mov64RM v13:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v14:def v6:use
  poll v14:usedef v13:use #1 ?
  Jmp L2
B4:
  Mov32RR v9:def v0:use
  Lea64RM v10:def [v9+-*1+16 x0 f0 m0 c-]
  Lea64RM v11:def [v8+-*1+-4 x0 f0 m0 c-]
  Cmp64RR v10:use v11:use
  trap-if #7 #4 v6:use
  Cmovcc64RM #7 v10:usedef k0.0
  Mov32RM v12:def [v7+v10*1+0 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v6:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v1:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "pointer on 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Lea64RM v7:def [v6+-*1+4 x0 f0 m0 c-]
  Lea64RM v8:def [v4+v6*1+0 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "pointer on 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Lea64RM v7:def [v6+-*1+20 x0 f0 m0 c-]
  Lea64RM v8:def [v4+v6*1+16 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "pointer on 7fffffff",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Mov32RI v8:def #2147483651
  Add64RR v7:usedef v8:use
  Lea64RM v9:def [v4+v6*1+2147483647 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v9:usedef k0.0
  Mov32RM v10:def [v9+-*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants: 0x80000003
)text" },
    { "pointer on 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Mov32RI v8:def #2147483652
  Add64RR v7:usedef v8:use
  Mov64RR v9:def v4:use
  Add64RR v9:usedef v6:use
  Mov32RI v10:def #2147483648
  Add64RR v9:usedef v10:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v9:usedef k0.0
  Mov32RM v11:def [v9+-*1+0 x0 f0 m0 c-]
  return v11:use #0 #0 #0 #0
constants: 0x0
register constants: 0x80000004 0x80000000
)text" },
    { "pointer off 0",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Lea64RM v7:def [v6+-*1+4 x0 f0 m0 c-]
  Lea64RM v8:def [v4+v6*1+0 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Mov32RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "pointer off 16",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Lea64RM v7:def [v6+-*1+20 x0 f0 m0 c-]
  Lea64RM v8:def [v4+v6*1+16 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Mov32RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "pointer off 7fffffff",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Mov32RI v8:def #2147483651
  Add64RR v7:usedef v8:use
  Lea64RM v9:def [v4+v6*1+2147483647 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Mov32RM v10:def [v9+-*1+0 x0 f0 m0 c-]
  return v10:use #0 #0 #0 #0
constants:
register constants: 0x80000003
)text" },
    { "pointer off 80000000",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RR v6:def v0:use
  Mov64RR v7:def v6:use
  Mov32RI v8:def #2147483652
  Add64RR v7:usedef v8:use
  Mov64RR v9:def v4:use
  Add64RR v9:usedef v6:use
  Mov32RI v10:def #2147483648
  Add64RR v9:usedef v10:use
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Mov32RM v11:def [v9+-*1+0 x0 f0 m0 c-]
  return v11:use #0 #0 #0 #0
constants:
register constants: 0x80000004 0x80000000
)text" },
    { "pointer on zero 16",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Lea32RM v6:def [v0+v1*1+0 x0 f0 m0 c-]
  Lea64RM v7:def [v6+-*1+20 x0 f0 m0 c-]
  Lea64RM v8:def [v4+v6*1+16 x0 f0 m0 c-]
  Cmp64RR v7:use v5:use
  trap-if #7 #4
  Cmovcc64RM #7 v8:usedef k0.0
  Mov32RM v9:def [v8+-*1+0 x0 f0 m0 c-]
  return v9:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "pointer on in loop",
      R"text(B0:
  entry #1 #1 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Jmp L2
B2:
  branch v0:use L3 L4
B3:
  Mov64RM v13:def [p0.15+-*1+0 x0 f0 m0 c-]
  Mov64RR v14:def v6:use
  poll v14:usedef v13:use #1 ?
  Jmp L2
B4:
  Mov32RR v9:def v0:use
  Lea64RM v10:def [v9+-*1+20 x0 f0 m0 c-]
  Lea64RM v11:def [v7+v9*1+16 x0 f0 m0 c-]
  Cmp64RR v10:use v8:use
  trap-if #7 #4 v6:use
  Cmovcc64RM #7 v11:usedef k0.0
  Mov32RM v12:def [v11+-*1+0 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v6:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #5
  return v1:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "add i32",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v3:def [v0+v1*1+0 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "add i64",
      R"text(B0:
  entry #1 #2 #5
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea64RM v3:def [v0+v1*1+0 x0 f0 m0 c-]
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
});

/// The old emitters' function of the case @p name.
std::string_view oldEmissionOf(std::string_view name)
{
    auto const row = std::ranges::find(OldEmissions, name, &OldEmission::name);
    REQUIRE(row != OldEmissions.end());
    return row->text;
}

// --- Meanings
// ------------------------------------------------------------------------------------------------

using isoline::compiler::machine::BitVector;
using isoline::compiler::x86_64::Flag;
using isoline::compiler::x86_64::flagVariableOf;
using isoline::compiler::x86_64::instructionVariableOf;
using isoline::compiler::x86_64::Mnemonic;

/// Enough variables for an instruction's operands and flags, and an operation's operands and immediates.
using Variables = std::array<BitVector, 64>;

/// The @p width-bit value @p bits.
constexpr BitVector bitsOf(uint64_t bits, uint8_t width = 64)
{
    return BitVector { .low = bits, .width = width };
}

/// The machine state a composition of instruction meanings runs on: registers by slot, and the flags.
struct MeaningState
{
    std::map<int, BitVector> slots;    ///< Each slot's value, by its slot's number.
    std::array<BitVector, 5> flags {}; ///< By Flag.
};

/// Runs @p mnemonic's meaning on @p sources, its explicit operands' values in its encoding row's order:
/// writes its result to @p destination's slot of @p state and its flags to @p state's.
void runMeaning(Mnemonic mnemonic,
                std::span<BitVector const> sources,
                int destination,
                MeaningState& state,
                std::span<uint8_t const> memory = {})
{
    auto const meaning = isoline::compiler::x86_64::meaningOf(mnemonic);
    REQUIRE(meaning.has_value());
    auto variables = Variables {};
    for (auto const position: std::views::iota(std::size_t { 0 }, sources.size()))
        variables[instructionVariableOf(static_cast<unsigned>(position))] = sources[position];
    for (auto const flag: std::views::iota(0U, 5U))
        variables[flagVariableOf(static_cast<Flag>(flag))] = state.flags[flag];
    if (meaning->result)
        state.slots[destination] =
            isoline::compiler::machine::evaluate(meaning->nodes, *meaning->result, variables, memory);
    for (auto const flag: std::views::iota(0U, 4U))
        if (auto const node = meaning->flags[flag])
            state.flags[flag] =
                isoline::compiler::machine::evaluate(meaning->nodes, *node, variables, memory);
}

/// splitmix64's next value of @p state.
uint64_t splitMix(uint64_t& state)
{
    state += 0x9E37'79B9'7F4A'7C15U;
    auto mixed = state;
    mixed = (mixed ^ (mixed >> 30U)) * 0xBF58'476D'1CE4'E5B9U;
    mixed = (mixed ^ (mixed >> 27U)) * 0x94D0'49BB'1331'11EBU;
    return mixed ^ (mixed >> 31U);
}

} // namespace

TEST_CASE("X86_64Steps.rowsAreWellFormed")
{
    // Checked at build time (StepInterpreter.hpp's static_assert); here row by row, so a failure names one.
    STATIC_REQUIRE(isoline::compiler::x86_64::stepRowsAreWellFormed());
    for (auto const& row: isoline::compiler::x86_64::StepRowTable)
    {
        INFO(row.name);
        CHECK(isoline::compiler::machine::isWellFormed(row.steps) == WellFormedness::Ok);
    }
}

TEST_CASE("X86_64Steps.addEmitsTheOldLea")
{
    // i32.add and i64.add of two registers: one lea of the width, its result a register of its own.
    for (auto const type: { isoline::binary::I32, isoline::binary::I64 })
    {
        auto const isI32 = type == isoline::binary::I32;
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { type, type }, .results = { type } });
        builder.function(
            0, {}, code({ localGet(0), localGet(1), { isI32 ? uint8_t { 0x6A } : uint8_t { 0x7C } } }));
        auto const selected = selectOf(builder);
        CHECK(selected->statistics.hitsOf(isI32 ? SelectionRowId::I32Add : SelectionRowId::I64Add) == 1);
        CHECK(textOf(*selected->function) == oldEmissionOf(isI32 ? "add i32" : "add i64"));
    }
}

TEST_CASE("X86_64Steps.guardsEmitTheOldCode")
{
    // checkMemoryIndex under SpectreGuard on and off, its index's high half zero or unknown; checkMemory of a
    // 32-bit memory, index-clamped or pointer-clamped, at offsets 0 (a copy), 16 (a lea), 0x7FFF'FFFF (the
    // last that fits a displacement, its end past it) and 0x8000'0000 (mov, mov imm and add): each function
    // as the C++ emitters selected it, register for register, role for role.
    for (auto const& access: accessCases())
    {
        INFO(access.name);
        auto const selected = selectOf(moduleOf(access), optionsOf(access));
        CHECK(selected->statistics.hitsOf(access.row) == 1);
        CHECK(textOf(*selected->function) == oldEmissionOf(access.name));
    }
}

TEST_CASE("X86_64Steps.trapSitesStoreTheCountdown")
{
    // A converted guard's trap is a trap site (Writer::emitTrap()), not a plain TrapIf: in a loop, where the
    // block names the step countdown, its TrapIf carries the countdown as one more use.
    for (auto const& access: accessCases())
    {
        if (access.placement != Placement::InLoop)
            continue;
        INFO(access.name);
        auto const selected = selectOf(moduleOf(access), optionsOf(access));
        auto const& function = *selected->function;
        auto trapSites = 0;
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            if (opcodeName(function.instruction(index).opcode) != "trap-if")
                continue;
            ++trapSites;
            CHECK(function.operands(index).size() == 3);
        }
        CHECK(trapSites == 1);
    }
}

TEST_CASE("X86_64Steps.factsAreReadBeforeTheFirstStep")
{
    // A step that writes an operand does not change what a later step of the row tests: the facts are the
    // instruction's, read before the first step. Here the add zeroes operand 0's high half, but the facts
    // said unknown, so the copy is the unless-HighHalfZero step's mov, not the when step's lea.
    using namespace isoline::compiler::x86_64::rowSteps;
    using enum isoline::compiler::machine::Slot;
    using isoline::compiler::x86_64::Mnemonic;
    static constexpr auto Row = std::to_array<Step>({
        instruction(Mnemonic::Add32RR, { useDef(Operand0), use(Operand1) }),
        instruction(Mnemonic::Lea64RM,
                    { def(Result), memory(Operand0, None, 1, NoDisplacement) },
                    Facts { Fact::HighHalfZero }),
        instruction(Mnemonic::Mov64RR, { def(Result), use(Operand0) }, {}, Facts { Fact::HighHalfZero }),
    });
    STATIC_REQUIRE(isoline::compiler::machine::isWellFormed(Row) == WellFormedness::Ok);
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const writer = isoline::compiler::x86_64::Writer { function, block };
    auto const operands = std::array { writer.general(), writer.general() };
    auto const bindings = isoline::compiler::x86_64::emitSteps(
        writer, Row, isoline::compiler::x86_64::StepInputs { .facts = {}, .operands = operands });
    CHECK(writer.highHalfOf(operands[0]) == isoline::compiler::x86_64::HighHalf::Zero);
    auto const names = isoline::compiler::x86_64::testing::namesOf(function, block);
    CHECK(names == std::vector<std::string_view> { "Add32RR", "Mov64RR" });
    REQUIRE(bindings.registers[std::to_underlying(Result)].has_value());
    CHECK_FALSE(bindings.address.has_value());
}

TEST_CASE("X86_64Steps.i8x16NeSequencesHaveItsMeaning")
{
    // i8x16.ne's three x86-64 sequences, legacy SSE, VEX and AVX-512, each step's instruction meaning run in
    // order on 32 vector pairs (half of them differing in a few bytes only): each leaves meaningOf(I8x16Ne)'s
    // value in the result.
    using isoline::compiler::x86_64::SequenceSlot;
    using isoline::compiler::x86_64::VectorEncoding;
    using isoline::compiler::x86_64::VectorSequence;
    struct Sequence
    {
        std::string_view name;
        VectorSequence sequence;
        VectorEncoding encoding;
    };
    auto const operation =
        isoline::compiler::intermediate::meaningOf(isoline::compiler::intermediate::Operation::I8x16Ne);
    REQUIRE(operation.has_value());
    for (auto const& [name, sequence, encoding]: std::to_array<Sequence>({
             { "legacy", VectorSequence::NotEqualBytes, VectorEncoding::Legacy },
             { "vex", VectorSequence::NotEqualBytes, VectorEncoding::Vex },
             { "avx-512", VectorSequence::NotEqualBytesAvx512, VectorEncoding::Evex },
         }))
    {
        INFO(name);
        auto const& row = isoline::compiler::x86_64::VectorSequenceTable[std::to_underlying(sequence)];
        auto state = uint64_t { 528 };
        for (auto const vector: std::views::iota(0U, 32U))
        {
            auto const lhs = std::array { splitMix(state), splitMix(state) };
            auto const mask = std::array { splitMix(state), splitMix(state) };
            auto const rhs = vector % 2 == 0 ? std::array { splitMix(state), splitMix(state) }
                                             : std::array { lhs[0] ^ (mask[0] & 0x00FF'0000'FF00'00FFU),
                                                            lhs[1] ^ (mask[1] & 0xFF00'00FF'0000'FF00U) };
            auto machine = MeaningState {};
            machine.slots[std::to_underlying(SequenceSlot::Operand0)] = { .low = lhs[0],
                                                                          .high = lhs[1],
                                                                          .width = 128 };
            machine.slots[std::to_underlying(SequenceSlot::Operand1)] = { .low = rhs[0],
                                                                          .high = rhs[1],
                                                                          .width = 128 };
            for (auto const& step: std::span(row.steps).first(row.count))
            {
                // VEX takes each legacy form's VEX form; AVX-512 names VEX and EVEX forms itself.
                auto const form = encoding == VectorEncoding::Vex
                                      ? *isoline::compiler::x86_64::vexFormOf(step.form)
                                      : step.form;
                auto const slots = isoline::compiler::x86_64::encodingRow(form).slots;
                auto const explicitCount =
                    static_cast<std::size_t>(std::ranges::count_if(slots, [](auto const& slot) {
                        return slot.placement == isoline::compiler::x86_64::Placement::Explicit;
                    }));
                auto const operands = std::span(step.operands).first(step.count);
                // A two-address form takes its destination's first source in place: the sequence names the
                // destination first, then the sources in the form's order. A three-address form's destination
                // is its first operand, which it only writes.
                auto const sources = explicitCount < operands.size() ? operands.subspan(1) : operands;
                auto values = std::vector<BitVector> {};
                for (auto const position: std::views::iota(std::size_t { 0 }, sources.size()))
                {
                    auto const& operand = sources[position];
                    if (slots[position].role == isoline::compiler::machine::OperandRole::Def)
                        values.push_back(bitsOf(0, 128));
                    else if (operand.slot == SequenceSlot::Immediate)
                        values.push_back(bitsOf(static_cast<uint64_t>(operand.value)));
                    else
                        values.push_back(machine.slots.at(std::to_underlying(operand.slot)));
                }
                runMeaning(form, values, std::to_underlying(operands[0].slot), machine);
            }
            auto variables = Variables {};
            variables[isoline::compiler::intermediate::operationVariableOf(0)] =
                machine.slots.at(std::to_underlying(SequenceSlot::Operand0));
            variables[isoline::compiler::intermediate::operationVariableOf(1)] =
                machine.slots.at(std::to_underlying(SequenceSlot::Operand1));
            CHECK(machine.slots.at(std::to_underlying(SequenceSlot::Result))
                  == isoline::compiler::machine::evaluate(operation->nodes, operation->result, variables));
        }
    }
}

TEST_CASE("X86_64Steps.rowsComputeTheirOperationsMeaning")
{
    // The steps of AddRegisters32 and CheckMemoryIndex, each instruction's meaning run in order under every
    // combination of the row's facts: the result (and the trap) meaningOf() their operation gives, on edge
    // values. A Trap step traps where its condition holds of the flags; a clamp's 0 is read from memory.
    using isoline::compiler::intermediate::ImmediateField;
    using isoline::compiler::intermediate::Operation;
    using isoline::compiler::intermediate::operationVariableOf;
    using isoline::compiler::machine::Slot;
    using isoline::compiler::machine::StepKind;
    using isoline::compiler::x86_64::StepRowId;
    auto const zeros = std::array<uint8_t, 8> {};
    /// What a row's steps leave: the result's value, or the trap they took.
    struct Outcome
    {
        BitVector result;
        bool trapped = false;
    };
    auto const run = [&](StepRowId rowId,
                         isoline::compiler::machine::Facts facts,
                         std::span<uint64_t const> operands,
                         uint64_t offset) {
        auto machine = MeaningState {};
        for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()))
            machine.slots[static_cast<int>(std::to_underlying(Slot::Operand0) + position)] =
                bitsOf(operands[position]);
        auto outcome = Outcome {};
        auto const addressOf = [&](isoline::compiler::machine::StepOperand const& operand) {
            auto const index =
                static_cast<Slot>(operand.b) == Slot::None ? 0 : machine.slots.at(operand.b).low;
            auto const displacement =
                isoline::compiler::x86_64::rowSteps::displacementOfValue(operand.value).source == 0 ? 0
                                                                                                    : offset;
            return bitsOf(machine.slots.at(operand.a).low
                          + (index * isoline::compiler::x86_64::rowSteps::scaleOf(operand.value))
                          + displacement);
        };
        for (auto const& step: isoline::compiler::x86_64::stepsOf(rowId))
        {
            if (!isoline::compiler::machine::appliesUnder(step, facts))
                continue;
            auto const operands = std::span(step.operands).first(step.count);
            switch (step.kind)
            {
                case StepKind::Instruction: {
                    auto values = std::vector<BitVector> {};
                    for (auto const& operand: operands)
                        switch (operand.slot)
                        {
                            case Slot::Memory: values.push_back(addressOf(operand)); break;
                            case Slot::Condition:
                                values.push_back(bitsOf(static_cast<uint64_t>(operand.value), 8));
                                break;
                            case Slot::ClampZero: values.push_back(bitsOf(0)); break;
                            default:
                                values.push_back(operand.role == isoline::compiler::machine::Role::Def
                                                     ? bitsOf(0)
                                                     : machine.slots.at(std::to_underlying(operand.slot)));
                        }
                    runMeaning(static_cast<Mnemonic>(step.form),
                               values,
                               std::to_underlying(operands[0].slot == Slot::Condition ? operands[1].slot
                                                                                      : operands[0].slot),
                               machine,
                               zeros);
                    break;
                }
                case StepKind::Trap: {
                    // The trap's condition, as cmovcc's meaning reads it: the trap taken where it selects 1.
                    auto probe = machine;
                    auto const values = std::array { bitsOf(static_cast<uint64_t>(operands[0].value), 8),
                                                     bitsOf(0),
                                                     bitsOf(1) };
                    runMeaning(Mnemonic::Cmovcc64RR, values, -1, probe);
                    outcome.trapped = outcome.trapped || probe.slots.at(-1).low == 1;
                    break;
                }
                case StepKind::Derive:
                    REQUIRE(static_cast<isoline::compiler::x86_64::StepProvider>(step.derive)
                            == isoline::compiler::x86_64::StepProvider::ZeroExtended);
                    machine.slots[std::to_underlying(operands[0].slot)] =
                        bitsOf(machine.slots.at(std::to_underlying(operands[1].slot)).low & 0xFFFF'FFFFU);
                    break;
                case StepKind::Bind: outcome.result = addressOf(operands[1]); break;
                default: FAIL("a step kind these rows do not use");
            }
        }
        if (!outcome.trapped && outcome.result.width == 0)
            outcome.result = machine.slots.at(std::to_underlying(Slot::Result));
        return outcome;
    };
    auto const edges = std::to_array<uint64_t>({ 0,
                                                 1,
                                                 0xFFFF'FFFF,
                                                 0x8000'0000,
                                                 0x7FFF'FFFF,
                                                 0xFFFF'FFFF'0000'0010U,
                                                 0x1'0000'0000U,
                                                 0xFFFF'FFFF'FFFF'FFFFU });
    SECTION("i32.add")
    {
        auto const operation = isoline::compiler::intermediate::meaningOf(Operation::I32Add);
        REQUIRE(operation.has_value());
        for (auto const lhs: edges)
            for (auto const rhs: edges)
            {
                auto variables = Variables {};
                variables[operationVariableOf(0)] = bitsOf(lhs);
                variables[operationVariableOf(1)] = bitsOf(rhs);
                auto const operands = std::array { lhs, rhs };
                auto const outcome = run(StepRowId::AddRegisters32, {}, operands, 0);
                auto const expected =
                    isoline::compiler::machine::evaluate(operation->nodes, operation->result, variables);
                // lea r32 leaves the sum in the low half and zeroes the high one.
                CHECK(outcome.result == bitsOf(expected.low));
            }
    }
    SECTION("checkMemoryIndex")
    {
        using isoline::compiler::machine::Fact;
        using isoline::compiler::machine::Facts;
        auto const operation = isoline::compiler::intermediate::meaningOf(Operation::CheckMemoryIndex);
        REQUIRE(operation.has_value());
        REQUIRE(operation->trapsWhen.has_value());
        constexpr auto Base = uint64_t { 0x10'0000 };
        for (auto const facts:
             { Facts {}, Facts { Fact::SpectreGuard }, Facts { Fact::SpectreGuard, Fact::HighHalfZero } })
            for (auto const index: edges)
                for (auto const bound: { uint64_t { 0 },
                                         uint64_t { 1 },
                                         uint64_t { 0x1'0000 },
                                         uint64_t { 0x8000'0000 },
                                         uint64_t { 0x1'0000'0000 } })
                    for (auto const offset: { uint64_t { 0 }, uint64_t { 16 } })
                    {
                        // HighHalfZero is a fact of a register whose high half is zero.
                        if (facts.contains(Fact::HighHalfZero) && (index >> 32U) != 0)
                            continue;
                        INFO("facts " << facts.bits() << " index " << index << " bound " << bound
                                      << " offset " << offset);
                        auto variables = Variables {};
                        variables[operationVariableOf(0)] = bitsOf(index);
                        variables[operationVariableOf(1)] = bitsOf(Base);
                        variables[operationVariableOf(2)] = bitsOf(bound);
                        variables[operationVariableOf(ImmediateField::Offset)] = bitsOf(offset);
                        auto const operands = std::array { index, Base, bound };
                        auto const outcome = run(StepRowId::CheckMemoryIndex, facts, operands, offset);
                        auto const traps = isoline::compiler::machine::evaluate(
                                               operation->nodes, *operation->trapsWhen, variables)
                                               .low
                                           == 1;
                        CHECK(outcome.trapped == traps);
                        if (!traps)
                            CHECK(outcome.result
                                  == isoline::compiler::machine::evaluate(
                                      operation->nodes, operation->result, variables));
                        else if (facts.contains(Fact::SpectreGuard))
                            CHECK(outcome.result
                                  == bitsOf(Base + offset)); // the clamped index: base + offset
                    }
    }
}
