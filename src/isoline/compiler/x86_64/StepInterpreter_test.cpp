// SPDX-License-Identifier: Apache-2.0
#include <core/Environment.hpp>
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/testing/GuardEdges.hpp>
#include <isoline/compiler/intermediate/testing/GuardMeanings.hpp>
#include <isoline/compiler/intermediate/testing/OperationMeanings.hpp>
#include <isoline/compiler/intermediate/testing/SimdMeanings.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Steps.hpp>
#include <isoline/compiler/translation/testing/OpcodeSamples.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Selector.hpp>
#include <isoline/compiler/x86_64/ShufflePatterns.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/StepInterpreter.hpp>
#include <isoline/compiler/x86_64/VectorSequences.hpp>
#include <isoline/compiler/x86_64/testing/Evaluator.hpp>
#include <isoline/compiler/x86_64/testing/Meanings.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/compiler/x86_64/testing/StepGuards.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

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
    /// Its memory's address type: an I64 memory's index and parameters are i64s.
    isoline::binary::AddressType address = isoline::binary::AddressType::I32;
};

/// The module of @p access: one function (param i32 i32) (result i32) loading at its index.
ModuleBuilder moduleOf(AccessCase const& access)
{
    auto const i32 = isoline::binary::I32;
    auto const is64 = access.address == isoline::binary::AddressType::I64;
    auto const parameter = is64 ? isoline::binary::I64 : i32;
    auto const index =
        access.index == IndexSource::Parameter
            ? localGet(0)
            : code({ localGet(0), localGet(1), { is64 ? uint8_t { 0x7C } : uint8_t { 0x6A } } }); // add
    auto const load = code({ index, memoryAccess(0x28, 2, access.offset) });
    auto const body =
        access.placement == Placement::Straight
            ? load
            : code({ { 0x03, 0x40 }, localGet(0), { 0x0D, 0x00 }, load, { 0x1A, 0x0B }, localGet(1) });
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { parameter, parameter }, .results = { i32 } });
    builder.function(0, {}, body);
    builder.memory(MemoryType {
        .limits =
            Limits { .min = access.minimumPages, .max = std::nullopt, .addressType = access.address } });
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
    auto const i64Address = isoline::binary::AddressType::I64;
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
        { "clamp64 on 0",              CheckMemory,      on,  Parameter, 0,           checked, Big, declared, Straight, i64Address },
        { "clamp64 on 16",             CheckMemory,      on,  Parameter, 16,          checked, Big, declared, Straight, i64Address },
        { "clamp64 on 7fffffff",       CheckMemory,      on,  Parameter, 0x7FFF'FFFF, checked, Big, declared, Straight, i64Address },
        { "clamp64 on 80000000",       CheckMemory,      on,  Parameter, 0x8000'0000, checked, Big, declared, Straight, i64Address },
        { "clamp64 off 16",            CheckMemory,      off, Parameter, 16,          checked, Big, declared, Straight, i64Address },
        { "clamp64 off 80000000",      CheckMemory,      off, Parameter, 0x8000'0000, checked, Big, declared, Straight, i64Address },
        { "clamp64 on sum 16",         CheckMemory,      on,  Sum,       16,          checked, Big, declared, Straight, i64Address },
        { "pointer64 on 0",            CheckMemory,      on,  Parameter, 0,           checked, 1, unknown, Straight, i64Address },
        { "pointer64 on 16",           CheckMemory,      on,  Parameter, 16,          checked, 1, unknown, Straight, i64Address },
        { "pointer64 on 7ffffff0",     CheckMemory,      on,  Parameter, 0x7FFF'FFF0, checked, 1, unknown, Straight, i64Address },
        { "pointer64 on 7fffffff",     CheckMemory,      on,  Parameter, 0x7FFF'FFFF, checked, 1, unknown, Straight, i64Address },
        { "pointer64 on 80000000",     CheckMemory,      on,  Parameter, 0x8000'0000, checked, 1, unknown, Straight, i64Address },
        { "pointer64 off 16",          CheckMemory,      off, Parameter, 16,          checked, 1, unknown, Straight, i64Address },
        { "pointer64 off 80000000",    CheckMemory,      off, Parameter, 0x8000'0000, checked, 1, unknown, Straight, i64Address },
        { "pointer64 on sum 16",       CheckMemory,      on,  Sum,       16,          checked, 1, unknown, Straight, i64Address },
        // clang-format on
    };
}

/// One function whose guard rows a case selects: (param i32 i32) (result i32) over one 32-bit memory.
struct GuardCase
{
    std::string_view name;                              ///< What it is, unique.
    SelectionRowId row;                                 ///< The guard row it selects.
    SpectreGuard spectre;                               ///< The guard.
    Bounds bounds;                                      ///< How its memory is bounded.
    uint64_t minimumPages;                              ///< The memory's declared minimum.
    Bytes body;                                         ///< The function's body.
    MemoryMinimums minimums = MemoryMinimums::Declared; ///< Whether selection is told the memory's minimum.
};

/// The module of @p guard.
ModuleBuilder moduleOf(GuardCase const& guard)
{
    auto const i32 = isoline::binary::I32;
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { i32, i32 }, .results = { i32 } });
    builder.function(0, {}, guard.body);
    builder.memory(MemoryType { .limits = Limits { .min = guard.minimumPages,
                                                   .max = std::nullopt,
                                                   .addressType = isoline::binary::AddressType::I32 } });
    return builder;
}

/// The selection options of @p guard.
SelectionOptions optionsOf(GuardCase const& guard)
{
    auto options = optionsOf(AccessCase { .name = guard.name,
                                          .row = guard.row,
                                          .spectre = guard.spectre,
                                          .index = IndexSource::Parameter,
                                          .offset = 0,
                                          .bounds = guard.bounds,
                                          .minimumPages = guard.minimumPages,
                                          .minimums = guard.minimums,
                                          .placement = Placement::Straight });
    options.optimization = isoline::compiler::x86_64::testing::Optimization::Passes;
    return options;
}

/// Every guard case: the rows bounds-check elimination rewrites a check to.
std::vector<GuardCase> guardCases()
{
    using enum SelectionRowId;
    auto const on = SpectreGuard::Enabled;
    auto const off = SpectreGuard::Disabled;
    auto const unknown = MemoryMinimums::Unknown;
    auto const load = [](uint32_t offset) {
        return memoryAccess(0x28, 2, offset);
    };
    auto const sum = code({ localGet(0), localGet(1), { 0x6A } });
    // Two loads of one index: the second's check proved by the first's (guard pages).
    auto const twice = [&](Bytes const& index, uint32_t offset) {
        return code({ index, load(0), index, load(offset), { 0x6A } });
    };
    return {
        { "in bounds 0",
          InBoundsAddress,
          on,
          Bounds::Explicit,
          1,
          code({ isoline::binary::testing::i32Const(0), load(0) }) },
        { "in bounds 100",
          InBoundsAddress,
          on,
          Bounds::Explicit,
          1,
          code({ isoline::binary::testing::i32Const(100), load(16) }) },
        { "in bounds 80000000",
          InBoundsAddress,
          on,
          Bounds::Explicit,
          Big,
          code({ isoline::binary::testing::i32Const(std::numeric_limits<int32_t>::min()), load(0) }) },
        { "unguarded parameter 4", UnguardedAddress, off, Bounds::GuardPages, 1, twice(localGet(0), 4) },
        { "unguarded parameter 16", UnguardedAddress, off, Bounds::GuardPages, 1, twice(localGet(0), 16) },
        { "unguarded sum 4",
          UnguardedAddress,
          off,
          Bounds::GuardPages,
          1,
          code({ sum, { 0x22, 0x00 }, load(0), localGet(0), load(4), { 0x6A } }) },
        { "guard pointer on 4", GuardAddress, on, Bounds::Explicit, 1, twice(localGet(0), 4), unknown },
        { "guard pointer off 4", GuardAddress, off, Bounds::Explicit, 1, twice(localGet(0), 4), unknown },
        { "guard clamp on 4", GuardAddress, on, Bounds::Explicit, Big, twice(localGet(0), 4) },
        { "guard clamp off 4", GuardAddress, off, Bounds::Explicit, Big, twice(localGet(0), 4) },
        { "clamp address 4", ClampAddress, on, Bounds::GuardPages, 1, twice(localGet(0), 4) },
        { "clamp address 16", ClampAddress, on, Bounds::GuardPages, 1, twice(localGet(0), 16) },
    };
}

/// The guard layout a text case's accesses rely on.
enum class GuardLayout : uint8_t
{
    None,   ///< None: every access is checked explicitly.
    Parity, ///< runtime::LayoutRow::WasmtimeParity's: 4 GiB and a guard.
    Capped, ///< runtime::LayoutRow::Capped's, under a 32 MiB cap: the index checked, the offset left to the
            ///< guard.
};

/// Where a text case's enter_frame stands (#541's L3).
enum class FramePlacement : uint8_t
{
    AsTranslated, ///< Where translation put it: after the entry poll, which the prologue runs.
    /// One instruction later, past the context's load: the prologue cannot run it, and its row emits it (no
    /// translation does; the rewrite moves it).
    Late,
};

/// One function, written as WebAssembly text, whose rows a case selects: the guards (the tables', the
/// function references', the arrays' and the atomics' alignment check), and the accesses of memories, tables,
/// globals and the GC heap, the atomics and the references (#539, #540).
struct TextCase
{
    std::string_view family; ///< The test that checks it.
    std::string_view name;   ///< What it is, unique.
    SelectionRowId row;      ///< A guard row it selects.
    SpectreGuard spectre;    ///< The guard.
    std::string_view wat;    ///< The module; its function 0 is selected.
    /// The guard layout its accesses rely on: none (every access checked), or a golden's (GoldenMatrix.hpp's
    /// WasmtimeParity and Capped, under its 32 MiB cap and 4 KiB pages).
    GuardLayout layout = GuardLayout::None;
    std::string_view tier = {}; ///< The SimdTierTable row whose features it selects for; SSE2's if empty.
    /// The host ABI it selects for: a stub's call follows its convention.
    isoline::compiler::machine::OperatingSystemAbi abi =
        isoline::compiler::machine::OperatingSystemAbi::SystemV;
    /// The frame cost every enter_frame and leave_frame of the function is given in place of its own; 0 keeps
    /// the translation's (#541's L3).
    uint64_t frameCost = 0;
    /// Where the function's enter_frame stands (#541's L3).
    FramePlacement framePlacement = FramePlacement::AsTranslated;
};

/// The memory layout of @p layout, as the x64-zen5-guard-* goldens configure it.
std::optional<isoline::runtime::MemoryLayout> memoryLayoutOf(GuardLayout layout)
{
    constexpr auto CappedMemoryBytes = uint64_t { 32 } << 20;
    constexpr auto GoldenPageSize = uint64_t { 4096 };
    switch (layout)
    {
        case GuardLayout::None: return std::nullopt;
        case GuardLayout::Parity:
            return isoline::runtime::layoutOf(
                isoline::runtime::LayoutRow::WasmtimeParity, CappedMemoryBytes, GoldenPageSize);
        case GuardLayout::Capped:
            return isoline::runtime::layoutOf(
                isoline::runtime::LayoutRow::Capped, CappedMemoryBytes, GoldenPageSize);
    }
    return std::nullopt;
}

/// The function @p text's case selects, selected.
std::unique_ptr<isoline::compiler::x86_64::testing::Selected> selectedOf(TextCase const& text)
{
    auto const bytes = isoline::text::compileText(text.wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto options = SelectionOptions { .spectre = text.spectre };
    options.translation.guardLayout = memoryLayoutOf(text.layout);
    options.abi = text.abi;
    if (!text.tier.empty())
    {
        auto const tier = std::ranges::find(isoline::compiler::x86_64::SimdTierTable,
                                            text.tier,
                                            &isoline::compiler::x86_64::SimdTierRow::name);
        REQUIRE(tier != isoline::compiler::x86_64::SimdTierTable.end());
        options.features = tier->features;
    }
    options.translation.features =
        isoline::compiler::translatedFeatures().with(isoline::Feature::GarbageCollection);
    options.lowered = isoline::compiler::moduleFeatures(isoline::compiler::machine::Architecture::X64)
                          .with(isoline::Feature::GarbageCollection);
    if (text.frameCost != 0 || text.framePlacement != FramePlacement::AsTranslated)
        options.rewrite = [cost = text.frameCost, placement = text.framePlacement](
                              isoline::compiler::intermediate::Function& function) {
            using isoline::compiler::intermediate::Operation;
            for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            {
                auto& instruction = function.instruction(index);
                if (cost != 0
                    && (instruction.operation == Operation::EnterFrame
                        || instruction.operation == Operation::LeaveFrame))
                    function.immediates(instruction.immediates)[0] = cost;
            }
            if (placement != FramePlacement::Late)
                return;
            auto& entry = function.block(isoline::compiler::intermediate::BlockId { 0 }).instructions;
            auto const frame = std::ranges::find_if(entry, [&function](uint32_t index) {
                return function.instruction(index).operation == Operation::EnterFrame;
            });
            REQUIRE((frame != entry.end() && std::next(frame) != entry.end()));
            std::iter_swap(frame, std::next(frame));
        };
    return selectOf(*bytes, options);
}

/// Every text case of the accesses and atomics (#539, #540): memories, tables, globals, references and the GC
/// heap, each under the layouts and guards its rows read.
std::vector<TextCase> accessTextCases()
{
    using enum SelectionRowId;
    using isoline::compiler::machine::OperatingSystemAbi;
    auto const on = SpectreGuard::Enabled;
    auto const off = SpectreGuard::Disabled;
    auto const parity = GuardLayout::Parity;
    auto const capped = GuardLayout::Capped;
    // clang-format off
    constexpr auto LoadsText = std::string_view { R"((module (memory 1)
        (func (param i32)
            (drop (i32.load (local.get 0))) (drop (i32.load offset=16 (local.get 0)))
            (drop (i64.load offset=8 (local.get 0))) (drop (f32.load (local.get 0))) (drop (f64.load (local.get 0)))
            (drop (i32.load8_s (local.get 0))) (drop (i32.load8_u (local.get 0)))
            (drop (i32.load16_s (local.get 0))) (drop (i32.load16_u (local.get 0)))
            (drop (i64.load8_s (local.get 0))) (drop (i64.load8_u (local.get 0)))
            (drop (i64.load16_s (local.get 0))) (drop (i64.load16_u (local.get 0)))
            (drop (i64.load32_s (local.get 0))) (drop (i64.load32_u (local.get 0)))
            (drop (v128.load offset=4096 (local.get 0))))))" };
    constexpr auto Loads64Text = std::string_view { R"((module (memory i64 1)
        (func (param i64)
            (drop (i32.load (local.get 0))) (drop (i64.load8_s offset=3 (local.get 0)))
            (drop (f64.load (local.get 0))) (drop (v128.load (local.get 0))))))" };
    constexpr auto StoresText = std::string_view { R"((module (memory 1)
        (func (param i32 i64 f32 f64 v128)
            (i32.store (local.get 0) (local.get 0)) (i32.store offset=8 (local.get 0) (local.get 0))
            (i64.store (local.get 0) (local.get 1)) (f32.store (local.get 0) (local.get 2))
            (f64.store (local.get 0) (local.get 3)) (v128.store offset=32 (local.get 0) (local.get 4))
            (i32.store8 (local.get 0) (local.get 0)) (i32.store16 (local.get 0) (local.get 0))
            (i64.store8 (local.get 0) (local.get 1)) (i64.store16 (local.get 0) (local.get 1))
            (i64.store32 (local.get 0) (local.get 1)))))" };
    constexpr auto StoreImmediatesText = std::string_view { R"((module (memory 1)
        (func (param i32)
            (i32.store (local.get 0) (i32.const 7)) (i32.store offset=4 (local.get 0) (i32.const -1))
            (i64.store (local.get 0) (i64.const 5)) (i64.store (local.get 0) (i64.const -9))
            (i64.store (local.get 0) (i64.const 0x100000000))
            (i32.store8 (local.get 0) (i32.const 300)) (i32.store16 (local.get 0) (i32.const 70000))
            (i64.store8 (local.get 0) (i64.const -1)) (i64.store32 (local.get 0) (i64.const 0x123456789))
            (f32.store (local.get 0) (f32.const 1.5)) (f64.store (local.get 0) (f64.const -2.5)))))" };
    constexpr auto SecondMemoryText = std::string_view { R"((module (memory 1) (memory 2)
        (func (param i32) (result i32)
            (i32.store 1 (local.get 0) (local.get 0))
            (i32.add (i32.load 1 offset=4 (local.get 0)) (memory.size 1)))))" };
    constexpr auto SharedSizeText = std::string_view { R"((module (memory 1 2 shared)
        (func (result i32) (i32.add (memory.size) (memory.size)))))" };
    constexpr auto AtomicAccessesText = std::string_view { R"((module (memory 1 1 shared)
        (func (param i32 i64)
            (drop (i32.atomic.load (local.get 0))) (drop (i64.atomic.load offset=8 (local.get 0)))
            (drop (i32.atomic.load8_u (local.get 0))) (drop (i64.atomic.load16_u (local.get 0)))
            (drop (i64.atomic.load32_u (local.get 0)))
            (i32.atomic.store (local.get 0) (local.get 0)) (i64.atomic.store offset=16 (local.get 0) (local.get 1))
            (i32.atomic.store8 (local.get 0) (local.get 0)) (i32.atomic.store16 (local.get 0) (local.get 0))
            (i64.atomic.store32 (local.get 0) (local.get 1))
            (atomic.fence))))" };
    constexpr auto AtomicReadModifyWrite32Text = std::string_view { R"((module (memory 1 1 shared)
        (func (param i32 i32) (result i32)
            (i32.atomic.rmw.add (local.get 0) (local.get 1))
            (i32.xor (i32.atomic.rmw.sub (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw.and (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw.or (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw.xor (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw.xchg (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw8.add_u (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw16.sub_u (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw8.and_u (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw16.or_u (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw8.xor_u (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw16.xchg_u (local.get 0) (local.get 1)))
            (i32.xor (i32.atomic.rmw8.xchg_u (local.get 0) (local.get 1))))))" };
    constexpr auto AtomicReadModifyWrite64Text = std::string_view { R"((module (memory 1 1 shared)
        (func (param i32 i64) (result i64)
            (i64.atomic.rmw.add (local.get 0) (local.get 1))
            (i64.xor (i64.atomic.rmw.sub offset=8 (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw.and (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw.or (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw.xor (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw.xchg (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw32.add_u (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw32.sub_u (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw32.and_u (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw8.or_u (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw16.xor_u (local.get 0) (local.get 1)))
            (i64.xor (i64.atomic.rmw32.xchg_u (local.get 0) (local.get 1))))))" };
    constexpr auto AtomicCompareExchangeText = std::string_view { R"((module (memory 1 1 shared)
        (func (param i32 i64) (result i64)
            (i64.extend_i32_u (i32.atomic.rmw.cmpxchg (local.get 0) (local.get 0) (i32.wrap_i64 (local.get 1))))
            (i64.xor (i64.extend_i32_u (i32.atomic.rmw8.cmpxchg_u (local.get 0) (local.get 0) (local.get 0))))
            (i64.xor (i64.extend_i32_u (i32.atomic.rmw16.cmpxchg_u offset=2 (local.get 0) (local.get 0) (local.get 0))))
            (i64.xor (i64.atomic.rmw.cmpxchg (local.get 0) (local.get 1) (local.get 1)))
            (i64.xor (i64.atomic.rmw32.cmpxchg_u (local.get 0) (local.get 1) (local.get 1)))
            (i64.xor (i64.atomic.rmw8.cmpxchg_u (local.get 0) (local.get 1) (local.get 1))))))" };
    constexpr auto AtomicUnusedText = std::string_view { R"((module (memory 1 1 shared)
        (func (param i32 i64)
            (drop (i32.atomic.rmw.add (local.get 0) (local.get 0)))
            (drop (i32.atomic.rmw.sub (local.get 0) (local.get 0)))
            (drop (i32.atomic.rmw.and (local.get 0) (local.get 0)))
            (drop (i32.atomic.rmw.or offset=4 (local.get 0) (local.get 0)))
            (drop (i32.atomic.rmw.xor (local.get 0) (local.get 0)))
            (drop (i32.atomic.rmw.xchg (local.get 0) (local.get 0)))
            (drop (i64.atomic.rmw.add (local.get 0) (local.get 1)))
            (drop (i64.atomic.rmw8.sub_u (local.get 0) (local.get 1)))
            (drop (i32.atomic.rmw16.and_u (local.get 0) (local.get 0)))
            (drop (i64.atomic.rmw32.xor_u (local.get 0) (local.get 1)))
            (drop (i32.atomic.rmw.cmpxchg (local.get 0) (local.get 0) (local.get 0))))))" };
    constexpr auto AtomicUnusedImmediateText = std::string_view { R"((module (memory 1 1 shared)
        (func (param i32)
            (drop (i32.atomic.rmw.add (local.get 0) (i32.const 5)))
            (drop (i32.atomic.rmw.sub (local.get 0) (i32.const -128)))
            (drop (i32.atomic.rmw8.or_u (local.get 0) (i32.const 200)))
            (drop (i32.atomic.rmw16.xor_u (local.get 0) (i32.const 0xFFFF)))
            (drop (i64.atomic.rmw.and offset=8 (local.get 0) (i64.const -2)))
            (drop (i64.atomic.rmw32.add_u (local.get 0) (i64.const 0xFFFFFFFF)))
            (drop (i32.atomic.rmw.add (local.get 0) (i32.const 1000)))
            (drop (i32.atomic.rmw.xchg (local.get 0) (i32.const 1))))))" };
    constexpr auto StoredReadModifyWriteText = std::string_view { R"((module (memory 1)
        (func (param i32 i32 i64)
            (drop (i32.atomic.rmw.add (local.get 0) (local.get 1)))
            (drop (i64.atomic.rmw.and offset=8 (local.get 0) (local.get 2)))
            (drop (i32.atomic.rmw.sub (local.get 0) (local.get 1)))
            (drop (i32.atomic.rmw.or (local.get 0) (local.get 1)))
            (drop (i64.atomic.rmw.xor (local.get 0) (local.get 2)))
            (drop (i32.atomic.rmw8.add_u (local.get 0) (local.get 1)))
            (drop (i64.atomic.rmw16.and_u (local.get 0) (local.get 2)))
            (drop (i64.atomic.rmw32.sub_u (local.get 0) (local.get 2))))))" };
    constexpr auto StoredReadModifyWriteImmediateText = std::string_view { R"((module (memory 1)
        (func (param i32)
            (drop (i32.atomic.rmw.add (local.get 0) (i32.const 3)))
            (drop (i32.atomic.rmw.sub offset=4 (local.get 0) (i32.const 100)))
            (drop (i64.atomic.rmw.or (local.get 0) (i64.const -16)))
            (drop (i32.atomic.rmw8.xor_u (local.get 0) (i32.const 255)))
            (drop (i32.atomic.rmw16.and_u (local.get 0) (i32.const 0xFF80)))
            (drop (i32.atomic.rmw.add (local.get 0) (i32.const 1000))))))" };
    constexpr auto ReferencesText = std::string_view { R"((module (type $f (func)) (type $s (struct))
        (elem declare func $g)
        (global $fr (mut funcref) (ref.null func)) (global $xr (mut externref) (ref.null extern))
        (global $ar (mut anyref) (ref.null any)) (global $fs (mut (ref null $f)) (ref.null $f))
        (global $ss (mut (ref null $s)) (ref.null $s))
        (func (param anyref eqref i31ref externref funcref i32) (result i32)
            (global.set $fr (ref.null func)) (global.set $xr (ref.null extern)) (global.set $ar (ref.null any))
            (global.set $fs (ref.null $f)) (global.set $ar (ref.null none)) (global.set $ss (ref.null $s))
            (global.set $fr (ref.func $g))
            (global.set $ar (ref.i31 (local.get 5)))
            (global.set $ar (any.convert_extern (local.get 3))) (global.set $xr (extern.convert_any (local.get 0)))
            (i32.add (ref.is_null (local.get 0)) (ref.is_null (local.get 4)))
            (i32.add (ref.eq (local.get 1) (local.get 1)))
            (i32.add (i31.get_s (local.get 2)))
            (i32.add (i31.get_u (local.get 2))))
        (func $g)))" };
    constexpr auto DispatchText = std::string_view { R"((module (type $t (func (param i32) (result i32)))
        (type $u (func (param i64) (result i32)))
        (table 2 funcref)
        (func (type $t) (i32.add (call_indirect (type $t) (local.get 0) (local.get 0))
                                 (call_indirect (type $u) (i64.const 1) (local.get 0))))))" };
    constexpr auto TablesText = std::string_view { R"((module (table $t 2 funcref) (table $e 3 externref)
        (table $w i64 4 funcref)
        (func (param i32 funcref externref i64) (result i64)
            (table.set $t (local.get 0) (local.get 1)) (table.set $e (local.get 0) (local.get 2))
            (table.set $w (local.get 3) (local.get 1))
            (drop (table.get $e (local.get 0))) (drop (table.get $w (local.get 3)))
            (i64.add (i64.extend_i32_u (i32.add (table.size $t) (table.size $e))) (table.size $w)))))" };
    constexpr auto GlobalsText = std::string_view { R"((module
        (global $a (mut i32) (i32.const 0)) (global $b (mut i64) (i64.const 0))
        (global $c (mut f32) (f32.const 0)) (global $d (mut f64) (f64.const 0))
        (global $v (mut v128) (v128.const i64x2 0 0)) (global $r (mut funcref) (ref.null func))
        (global $x (mut externref) (ref.null extern))
        (func (param i32 i64 f32 f64 v128 funcref externref)
            (global.set $a (local.get 0)) (global.set $b (local.get 1)) (global.set $c (local.get 2))
            (global.set $d (local.get 3)) (global.set $v (local.get 4)) (global.set $r (local.get 5))
            (global.set $x (local.get 6))
            (drop (global.get $a)) (drop (global.get $b)) (drop (global.get $c)) (drop (global.get $d))
            (drop (global.get $v)) (drop (global.get $r)) (drop (global.get $x)))))" };
    constexpr auto FieldsText = std::string_view { R"((module
        (type $s (struct (field (mut i32)) (field (mut i64)) (field (mut i8)) (field (mut i16)) (field (mut f64))
                         (field (mut anyref)) (field (mut v128)) (field (mut f32))))
        (func (param (ref $s) i32 i64 anyref f64 v128 f32) (result i32)
            (struct.set $s 0 (local.get 0) (local.get 1)) (struct.set $s 1 (local.get 0) (local.get 2))
            (struct.set $s 2 (local.get 0) (local.get 1)) (struct.set $s 3 (local.get 0) (local.get 1))
            (struct.set $s 4 (local.get 0) (local.get 4)) (struct.set $s 5 (local.get 0) (local.get 3))
            (struct.set $s 6 (local.get 0) (local.get 5)) (struct.set $s 7 (local.get 0) (local.get 6))
            (drop (struct.get $s 1 (local.get 0))) (drop (struct.get_s $s 2 (local.get 0)))
            (drop (struct.get_u $s 3 (local.get 0))) (drop (struct.get_s $s 3 (local.get 0)))
            (drop (struct.get_u $s 2 (local.get 0))) (drop (struct.get $s 4 (local.get 0)))
            (drop (struct.get $s 5 (local.get 0))) (drop (struct.get $s 6 (local.get 0)))
            (drop (struct.get $s 7 (local.get 0)))
            (struct.get $s 0 (local.get 0)))))" };
    constexpr auto TwoFieldsText = std::string_view { R"((module
        (type $s (struct (field i32) (field i64)))
        (func (param (ref $s)) (result i64)
            (i64.add (i64.extend_i32_u (struct.get $s 0 (local.get 0))) (struct.get $s 1 (local.get 0))))))" };
    constexpr auto NullableFieldText = std::string_view { R"((module
        (type $s (struct (field (mut i32))))
        (func (param (ref null $s) (ref null $s)) (result i32)
            (struct.set $s 0 (local.get 1) (struct.get $s 0 (local.get 0)))
            (struct.get $s 0 (local.get 1)))))" };
    constexpr auto ArraysText = std::string_view { R"((module (type $a (array (mut i32))) (type $b (array (mut i8)))
        (type $q (array (mut i64)))
        (func (param (ref $a) i32 (ref $b) (ref $q) i64) (result i32)
            (array.set $a (local.get 0) (local.get 1) (local.get 1))
            (array.set $b (local.get 2) (local.get 1) (local.get 1))
            (array.set $q (local.get 3) (local.get 1) (local.get 4))
            (drop (array.len (local.get 0))) (drop (array.len (local.get 2)))
            (drop (array.get_s $b (local.get 2) (local.get 1)))
            (drop (array.get $q (local.get 3) (local.get 1)))
            (array.get_u $b (local.get 2) (local.get 1)))))" };
    constexpr auto ArrayCopyText = std::string_view { R"((module (type $a (array (mut i32))) (type $b (array (mut i8)))
        (func (param (ref $a) (ref $a) i32 (ref $b)) (result i32)
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 2) (local.get 2))
            (array.copy $b $b (local.get 3) (local.get 2) (local.get 3) (i32.const 1) (local.get 2))
            (array.len (local.get 0)))))" };
    constexpr auto BulkArrayText = std::string_view { R"((module (type $a (array (mut i32))) (type $f (array (mut funcref)))
        (data $d "\01\02\03\04\05\06\07\08")
        (elem $e func 0)
        (func (param (ref $a) i32 (ref $f))
            (array.fill $a (local.get 0) (local.get 1) (local.get 1) (local.get 1))
            (array.init_data $a $d (local.get 0) (local.get 1) (local.get 1) (local.get 1))
            (array.init_elem $f $e (local.get 2) (local.get 1) (local.get 1) (local.get 1)))))" };
    constexpr auto AllocationsText = std::string_view { R"((module
        (type $s (struct (field (mut i32)) (field (mut i64))))
        (type $e (struct))
        (type $a (array (mut i32)))
        (data $d "\01\02\03\04\05\06\07\08")
        (func (param i32 i64) (result anyref)
            (drop (struct.new $s (local.get 0) (local.get 1)))
            (drop (struct.new_default $s))
            (drop (struct.new $e))
            (drop (array.new $a (local.get 0) (local.get 0)))
            (drop (array.new_default $a (local.get 0)))
            (drop (array.new_fixed $a 3 (local.get 0) (local.get 0) (local.get 0)))
            (drop (array.new_data $a $d (local.get 0) (local.get 0)))
            (struct.new_default $s))))" };
    constexpr auto CastsText = std::string_view { R"((module
        (type $s (sub (struct (field i32)))) (type $t (sub $s (struct (field i32) (field i64)))) (type $f (func))
        (type $a (array i8))
        (func (param anyref funcref eqref) (result i32)
            (drop (ref.test (ref $s) (local.get 0))) (drop (ref.test (ref null $t) (local.get 0)))
            (drop (ref.test i31ref (local.get 0))) (drop (ref.test (ref eq) (local.get 0)))
            (drop (ref.test (ref null struct) (local.get 0))) (drop (ref.test (ref array) (local.get 2)))
            (drop (ref.test (ref $a) (local.get 2))) (drop (ref.test (ref $f) (local.get 1)))
            (drop (ref.test (ref null $f) (local.get 1))) (drop (ref.test (ref none) (local.get 0)))
            (drop (ref.cast (ref null $s) (local.get 0)))
            (ref.test (ref any) (local.get 0)))))" };
    constexpr auto BranchOnCastText = std::string_view { R"((module
        (type $ft (func (result i32))) (type $st (struct (field i16))) (type $at (array i8))
        (table 10 anyref)
        (func (export "br_on_struct") (param $i i32) (result i32)
            (block $l (result (ref struct))
                (br_on_cast $l anyref (ref struct) (table.get (local.get $i)))
                (return (i32.const -1)))
            (block $l2 (param structref) (result (ref $st))
                (block $l3 (param structref) (result (ref $at))
                    (br_on_cast $l2 structref (ref $st))
                    (br_on_cast $l3 anyref (ref $at))
                    (return (i32.const -2)))
                (return (array.get_u $at (i32.const 0))))
            (struct.get_s $st 0))))" };
    // Functions of br_on_cast.wast's first module (the spec suite's GC tests), one module each.
    constexpr auto BranchOnCastInitText = std::string_view { R"((module
        (type $ft (func (result i32))) (type $st (struct (field i16))) (type $at (array i8))
        (table 10 anyref)
        (func (param $x externref)
            (table.set (i32.const 0) (ref.null any)) (table.set (i32.const 1) (ref.i31 (i32.const 7)))
            (table.set (i32.const 2) (struct.new $st (i32.const 6)))
            (table.set (i32.const 3) (array.new $at (i32.const 5) (i32.const 3)))
            (table.set (i32.const 4) (any.convert_extern (local.get $x))))))" };
    constexpr auto BranchOnCastI31Text = std::string_view { R"((module
        (type $ft (func (result i32))) (type $st (struct (field i16))) (type $at (array i8))
        (table 10 anyref)
        (func (param $i i32) (result i32)
            (block $l (result (ref i31))
                (br_on_cast $l anyref (ref i31) (table.get (local.get $i)))
                (return (i32.const -1)))
            (i31.get_u))))" };
    constexpr auto BranchOnCastArrayText = std::string_view { R"((module
        (type $ft (func (result i32))) (type $st (struct (field i16))) (type $at (array i8))
        (table 10 anyref)
        (func (param $i i32) (result i32)
            (block $l (result (ref array))
                (br_on_cast $l anyref (ref array) (table.get (local.get $i)))
                (return (i32.const -1)))
            (array.len))))" };
    constexpr auto BranchOnCastNullText = std::string_view { R"((module
        (type $ft (func (result i32))) (type $st (struct (field i16))) (type $at (array i8))
        (table 10 anyref)
        (func (param $i i32) (result i32)
            (block $l (result (ref null struct))
                (block (result (ref any))
                    (br_on_cast $l (ref null any) (ref null struct) (table.get (local.get $i))))
                (return (i32.const 0)))
            (return (i32.const 1)))))" };
    return {
        { "memory", "loads on", Load, on, LoadsText },
        { "memory", "loads off", Load, off, LoadsText },
        { "memory", "loads parity on", Load, on, LoadsText, parity },
        { "memory", "loads parity off", Load, off, LoadsText, parity },
        { "memory", "loads capped on", Load, on, LoadsText, capped },
        { "memory", "loads avx2", Load, on, LoadsText, GuardLayout::None, "AVX2" },
        { "memory", "loads64 on", Load, on, Loads64Text },
        { "memory", "loads64 parity", Load, on, Loads64Text, parity },
        { "memory", "stores on", Store, on, StoresText },
        { "memory", "stores off", Store, off, StoresText },
        { "memory", "stores parity", Store, on, StoresText, parity },
        { "memory", "stores capped", Store, on, StoresText, capped },
        { "memory", "stores avx2", Store, on, StoresText, GuardLayout::None, "AVX2" },
        { "memory", "store immediates on", StoreImmediate, on, StoreImmediatesText },
        { "memory", "store immediates parity", StoreImmediate, on, StoreImmediatesText, parity },
        { "memory", "second memory on", MemoryBase, on, SecondMemoryText },
        { "memory", "second memory bound", MemoryBound, off, SecondMemoryText },
        { "memory", "second memory parity", MemoryBase, on, SecondMemoryText, parity },
        { "memory", "shared memory size", SharedMemorySize, on, SharedSizeText },
        { "atomic", "atomic accesses", AtomicStore, on, AtomicAccessesText },
        { "atomic", "atomic accesses off", AtomicLoad, off, AtomicAccessesText },
        { "atomic", "atomic fence", Fence, on, AtomicAccessesText },
        { "atomic", "atomic rmw 32", AtomicReadModifyWrite, on, AtomicReadModifyWrite32Text },
        { "atomic", "atomic rmw 64", AtomicReadModifyWrite, on, AtomicReadModifyWrite64Text },
        { "atomic", "atomic rmw 64 off", AtomicReadModifyWrite, off, AtomicReadModifyWrite64Text },
        { "atomic", "atomic cmpxchg", AtomicCompareExchange, on, AtomicCompareExchangeText },
        { "atomic", "atomic unused", AtomicUnusedReadModifyWrite, on, AtomicUnusedText },
        { "atomic", "atomic unused immediate", AtomicUnusedReadModifyWriteImmediate, on, AtomicUnusedImmediateText },
        { "atomic", "stored rmw", StoreReadModifyWrite, on, StoredReadModifyWriteText },
        { "atomic", "stored rmw parity", StoreReadModifyWrite, on, StoredReadModifyWriteText, parity },
        { "atomic", "stored rmw immediate", StoreReadModifyWriteImmediate, on, StoredReadModifyWriteImmediateText },
        { "atomic", "stored rmw immediate capped", StoreReadModifyWriteImmediate, on, StoredReadModifyWriteImmediateText, capped },
        { "reference", "references", RefNull, on, ReferencesText },
        { "reference", "references func", RefFunc, off, ReferencesText },
        { "reference", "references is null", RefIsNull, on, ReferencesText },
        { "reference", "references eq", RefEq, on, ReferencesText },
        { "reference", "references i31", RefI31, on, ReferencesText },
        { "reference", "references i31 get", I31Get, on, ReferencesText },
        { "reference", "references convert", ConvertView, on, ReferencesText },
        { "reference", "dispatch type", TypeId, on, DispatchText },
        { "reference", "dispatch type id", TypeId, off, DispatchText },
        { "table access", "tables on", StoreTableElement, on, TablesText },
        { "table access", "tables off", StoreTableElement, off, TablesText },
        { "table access", "tables load", LoadTableElement, on, TablesText },
        { "table access", "tables size", TableSize, on, TablesText },
        { "global", "globals", LoadGlobal, on, GlobalsText },
        { "global", "globals stored", StoreGlobal, on, GlobalsText },
        { "gc", "fields on", LoadField, on, FieldsText },
        { "gc", "fields off", StoreField, off, FieldsText },
        { "gc", "fields heap", HeapBase, on, FieldsText },
        { "gc", "two fields", LoadField, on, TwoFieldsText },
        { "gc", "nullable field", StoreField, on, NullableFieldText },
        { "gc", "arrays on", ArrayLength, on, ArraysText },
        { "gc", "arrays off", ArrayLength, off, ArraysText },
        { "gc", "array copy on", CopyArrayInline, on, ArrayCopyText },
        { "gc", "array copy off", CopyArrayInline, off, ArrayCopyText },
        { "gc", "bulk arrays", BulkArray, on, BulkArrayText },
        { "gc", "allocations", ReserveObject, on, AllocationsText },
        { "gc", "allocations array", ReserveArray, on, AllocationsText },
        { "gc", "allocations stub", AllocateStruct, on, AllocationsText },
        { "gc", "allocations stub array", AllocateArray, on, AllocationsText },
        { "gc", "allocations windows", AllocateStruct, on, AllocationsText, GuardLayout::None, {}, OperatingSystemAbi::Windows },
        { "gc", "casts on", TestCast, on, CastsText },
        { "gc", "casts off", TestCast, off, CastsText },
        { "gc", "casts br_on_cast init", ReserveObject, on, BranchOnCastInitText },
        { "gc", "casts br_on_cast i31", TestCast, on, BranchOnCastI31Text },
        { "gc", "casts br_on_cast array", TestCast, on, BranchOnCastArrayText },
        { "gc", "casts br_on_cast null", TestCast, on, BranchOnCastNullText },
        { "gc", "casts of a branch", TestCast, on, BranchOnCastText },
    };
    // clang-format on
}

/// The text cases of the control rows stage 7's foundation converts (#541's F3): a jump, a switch under
/// each of its guards, and the FunctionEntry poll.
std::vector<TextCase> controlTextCases()
{
    using enum SelectionRowId;
    auto const on = SpectreGuard::Enabled;
    auto const off = SpectreGuard::Disabled;
    // clang-format off
    constexpr auto IfElseText = std::string_view { R"((module
        (func (param i32) (result i32)
            (if (result i32) (local.get 0) (then (i32.const 1)) (else (i32.const 2))))))" };
    constexpr auto LoopText = std::string_view { R"((module
        (func (param i32) (result i32)
            (loop $l (br_if $l (i32.eqz (local.get 0)))) (local.get 0))))" };
    constexpr auto SwitchText = std::string_view { R"((module
        (func (param i32) (result i32)
            (block $c (block $b (block $a (br_table $a $b $c (local.get 0))) (return (i32.const 1)))
                (return (i32.const 2)))
            (i32.const 3))))" };
    constexpr auto SwitchBoundedText = std::string_view { R"((module
        (func (param i32) (result i32)
            (block $c (block $b (block $a (br_table $a $b $c (i32.and (local.get 0) (i32.const 1))))
                (return (i32.const 1))) (return (i32.const 2)))
            (i32.const 3))))" };
    constexpr auto SwitchSharedText = std::string_view { R"((module
        (func (param i32) (result i32)
            (block $b (block $a (br_table $a $a $b $a (local.get 0))) (return (i32.const 1)))
            (i32.const 3))))" };
    constexpr auto EntryPollText = std::string_view { R"((module
        (func (param i32) (result i32) (i32.add (local.get 0) (local.get 0)))))" };
    // clang-format on
    return {
        { "control", "jump of an if", Jump, on, IfElseText },
        { "control", "jump of a loop", Jump, on, LoopText },
        { "control", "switch clamped", Switch, on, SwitchText },
        { "control", "switch branched", Switch, off, SwitchText },
        { "control", "switch bounded", Switch, on, SwitchBoundedText },
        { "control", "switch bounded off", Switch, off, SwitchBoundedText },
        { "control", "switch of shared edges", Switch, on, SwitchSharedText },
        { "control", "entry poll", PollStoredAtEntry, on, EntryPollText },
        { "control",
          "entry poll windows",
          PollStoredAtEntry,
          on,
          EntryPollText,
          GuardLayout::None,
          {},
          isoline::compiler::machine::OperatingSystemAbi::Windows },
    };
}

/// The text cases of array.copy's inline path (CopyArrayInline, #541's F3): each element width, its arrays
/// checked by the block before or not, the same array twice, under the Spectre guard or not.
std::vector<TextCase> arrayCopyTextCases()
{
    using enum SelectionRowId;
    auto const on = SpectreGuard::Enabled;
    auto const off = SpectreGuard::Disabled;
    // clang-format off
    constexpr auto CopyI8Text = std::string_view { R"((module (type $a (array (mut i8)))
        (func (param (ref $a) (ref $a) i32 i32 i32)
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
    constexpr auto CopyI16Text = std::string_view { R"((module (type $a (array (mut i16)))
        (func (param (ref $a) (ref $a) i32 i32 i32)
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
    constexpr auto CopyI32Text = std::string_view { R"((module (type $a (array (mut i32)))
        (func (param (ref $a) (ref $a) i32 i32 i32)
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
    constexpr auto CopyF64Text = std::string_view { R"((module (type $a (array (mut f64)))
        (func (param (ref $a) (ref $a) i32 i32 i32)
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
    constexpr auto CopyV128Text = std::string_view { R"((module (type $a (array (mut v128)))
        (func (param (ref $a) (ref $a) i32 i32 i32)
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
    constexpr auto CopyCheckedText = std::string_view { R"((module (type $a (array (mut i64)))
        (func (param (ref $a) (ref $a) i32 i32 i32) (result i32)
            (drop (array.len (local.get 0))) (drop (array.get $a (local.get 1) (local.get 2)))
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4))
            (array.len (local.get 1)))))" };
    constexpr auto CopyOneCheckedText = std::string_view { R"((module (type $a (array (mut i16)))
        (func (param (ref $a) (ref $a) i32 i32 i32)
            (drop (array.len (local.get 1)))
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 3) (local.get 4)))))" };
    constexpr auto CopySameText = std::string_view { R"((module (type $a (array (mut i32)))
        (func (param (ref $a) i32 i32 i32)
            (array.copy $a $a (local.get 0) (local.get 1) (local.get 0) (local.get 2) (local.get 3))
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 0) (local.get 1) (local.get 3)))))" };
    constexpr auto CopyConstantText = std::string_view { R"((module (type $a (array (mut i8)))
        (func (param (ref $a) (ref $a) i32)
            (array.copy $a $a (local.get 0) (i32.const 0) (local.get 1) (i32.const 4) (local.get 2)))))" };
    // clang-format on
    return {
        { "arrayCopy", "copy i8", CopyArrayInline, on, CopyI8Text },
        { "arrayCopy", "copy i16", CopyArrayInline, on, CopyI16Text },
        { "arrayCopy", "copy i32", CopyArrayInline, on, CopyI32Text },
        { "arrayCopy", "copy i32 off", CopyArrayInline, off, CopyI32Text },
        { "arrayCopy", "copy f64", CopyArrayInline, on, CopyF64Text },
        { "arrayCopy", "copy v128", CopyArrayInline, on, CopyV128Text },
        { "arrayCopy", "copy both checked", CopyArrayInline, on, CopyCheckedText },
        { "arrayCopy", "copy source checked", CopyArrayInline, on, CopyOneCheckedText },
        { "arrayCopy", "copy within one array", CopyArrayInline, on, CopySameText },
        { "arrayCopy", "copy of constants", CopyArrayInline, on, CopyConstantText },
        { "arrayCopy",
          "copy windows",
          CopyArrayInline,
          on,
          CopyI32Text,
          GuardLayout::None,
          {},
          isoline::compiler::machine::OperatingSystemAbi::Windows },
    };
}

/// The text cases of the rows that derive a code-emitting provider (#541's L9), each family named after its
/// provider: its memo missed and hit within a block, and each shape it emits.
std::vector<TextCase> providerTextCases()
{
    using enum SelectionRowId;
    auto const on = SpectreGuard::Enabled;
    auto const off = SpectreGuard::Disabled;
    auto const parity = GuardLayout::Parity;
    auto const none = GuardLayout::None;
    // clang-format off
    constexpr auto LoadTwiceText = std::string_view { R"((module (memory 1)
        (func (param i32) (result i32) (i32.add (i32.load (local.get 0)) (i32.load offset=4 (local.get 0))))))" };
    constexpr auto LoadOfSumText = std::string_view { R"((module (memory 1)
        (func (param i32 i32) (result i32) (i32.load (i32.add (local.get 0) (local.get 1))))))" };
    constexpr auto LoadThriceText = std::string_view { R"((module (memory 1)
        (func (param i32 i32) (result i32)
            (i32.add (i32.add (i32.load (local.get 0)) (i32.load (local.get 1)))
                (i32.load8_u (local.get 0))))))" };
    constexpr auto LoadSizesText = std::string_view { R"((module (memory 1)
        (func (param i32 i32) (result i64)
            (i64.add (i64.load (local.get 0))
                (i64.add (i64.extend_i32_u (i32.load (local.get 1))) (i64.load (local.get 1)))))))" };
    constexpr auto LoadAcrossBlocksText = std::string_view { R"((module (memory 1)
        (func (param i32) (result i32)
            (if (local.get 0) (then (return (i32.load (local.get 0)))))
            (i32.load offset=8 (local.get 0)))))" };
    constexpr auto QuotientText = std::string_view { R"((module
        (func (param i32) (result i32) (i32.add (i32.div_u (local.get 0) (i32.const 7)) (i32.div_u (local.get 0) (i32.const 9))))))" };
    constexpr auto RemainderText = std::string_view { R"((module
        (func (param i32) (result i32) (i32.add (i32.rem_u (local.get 0) (i32.const 7)) (i32.rem_u (local.get 0) (i32.const 9))))))" };
    constexpr auto RemainderOfSumText = std::string_view { R"((module
        (func (param i32 i32) (result i32) (i32.rem_u (i32.add (local.get 0) (local.get 1)) (i32.const 7)))))" };
    constexpr auto ConversionsText = std::string_view { R"((module
        (func (param i32) (result f64)
            (f64.add (f64.convert_i32_u (local.get 0)) (f64.promote_f32 (f32.convert_i32_u (local.get 0)))))))" };
    constexpr auto TableTwiceText = std::string_view { R"((module (table 2 funcref)
        (func (param i32) (result i32)
            (i32.add (ref.is_null (table.get 0 (local.get 0))) (ref.is_null (table.get 0 (local.get 0)))))))" };
    constexpr auto TableOneText = std::string_view { R"((module (table 2 funcref) (table 3 funcref)
        (func (param i32) (result i32) (ref.is_null (table.get 1 (local.get 0))))))" };
    constexpr auto TableSizesText = std::string_view { R"((module (table 2 funcref) (table 3 funcref)
        (func (result i32) (i32.add (table.size 0) (table.size 1)))))" };
    constexpr auto ArrayTwiceText = std::string_view { R"((module (type $a (array (mut i32)))
        (func (param (ref $a) i32 i32) (result i32)
            (i32.add (array.get $a (local.get 0) (local.get 1)) (array.get $a (local.get 0) (local.get 2))))))" };
    constexpr auto ArrayLengthAfterText = std::string_view { R"((module (type $a (array (mut i32)))
        (func (param (ref $a) i32) (result i32)
            (i32.add (array.get $a (local.get 0) (local.get 1)) (array.len (local.get 0))))))" };
    constexpr auto ArrayLengthText = std::string_view { R"((module (type $a (array (mut i64)))
        (func (param (ref $a)) (result i32) (array.len (local.get 0)))))" };
    constexpr auto ArraysText = std::string_view { R"((module (type $a (array (mut i8)))
        (func (param (ref $a) (ref $a) i32) (result i32)
            (i32.add (array.get_u $a (local.get 0) (local.get 2)) (array.get_s $a (local.get 1) (local.get 2))))))" };
    constexpr auto SelectLessText = std::string_view { R"((module
        (func (param i32 i32 i32 i32) (result i32) (select (local.get 1) (local.get 2) (i32.lt_s (local.get 0) (local.get 3))))))" };
    constexpr auto SelectByteText = std::string_view { R"((module
        (func (param i32 i32 i32) (result i32) (select (local.get 1) (local.get 2) (i32.lt_u (local.get 0) (i32.const 5))))))" };
    constexpr auto SelectWordText = std::string_view { R"((module
        (func (param i64 i64 i64) (result i64) (select (local.get 1) (local.get 2) (i64.ge_s (local.get 0) (i64.const 1000))))))" };
    constexpr auto SelectZeroText = std::string_view { R"((module
        (func (param i64 i32 i32) (result i32) (select (local.get 1) (local.get 2) (i64.eqz (local.get 0))))))" };
    constexpr auto SelectFloatText = std::string_view { R"((module
        (func (param f64 f64 i32 i32) (result i32) (select (local.get 2) (local.get 3) (f64.lt (local.get 0) (local.get 1))))))" };
    constexpr auto SelectFloatSwappedText = std::string_view { R"((module
        (func (param f32 f32 f64 f64) (result f64) (select (local.get 2) (local.get 3) (f32.gt (local.get 0) (local.get 1))))))" };
    constexpr auto SelectNullText = std::string_view { R"((module
        (func (param funcref v128 v128) (result v128) (select (local.get 1) (local.get 2) (ref.is_null (local.get 0))))))" };
    constexpr auto SelectTestedText = std::string_view { R"((module
        (func (param i32 i32 i32) (result i32) (select (local.get 1) (local.get 2) (i32.and (local.get 0) (i32.const 8))))))" };
    constexpr auto SelectUntestedText = std::string_view { R"((module
        (func (param i64 i32 i32) (result i32)
            (select (local.get 1) (local.get 2) (i64.eqz (i64.and (local.get 0) (i64.const 255)))))))" };
    constexpr auto CallRefText = std::string_view { R"((module (type $t (func (param i32) (result i32)))
        (elem declare func 0)
        (func (type $t) (call_ref $t (local.get 0) (ref.func 0)))))" };
    constexpr auto TableSetText = std::string_view { R"((module (table 2 funcref) (elem declare func 0)
        (func (param i32) (table.set 0 (local.get 0) (ref.func 0)))))" };
    constexpr auto TestFunctionText = std::string_view { R"((module (type $t (func))
        (func (param funcref) (result i32) (ref.test (ref $t) (local.get 0)))))" };
    // clang-format on
    return {
        { "zeroExtended", "zero-extended index twice", UnguardedAddress, off, LoadTwiceText, parity },
        { "zeroExtended", "zero-extended index known", UnguardedAddress, off, LoadOfSumText, parity },
        { "zeroExtended", "zero-extended index checked", CheckMemory, on, LoadTwiceText, none },
        { "zeroExtended", "zero-extended index checked off", CheckMemory, off, LoadTwiceText, none },
        { "zeroExtended", "zero-extended quotient", I32DivUConstant, on, QuotientText },
        { "zeroExtended", "zero-extended remainder", I32RemUConstant, on, RemainderText },
        { "zeroExtended", "zero-extended remainder known", I32RemUConstant, on, RemainderOfSumText },
        { "zeroExtended", "zero-extended conversions", F32ConvertI32U, on, ConversionsText },
        { "zeroExtended", "zero-extended table index", CheckTable, on, TableTwiceText },
        { "zeroExtended", "zero-extended table index off", CheckTable, off, TableTwiceText },
        { "boundLess", "bound less thrice", CheckMemory, on, LoadThriceText, none },
        { "boundLess", "bound less thrice off", CheckMemory, off, LoadThriceText, none },
        { "boundLess", "bound less of sizes", CheckMemory, on, LoadSizesText, none },
        { "boundLess", "bound less across blocks", CheckMemory, on, LoadAcrossBlocksText, none },
        { "checkedArray", "checked array twice", CheckArrayIndex, on, ArrayTwiceText },
        { "checkedArray", "checked array length after", ArrayLength, on, ArrayLengthAfterText },
        { "checkedArray", "checked array length", ArrayLength, on, ArrayLengthText },
        { "checkedArray", "checked arrays", CheckArrayIndex, off, ArraysText },
        { "foldedComparison", "folded less", SelectCompare, on, SelectLessText },
        { "foldedComparison", "folded byte immediate", SelectCompare, on, SelectByteText },
        { "foldedComparison", "folded word immediate", SelectCompare, on, SelectWordText },
        { "foldedComparison", "folded zero test", SelectCompare, on, SelectZeroText },
        { "foldedComparison", "folded float", SelectCompare, on, SelectFloatText },
        { "foldedComparison", "folded float swapped", SelectCompare, on, SelectFloatSwappedText },
        { "foldedComparison", "folded null test", SelectCompare, on, SelectNullText },
        { "foldedComparison", "folded and", SelectCompare, on, SelectTestedText },
        { "foldedComparison", "folded and's zero test", SelectCompare, on, SelectUntestedText },
        { "foldedComparison", "folded vex", SelectCompare, on, SelectNullText, none, "AVX2" },
        { "tableView", "table view of table 0", CheckTable, on, TableTwiceText },
        { "tableView", "table view of table 1", CheckTable, on, TableOneText },
        { "tableView", "table sizes", TableSize, on, TableSizesText },
        { "dispatchRows", "dispatch rows of a call_ref", CheckFunctionReference, on, CallRefText },
        { "dispatchRows", "dispatch rows of a call_ref off", CheckFunctionReference, off, CallRefText },
        { "dispatchRows", "dispatch rows of table.set", StoreTableElement, on, TableSetText },
        { "dispatchRows", "dispatch rows of a function cast", TestCast, on, TestFunctionText },
    };
}

/// The text cases of the control families (#541's L1): a branch on a register, a branch of each comparison
/// folded into it (an integer compare, of an immediate, a zero test, an and's test, a float ordering, a null
/// test), an unconditional trap, and a trap on a condition, folded (a zero divisor, a null) and not (a
/// signed division's overflow).
std::vector<TextCase> branchTrapTextCases()
{
    using enum SelectionRowId;
    auto const on = SpectreGuard::Enabled;
    // clang-format off
    constexpr auto BranchText = std::string_view { R"((module
        (func (param i32) (result i32)
            (if (result i32) (local.get 0) (then (i32.const 1)) (else (i32.const 2))))))" };
    constexpr auto BranchLoopText = std::string_view { R"((module
        (func (param i32) (result i32)
            (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))))" };
    constexpr auto CompareText = std::string_view { R"((module
        (func (param i32 i32) (result i32)
            (if (result i32) (i32.lt_s (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))" };
    constexpr auto CompareImmediateText = std::string_view { R"((module
        (func (param i64) (result i32)
            (if (result i32) (i64.gt_u (local.get 0) (i64.const 1000)) (then (i32.const 1)) (else (i32.const 2))))))" };
    constexpr auto ZeroTestText = std::string_view { R"((module
        (func (param i32) (result i32)
            (loop $l (br_if $l (i32.eqz (local.get 0)))) (local.get 0))))" };
    constexpr auto AndTestText = std::string_view { R"((module
        (func (param i32) (result i32)
            (if (result i32) (i32.and (local.get 0) (i32.const 4)) (then (i32.const 1)) (else (i32.const 2))))))" };
    constexpr auto FloatText = std::string_view { R"((module
        (func (param f64 f64) (result i32)
            (if (result i32) (f64.lt (local.get 0) (local.get 1)) (then (i32.const 1)) (else (i32.const 2))))))" };
    constexpr auto NullTestText = std::string_view { R"((module
        (func (param externref) (result i32)
            (if (result i32) (ref.is_null (local.get 0)) (then (i32.const 1)) (else (i32.const 2))))))" };
    constexpr auto TrapText = std::string_view { R"((module
        (func (param i32) (result i32)
            (if (local.get 0) (then (unreachable))) (local.get 0))))" };
    constexpr auto DivideText = std::string_view { R"((module
        (func (param i32 i32) (result i32) (i32.div_u (local.get 0) (local.get 1)))))" };
    constexpr auto SignedDivideText = std::string_view { R"((module
        (func (param i64 i64) (result i64) (i64.div_s (local.get 0) (local.get 1)))))" };
    constexpr auto NonNullText = std::string_view { R"((module
        (func (param externref) (result externref) (ref.as_non_null (local.get 0)))))" };
    constexpr auto LoopDivideText = std::string_view { R"((module
        (func (param i32 i32) (result i32)
            (loop $l (local.set 0 (i32.div_u (local.get 0) (local.get 1))) (br_if $l (local.get 0)))
            (local.get 0))))" };
    // clang-format on
    return {
        { "branchTrap", "branch of an if", Branch, on, BranchText },
        { "branchTrap", "branch of a loop", Branch, on, BranchLoopText },
        { "branchTrap", "branch compare", BranchCompare, on, CompareText },
        { "branchTrap", "branch compare immediate", BranchCompare, on, CompareImmediateText },
        { "branchTrap", "branch zero test", BranchCompare, on, ZeroTestText },
        { "branchTrap", "branch and test", BranchCompare, on, AndTestText },
        { "branchTrap", "branch float", BranchCompare, on, FloatText },
        { "branchTrap", "branch null test", BranchCompare, on, NullTestText },
        { "branchTrap", "trap", Trap, on, TrapText },
        { "branchTrap", "trap if overflow", TrapIf, on, SignedDivideText },
        { "branchTrap", "trap if zero divisor", TrapIfCompare, on, DivideText },
        { "branchTrap", "trap if null", TrapIfCompare, on, NonNullText },
        { "branchTrap", "trap if in a loop", TrapIfCompare, on, LoopDivideText },
    };
}

/// The text cases of the context and poll families (#541's L2): the step countdown and memory 0's base and
/// bound loaded, the countdown stored before a call, named to a trap site, and taken past a callee's entry,
/// the interrupt flag's address, a loop's poll of both and of the countdown alone. (A stored poll past the
/// function's entry, PollStored's own row, comes of no module: translation emits only the entry's.)
std::vector<TextCase> pollTextCases()
{
    using enum SelectionRowId;
    auto const on = SpectreGuard::Enabled;
    // clang-format off
    constexpr auto LoopText = std::string_view { R"((module
        (func (param i32) (result i32)
            (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))))" };
    constexpr auto MemoryText = std::string_view { R"((module (memory 1)
        (func (param i32) (result i32) (i32.load (local.get 0)))))" };
    constexpr auto CallText = std::string_view { R"((module
        (func (param i32) (result i32)
            (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (call $g (local.get 0)))
        (func $g (param i32) (result i32)
            (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))))" };
    constexpr auto LeafCallText = std::string_view { R"((module
        (func (param i32) (result i32)
            (i32.add (call $leaf (local.get 0)) (call $leaf (local.get 0))))
        (func $leaf (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))))" };
    constexpr auto LoopCallText = std::string_view { R"((module
        (func (param i32) (result i32)
            (loop $l (br_if $l (call $g (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))) (local.get 0))
        (func $g (param i32) (result i32)
            (loop $l (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1))))) (local.get 0))))" };
    constexpr auto TrapCountdownText = std::string_view { R"((module
        (func (param i32 i32) (result i32)
            (loop $l (local.set 0 (i32.div_u (local.get 0) (local.get 1))) (br_if $l (local.get 0)))
            (local.get 0))))" };
    // clang-format on
    return {
        { "poll", "load countdown", LoadContext, on, LoopText },
        { "poll", "load memory", LoadContext, on, MemoryText },
        { "poll", "store countdown", StoreContext, on, CallText },
        { "poll", "trap countdown", TrapCountdown, on, TrapCountdownText },
        { "poll", "countdown past entry", CountdownPastEntry, on, LeafCallText },
        { "poll", "interrupt flag address", InterruptFlagAddress, on, LoopText },
        { "poll", "poll", Poll, on, LoopText },
        { "poll", "poll countdown", PollCountdown, on, LoopCallText },
    };
}

/// The text cases of the bulk memory family (#541's L7): memory.copy within one memory (memory 0, or another)
/// and across two, past an offset span or of none (a memory of minimum 0), of a dynamic and a constant count;
/// memory.fill of either span and count; a shared memory's copy and fill; each under the Spectre guard and
/// without it, and the Microsoft x64 convention's clobbers.
std::vector<TextCase> bulkMemoryTextCases()
{
    using enum SelectionRowId;
    using isoline::compiler::machine::OperatingSystemAbi;
    auto const on = SpectreGuard::Enabled;
    auto const off = SpectreGuard::Disabled;
    // clang-format off
    constexpr auto CopyText = std::string_view { R"((module (memory 3)
        (func (param i32 i32 i32) (memory.copy (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto CopyConstantText = std::string_view { R"((module (memory 3)
        (func (param i32 i32) (memory.copy (local.get 0) (local.get 1) (i32.const 16)))))" };
    constexpr auto CopyAcrossText = std::string_view { R"((module (memory 3) (memory $b 4)
        (func (param i32 i32 i32) (memory.copy $b 0 (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto CopyNoSpanText = std::string_view { R"((module (memory 1) (memory $z 0)
        (func (param i32 i32 i32) (memory.copy $z $z (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto SharedCopyText = std::string_view { R"((module (memory 3 3 shared)
        (func (param i32 i32 i32) (memory.copy (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto SharedCopyAcrossText = std::string_view { R"((module (memory 3) (memory $s 3 3 shared)
        (func (param i32 i32 i32) (memory.copy 0 $s (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto FillText = std::string_view { R"((module (memory 3)
        (func (param i32 i32 i32) (memory.fill (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto FillConstantText = std::string_view { R"((module (memory 3)
        (func (param i32 i32) (memory.fill (local.get 0) (i32.const 7) (local.get 1)))))" };
    constexpr auto FillNoSpanText = std::string_view { R"((module (memory 1) (memory $z 0)
        (func (param i32 i32 i32) (memory.fill $z (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto SharedFillText = std::string_view { R"((module (memory 3 3 shared)
        (func (param i32 i32 i32) (memory.fill (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto CopyPageText = std::string_view { R"((module (memory 1)
        (func (param i32 i32 i32) (memory.copy (local.get 0) (local.get 1) (local.get 2)))))" };
    // clang-format on
    return {
        { "bulk", "copy one page", CopyMemory, on, CopyPageText },
        { "bulk", "copy", CopyMemory, on, CopyText },
        { "bulk", "copy unguarded", CopyMemory, off, CopyText },
        { "bulk",
          "copy windows",
          CopyMemory,
          on,
          CopyText,
          GuardLayout::None,
          {},
          OperatingSystemAbi::Windows },
        { "bulk", "copy constant count", CopyMemory, on, CopyConstantText },
        { "bulk", "copy across", CopyMemory, on, CopyAcrossText },
        { "bulk", "copy no span", CopyMemory, on, CopyNoSpanText },
        { "bulk", "shared copy", SharedCopyMemory, on, SharedCopyText },
        { "bulk", "shared copy unguarded", SharedCopyMemory, off, SharedCopyText },
        { "bulk",
          "shared copy windows",
          SharedCopyMemory,
          on,
          SharedCopyText,
          GuardLayout::None,
          {},
          OperatingSystemAbi::Windows },
        { "bulk", "shared copy across", SharedCopyMemory, on, SharedCopyAcrossText },
        { "bulk", "fill", FillMemory, on, FillText },
        { "bulk", "fill unguarded", FillMemory, off, FillText },
        { "bulk",
          "fill windows",
          FillMemory,
          on,
          FillText,
          GuardLayout::None,
          {},
          OperatingSystemAbi::Windows },
        { "bulk", "fill constant value", FillMemory, on, FillConstantText },
        { "bulk", "fill no span", FillMemory, on, FillNoSpanText },
        { "bulk", "shared fill", SharedFillMemory, on, SharedFillText },
        { "bulk", "shared fill unguarded", SharedFillMemory, off, SharedFillText },
    };
}

/// The text cases of the frames' selection rows (#541's L3): enter_frame at the entry, which the prologue
/// runs (its Entry pseudo-instruction's charge or check and cost), of a frame charged (a caller's) and only
/// checked (a leaf's); enter_frame where the prologue cannot run it, charged and only checked, of a cost of
/// an 8-bit immediate, a 32-bit one and past INT32_MAX; leave_frame of each; and return of no value, of
/// values in each result register, and of values past them in the caller's result area, of each slot class.
std::vector<TextCase> frameTextCases()
{
    using enum SelectionRowId;
    auto const on = SpectreGuard::Enabled;
    constexpr auto Large = uint64_t { 1 } << 33U;
    // clang-format off
    constexpr auto LeafText = std::string_view { R"((module
        (func (param i32) (result i32) (i32.add (local.get 0) (i32.const 1)))))" };
    constexpr auto CallerText = std::string_view { R"((module
        (func (param i32) (result i32) (i32.add (call 1 (local.get 0)) (i32.const 1)))
        (func (param i32) (result i32) (local.get 0))))" };
    constexpr auto NothingText = std::string_view { R"((module (func)))" };
    constexpr auto RegistersText = std::string_view { R"((module
        (func (param i32 i64 f32 f64) (result i32 i64 f32 f64)
            (local.get 0) (local.get 1) (local.get 2) (local.get 3))))" };
    constexpr auto AreaText = std::string_view { R"((module
        (func (param i32 f64 externref v128) (result i32 f64 externref i32 f64 i32 v128 f32 v128 i64)
            (local.get 0) (local.get 1) (local.get 2) (local.get 0) (local.get 1) (local.get 0) (local.get 3)
            (f32.const 1.5) (local.get 3) (i64.const 7))))" };
    // clang-format on
    auto const late = FramePlacement::Late;
    using isoline::compiler::machine::OperatingSystemAbi;
    auto const systemV = OperatingSystemAbi::SystemV;
    return {
        { "frame", "enter at entry charged", EnterFrameAtEntry, on, CallerText },
        { "frame", "enter at entry checked", EnterFrameAtEntry, on, LeafText },
        { "frame", "enter at entry charged imm32", EnterFrameAtEntry, on, CallerText, {}, {}, systemV, 128 },
        { "frame", "enter charged", EnterFrame, on, CallerText, {}, {}, systemV, 0, late },
        { "frame", "enter charged imm32", EnterFrame, on, CallerText, {}, {}, systemV, 128, late },
        { "frame", "enter charged register", EnterFrame, on, CallerText, {}, {}, systemV, Large, late },
        { "frame", "enter checked", EnterFrame, on, LeafText, {}, {}, systemV, 0, late },
        { "frame", "enter checked imm32", EnterFrame, on, LeafText, {}, {}, systemV, 128, late },
        { "frame", "enter checked register", EnterFrame, on, LeafText, {}, {}, systemV, Large, late },
        { "frame", "leave", LeaveFrame, on, CallerText },
        { "frame", "leave imm32", LeaveFrame, on, CallerText, {}, {}, systemV, 200 },
        { "frame", "leave register", LeaveFrame, on, CallerText, {}, {}, systemV, Large },
        { "frame", "return one", Return, on, LeafText },
        { "frame", "return nothing", Return, on, NothingText },
        { "frame", "return registers", Return, on, RegistersText },
        { "frame", "return area", Return, on, AreaText },
        { "frame", "return area windows", Return, on, AreaText, {}, {}, OperatingSystemAbi::Windows },
    };
}

/// The text cases of the calls' selection rows (#541's L4): a direct call of 0, 1, 7, 9 and 20 arguments of
/// each class (some on the stack) and of results in registers and past them in an area; a host import's call,
/// of few arguments and of more than its registers, under System V and Windows (its shadow space);
/// call_indirect and call_ref; and a runtime stub's call (CallStub) of a word, of an I32 widened and of
/// several words.
std::vector<TextCase> callTextCases()
{
    using enum SelectionRowId;
    using isoline::compiler::machine::OperatingSystemAbi;
    auto const on = SpectreGuard::Enabled;
    auto const windows = OperatingSystemAbi::Windows;
    // clang-format off
    constexpr auto NoArgumentsText = std::string_view { R"((module
        (func (call 1)) (func)))" };
    constexpr auto OneText = std::string_view { R"((module
        (func (param i32) (result i32) (call 1 (local.get 0))) (func (param i32) (result i32) (local.get 0))))" };
    constexpr auto SevenText = std::string_view { R"((module
        (func (param i32 i64 f32 f64 v128) (result f64)
            (call 1 (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 0) (local.get 3)))
        (func (param i32 i64 f32 f64 v128 i32 f64) (result f64) (local.get 6))))" };
    constexpr auto NineText = std::string_view { R"((module
        (func (param i32 i64) (result i64)
            (call 1 (local.get 0) (local.get 1) (local.get 0) (local.get 1) (local.get 0) (local.get 1) (local.get 0)
                    (local.get 1) (local.get 0)))
        (func (param i32 i64 i32 i64 i32 i64 i32 i64 i32) (result i64) (local.get 7))))" };
    constexpr auto TwentyText = std::string_view { R"((module
        (func (param i32 i64 f32 f64 v128 externref) (result i32)
            (call 1 (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
                    (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
                    (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
                    (local.get 0) (local.get 3)))
        (func (param i32 i64 f32 f64 v128 externref i32 i64 f32 f64 v128 externref i32 i64 f32 f64 v128 externref
                     i32 f64) (result i32) (local.get 18))))" };
    constexpr auto ResultsText = std::string_view { R"((module
        (func (param i32) (result i32)
            (call 1 (local.get 0)) (drop) (drop) (drop) (drop) (drop) (drop) (drop))
        (func (param i32) (result i32 f64 i64 f32 v128 i32 f64 i32)
            (local.get 0) (f64.const 1) (i64.const 2) (f32.const 3) (v128.const i64x2 4 5) (local.get 0)
            (f64.const 6) (local.get 0))))" };
    constexpr auto ImportText = std::string_view { R"((module
        (import "m" "f" (func $f (param i32 i64 f64) (result i64)))
        (func (param i32 i64 f64) (result i64) (call $f (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto ImportManyText = std::string_view { R"((module
        (import "m" "f" (func $f (param i32 i64 f32 f64 i32 i64 f32 f64 i32 i64) (result f64)))
        (func (param i32 i64 f32 f64) (result f64)
            (call $f (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 0) (local.get 1)
                     (local.get 2) (local.get 3) (local.get 0) (local.get 1)))))" };
    constexpr auto IndirectText = std::string_view { R"((module (type $t (func (param i32 f64) (result i32)))
        (table 2 funcref)
        (func (param i32 f64) (result i32) (call_indirect (type $t) (local.get 0) (local.get 1) (local.get 0)))))" };
    constexpr auto ReferenceText = std::string_view { R"((module (type $t (func (param i32 f64) (result i32)))
        (elem declare func 0)
        (func (type $t) (call_ref $t (local.get 0) (local.get 1) (ref.func 0)))))" };
    constexpr auto GrowText = std::string_view { R"((module (memory 1)
        (func (param i32) (result i32) (memory.grow (local.get 0)))))" };
    constexpr auto TableGrowText = std::string_view { R"((module (table 1 funcref)
        (func (param i32) (result i32) (table.grow 0 (ref.null func) (local.get 0)))))" };
    constexpr auto InitText = std::string_view { R"((module (memory 1) (data "abc")
        (func (param i32 i32 i32) (memory.init 0 (local.get 0) (local.get 1) (local.get 2)))))" };
    // clang-format on
    return {
        { "call", "call none", Call, on, NoArgumentsText },
        { "call", "call one", Call, on, OneText },
        { "call", "call seven", Call, on, SevenText },
        { "call", "call nine", Call, on, NineText },
        { "call", "call twenty", Call, on, TwentyText },
        { "call", "call results", Call, on, ResultsText },
        { "call", "call windows", Call, on, TwentyText, {}, {}, windows },
        { "call", "import", CallImport, on, ImportText },
        { "call", "import many", CallImport, on, ImportManyText },
        { "call", "import windows", CallImport, on, ImportText, {}, {}, windows },
        { "call", "import many windows", CallImport, on, ImportManyText, {}, {}, windows },
        { "call", "indirect", CallIndirect, on, IndirectText },
        { "call", "reference", CallReference, on, ReferenceText },
        { "call", "stub grow", CallStub, on, GrowText },
        { "call", "stub grow windows", CallStub, on, GrowText, {}, {}, windows },
        { "call", "stub table grow", CallStub, on, TableGrowText },
        { "call", "stub init", CallStub, on, InitText },
    };
}

/// The text cases of the tail calls' selection rows (#541's L5): return_call of 0, 1, 7 and 20 arguments of
/// each class (some on the stack, under System V and Windows), of the function itself, of results past the
/// result registers (the caller's area forwarded), and from a function with stack arguments of its own to one
/// with fewer; return_call of a host import, of few arguments and of more than its registers, under System V
/// and Windows; return_call_indirect and return_call_ref.
std::vector<TextCase> tailCallTextCases()
{
    using enum SelectionRowId;
    using isoline::compiler::machine::OperatingSystemAbi;
    auto const on = SpectreGuard::Enabled;
    auto const windows = OperatingSystemAbi::Windows;
    // clang-format off
    constexpr auto NoArgumentsText = std::string_view { R"((module
        (func (return_call 1)) (func)))" };
    constexpr auto OneText = std::string_view { R"((module
        (func (param i32) (result i32) (return_call 1 (local.get 0))) (func (param i32) (result i32) (local.get 0))))" };
    constexpr auto SevenText = std::string_view { R"((module
        (func (param i32 i64 f32 f64 v128) (result f64)
            (return_call 1 (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 0)
                           (local.get 3)))
        (func (param i32 i64 f32 f64 v128 i32 f64) (result f64) (local.get 6))))" };
    constexpr auto TwentyText = std::string_view { R"((module
        (func (param i32 i64 f32 f64 v128 externref) (result i32)
            (return_call 1 (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
                           (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
                           (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
                           (local.get 0) (local.get 3)))
        (func (param i32 i64 f32 f64 v128 externref i32 i64 f32 f64 v128 externref i32 i64 f32 f64 v128 externref
                     i32 f64) (result i32) (local.get 18))))" };
    constexpr auto SelfText = std::string_view { R"((module
        (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)
            (return_call 0 (local.get 9) (local.get 8) (local.get 7) (local.get 6) (local.get 5) (local.get 4)
                           (local.get 3) (local.get 2) (local.get 1) (local.get 0)))))" };
    constexpr auto ResultsText = std::string_view { R"((module
        (func (param i32) (result i32 f64 i64 f32 v128 i32 f64 i32) (return_call 1 (local.get 0)))
        (func (param i32) (result i32 f64 i64 f32 v128 i32 f64 i32)
            (local.get 0) (f64.const 1) (i64.const 2) (f32.const 3) (v128.const i64x2 4 5) (local.get 0)
            (f64.const 6) (local.get 0))))" };
    constexpr auto IncomingText = std::string_view { R"((module
        (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)
            (return_call 1 (local.get 11) (local.get 10) (local.get 9) (local.get 8) (local.get 7) (local.get 6)
                           (local.get 5) (local.get 4)))
        (func (param i64 i64 i64 i64 i64 i64 i64 i64) (result i64) (local.get 7))))" };
    constexpr auto ImportText = std::string_view { R"((module
        (import "m" "f" (func $f (param i32 i64 f64) (result i64)))
        (func (param i32 i64 f64) (result i64) (return_call $f (local.get 0) (local.get 1) (local.get 2)))))" };
    constexpr auto ImportManyText = std::string_view { R"((module
        (import "m" "f" (func $f (param i32 i64 f32 f64 i32 i64 f32 f64 i32 i64) (result f64)))
        (func (param i32 i64 f32 f64) (result f64)
            (return_call $f (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 0) (local.get 1)
                            (local.get 2) (local.get 3) (local.get 0) (local.get 1)))))" };
    constexpr auto IndirectText = std::string_view { R"((module (type $t (func (param i32 f64) (result i32)))
        (table 2 funcref)
        (func (param i32 f64) (result i32)
            (return_call_indirect (type $t) (local.get 0) (local.get 1) (local.get 0)))))" };
    constexpr auto ReferenceText = std::string_view { R"((module (type $t (func (param i32 f64) (result i32)))
        (elem declare func 0)
        (func (type $t) (return_call_ref $t (local.get 0) (local.get 1) (ref.func 0)))))" };
    // clang-format on
    return {
        { "tail", "tail none", ReturnCall, on, NoArgumentsText },
        { "tail", "tail one", ReturnCall, on, OneText },
        { "tail", "tail seven", ReturnCall, on, SevenText },
        { "tail", "tail twenty", ReturnCall, on, TwentyText },
        { "tail", "tail twenty windows", ReturnCall, on, TwentyText, {}, {}, windows },
        { "tail", "tail self", ReturnCall, on, SelfText },
        { "tail", "tail results", ReturnCall, on, ResultsText },
        { "tail", "tail incoming", ReturnCall, on, IncomingText },
        { "tail", "tail import", ReturnCallImport, on, ImportText },
        { "tail", "tail import many", ReturnCallImport, on, ImportManyText },
        { "tail", "tail import windows", ReturnCallImport, on, ImportText, {}, {}, windows },
        { "tail", "tail import many windows", ReturnCallImport, on, ImportManyText, {}, {}, windows },
        { "tail", "tail indirect", ReturnCallIndirect, on, IndirectText },
        { "tail", "tail reference", ReturnCallReference, on, ReferenceText },
    };
}

/// The text cases of the exceptions' selection rows (#541's L6): throw of no value, of one, of every type and
/// of more values than the argument registers, under System V and Windows (whose stub call returns its value
/// in memory); throw_ref; a landing pad's caught values of every type, by catch, catch_ref and
/// catch_all_ref; and a throw a try_table of the same function catches.
std::vector<TextCase> exceptionTextCases()
{
    using enum SelectionRowId;
    using isoline::compiler::machine::OperatingSystemAbi;
    auto const on = SpectreGuard::Enabled;
    auto const windows = OperatingSystemAbi::Windows;
    // clang-format off
    constexpr auto NoneText = std::string_view { R"((module (tag $e) (func (throw $e))))" };
    constexpr auto OneText = std::string_view { R"((module (tag $e (param i32))
        (func (param i32) (throw $e (local.get 0)))))" };
    constexpr auto EveryTypeText = std::string_view { R"((module (tag $e (param i32 i64 f32 f64 v128 externref funcref))
        (func (param i32 i64 f32 f64 v128 externref funcref)
            (throw $e (local.get 0) (local.get 1) (local.get 2) (local.get 3) (local.get 4) (local.get 5)
                      (local.get 6)))))" };
    constexpr auto ManyText = std::string_view { R"((module (tag $e (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64))
        (func (param i64)
            (throw $e (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
                      (local.get 0) (local.get 0) (local.get 0) (local.get 0)))))" };
    constexpr auto ReferenceText = std::string_view { R"((module (func (param exnref) (throw_ref (local.get 0)))))" };
    constexpr auto CaughtText = std::string_view { R"((module (tag $e (param i32 i64 f32 f64 v128 externref))
        (func (result i32 i64 f32 f64 v128 externref)
            (block $h (result i32 i64 f32 f64 v128 externref)
                (try_table (catch $e $h) (call 1))
                (unreachable)))
        (func)))" };
    constexpr auto CaughtReferenceText = std::string_view { R"((module (tag $e (param f64 i32))
        (func (result f64 i32 exnref)
            (block $h (result f64 i32 exnref)
                (try_table (catch_ref $e $h) (call 1))
                (unreachable)))
        (func)))" };
    constexpr auto CaughtAllText = std::string_view { R"((module (tag $e (param i64))
        (func (param i64) (result i64)
            (block $all (result exnref)
                (block $h (result i64)
                    (try_table (catch $e $h) (catch_all_ref $all) (call 1 (local.get 0)))
                    (return (i64.const 0)))
                (return))
            (throw_ref))
        (func (param i64) (throw 0 (local.get 0)))))" };
    constexpr auto LocalText = std::string_view { R"((module (tag $e (param i32))
        (func (param i32) (result i32)
            (block $h (result i32)
                (try_table (catch $e $h) (throw $e (local.get 0)))
                (unreachable))
            (i32.const 1) (i32.add))))" };
    // clang-format on
    return {
        { "exceptions", "throw none", Throw, on, NoneText },
        { "exceptions", "throw one", Throw, on, OneText },
        { "exceptions", "throw every type", Throw, on, EveryTypeText },
        { "exceptions", "throw every type windows", Throw, on, EveryTypeText, {}, {}, windows },
        { "exceptions", "throw many", Throw, on, ManyText },
        { "exceptions", "throw many windows", Throw, on, ManyText, {}, {}, windows },
        { "exceptions", "throw ref", ThrowReference, on, ReferenceText },
        { "exceptions", "throw ref windows", ThrowReference, on, ReferenceText, {}, {}, windows },
        { "exceptions", "caught", CaughtValue, on, CaughtText },
        { "exceptions", "caught windows", CaughtValue, on, CaughtText, {}, {}, windows },
        { "exceptions", "caught ref", CaughtValue, on, CaughtReferenceText },
        { "exceptions", "caught all ref", ThrowReference, on, CaughtAllText },
        { "exceptions", "throw caught here", Throw, on, LocalText },
    };
}

/// The text cases of the stub calls a row makes (#541's L6, whose stub calls go through L4's stub rows): a
/// v128 stub's two calls (Halves) and a float stub's bits (Bits), under System V and Windows, and
/// array.copy's CopyElements, a StubCall step, under Windows.
std::vector<TextCase> stubCallTextCases()
{
    using enum SelectionRowId;
    using isoline::compiler::machine::OperatingSystemAbi;
    auto const on = SpectreGuard::Enabled;
    auto const windows = OperatingSystemAbi::Windows;
    // clang-format off
    constexpr auto SwizzleText = std::string_view { R"((module
        (func (param v128 v128) (result v128) (i8x16.swizzle (local.get 0) (local.get 1)))))" };
    constexpr auto CeilText = std::string_view { R"((module (func (param f32) (result f32) (f32.ceil (local.get 0)))))" };
    constexpr auto FloorText = std::string_view { R"((module (func (param f64) (result f64) (f64.floor (local.get 0)))))" };
    constexpr auto ArrayCopyText = std::string_view { R"((module (type $a (array (mut i32)))
        (func (param (ref $a) (ref $a) i32)
            (array.copy $a $a (local.get 0) (local.get 2) (local.get 1) (local.get 2) (local.get 2)))))" };
    // clang-format on
    return {
        { "stubs", "stub swizzle", I8x16Swizzle, on, SwizzleText },
        { "stubs", "stub swizzle windows", I8x16Swizzle, on, SwizzleText, {}, {}, windows },
        { "stubs", "stub ceil", F32Ceil, on, CeilText },
        { "stubs", "stub floor windows", F64Floor, on, FloorText, {}, {}, windows },
        { "stubs", "stub array copy windows", CopyArrayInline, on, ArrayCopyText, {}, {}, windows },
    };
}

/// Every text case.
std::vector<TextCase> textCases()
{
    using enum SelectionRowId;
    auto const on = SpectreGuard::Enabled;
    auto const off = SpectreGuard::Disabled;
    // clang-format off
    constexpr auto TableGetText = std::string_view { R"((module (table 2 funcref)
        (func (param i32) (result i32) (ref.is_null (table.get 0 (local.get 0))))))" };
    constexpr auto TableGet64Text = std::string_view { R"((module (table i64 2 funcref)
        (func (param i64) (result i32) (ref.is_null (table.get 0 (local.get 0))))))" };
    constexpr auto TableGet1Text = std::string_view { R"((module (table 2 funcref) (table 2 funcref)
        (func (param i32) (result i32) (ref.is_null (table.get 1 (local.get 0))))))" };
    constexpr auto CallIndirectText = std::string_view { R"((module (type $t (func (param i32) (result i32)))
        (table 2 funcref)
        (func (type $t) (call_indirect (type $t) (local.get 0) (local.get 0)))))" };
    constexpr auto CallIndirect64Text = std::string_view { R"((module (type $t (func (param i64) (result i32)))
        (table i64 2 funcref)
        (func (type $t) (call_indirect (type $t) (local.get 0) (local.get 0)))))" };
    constexpr auto CallRefText = std::string_view { R"((module (type $t (func (param i32) (result i32)))
        (elem declare func 0)
        (func (type $t) (call_ref $t (local.get 0) (ref.func 0)))))" };
    constexpr auto CallRefNullableText = std::string_view { R"((module (type $t (func (param i32) (result i32)))
        (elem declare func 0)
        (func (type $t) (call_ref $t (local.get 0)
            (if (result (ref null $t)) (local.get 0) (then (ref.func 0)) (else (ref.null $t)))))))" };
    constexpr auto ArrayI32Text = std::string_view { R"((module (type $a (array (mut i32)))
        (func (param i32) (result i32) (array.get $a (array.new $a (local.get 0) (i32.const 3)) (local.get 0)))))" };
    constexpr auto ArrayI8Text = std::string_view { R"((module (type $a (array (mut i8)))
        (func (param i32) (result i32) (array.get_u $a (array.new $a (local.get 0) (i32.const 3)) (local.get 0)))))" };
    constexpr auto ArrayI64Text = std::string_view { R"((module (type $a (array (mut i64)))
        (func (param i32) (result i32)
            (i32.wrap_i64 (array.get $a (array.new $a (i64.const 5) (i32.const 3)) (local.get 0))))))" };
    constexpr auto ArrayV128Text = std::string_view { R"((module (type $a (array (mut v128)))
        (func (param i32) (result i32)
            (i32x4.extract_lane 0 (array.get $a (array.new $a (v128.const i32x4 1 2 3 4) (i32.const 3)) (local.get 0))))))" };
    constexpr auto Atomic0Text = std::string_view { R"((module (memory 1)
        (func (param i32) (result i32) (i32.atomic.load (local.get 0)))))" };
    constexpr auto Atomic6Text = std::string_view { R"((module (memory 1)
        (func (param i32) (result i32) (i32.atomic.load offset=6 (local.get 0)))))" };
    constexpr auto Atomic64Text = std::string_view { R"((module (memory 1)
        (func (param i32) (result i32) (i32.wrap_i64 (i64.atomic.load offset=13 (local.get 0))))))" };
    constexpr auto Atomic8Text = std::string_view { R"((module (memory 1)
        (func (param i32) (result i32) (i32.atomic.load8_u offset=3 (local.get 0)))))" };
    auto cases = std::vector<TextCase> {
        { "table", "table get on", CheckTable, on, TableGetText },
        { "table", "table get off", CheckTable, off, TableGetText },
        { "table", "table get i64 on", CheckTable, on, TableGet64Text },
        { "table", "table get table 1", CheckTable, on, TableGet1Text },
        { "table", "call indirect on", LoadTableRow, on, CallIndirectText },
        { "table", "call indirect off", LoadTableRow, off, CallIndirectText },
        { "table", "call indirect i64 on", LoadTableRow, on, CallIndirect64Text },
        { "table", "call ref on", CheckFunctionReference, on, CallRefText },
        { "table", "call ref off", CheckFunctionReference, off, CallRefText },
        { "table", "call ref nullable on", CheckFunctionReference, on, CallRefNullableText },
        { "table", "call ref nullable off", CheckFunctionReference, off, CallRefNullableText },
        { "array", "array i32 on", CheckArrayIndex, on, ArrayI32Text },
        { "array", "array i32 off", CheckArrayIndex, off, ArrayI32Text },
        { "array", "array i8 on", CheckArrayIndex, on, ArrayI8Text },
        { "array", "array i64 on", CheckArrayIndex, on, ArrayI64Text },
        { "array", "array v128 on", CheckArrayIndex, on, ArrayV128Text },
        { "array", "array v128 off", CheckArrayIndex, off, ArrayV128Text },
        { "alignment", "atomic offset 0", CheckAlignment, on, Atomic0Text },
        { "alignment", "atomic offset 6", CheckAlignment, on, Atomic6Text },
        { "alignment", "atomic i64 offset 13", CheckAlignment, on, Atomic64Text },
        { "alignment", "atomic byte offset 3", CheckAlignment, on, Atomic8Text },
    };
    // clang-format on
    std::ranges::copy(accessTextCases(), std::back_inserter(cases));
    return cases;
}

/// Checks every text case of @p family against the old emitters' function.
void checkTextFamily(std::string_view family);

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
/// What the old guard emitters selected for the access cases OldEmissions lacks, captured from the tree
/// before each guard was converted (X86_64Steps.captureOldGuardEmissions).
constexpr auto OldGuardEmissions = std::to_array<OldEmission>({
#include "testing/OldGuardEmissions.inc"
});

/// What the old emitters of the accesses, the atomics and the references selected for their text cases
/// (accessTextCases()), captured from the tree before any of their rows was converted
/// (X86_64Steps.captureOldAccessEmissions).
[[nodiscard]] std::span<OldEmission const> oldAccessEmissions()
{
    // Not constexpr: its text takes more steps than a constant may.
    static auto const emissions = std::to_array<OldEmission>({
#include "testing/OldAccessEmissions.inc"
    });
    return emissions;
}

/// What the old emitters of a jump, a switch and the FunctionEntry poll selected for their text cases
/// (controlTextCases()), captured from the tree before their rows were converted
/// (X86_64Steps.captureOldStageSevenEmissions at f35f397e6, since removed).
constexpr auto OldControlEmissions = std::to_array<OldEmission>({
#include "testing/OldControlEmissions.inc"
});

/// What the old emitter of array.copy's inline path selected for its text cases (arrayCopyTextCases()),
/// captured from the tree before its row was converted (X86_64Steps.captureOldStageSevenEmissions at
/// f35f397e6, since removed).
constexpr auto OldArrayCopyEmissions = std::to_array<OldEmission>({
#include "testing/OldArrayCopyEmissions.inc"
});

/// What the rows that derive a code-emitting provider selected for their text cases (providerTextCases()),
/// captured from the tree before the providers were made steps (X86_64Steps.captureOldProviderEmissions at
/// 7b3bc9b39, since removed).
constexpr auto OldProviderEmissions = std::to_array<OldEmission>({
#include "testing/OldProviderEmissions.inc"
});

/// Whether StepProviders.def's provider @p name emits code: none of that name does once it is steps.
bool providerEmitsCode(std::string_view name)
{
    return std::ranges::any_of(isoline::compiler::x86_64::StepProviderTable, [&](auto const& row) {
        return row.name == name && row.effect == isoline::compiler::machine::ProviderEffect::EmitsCode;
    });
}

/// Checks every case of providerTextCases() of @p family against its record in OldProviderEmissions, and that
/// the provider @p provider emits no code: its emission is the rows' steps (#541's L9).
void checkProviderFamily(std::string_view family, std::string_view provider)
{
    auto checked = 0;
    for (auto const& text: providerTextCases())
    {
        if (text.family != family)
            continue;
        INFO(text.name);
        auto const row = std::ranges::find(OldProviderEmissions, text.name, &OldEmission::name);
        REQUIRE(row != OldProviderEmissions.end());
        auto const selected = selectedOf(text);
        CHECK(selected->statistics.hitsOf(text.row) >= 1);
        CHECK(textOf(*selected->function) == row->text);
        ++checked;
    }
    CHECK(checked > 0);
    CHECK_FALSE(providerEmitsCode(provider));
}

/// What the old emitters of the branches and traps selected for their text cases (branchTrapTextCases()),
/// captured from the tree before their rows were converted (X86_64Steps.captureOldControlFamilyEmissions at
/// 7bf942a6b, since removed).
constexpr auto OldBranchTrapEmissions = std::to_array<OldEmission>({
#include "testing/OldBranchTrapEmissions.inc"
});

/// What the old emitters of the context values and polls selected for their text cases (pollTextCases()),
/// captured from the tree before their rows were converted (X86_64Steps.captureOldControlFamilyEmissions at
/// 1e025dc13, since removed).
constexpr auto OldPollEmissions = std::to_array<OldEmission>({
#include "testing/OldPollEmissions.inc"
});

/// What the old emitters of bulk memory selected for their text cases (bulkMemoryTextCases()), captured from
/// the tree before their rows were converted (X86_64Steps.captureOldBulkMemoryEmissions at 30df33bba, since
/// removed).
constexpr auto OldBulkMemoryEmissions = std::to_array<OldEmission>({
#include "testing/OldBulkMemoryEmissions.inc"
});

/// What the old emitters of the frames' selection rows selected for their text cases (frameTextCases()),
/// captured from the tree before their rows were converted (X86_64Steps.captureOldFrameEmissions, removed
/// with their conversion).
constexpr auto OldFrameEmissions = std::to_array<OldEmission>({
#include "testing/OldFrameEmissions.inc"
});

/// What the old emitters of the calls' selection rows selected for their text cases (callTextCases()),
/// captured from the tree before their rows were converted (X86_64Steps.captureOldCallEmissions, removed
/// with their conversion).
constexpr auto OldCallEmissions = std::to_array<OldEmission>({
#include "testing/OldCallEmissions.inc"
});

/// What the old emitters of the tail calls' selection rows selected for their text cases
/// (tailCallTextCases()), captured from the tree before their rows were converted
/// (X86_64Steps.captureOldTailCallEmissions at a870476d6, since removed).
constexpr auto OldTailCallEmissions = std::to_array<OldEmission>({
#include "testing/OldTailCallEmissions.inc"
});

/// What the old emitters of the exceptions' selection rows and the stub calls selected for their text cases
/// (exceptionTextCases(), stubCallTextCases()), captured from the tree before their rows were converted
/// (X86_64Steps.captureOldExceptionEmissions at 5809031f3, since removed).
constexpr auto OldExceptionEmissions = std::to_array<OldEmission>({
#include "testing/OldExceptionEmissions.inc"
});

/// Whether a stage 7 case's row is steps yet.
enum class RowConversion : uint8_t
{
    Pending, ///< Still its C++ emitter: the record pins it until its row is converted.
    Steps,   ///< Steps.
};

/// Checks every case of @p cases against @p old, the old emitters' functions of them, by name, and that
/// each case's row is steps now where @p conversion says so.
void checkStageSevenCases(std::span<TextCase const> cases,
                          std::span<OldEmission const> old,
                          RowConversion conversion = RowConversion::Steps)
{
    REQUIRE(cases.size() == old.size());
    for (auto const& text: cases)
    {
        INFO(text.name);
        auto const row = std::ranges::find(old, text.name, &OldEmission::name);
        REQUIRE(row != old.end());
        auto const selected = selectedOf(text);
        CHECK(selected->statistics.hitsOf(text.row) >= 1);
        CHECK(textOf(*selected->function) == row->text);
        if (conversion == RowConversion::Steps)
            CHECK(isoline::compiler::x86_64::SelectionTable[std::to_underlying(text.row)].emitter.kind
                  == isoline::compiler::x86_64::EmitterKind::Steps);
    }
}

/// The old emission of the case @p name, if OldEmissions, OldGuardEmissions or oldAccessEmissions() has it.
std::optional<std::string_view> findOldEmission(std::string_view name)
{
    for (auto const& table: { std::span<OldEmission const>(OldEmissions),
                              std::span<OldEmission const>(OldGuardEmissions),
                              oldAccessEmissions() })
        if (auto const row = std::ranges::find(table, name, &OldEmission::name); row != table.end())
            return row->text;
    return std::nullopt;
}

std::string_view oldEmissionOf(std::string_view name)
{
    auto const text = findOldEmission(name);
    REQUIRE(text.has_value());
    return *text;
}

void checkTextFamily(std::string_view family)
{
    auto checked = 0;
    for (auto const& text: textCases())
    {
        if (text.family != family)
            continue;
        INFO(text.name);
        auto const selected = selectedOf(text);
        CHECK(selected->statistics.hitsOf(text.row) >= 1);
        CHECK(textOf(*selected->function) == oldEmissionOf(text.name));
        ++checked;
    }
    CHECK(checked > 0);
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

/// What a row's steps leave when their meanings run in order: the result, whether a Trap step's condition
/// held, and whether a Spectre clamp (a cmov of the function's 0) selected its 0.
struct RowOutcome
{
    BitVector result;     ///< The result's value, or the bound address's.
    bool trapped = false; ///< Whether some Trap step's condition held.
    bool clamped = false; ///< Whether some clamp's condition held.
    int clamps = 0;       ///< How many clamps ran.
};

/// Whether @p condition holds of @p state's flags, as cmovcc's meaning reads it.
bool conditionHolds(int32_t condition, MeaningState const& state)
{
    auto probe = state;
    auto const values = std::array { bitsOf(static_cast<uint64_t>(condition), 8), bitsOf(0), bitsOf(1) };
    runMeaning(Mnemonic::Cmovcc64RR, values, -1, probe);
    return probe.slots.at(-1).low == 1;
}

/// Runs the steps of @p rowId that apply under @p facts, each instruction's meaning in order, on the
/// instruction operands @p operands and immediates @p immediates (Itself, PlusNext, SaturatedEnd and Negated
/// transforms; a BoundLess derive is bound - its immediate, a ZeroExtended one the low 32 bits, of a Def or
/// of the Use it keeps alike).
RowOutcome evaluateRow(isoline::compiler::x86_64::StepRowId rowId,
                       isoline::compiler::machine::Facts facts,
                       std::span<uint64_t const> operands,
                       std::span<uint64_t const> immediates)
{
    using isoline::compiler::machine::Role;
    using isoline::compiler::machine::Slot;
    using isoline::compiler::machine::StepKind;
    using isoline::compiler::machine::StepOperand;
    using isoline::compiler::x86_64::ImmediateTransform;
    using isoline::compiler::x86_64::StepProvider;
    static constexpr auto Zeros = std::array<uint8_t, 8> {};
    auto machine = MeaningState {};
    for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()))
        machine.slots[static_cast<int>(std::to_underlying(Slot::Operand0) + position)] =
            bitsOf(operands[position]);
    auto const immediateOf = [&](uint8_t which, ImmediateTransform transform) -> uint64_t {
        auto const value = immediates[which];
        switch (transform)
        {
            case ImmediateTransform::Itself: return value;
            case ImmediateTransform::PlusNext: return value + immediates[which + 1U];
            case ImmediateTransform::SaturatedEnd:
                return isoline::compiler::intermediate::staticEndOverflows(value, immediates[which + 1U])
                           ? ~uint64_t { 0 }
                           : value + immediates[which + 1U];
            case ImmediateTransform::Negated: return uint64_t { 0 } - value;
            default: FAIL("a transform the guards do not use"); return 0;
        }
    };
    auto const valueOf = [&](StepOperand const& operand) -> BitVector {
        switch (operand.slot)
        {
            case Slot::Memory: {
                auto const index =
                    static_cast<Slot>(operand.b) == Slot::None ? 0 : machine.slots.at(operand.b).low;
                auto const displacement =
                    isoline::compiler::x86_64::rowSteps::displacementOfValue(operand.value);
                auto const offset =
                    displacement.source == 0
                        ? 0
                        : immediateOf(static_cast<uint8_t>(displacement.source - 1U), displacement.transform);
                return bitsOf(machine.slots.at(operand.a).low
                              + (index * isoline::compiler::x86_64::rowSteps::scaleOf(operand.value))
                              + offset);
            }
            case Slot::Condition: return bitsOf(static_cast<uint64_t>(operand.value), 8);
            case Slot::ClampZero: return bitsOf(0);
            case Slot::Immediate: return bitsOf(static_cast<uint64_t>(static_cast<int64_t>(operand.value)));
            case Slot::InstructionImmediate:
                return bitsOf(immediateOf(operand.a, static_cast<ImmediateTransform>(operand.b)));
            default:
                return operand.role == Role::Def ? bitsOf(0)
                                                 : machine.slots.at(std::to_underlying(operand.slot));
        }
    };
    auto outcome = RowOutcome {};
    for (auto const& step: isoline::compiler::x86_64::stepsOf(rowId))
    {
        if (!isoline::compiler::machine::appliesUnder(step, facts))
            continue;
        auto const stepOperands = std::span(step.operands).first(step.count);
        switch (step.kind)
        {
            case StepKind::Instruction: {
                auto values = std::vector<BitVector> {};
                for (auto const& operand: stepOperands)
                    values.push_back(valueOf(operand));
                auto const isClamp = std::ranges::any_of(
                    stepOperands, [](StepOperand const& operand) { return operand.slot == Slot::ClampZero; });
                if (isClamp)
                {
                    ++outcome.clamps;
                    outcome.clamped = outcome.clamped || conditionHolds(stepOperands[0].value, machine);
                }
                runMeaning(static_cast<Mnemonic>(step.form),
                           values,
                           std::to_underlying(stepOperands[0].slot == Slot::Condition ? stepOperands[1].slot
                                                                                      : stepOperands[0].slot),
                           machine,
                           Zeros);
                break;
            }
            case StepKind::Trap:
                outcome.trapped = outcome.trapped || conditionHolds(stepOperands[0].value, machine);
                break;
            case StepKind::Constant:
                machine.slots[std::to_underlying(stepOperands[0].slot)] = valueOf(stepOperands[1]);
                break;
            case StepKind::Derive:
                switch (static_cast<StepProvider>(step.derive))
                {
                    case StepProvider::ZeroExtended:
                        machine.slots[std::to_underlying(stepOperands[0].slot)] = bitsOf(
                            machine.slots.at(std::to_underlying(stepOperands[1].slot)).low & 0xFFFF'FFFFU);
                        break;
                    case StepProvider::BoundLess:
                        machine.slots[std::to_underlying(stepOperands[0].slot)] =
                            bitsOf(machine.slots.at(std::to_underlying(stepOperands[1].slot)).low
                                   - valueOf(stepOperands[2]).low);
                        break;
                    case StepProvider::Reserve: break;
                    default: FAIL("a provider the guards do not use");
                }
                break;
            case StepKind::Bind: outcome.result = valueOf(stepOperands[1]); break;
            default: FAIL("a step kind these rows do not use");
        }
    }
    if (outcome.result.width == 0 && machine.slots.contains(std::to_underlying(Slot::Result)))
        outcome.result = machine.slots.at(std::to_underlying(Slot::Result));
    return outcome;
}

/// Every combination of @p facts, with SpectreGuard: the facts under which a guard row clamps.
std::vector<isoline::compiler::machine::Facts> clampedCombinationsOf(
    std::initializer_list<isoline::compiler::machine::Fact> facts)
{
    auto const named = std::vector(facts);
    auto combinations = std::vector<isoline::compiler::machine::Facts> {};
    for (auto const mask: std::views::iota(0U, 1U << named.size()))
    {
        auto combination =
            isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::SpectreGuard };
        for (auto const [position, fact]: core::views::enumerate(named))
            if ((mask & (1U << position)) != 0)
                combination = combination.with(fact);
        combinations.push_back(combination);
    }
    return combinations;
}

/// The edge values of a guard's index and bound: 0, 1, around 2^31 and 2^32, and around 2^64.
constexpr auto GuardEdges = std::to_array<uint64_t>({ 0,
                                                      1,
                                                      0x7FFF'FFFF,
                                                      0x8000'0000,
                                                      0xFFFF'FFFF,
                                                      0x1'0000'0000U,
                                                      0x7FFF'FFFF'FFFF'FFFFU,
                                                      0xFFFF'FFFF'FFFF'FFF0U,
                                                      0xFFFF'FFFF'FFFF'FFFFU });

// --- Integer rows
// ---------------------------------------------------------------------------------------------

using isoline::binary::testing::i32Const;
using isoline::binary::testing::i64Const;
using isoline::compiler::x86_64::testing::AllFeatures;

/// Which CPU features a case selects for.
enum class Tier : uint8_t
{
    Baseline, ///< None: every operation's baseline row.
    Every,    ///< AllFeatures: the rows gated on LZCNT, BMI1, BMI2 and POPCNT.
    Avx,      ///< AllFeatures and AVX: the vector forms VEX's three-address ones (VexEncoding).
};

/// One integer instruction whose row a case selects: a function of two (or three) parameters returning it.
struct IntegerCase
{
    std::string_view family;    ///< The family of rows it exercises (the test that checks it).
    std::string name;           ///< What it is, unique.
    SelectionRowId row;         ///< The row it selects.
    uint8_t type;               ///< The parameters' value type (0x7F i32, 0x7E i64, 0x7D f32, 0x7C f64).
    uint8_t result;             ///< The result's value type.
    Bytes body;                 ///< The function's body.
    Tier tier = Tier::Baseline; ///< Its CPU features.
    bool memory = false;        ///< Whether its module has a memory (a folded load reads it).
    bool third = false;         ///< Whether it takes a third parameter, an i32 (a select's condition).
};

/// `local.get 0; <rhs>; <opcode>`.
Bytes binaryOf(Bytes const& rhs, uint8_t opcode)
{
    return code({ localGet(0), rhs, { opcode } });
}

/// Every integer case.
std::vector<IntegerCase> integerCases()
{
    using enum SelectionRowId;
    using enum Tier;
    constexpr auto I32Code = uint8_t { 0x7F };
    constexpr auto I64Code = uint8_t { 0x7E };
    constexpr auto F32Code = uint8_t { 0x7D };
    constexpr auto F64Code = uint8_t { 0x7C };
    auto const p1 = localGet(1);
    auto cases = std::vector<IntegerCase> {};
    auto const add = [&](IntegerCase c) {
        cases.push_back(std::move(c));
    };
    // Constants.
    for (auto const value: { 0, 1, -1, 0x7FFF'FFFF, std::numeric_limits<int32_t>::min() })
        add({ "constant", std::format("i32.const {}", value), I32Const, I32Code, I32Code, i32Const(value) });
    for (auto const value: { int64_t { 0 },
                             int64_t { -1 },
                             int64_t { 0xFFFF'FFFF },
                             int64_t { 0x1'0000'0000 },
                             int64_t { 0x7FFF'FFFF'FFFF'FFFF },
                             int64_t { 0x8000'0000 } })
        add({ "constant", std::format("i64.const {}", value), I64Const, I64Code, I64Code, i64Const(value) });
    // Two registers, two-address.
    struct Binary
    {
        std::string_view name;
        uint8_t opcode32;
        SelectionRowId row32;
        uint8_t opcode64;
        SelectionRowId row64;
    };
    static auto const binaries = std::to_array<Binary>({
        { "sub", 0x6B, I32Sub, 0x7D, I64Sub },
        { "mul", 0x6C, I32Mul, 0x7E, I64Mul },
        { "and", 0x71, I32And, 0x83, I64And },
        { "or", 0x72, I32Or, 0x84, I64Or },
        { "xor", 0x73, I32Xor, 0x85, I64Xor },
        { "shl", 0x74, I32Shl, 0x86, I64Shl },
        { "shr_s", 0x75, I32ShrS, 0x87, I64ShrS },
        { "shr_u", 0x76, I32ShrU, 0x88, I64ShrU },
        { "rotl", 0x77, I32Rotl, 0x89, I64Rotl },
        { "rotr", 0x78, I32Rotr, 0x8A, I64Rotr },
    });
    for (auto const& binary: binaries)
    {
        add({ "binary",
              std::format("i32.{}", binary.name),
              binary.row32,
              I32Code,
              I32Code,
              binaryOf(p1, binary.opcode32) });
        add({ "binary",
              std::format("i64.{}", binary.name),
              binary.row64,
              I64Code,
              I64Code,
              binaryOf(p1, binary.opcode64) });
    }
    // A register and a constant.
    struct Immediate
    {
        std::string_view family;
        std::string_view name;
        uint8_t opcode;
        SelectionRowId row;
        bool is64;
        int64_t value;
        Tier tier = Baseline;
    };
    static auto const immediates = std::to_array<Immediate>({
        { "binaryImmediate", "sub", 0x6B, I32SubImmediate, false, 5 },
        { "binaryImmediate", "sub", 0x6B, I32SubImmediate, false, 1000 },
        { "binaryImmediate", "and", 0x71, I32AndImmediate, false, -128 },
        { "binaryImmediate", "and", 0x71, I32AndImmediate, false, -129 },
        { "binaryImmediate", "or", 0x72, I32OrImmediate, false, 127 },
        { "binaryImmediate", "or", 0x72, I32OrImmediate, false, 128 },
        { "binaryImmediate", "xor", 0x73, I32XorImmediate, false, -1 },
        { "binaryImmediate", "xor", 0x73, I32XorImmediate, false, 0x7FFF'FFFF },
        { "binaryImmediate", "sub", 0x7D, I64SubImmediate, true, 5 },
        { "binaryImmediate", "and", 0x83, I64AndImmediate, true, -1 },
        { "binaryImmediate", "or", 0x84, I64OrImmediate, true, 0x7FFF'FFFF },
        { "binaryImmediate", "xor", 0x85, I64XorImmediate, true, -0x7FFF'FFFF - 1 },
        { "multiplyImmediate", "mul", 0x6C, I32MulImmediate, false, 7 },
        { "multiplyImmediate", "mul", 0x6C, I32MulImmediate, false, -100'000 },
        { "multiplyImmediate", "mul", 0x7E, I64MulImmediate, true, 1000 },
        { "shiftImmediate", "shl", 0x74, I32ShlImmediate, false, 3 },
        { "shiftImmediate", "shl", 0x74, I32ShlImmediate, false, 33 },
        { "shiftImmediate", "shr_s", 0x75, I32ShrSImmediate, false, 31 },
        { "shiftImmediate", "shr_u", 0x76, I32ShrUImmediate, false, 0 },
        { "shiftImmediate", "shr_u", 0x76, I32ShrUImmediate, false, -1 },
        { "shiftImmediate", "rotl", 0x77, I32RotlImmediate, false, 3 },
        { "shiftImmediate", "rotr", 0x78, I32RotrImmediate, false, 37 },
        { "shiftImmediate", "shl", 0x86, I64ShlImmediate, true, 65 },
        { "shiftImmediate", "shr_s", 0x87, I64ShrSImmediate, true, 63 },
        { "shiftImmediate", "shr_u", 0x88, I64ShrUImmediate, true, 1 },
        { "shiftImmediate", "rotl", 0x89, I64RotlImmediate, true, 3 },
        { "shiftImmediate", "rotr", 0x8A, I64RotrImmediate, true, 127 },
        { "rotateImmediate", "rotl", 0x77, I32RotlRorx, false, 0, Every },
        { "rotateImmediate", "rotl", 0x77, I32RotlRorx, false, 5, Every },
        { "rotateImmediate", "rotl", 0x77, I32RotlRorx, false, 37, Every },
        { "rotateImmediate", "rotr", 0x78, I32RotrRorx, false, 5, Every },
        { "rotateImmediate", "rotr", 0x78, I32RotrRorx, false, -1, Every },
        { "rotateImmediate", "rotl", 0x89, I64RotlRorx, true, 1, Every },
        { "rotateImmediate", "rotl", 0x89, I64RotlRorx, true, 64, Every },
        { "rotateImmediate", "rotr", 0x8A, I64RotrRorx, true, 63, Every },
        { "addImmediate", "add", 0x6A, I32AddImmediate, false, 5 },
        { "addImmediate", "add", 0x6A, I32AddImmediate, false, 0x7FFF'FFFF },
        { "addImmediate", "add", 0x6A, I32AddImmediate, false, -1 },
        { "addImmediate", "add", 0x7C, I64AddImmediate, true, -8 },
        { "addImmediate", "add", 0x7C, I64AddImmediate, true, 0x10'0000 },
        { "compareImmediate", "eq", 0x46, I32EqImmediate, false, 5 },
        { "compareImmediate", "ne", 0x47, I32NeImmediate, false, 1000 },
        { "compareImmediate", "lt_s", 0x48, I32LtSImmediate, false, -128 },
        { "compareImmediate", "gt_u", 0x4B, I32GtUImmediate, false, -1 },
        { "compareImmediate", "ge_u", 0x4F, I32GeUImmediate, false, 128 },
        { "compareImmediate", "eq", 0x51, I64EqImmediate, true, 5 },
        { "compareImmediate", "le_s", 0x57, I64LeSImmediate, true, -0x7FFF'FFFF - 1 },
        { "compareImmediate", "gt_u", 0x56, I64GtUImmediate, true, 127 },
        { "divideConstant", "div_u", 0x6E, I32DivUConstant, false, 1 },
        { "divideConstant", "div_u", 0x6E, I32DivUConstant, false, 3 },
        { "divideConstant", "div_u", 0x6E, I32DivUConstant, false, 7 },
        { "divideConstant", "div_u", 0x6E, I32DivUConstant, false, 10 },
        { "divideConstant", "div_u", 0x6E, I32DivUConstant, false, 16 },
        { "divideConstant", "div_u", 0x6E, I32DivUConstant, false, 0x8000'0000 },
        { "divideConstant", "div_u", 0x6E, I32DivUConstant, false, -1 },
        { "divideConstant", "rem_u", 0x70, I32RemUConstant, false, 1 },
        { "divideConstant", "rem_u", 0x70, I32RemUConstant, false, 3 },
        { "divideConstant", "rem_u", 0x70, I32RemUConstant, false, 7 },
        { "divideConstant", "rem_u", 0x70, I32RemUConstant, false, 16 },
        { "divideConstant", "rem_u", 0x70, I32RemUConstant, false, -1 },
    });
    for (auto const& immediate: immediates)
    {
        auto const type = immediate.is64 ? I64Code : I32Code;
        auto const isCompare = immediate.family == "compareImmediate";
        auto const rhs =
            immediate.is64 ? i64Const(immediate.value) : i32Const(static_cast<int32_t>(immediate.value));
        add({ immediate.family,
              std::format("{}.{} {}", immediate.is64 ? "i64" : "i32", immediate.name, immediate.value),
              immediate.row,
              type,
              isCompare ? I32Code : type,
              binaryOf(rhs, immediate.opcode),
              immediate.tier });
    }
    // comparisons of two registers, and the zero tests.
    struct Comparison
    {
        std::string_view name;
        uint8_t opcode;
        SelectionRowId row;
        bool is64;
    };
    static auto const comparisons = std::to_array<Comparison>({
        { "eq", 0x46, I32Eq, false },
        { "lt_u", 0x49, I32LtU, false },
        { "ge_s", 0x4E, I32GeS, false },
        { "le_u", 0x4D, I32LeU, false },
        { "ne", 0x52, I64Ne, true },
        { "gt_s", 0x55, I64GtS, true },
        { "lt_u", 0x54, I64LtU, true },
    });
    for (auto const& comparison: comparisons)
        add({ "compare",
              std::format("{}.{}", comparison.is64 ? "i64" : "i32", comparison.name),
              comparison.row,
              comparison.is64 ? I64Code : I32Code,
              I32Code,
              binaryOf(p1, comparison.opcode) });
    add({ "compare", std::string { "i32.eqz" }, I32Eqz, I32Code, I32Code, code({ localGet(0), { 0x45 } }) });
    add({ "compare", "i64.eqz", I64Eqz, I64Code, I32Code, code({ localGet(0), { 0x50 } }) });
    // One register.
    struct Unary
    {
        std::string_view name;
        uint8_t opcode;
        SelectionRowId row;
        uint8_t type;
        uint8_t result;
        Tier tier;
        std::string_view family = "unary";
    };
    static auto const unaries = std::to_array<Unary>({
        { "i32.clz", 0x67, I32ClzLzcnt, I32Code, I32Code, Every },
        { "i32.ctz", 0x68, I32CtzTzcnt, I32Code, I32Code, Every },
        { "i32.popcnt", 0x69, I32PopcntPopcnt, I32Code, I32Code, Every },
        { "i64.clz", 0x79, I64ClzLzcnt, I64Code, I64Code, Every },
        { "i64.ctz", 0x7A, I64CtzTzcnt, I64Code, I64Code, Every },
        { "i64.popcnt", 0x7B, I64PopcntPopcnt, I64Code, I64Code, Every },
        { "i32.wrap_i64", 0xA7, I32WrapI64, I64Code, I32Code, Baseline },
        { "i64.extend_i32_s", 0xAC, I64ExtendI32S, I32Code, I64Code, Baseline },
        { "i64.extend_i32_u", 0xAD, I64ExtendI32U, I32Code, I64Code, Baseline },
        { "i32.extend8_s", 0xC0, I32Extend8S, I32Code, I32Code, Baseline },
        { "i32.extend16_s", 0xC1, I32Extend16S, I32Code, I32Code, Baseline },
        { "i64.extend8_s", 0xC2, I64Extend8S, I64Code, I64Code, Baseline },
        { "i64.extend16_s", 0xC3, I64Extend16S, I64Code, I64Code, Baseline },
        { "i64.extend32_s", 0xC4, I64Extend32S, I64Code, I64Code, Baseline },
        { "i32.clz baseline", 0x67, I32Clz, I32Code, I32Code, Baseline, "bitCount" },
        { "i32.ctz baseline", 0x68, I32Ctz, I32Code, I32Code, Baseline, "bitCount" },
        { "i32.popcnt baseline", 0x69, I32Popcnt, I32Code, I32Code, Baseline, "bitCount" },
        { "i64.clz baseline", 0x79, I64Clz, I64Code, I64Code, Baseline, "bitCount" },
        { "i64.ctz baseline", 0x7A, I64Ctz, I64Code, I64Code, Baseline, "bitCount" },
        { "i64.popcnt baseline", 0x7B, I64Popcnt, I64Code, I64Code, Baseline, "bitCount" },
    });
    for (auto const& unary: unaries)
        add({ unary.family,
              std::string { unary.name },
              unary.row,
              unary.type,
              unary.result,
              code({ localGet(0), { unary.opcode } }),
              unary.tier });
    // Division of two registers, with its traps.
    struct Division
    {
        std::string_view name;
        uint8_t opcode;
        SelectionRowId row;
        bool is64;
    };
    static auto const divisions = std::to_array<Division>({
        { "div_s", 0x6D, I32DivS, false },
        { "div_u", 0x6E, I32DivU, false },
        { "rem_s", 0x6F, I32RemS, false },
        { "rem_u", 0x70, I32RemU, false },
        { "div_s", 0x7F, I64DivS, true },
        { "div_u", 0x80, I64DivU, true },
        { "rem_s", 0x81, I64RemS, true },
        { "rem_u", 0x82, I64RemU, true },
    });
    for (auto const& division: divisions)
        add({ "divide",
              std::format("{}.{}", division.is64 ? "i64" : "i32", division.name),
              division.row,
              division.is64 ? I64Code : I32Code,
              division.is64 ? I64Code : I32Code,
              binaryOf(p1, division.opcode) });
    // The lea forms and andn, which fold an operand's definition.
    add({ "leaForms",
          std::string { "i32 (a + b) + 5" },
          I32AddOfAdd,
          I32Code,
          I32Code,
          code({ localGet(0), p1, { 0x6A }, i32Const(5), { 0x6A } }) });
    add({ "leaForms",
          std::string { "i64 (a + b) + -3" },
          I64AddOfAdd,
          I64Code,
          I64Code,
          code({ localGet(0), p1, { 0x7C }, i64Const(-3), { 0x7C } }) });
    add({ "leaForms",
          std::string { "i32 a + (b << 2)" },
          I32AddScaled,
          I32Code,
          I32Code,
          code({ localGet(0), p1, i32Const(2), { 0x74 }, { 0x6A } }) });
    add({ "leaForms",
          std::string { "i32 (b << 3) + a" },
          I32AddScaled,
          I32Code,
          I32Code,
          code({ p1, i32Const(3), { 0x74 }, localGet(0), { 0x6A } }) });
    add({ "leaForms",
          std::string { "i64 a + (b << 1)" },
          I64AddScaled,
          I64Code,
          I64Code,
          code({ localGet(0), p1, i64Const(1), { 0x86 }, { 0x7C } }) });
    add({ "andNot",
          std::string { "i32 a & ~b" },
          I32AndNot,
          I32Code,
          I32Code,
          code({ localGet(0), p1, i32Const(-1), { 0x73 }, { 0x71 } }),
          Every });
    add({ "andNot",
          std::string { "i32 ~a & b" },
          I32AndNot,
          I32Code,
          I32Code,
          code({ localGet(0), i32Const(-1), { 0x73 }, p1, { 0x71 } }),
          Every });
    add({ "andNot",
          std::string { "i64 a & ~b" },
          I64AndNot,
          I64Code,
          I64Code,
          code({ localGet(0), p1, i64Const(-1), { 0x85 }, { 0x83 } }),
          Every });
    // A folded load.
    add({ "binaryMemory",
          std::string { "i32 a + load b" },
          I32AddMemory,
          I32Code,
          I32Code,
          code({ localGet(0), p1, memoryAccess(0x28, 2, 4), { 0x6A } }),
          Baseline,
          true });
    add({ "binaryMemory",
          std::string { "i32 a - load b" },
          I32SubMemory,
          I32Code,
          I32Code,
          code({ localGet(0), p1, memoryAccess(0x28, 2, 0), { 0x6B } }),
          Baseline,
          true });
    add({ "binaryMemory",
          std::string { "i32 a * load b" },
          I32MulMemory,
          I32Code,
          I32Code,
          code({ localGet(0), p1, memoryAccess(0x28, 2, 0), { 0x6C } }),
          Baseline,
          true });
    add({ "binaryMemory",
          std::string { "i32 a xor load b" },
          I32XorMemory,
          I32Code,
          I32Code,
          code({ localGet(0), p1, memoryAccess(0x28, 2, 0), { 0x73 } }),
          Baseline,
          true });
    // Selects.
    for (auto const type: { I32Code, I64Code, F32Code, F64Code })
        add({ "select",
              std::format("select {:#x}", type),
              Select,
              type,
              type,
              code({ localGet(0), p1, localGet(2), { 0x1B } }),
              Baseline,
              false,
              true });
    add({ "select",
          std::string { "select i32 by lt_u" },
          SelectCompare,
          I32Code,
          I32Code,
          code({ localGet(0), p1, localGet(0), p1, { 0x49 }, { 0x1B } }) });
    add({ "select",
          std::string { "select i64 by eq 5" },
          SelectCompare,
          I64Code,
          I64Code,
          code({ localGet(0), p1, localGet(0), i64Const(5), { 0x51 }, { 0x1B } }) });
    add({ "select",
          std::string { "select f64 by eqz" },
          SelectCompare,
          F64Code,
          F64Code,
          code({ localGet(0), p1, localGet(2), { 0x45 }, { 0x1B } }),
          Baseline,
          false,
          true });
    // Selects of two V128s: the condition's mask, pand, pandn and por, in the legacy encoding (Baseline, and
    // AllFeatures, which has no AVX) and in VEX's (Avx).
    constexpr auto V128Code = uint8_t { 0x7B };
    for (auto const tier: { Baseline, Every, Avx })
    {
        auto const tierName = [tier] {
            if (tier == Baseline)
                return "legacy";
            return tier == Every ? "vex" : "avx";
        }();
        add({ "select",
              std::format("select v128 {}", tierName),
              Select,
              V128Code,
              V128Code,
              code({ localGet(0), p1, localGet(2), { 0x1B } }),
              tier,
              false,
              true });
        add({ "select",
              std::format("select v128 by lt_u 5 {}", tierName),
              SelectCompare,
              V128Code,
              V128Code,
              code({ localGet(0), p1, localGet(2), i32Const(5), { 0x49 }, { 0x1B } }),
              tier,
              false,
              true });
    }
    add({ "binaryMemory",
          std::string { "i64 a and load b" },
          I64AndMemory,
          I64Code,
          I64Code,
          code({ localGet(0), p1, { 0xA7 }, memoryAccess(0x29, 3, 8), { 0x83 } }),
          Baseline,
          true });
    // Wide arithmetic: two results each, xor'd into the function's one.
    add({ "wide",
          std::string { "i64.add128" },
          I64Add128,
          I64Code,
          I64Code,
          code({ localGet(0), p1, p1, localGet(0), { 0xFC, 19 }, { 0x85 } }) });
    add({ "wide",
          std::string { "i64.sub128" },
          I64Sub128,
          I64Code,
          I64Code,
          code({ localGet(0), p1, p1, localGet(0), { 0xFC, 20 }, { 0x85 } }) });
    add({ "wide",
          std::string { "i64.add128 high 5" },
          I64Add128Immediate,
          I64Code,
          I64Code,
          code({ localGet(0), p1, p1, i64Const(5), { 0xFC, 19 }, { 0x85 } }) });
    add({ "wide",
          std::string { "i64.sub128 high -128" },
          I64Sub128Immediate,
          I64Code,
          I64Code,
          code({ localGet(0), p1, p1, i64Const(-128), { 0xFC, 20 }, { 0x85 } }) });
    add({ "wide",
          std::string { "i64.mul_wide_s" },
          I64MulWideS,
          I64Code,
          I64Code,
          code({ localGet(0), p1, { 0xFC, 21 }, { 0x85 } }) });
    add({ "wide",
          std::string { "i64.mul_wide_u" },
          I64MulWideU,
          I64Code,
          I64Code,
          code({ localGet(0), p1, { 0xFC, 22 }, { 0x85 } }) });
    add({ "wide",
          std::string { "i64.mul_wide_u mulx" },
          I64MulWideUMulx,
          I64Code,
          I64Code,
          code({ localGet(0), p1, { 0xFC, 22 }, { 0x85 } }),
          Every });
    return cases;
}

/// The value type of the binary encoding @p code: 0x7F i32, 0x7E i64, 0x7D f32, 0x7C f64, 0x7B v128.
isoline::binary::ValueType valueTypeOf(uint8_t code)
{
    static constexpr auto Types = std::to_array({ isoline::binary::V128,
                                                  isoline::binary::F64,
                                                  isoline::binary::F32,
                                                  isoline::binary::I64,
                                                  isoline::binary::I32 });
    return Types[code - 0x7BU];
}

/// The module of @p integer: one function of its parameters, returning its body's value.
ModuleBuilder moduleOf(IntegerCase const& integer)
{
    auto const type = valueTypeOf(integer.type);
    auto params = std::vector<isoline::binary::ValueType> { type, type };
    if (integer.third)
        params.push_back(isoline::binary::I32);
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = params, .results = { valueTypeOf(integer.result) } });
    builder.function(0, {}, integer.body);
    if (integer.memory)
        builder.memory(MemoryType {
            .limits =
                Limits { .min = 1, .max = std::nullopt, .addressType = isoline::binary::AddressType::I32 } });
    return builder;
}

/// The selection options of @p integer.
SelectionOptions optionsOf(IntegerCase const& integer)
{
    auto options = SelectionOptions {};
    if (integer.tier == Tier::Every)
        options.features = AllFeatures;
    if (integer.tier == Tier::Avx)
        options.features = AllFeatures.with(isoline::compiler::machine::CpuFeature::Avx);
    return options;
}

/// What the old emitters selected for every integer case, captured from the tree before any integer row was
/// converted (X86_64Steps.captureOldEmissions).
constexpr auto OldIntegerEmissions = std::to_array<OldEmission>({
#include "testing/OldIntegerEmissions.inc"
});

/// Checks every integer case of @p family against the old emitters' function.
void checkIntegerFamily(std::string_view family)
{
    auto checked = 0;
    for (auto const& integer: integerCases())
    {
        if (integer.family != family)
            continue;
        INFO(integer.name);
        auto const selected = selectOf(moduleOf(integer), optionsOf(integer));
        CHECK(selected->statistics.hitsOf(integer.row) == 1);
        auto const row = std::ranges::find(OldIntegerEmissions, integer.name, &OldEmission::name);
        REQUIRE(row != OldIntegerEmissions.end());
        CHECK(textOf(*selected->function) == row->text);
        ++checked;
    }
    CHECK(checked > 0);
}

/// One function, written as WebAssembly text, whose vector row (#537) a case selects at a SimdTierTable tier.
struct VectorCase
{
    std::string_view family;              ///< The test that checks it.
    std::string_view tier;                ///< Its SimdTierTable row's name.
    SelectionRowId row;                   ///< The row it selects.
    isoline::runtime::ExecutionMode mode; ///< The mode it translates in (a relaxed operation's row).
    std::string_view wat;                 ///< The module; its function 0 is selected.
    /// The host ABI it selects for: a stub's call follows its convention.
    isoline::compiler::machine::OperatingSystemAbi abi =
        isoline::compiler::machine::OperatingSystemAbi::SystemV;
};

/// The name of @p vector's case: its text's family, its tier and its mode, and its text; "windows" after its
/// mode where it selects for the Microsoft x64 convention.
std::string nameOf(VectorCase const& vector)
{
    return std::format(
        "{} {} {}{} {}",
        vector.family,
        vector.tier,
        vector.mode == isoline::runtime::ExecutionMode::Production ? "production" : "deterministic",
        vector.abi == isoline::compiler::machine::OperatingSystemAbi::Windows ? " windows" : "",
        vector.wat);
}

/// The tier of a vector case that SimdTierTable has not: AVX without SSSE3, which no CPU is, but whose
/// shuffle falls back to SSE2's words in their VEX forms (vpinsrw).
constexpr auto AvxAloneTier = std::string_view { "AVX alone" };

/// What a shuffle case's lanes are, which decides the tiers it is selected at.
enum class ShuffleText : uint8_t
{
    Pattern,    ///< A ShufflePatterns.def generator's lanes: at every tier.
    Random,     ///< Random lanes of both operands: at SSE2 (the words), the first few at every tier.
    OneOperand, ///< Random lanes of one operand (pshufb's TableOne): at every tier.
    Constant,   ///< Random lanes, the second operand a v128.const: at every tier.
};

/// One shuffle case's text and what its lanes are.
struct ShuffleCaseText
{
    std::string text;  ///< The module.
    ShuffleText kind;  ///< What its lanes are.
    std::size_t index; ///< Its position among the texts of its kind.
};

/// The module of i8x16.shuffle of @p lanes of its two parameters, or of its first and @p second.
std::string shuffleModuleOf(isoline::compiler::x86_64::ShuffleLanes const& lanes,
                            std::string_view second = "(local.get 1)")
{
    auto text = std::string { "(module (func (param v128 v128) (result v128) (i8x16.shuffle" };
    for (auto const lane: lanes)
        text += std::format(" {}", lane);
    return text + std::format(" (local.get 0) {})))", second);
}

/// The shuffle cases' texts (#537): one per generator row of ShufflePatterns.def, its operands swapped and a
/// parameter of its own; 40 of random lanes (a fixed seed), 4 of one operand's, 2 of a constant second.
std::vector<ShuffleCaseText> const& shuffleTexts()
{
    static auto const texts = [] {
        using isoline::compiler::x86_64::ShufflePatternTable;
        using isoline::compiler::x86_64::ShuffleShape;
        auto result = std::vector<ShuffleCaseText> {};
        auto patterns = std::size_t { 0 };
        for (auto const& row: ShufflePatternTable)
        {
            auto const index = static_cast<std::size_t>(row.pattern);
            auto parameter = static_cast<uint8_t>(((index * 37U) + 0x1BU) & 0xFFU);
            if (row.shape == ShuffleShape::AlignRight)
                parameter = static_cast<uint8_t>((index % 15U) + 1U);
            auto const lanes = isoline::compiler::x86_64::detail::lanesOf(row, 1, 0, parameter);
            if (!lanes)
                continue;
            result.push_back({ shuffleModuleOf(*lanes), ShuffleText::Pattern, patterns++ });
        }
        auto state = uint64_t { 0x537 };
        auto const randomLanes = [&](unsigned bound) {
            auto lanes = isoline::compiler::x86_64::ShuffleLanes {};
            for (auto& lane: lanes)
                lane =
                    static_cast<uint8_t>(isoline::compiler::intermediate::testing::splitMix(state) % bound);
            return lanes;
        };
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 40 }))
            result.push_back({ shuffleModuleOf(randomLanes(32)), ShuffleText::Random, index });
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 4 }))
            result.push_back({ shuffleModuleOf(randomLanes(16)), ShuffleText::OneOperand, index });
        for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 2 }))
            result.push_back({ shuffleModuleOf(randomLanes(32), "(v128.const i32x4 1 2 3 4)"),
                               ShuffleText::Constant,
                               index });
        return result;
    }();
    return texts;
}

/// A tier a float case (#538) is selected at, and what of the float rows its features reach.
struct FloatTier
{
    std::string_view name; ///< Its SimdTierTable row's name, or AvxAloneTier.
    bool hasRoundss;       ///< SSE4.1's roundss and the rows that need it.
    bool hasVex;           ///< AVX: the VEX forms.
    bool hasFma;           ///< FMA: no fused multiply-add stub.
};

/// The tiers a float case is selected at: SSE2 (legacy forms, no roundss), SSSE3 (the same), SSE4.1 and
/// SSE4.2 (roundss), AVX alone (VEX forms, neither SSE4.1's rows nor FMA), AVX2 (VEX forms, FMA) and AVX-512.
constexpr auto FloatTiers = std::to_array<FloatTier>({
    { "SSE2", false, false, false },
    { "SSSE3", false, false, false },
    { "SSE4.1", true, false, false },
    { "SSE4.2", true, false, false },
    { AvxAloneTier, false, true, false },
    { "AVX2", true, true, true },
    { "AVX-512 full", true, true, true },
});

/// Which of FloatTiers a float case is selected at.
enum class FloatTierSet : uint8_t
{
    Every,    ///< Every tier.
    BelowFma, ///< The tiers without FMA: a fused multiply-add's stub.
    Legacy,   ///< The tiers without AVX: a legacy SSE row's.
    Avx,      ///< The tiers with AVX: a VEX row's.
};

/// One float case's text (#538): its family, the row it selects at SSE2 and at the tiers above it, its mode.
struct FloatText
{
    std::string_view family; ///< The test that checks it.
    SelectionRowId row;      ///< Its row at SSE2.
    SelectionRowId sse41Row; ///< Its row at SSE4.1 and above.
    std::string_view wat;    ///< The module.
    isoline::runtime::ExecutionMode mode = isoline::runtime::ExecutionMode::Production; ///< Its mode.
    FloatTierSet tiers = FloatTierSet::Every; ///< Where it is selected.
};

/// Every float case's text: the scalar float rows of every emitter #538 converts, and the vector ones.
std::vector<FloatText> const& floatTexts()
{
    static auto const texts = [] {
        using enum SelectionRowId;
        using isoline::runtime::ExecutionMode;
        auto result = std::vector<FloatText> {};
        auto const add = [&](std::string_view family,
                             SelectionRowId row,
                             std::string_view wat,
                             ExecutionMode mode = ExecutionMode::Production,
                             FloatTierSet tiers = FloatTierSet::Every) {
            result.push_back({ family, row, row, wat, mode, tiers });
        };
        // clang-format off
        add("floatArithmetic", F32Sqrt, R"((module (func (param f32) (result f32) (f32.sqrt (local.get 0)))))");
        add("floatArithmetic", F64Sqrt, R"((module (func (param f64) (result f64) (f64.sqrt (local.get 0)))))");
        add("floatArithmetic", F32ConvertI32S, R"((module (func (param i32) (result f32) (f32.convert_i32_s (local.get 0)))))");
        add("floatArithmetic", F32ConvertI64S, R"((module (func (param i64) (result f32) (f32.convert_i64_s (local.get 0)))))");
        add("floatArithmetic", F64ConvertI32S, R"((module (func (param i32) (result f64) (f64.convert_i32_s (local.get 0)))))");
        add("floatArithmetic", F64ConvertI64S, R"((module (func (param i64) (result f64) (f64.convert_i64_s (local.get 0)))))");
        add("floatArithmetic", F32DemoteF64, R"((module (func (param f64) (result f32) (f32.demote_f64 (local.get 0)))))");
        add("floatArithmetic", F64PromoteF32, R"((module (func (param f32) (result f64) (f64.promote_f32 (local.get 0)))))");
        add("floatArithmetic", I32ReinterpretF32, R"((module (func (param f32) (result i32) (i32.reinterpret_f32 (local.get 0)))))");
        add("floatArithmetic", I64ReinterpretF64, R"((module (func (param f64) (result i64) (i64.reinterpret_f64 (local.get 0)))))");
        add("floatArithmetic", F32ReinterpretI32, R"((module (func (param i32) (result f32) (f32.reinterpret_i32 (local.get 0)))))");
        add("floatArithmetic", F64ReinterpretI64, R"((module (func (param i64) (result f64) (f64.reinterpret_i64 (local.get 0)))))");
        add("floatArithmetic", F32Add, R"((module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))");
        add("floatArithmetic", F32Sub, R"((module (func (param f32 f32) (result f32) (f32.sub (local.get 0) (local.get 1)))))");
        add("floatArithmetic", F32Mul, R"((module (func (param f32 f32) (result f32) (f32.mul (local.get 0) (local.get 1)))))");
        add("floatArithmetic", F32Div, R"((module (func (param f32 f32) (result f32) (f32.div (local.get 0) (local.get 1)))))");
        add("floatArithmetic", F64Add, R"((module (func (param f64 f64) (result f64) (f64.add (local.get 0) (local.get 1)))))");
        add("floatArithmetic", F64Sub, R"((module (func (param f64 f64) (result f64) (f64.sub (local.get 0) (local.get 1)))))");
        add("floatArithmetic", F64Mul, R"((module (func (param f64 f64) (result f64) (f64.mul (local.get 0) (local.get 1)))))");
        add("floatArithmetic", F64Div, R"((module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))");
        add("floatArithmetic", F32AddMemory, R"((module (memory 1) (func (param f32 i32) (result f32) (f32.add (local.get 0) (f32.load (local.get 1))))))");
        add("floatArithmetic", F32SubMemory, R"((module (memory 1) (func (param f32 i32) (result f32) (f32.sub (local.get 0) (f32.load offset=8 (local.get 1))))))");
        add("floatArithmetic", F32MulMemory, R"((module (memory 1) (func (param f32 i32) (result f32) (f32.mul (local.get 0) (f32.load (local.get 1))))))");
        add("floatArithmetic", F32DivMemory, R"((module (memory 1) (func (param f32 i32) (result f32) (f32.div (local.get 0) (f32.load (local.get 1))))))");
        add("floatArithmetic", F64AddMemory, R"((module (memory 1) (func (param f64 i32) (result f64) (f64.add (local.get 0) (f64.load (local.get 1))))))");
        add("floatArithmetic", F64SubMemory, R"((module (memory 1) (func (param f64 i32) (result f64) (f64.sub (local.get 0) (f64.load (local.get 1))))))");
        add("floatArithmetic", F64MulMemory, R"((module (memory 1) (func (param f64 i32) (result f64) (f64.mul (local.get 0) (f64.load offset=16 (local.get 1))))))");
        add("floatArithmetic", F64DivMemory, R"((module (memory 1) (func (param f64 i32) (result f64) (f64.div (local.get 0) (f64.load (local.get 1))))))");
        add("floatArithmetic", F32AddConstant, R"((module (func (param f32) (result f32) (f32.add (local.get 0) (f32.const 1.5)))))");
        add("floatArithmetic", F32SubConstant, R"((module (func (param f32) (result f32) (f32.sub (local.get 0) (f32.const 1.5)))))");
        add("floatArithmetic", F32MulConstant, R"((module (func (param f32) (result f32) (f32.mul (local.get 0) (f32.const -3)))))");
        add("floatArithmetic", F32DivConstant, R"((module (func (param f32) (result f32) (f32.div (local.get 0) (f32.const 7)))))");
        add("floatArithmetic", F32AddConstantLeft, R"((module (func (param f32) (result f32) (f32.add (f32.const 1.5) (local.get 0)))))");
        add("floatArithmetic", F32MulConstantLeft, R"((module (func (param f32) (result f32) (f32.mul (f32.const 2.5) (local.get 0)))))");
        add("floatArithmetic", F64AddConstant, R"((module (func (param f64) (result f64) (f64.add (local.get 0) (f64.const 1.5)))))");
        add("floatArithmetic", F64SubConstant, R"((module (func (param f64) (result f64) (f64.sub (local.get 0) (f64.const 1.5)))))");
        add("floatArithmetic", F64MulConstant, R"((module (func (param f64) (result f64) (f64.mul (local.get 0) (f64.const -3)))))");
        add("floatArithmetic", F64DivConstant, R"((module (func (param f64) (result f64) (f64.div (local.get 0) (f64.const 7)))))");
        add("floatArithmetic", F64AddConstantLeft, R"((module (func (param f64) (result f64) (f64.add (f64.const 1.5) (local.get 0)))))");
        add("floatArithmetic", F64MulConstantLeft, R"((module (func (param f64) (result f64) (f64.mul (f64.const 2.5) (local.get 0)))))");
        add("floatCompare", F32Eq, R"((module (func (param f32 f32) (result i32) (f32.eq (local.get 0) (local.get 1)))))");
        add("floatCompare", F32Ne, R"((module (func (param f32 f32) (result i32) (f32.ne (local.get 0) (local.get 1)))))");
        add("floatCompare", F32Lt, R"((module (func (param f32 f32) (result i32) (f32.lt (local.get 0) (local.get 1)))))");
        add("floatCompare", F32Gt, R"((module (func (param f32 f32) (result i32) (f32.gt (local.get 0) (local.get 1)))))");
        add("floatCompare", F32Le, R"((module (func (param f32 f32) (result i32) (f32.le (local.get 0) (local.get 1)))))");
        add("floatCompare", F32Ge, R"((module (func (param f32 f32) (result i32) (f32.ge (local.get 0) (local.get 1)))))");
        add("floatCompare", F64Eq, R"((module (func (param f64 f64) (result i32) (f64.eq (local.get 0) (local.get 1)))))");
        add("floatCompare", F64Ne, R"((module (func (param f64 f64) (result i32) (f64.ne (local.get 0) (local.get 1)))))");
        add("floatCompare", F64Lt, R"((module (func (param f64 f64) (result i32) (f64.lt (local.get 0) (local.get 1)))))");
        add("floatCompare", F64Gt, R"((module (func (param f64 f64) (result i32) (f64.gt (local.get 0) (local.get 1)))))");
        add("floatCompare", F64Le, R"((module (func (param f64 f64) (result i32) (f64.le (local.get 0) (local.get 1)))))");
        add("floatCompare", F64Ge, R"((module (func (param f64 f64) (result i32) (f64.ge (local.get 0) (local.get 1)))))");
        add("floatConstant", F32Const, R"((module (func (result f32) (f32.const 0))))");
        add("floatConstant", F32Const, R"((module (func (result f32) (f32.const -1.5))))");
        add("floatConstant", F32Const, R"((module (func (result f32) (f32.const -0))))");
        add("floatConstant", F64Const, R"((module (func (result f64) (f64.const 0))))");
        add("floatConstant", F64Const, R"((module (func (result f64) (f64.const 1e300))))");
        add("floatConstant", F64Const, R"((module (func (result f64) (f64.const nan:0x1))))");
        // clang-format on
        // The rounding rows: the stub at SSE2, roundss and roundsd above it.
        auto const rounding = [&](SelectionRowId row, SelectionRowId sse41Row, std::string_view wat) {
            result.push_back({ "rounding", row, sse41Row, wat });
        };
        // clang-format off
        rounding(F32Ceil, F32CeilSse41, R"((module (func (param f32) (result f32) (f32.ceil (local.get 0)))))");
        rounding(F32Floor, F32FloorSse41, R"((module (func (param f32) (result f32) (f32.floor (local.get 0)))))");
        rounding(F32Trunc, F32TruncSse41, R"((module (func (param f32) (result f32) (f32.trunc (local.get 0)))))");
        rounding(F32Nearest, F32NearestSse41, R"((module (func (param f32) (result f32) (f32.nearest (local.get 0)))))");
        rounding(F64Ceil, F64CeilSse41, R"((module (func (param f64) (result f64) (f64.ceil (local.get 0)))))");
        rounding(F64Floor, F64FloorSse41, R"((module (func (param f64) (result f64) (f64.floor (local.get 0)))))");
        rounding(F64Trunc, F64TruncSse41, R"((module (func (param f64) (result f64) (f64.trunc (local.get 0)))))");
        rounding(F64Nearest, F64NearestSse41, R"((module (func (param f64) (result f64) (f64.nearest (local.get 0)))))");
        add("floatSign", F32Abs, R"((module (func (param f32) (result f32) (f32.abs (local.get 0)))))");
        add("floatSign", F32Neg, R"((module (func (param f32) (result f32) (f32.neg (local.get 0)))))");
        add("floatSign", F32Copysign, R"((module (func (param f32 f32) (result f32) (f32.copysign (local.get 0) (local.get 1)))))");
        add("floatSign", F64Abs, R"((module (func (param f64) (result f64) (f64.abs (local.get 0)))))");
        add("floatSign", F64Neg, R"((module (func (param f64) (result f64) (f64.neg (local.get 0)))))");
        add("floatSign", F64Copysign, R"((module (func (param f64 f64) (result f64) (f64.copysign (local.get 0) (local.get 1)))))");
        add("floatMinMax", F32Min, R"((module (func (param f32 f32) (result f32) (f32.min (local.get 0) (local.get 1)))))");
        add("floatMinMax", F32Max, R"((module (func (param f32 f32) (result f32) (f32.max (local.get 0) (local.get 1)))))");
        add("floatMinMax", F64Min, R"((module (func (param f64 f64) (result f64) (f64.min (local.get 0) (local.get 1)))))");
        add("floatMinMax", F64Max, R"((module (func (param f64 f64) (result f64) (f64.max (local.get 0) (local.get 1)))))");
        add("floatMinMax", CanonicalizeNan, R"((module (func (param f32 f32) (result f32) (f32.add (local.get 0) (local.get 1)))))", ExecutionMode::Deterministic);
        add("floatMinMax", CanonicalizeNan, R"((module (func (param f64 f64) (result f64) (f64.div (local.get 0) (local.get 1)))))", ExecutionMode::Deterministic);
        add("floatConvert", F32ConvertI32U, R"((module (func (param i32) (result f32) (f32.convert_i32_u (local.get 0)))))");
        add("floatConvert", F64ConvertI32U, R"((module (func (param i32) (result f64) (f64.convert_i32_u (local.get 0)))))");
        add("floatConvert", F32ConvertI64U, R"((module (func (param i64) (result f32) (f32.convert_i64_u (local.get 0)))))");
        add("floatConvert", F64ConvertI64U, R"((module (func (param i64) (result f64) (f64.convert_i64_u (local.get 0)))))");
        add("truncation", I32TruncF32S, R"((module (func (param f32) (result i32) (i32.trunc_f32_s (local.get 0)))))");
        add("truncation", I32TruncF32U, R"((module (func (param f32) (result i32) (i32.trunc_f32_u (local.get 0)))))");
        add("truncation", I32TruncF64S, R"((module (func (param f64) (result i32) (i32.trunc_f64_s (local.get 0)))))");
        add("truncation", I32TruncF64U, R"((module (func (param f64) (result i32) (i32.trunc_f64_u (local.get 0)))))");
        add("truncation", I64TruncF32S, R"((module (func (param f32) (result i64) (i64.trunc_f32_s (local.get 0)))))");
        add("truncation", I64TruncF32U, R"((module (func (param f32) (result i64) (i64.trunc_f32_u (local.get 0)))))");
        add("truncation", I64TruncF64S, R"((module (func (param f64) (result i64) (i64.trunc_f64_s (local.get 0)))))");
        add("truncation", I64TruncF64U, R"((module (func (param f64) (result i64) (i64.trunc_f64_u (local.get 0)))))");
        add("truncation", I32TruncSatF32S, R"((module (func (param f32) (result i32) (i32.trunc_sat_f32_s (local.get 0)))))");
        add("truncation", I32TruncSatF32U, R"((module (func (param f32) (result i32) (i32.trunc_sat_f32_u (local.get 0)))))");
        add("truncation", I32TruncSatF64S, R"((module (func (param f64) (result i32) (i32.trunc_sat_f64_s (local.get 0)))))");
        add("truncation", I32TruncSatF64U, R"((module (func (param f64) (result i32) (i32.trunc_sat_f64_u (local.get 0)))))");
        add("truncation", I64TruncSatF32S, R"((module (func (param f32) (result i64) (i64.trunc_sat_f32_s (local.get 0)))))");
        add("truncation", I64TruncSatF32U, R"((module (func (param f32) (result i64) (i64.trunc_sat_f32_u (local.get 0)))))");
        add("truncation", I64TruncSatF64S, R"((module (func (param f64) (result i64) (i64.trunc_sat_f64_s (local.get 0)))))");
        add("truncation", I64TruncSatF64U, R"((module (func (param f64) (result i64) (i64.trunc_sat_f64_u (local.get 0)))))");
        add("floatVector", FusedMultiplyAddF32x4, R"((module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))", ExecutionMode::Production, FloatTierSet::BelowFma);
        add("floatVector", FusedNegatedMultiplyAddF32x4, R"((module (func (param v128 v128 v128) (result v128) (f32x4.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))", ExecutionMode::Production, FloatTierSet::BelowFma);
        add("floatVector", FusedMultiplyAddF64x2, R"((module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_madd (local.get 0) (local.get 1) (local.get 2)))))", ExecutionMode::Production, FloatTierSet::BelowFma);
        add("floatVector", FusedNegatedMultiplyAddF64x2, R"((module (func (param v128 v128 v128) (result v128) (f64x2.relaxed_nmadd (local.get 0) (local.get 1) (local.get 2)))))", ExecutionMode::Production, FloatTierSet::BelowFma);
        // clang-format on
        // canonicalizeNanVector after a vector float operation in Deterministic mode: legacy SSE below AVX,
        // its VEX row from AVX on.
        for (
            auto const wat:
            { std::string_view {
                  R"((module (func (param v128 v128) (result v128) (f32x4.add (local.get 0) (local.get 1)))))" },
              std::string_view {
                  R"((module (func (param v128 v128) (result v128) (f64x2.div (local.get 0) (local.get 1)))))" } })
        {
            result.push_back({ "floatVector",
                               CanonicalizeNanVector,
                               CanonicalizeNanVector,
                               wat,
                               ExecutionMode::Deterministic,
                               FloatTierSet::Legacy });
            result.push_back({ "floatVector",
                               CanonicalizeNanVectorAvx,
                               CanonicalizeNanVectorAvx,
                               wat,
                               ExecutionMode::Deterministic,
                               FloatTierSet::Avx });
        }
        return result;
    }();
    return texts;
}

/// Every vector case: each text at each tier that selects its row.
std::vector<VectorCase> vectorCases()
{
    using enum SelectionRowId;
    using isoline::runtime::ExecutionMode;
    // clang-format off
    constexpr auto ConstantTexts = std::to_array<std::string_view>({
        R"((module (func (result v128) (v128.const i64x2 0 0))))",
        R"((module (func (result v128) (v128.const i64x2 -1 -1))))",
        R"((module (func (result v128) (v128.const i32x4 1 2 3 4))))",
        R"((module (func (result v128) (local v128) (local.set 0 (v128.const i32x4 1 2 3 4))
            (i32x4.add (local.get 0) (local.get 0)))))",
    });
    constexpr auto SwizzleText = std::string_view {
        R"((module (func (param v128 v128) (result v128) (i8x16.swizzle (local.get 0) (local.get 1)))))" };
    constexpr auto RelaxedSwizzleText = std::string_view {
        R"((module (func (param v128 v128) (result v128) (i8x16.relaxed_swizzle (local.get 0) (local.get 1)))))" };
    // clang-format on
    auto cases = std::vector<VectorCase> {};
    for (auto const tier: { "SSE2", "AVX2", "AVX-512 full" })
        for (auto const text: ConstantTexts)
            cases.push_back({ "constant", tier, V128Const, ExecutionMode::Production, text });
    cases.push_back({ "swizzle", "SSE2", I8x16Swizzle, ExecutionMode::Production, SwizzleText });
    cases.push_back(
        { "swizzle", "SSE2", I8x16RelaxedSwizzle, ExecutionMode::Deterministic, RelaxedSwizzleText });
    cases.push_back(
        { "swizzle", "SSE2", I8x16RelaxedSwizzleProduction, ExecutionMode::Production, RelaxedSwizzleText });
    // The shuffle at every tier, which chooses its pattern by the tier's features; the random lanes mostly at
    // SSE2, whose fallback makes each word.
    for (auto const& shuffle: shuffleTexts())
    {
        auto const everyTier = shuffle.kind != ShuffleText::Random || shuffle.index < 8;
        for (auto const& tier: isoline::compiler::x86_64::SimdTierTable)
            if (everyTier || tier.name == "SSE2")
                cases.push_back({ "shuffle", tier.name, Shuffle, ExecutionMode::Production, shuffle.text });
        if (shuffle.kind == ShuffleText::Random && shuffle.index < 4)
            cases.push_back({ "shuffle", AvxAloneTier, Shuffle, ExecutionMode::Production, shuffle.text });
    }
    for (auto const& text: floatTexts())
        for (auto const tier: FloatTiers)
        {
            if ((text.tiers == FloatTierSet::BelowFma && tier.hasFma)
                || (text.tiers == FloatTierSet::Legacy && tier.hasVex)
                || (text.tiers == FloatTierSet::Avx && !tier.hasVex))
                continue;
            cases.push_back(
                { text.family, tier.name, tier.hasRoundss ? text.sse41Row : text.row, text.mode, text.wat });
        }
    // The stubs' calls under the Microsoft x64 convention too, whose words cross the stack and whose results
    // return through a hidden pointer: a rounding below SSE4.1 of each width, and a fused multiply-add.
    for (auto const& text: floatTexts())
        if (text.row == SelectionRowId::F64Nearest || text.row == SelectionRowId::F32Ceil
            || text.row == SelectionRowId::FusedMultiplyAddF32x4)
            cases.push_back({ text.family,
                              FloatTiers.front().name,
                              text.row,
                              text.mode,
                              text.wat,
                              isoline::compiler::machine::OperatingSystemAbi::Windows });
    return cases;
}

/// The function @p vector's case selects, selected at its tier.
std::unique_ptr<isoline::compiler::x86_64::testing::Selected> selectedOf(VectorCase const& vector)
{
    auto const bytes = isoline::text::compileText(vector.wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const features = [&] {
        if (vector.tier == AvxAloneTier)
            return isoline::compiler::machine::CpuFeatures {}.with(
                isoline::compiler::machine::CpuFeature::Avx);
        auto const tier = std::ranges::find(isoline::compiler::x86_64::SimdTierTable,
                                            vector.tier,
                                            &isoline::compiler::x86_64::SimdTierRow::name);
        REQUIRE(tier != isoline::compiler::x86_64::SimdTierTable.end());
        return tier->features;
    }();
    auto options = isoline::compiler::x86_64::testing::simdSelection(features);
    options.translation.mode = vector.mode;
    options.abi = vector.abi;
    return selectOf(*bytes, options);
}

/// What the old emitters selected for every vector case, captured from the tree before its row was converted
/// (X86_64Steps.captureOldVectorEmissions).
[[nodiscard]] std::span<OldEmission const> oldVectorEmissions()
{
    // Not constexpr: its text takes more steps than a constant may.
    static auto const emissions = std::to_array<OldEmission>({
#include "testing/OldVectorEmissions.inc"
// The float cases (#538), captured before their rows were converted.
#include "testing/OldFloatEmissions.inc"
    });
    return emissions;
}

/// Checks every vector case of @p family against the old emitters' function.
void checkVectorFamily(std::string_view family)
{
    auto checked = 0;
    for (auto const& vector: vectorCases())
    {
        if (vector.family != family)
            continue;
        auto const name = nameOf(vector);
        INFO(name);
        auto const selected = selectedOf(vector);
        CHECK(selected->statistics.hitsOf(vector.row) == 1);
        auto const old = oldVectorEmissions();
        auto const row = std::ranges::find(old, std::string_view { name }, &OldEmission::name);
        REQUIRE(row != old.end());
        CHECK(textOf(*selected->function) == row->text);
        ++checked;
    }
    CHECK(checked > 0);
}

} // namespace

TEST_CASE("X86_64Steps.rowsAreWellFormed")
{
    // Checked at build time (StepInterpreter.hpp's static_asserts, in parts cut by work, which cover the
    // table); here row by row, so a failure names one.
    using isoline::compiler::x86_64::StepRowCheckBounds;
    using isoline::compiler::x86_64::stepRowsAreWellFormed;
    STATIC_REQUIRE(StepRowCheckBounds.front() == 0);
    STATIC_REQUIRE(StepRowCheckBounds.back() == isoline::compiler::x86_64::StepRowTable.size());
    // A row may name only facts x86-64 computes: arm64's OffsetEncodes, which it never computes, is refused.
    STATIC_REQUIRE(isoline::compiler::x86_64::namesOnlyComputedFacts(
        isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::SpectreGuard }));
    STATIC_REQUIRE(!isoline::compiler::x86_64::namesOnlyComputedFacts(
        isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::OffsetEncodes }));
    CHECK(stepRowsAreWellFormed());
    for (auto const& row: isoline::compiler::x86_64::StepRowTable)
    {
        INFO(row.name);
        CHECK(isoline::compiler::x86_64::stepRowWellFormednessOf(row.steps, row.result)
              == WellFormedness::Ok);
    }
}

TEST_CASE("X86_64Steps.reserveIsConsumedUnderItsFacts")
{
    // A Reserve creates a register a later step defines: one no step defines would carry into the next
    // ForEach iteration's created(), or past the row. Each is refused.
    using namespace isoline::compiler::x86_64::rowSteps;
    using isoline::compiler::x86_64::Mnemonic;
    constexpr auto UnconsumedInBody = std::to_array<isoline::compiler::machine::Step>({
        instruction(Mnemonic::MovapsRR, { def(Result), use(Operand0) }),
        forEachOf(ShuffleWords, Result, Vector0),
        reserve(General0),
        instruction(Mnemonic::MovapsRR, { def(Vector0), use(Result) }),
        endForEach(),
    });
    constexpr auto UnconsumedAtTheEnd = std::to_array<isoline::compiler::machine::Step>({
        reserve(General0),
        instruction(Mnemonic::MovapsRR, { def(Result), use(Operand0) }),
    });
    constexpr auto ConsumedUnderOtherFacts = std::to_array<isoline::compiler::machine::Step>({
        reserve(Result, Facts { VexEncoding }),
        instruction(Mnemonic::MovapsRR, { def(Result), use(Operand0) }, {}, Facts { VexEncoding }),
        instruction(Mnemonic::VmovapsRR, { def(Result), use(Operand0) }, Facts { VexEncoding }),
    });
    STATIC_CHECK(isoline::compiler::x86_64::stepRowWellFormednessOf(UnconsumedInBody)
                 == WellFormedness::ReserveUnconsumed);
    STATIC_CHECK(isoline::compiler::x86_64::stepRowWellFormednessOf(UnconsumedAtTheEnd)
                 == WellFormedness::ReserveUnconsumed);
    STATIC_CHECK(isoline::compiler::x86_64::stepRowWellFormednessOf(ConsumedUnderOtherFacts)
                 == WellFormedness::Ok);
}

TEST_CASE("X86_64Steps.instructionStepsTakeTheirFormsRoles")
{
    // Every instruction step takes its encoding row's operands (Writer::emit() checks only their count at
    // run time), each register in the role the row gives it: a step of a fixed form in every row, and a row
    // form's step in the form of each selection row that names its row (#528's E2), as Arm64's do.
    using isoline::compiler::machine::Role;
    using isoline::compiler::machine::StepKind;
    using isoline::compiler::x86_64::Mnemonic;
    namespace x64 = isoline::compiler::x86_64;
    auto const roleOfStep = [](Role role) {
        switch (role)
        {
            case Role::Def: return isoline::compiler::machine::OperandRole::Def;
            case Role::UseDef: return isoline::compiler::machine::OperandRole::UseDef;
            case Role::Early: return isoline::compiler::machine::OperandRole::Early;
            default: return isoline::compiler::machine::OperandRole::Use;
        }
    };
    auto const checkRoles = [&](isoline::compiler::machine::Step const& step, Mnemonic form) {
        auto const constraints = x64::constraintsOf(form);
        INFO(x64::encodingRow(form).name);
        REQUIRE(step.count == constraints.size());
        for (auto const position: std::views::iota(std::size_t { 0 }, std::size_t { step.count }))
        {
            auto const& operand = step.operands[position];
            INFO(position);
            if (operand.role == Role::Value)
                continue;
            // An early clobber is a definition the allocator keeps apart from the uses.
            auto const expected = constraints[position].role == isoline::compiler::machine::OperandRole::Def
                                          && operand.role == Role::Early
                                      ? isoline::compiler::machine::OperandRole::Early
                                      : constraints[position].role;
            CHECK(roleOfStep(operand.role) == expected);
        }
    };
    for (auto const& row: x64::StepRowTable)
    {
        INFO(row.name);
        for (auto const& step: row.steps)
            if (step.kind == StepKind::Instruction && !isoline::compiler::machine::isRowForm(step.form)
                && step.form < x64::ChosenFormFirst)
                checkRoles(step, static_cast<Mnemonic>(step.form));
    }
    auto checkedForms = std::size_t { 0 };
    for (auto const& selection: x64::SelectionTable)
    {
        if (selection.emitter.kind != x64::EmitterKind::Steps)
            continue;
        INFO(selection.name);
        for (auto const& step: x64::stepsOf(static_cast<x64::StepRowId>(selection.emitter.parameter)))
        {
            if (step.kind != StepKind::Instruction || !isoline::compiler::machine::isRowForm(step.form))
                continue;
            auto const form = isoline::compiler::machine::resolveRowForm(
                step.form, selection.emitter.form, selection.emitter.alternate);
            // ud2 is the form of a row whose forms the instruction chooses (the selector's FormChoice).
            if (form == Mnemonic::Ud2)
                continue;
            checkRoles(step, form);
            ++checkedForms;
        }
    }
    CHECK(checkedForms > 0);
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

TEST_CASE("X86_64Steps.trapConditionIsReadAsEveryConditionOperandIs")
{
    // A Trap step's condition names its selection row's condition (rowCondition()) as an instruction step's
    // does: the trap site branches on the row's code, not on the value that names it.
    using namespace isoline::compiler::x86_64::rowSteps;
    using isoline::compiler::x86_64::ConditionCode;
    auto trap = stepOf(StepKind::Trap, 0, { rowCondition() }, {}, {});
    trap.trap = isoline::runtime::TrapCode::IntegerOverflow;
    auto const row = std::array { trap };
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const writer = isoline::compiler::x86_64::Writer { function, block };
    std::ignore = isoline::compiler::x86_64::emitSteps(
        writer, row, isoline::compiler::x86_64::StepInputs { .condition = ConditionCode::Below });
    auto const instructions = function.instructions(block);
    REQUIRE(instructions.size() == 1);
    auto const operands = function.operands(instructions[0]);
    REQUIRE(!operands.empty());
    CHECK(operands[0] == isoline::compiler::x86_64::conditionOperand(ConditionCode::Below));
}

TEST_CASE("X86_64Steps.highHalfZeroIsOnlyOfAnOperandTheRowReads")
{
    // An operand the row does not read has no register (the selector leaves it a default one): its high
    // half is no fact, even where the register that default names has a zero high half.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const writer = isoline::compiler::x86_64::Writer { function, block };
    auto const zeroed = writer.general();
    writer.zeroThroughout(zeroed);
    auto const registers = std::array { zeroed, writer.general() };
    using isoline::compiler::x86_64::operandHighHalfIsZero;
    CHECK(operandHighHalfIsZero(writer, 0b01, registers));
    CHECK(operandHighHalfIsZero(writer, 0b11, registers));
    CHECK_FALSE(operandHighHalfIsZero(writer, 0b10, registers));
    CHECK_FALSE(operandHighHalfIsZero(writer, 0b00, registers));
}

TEST_CASE("X86_64Steps.zeroHighHalvesAreRecordedInAnyOrder")
{
    // A register recorded after a later one keeps the later one's record, and one between them has none.
    using isoline::compiler::x86_64::HighHalf;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const writer = isoline::compiler::x86_64::Writer { function, block };
    auto const early = writer.general();
    auto const between = writer.general();
    auto const late = writer.general();
    writer.zeroThroughout(late);
    writer.zeroThroughout(early);
    CHECK(writer.highHalfOf(late) == HighHalf::Zero);
    CHECK(writer.highHalfOf(early) == HighHalf::Zero);
    CHECK(writer.highHalfOf(between) == HighHalf::Unknown);
}

TEST_CASE("X86_64Steps.providersAreClassifiedByTheirTable")
{
    // Each provider StepProviderTable marks EmitsNothing emits nothing, run on a sample of its operands; a
    // new one needs a sample here. Those that emit code are scripts/lowering-data-lists.txt's [provider].
    using namespace isoline::compiler::x86_64::rowSteps;
    using isoline::compiler::machine::ProviderEffect;
    using isoline::compiler::x86_64::StepProvider;
    CHECK(isoline::compiler::x86_64::effectOf(StepProvider::FoldedComparison)
          == ProviderEffect::EmitsNothing);
    CHECK(isoline::compiler::x86_64::effectOf(StepProvider::Reserve) == ProviderEffect::EmitsNothing);
    for (auto const& provider: isoline::compiler::x86_64::StepProviderTable)
    {
        INFO(provider.name);
        CHECK(!provider.meaning.empty());
        if (provider.effect != ProviderEffect::EmitsNothing)
            continue;
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = MachineFunction { memory };
        auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
        auto const writer = isoline::compiler::x86_64::Writer { function, block };
        auto const operands = std::array { writer.general() };
        auto const addresses = std::array { std::optional { isoline::compiler::x86_64::GuardedAddress {
            .base = writer.general(), .index = writer.general(), .displacement = 0 } } };
        auto const immediates = std::array { uint64_t { 4 } };
        // An operand whose high half is known zero, which ZeroExtended names as it is.
        writer.zeroThroughout(operands[0]);
        auto const row = [&]() -> std::optional<Step> {
            switch (provider.provider)
            {
                case StepProvider::Reserve: return reserve(General0);
                case StepProvider::Unused: return derive(provider.provider, { def(General0) });
                case StepProvider::ZeroExtended:
                    return derive(provider.provider, { def(General0), use(Operand0) });
                case StepProvider::BoundLess:
                    return derive(provider.provider, { def(General0), use(Operand0), immediateOf(0) });
                case StepProvider::CheckedArray:
                    return derive(provider.provider,
                                  { def(General0), def(General1), def(General2), immediateValue(1) });
                case StepProvider::FoldedComparison: return foldedComparison(0, General0, General1);
                case StepProvider::AddressIndex: return addressIndex(General0, 0);
                case StepProvider::OperandRegister: return operandRegister(General0, 0);
                case StepProvider::HeapOf:
                case StepProvider::HeapView:
                case StepProvider::CheckedObject:
                    return derive(provider.provider, { def(General0), def(General1) });
                case StepProvider::TrapsStore: return derive(provider.provider, { use(Operand0) });
                case StepProvider::MemoryView:
                case StepProvider::ResultArea: return derive(provider.provider, { def(General0) });
                case StepProvider::PollCallSite:
                case StepProvider::CallSite:
                case StepProvider::DiscardedSite:
                case StepProvider::ExceptionEdges: return derive(provider.provider, {});
                case StepProvider::StubWord:
                    return derive(provider.provider, { use(Operand0), immediateValue(0) });
                case StepProvider::ElementReserved: return derive(provider.provider, {});
                case StepProvider::NarrowedOperand: return narrowedOperand(General0, 0);
                case StepProvider::CallRow:
                case StepProvider::CallContext: return derive(provider.provider, { def(General0) });
                case StepProvider::StubPointers:
                    return derive(provider.provider, { use(Operand0), use(Operand0) });
                case StepProvider::StubResult:
                    return derive(provider.provider, { def(General0), def(General1) });
                default: return std::nullopt;
            }
        }();
        REQUIRE(row.has_value());
        // A selection whose block's array, heap and checked object are registers of their own.
        auto selection = isoline::compiler::x86_64::testing::GivenSelection {
            writer.general(),
            isoline::compiler::x86_64::CheckedArrayRegisters {
                .offset = writer.general(), .relative = writer.general(), .length = writer.general() },
            isoline::compiler::x86_64::HeapRegisters { .view = writer.general(),
                                                       .base = writer.general(),
                                                       .start = writer.general(),
                                                       .bound = writer.general() },
            isoline::compiler::x86_64::CheckedObject {
                .offset = writer.general(), .relative = writer.general(), .reach = 8, .length = std::nullopt }
        };
        // A call's lists: a throw's one word, an import's row and the caller's context made, a stub's status
        // and value defined, a caught value's element.
        auto call = isoline::compiler::x86_64::CallSpreads {
            .arguments = std::pmr::vector<isoline::compiler::x86_64::SpreadElement>(1, &memory),
            .results = std::pmr::vector<isoline::compiler::x86_64::SpreadElement>(2, &memory),
            .row = writer.general(),
            .context = writer.general(),
            .payload = std::pmr::vector<isoline::compiler::x86_64::SpreadElement>(1, &memory),
        };
        // ElementReserved reserves the element of the ForEach it stands in.
        auto const steps =
            provider.provider == StepProvider::ElementReserved
                ? std::vector { forEachOperand(isoline::compiler::machine::SpreadRule::Payload),
                                *row,
                                endForEach() }
                : std::vector { *row };
        std::ignore = isoline::compiler::x86_64::emitSteps(
            writer,
            std::span { steps },
            isoline::compiler::x86_64::StepInputs { .operands = operands,
                                                    .immediates = immediates,
                                                    .addresses = addresses,
                                                    .sharedLimit = writer.general(),
                                                    .selection = &selection,
                                                    .call = &call });
        CHECK(function.instructions(block).empty());
    }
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
                  == isoline::compiler::machine::evaluate(operation->nodes, *operation->result, variables));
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
            auto const stepOperands = std::span(step.operands).first(step.count);
            switch (step.kind)
            {
                case StepKind::Instruction: {
                    auto values = std::vector<BitVector> {};
                    for (auto const& operand: stepOperands)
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
                               std::to_underlying(stepOperands[0].slot == Slot::Condition
                                                      ? stepOperands[1].slot
                                                      : stepOperands[0].slot),
                               machine,
                               zeros);
                    break;
                }
                case StepKind::Trap: {
                    // The trap's condition, as cmovcc's meaning reads it: the trap taken where it selects 1.
                    auto probe = machine;
                    auto const values = std::array { bitsOf(static_cast<uint64_t>(stepOperands[0].value), 8),
                                                     bitsOf(0),
                                                     bitsOf(1) };
                    runMeaning(Mnemonic::Cmovcc64RR, values, -1, probe);
                    outcome.trapped = outcome.trapped || probe.slots.at(-1).low == 1;
                    break;
                }
                case StepKind::Derive:
                    REQUIRE(static_cast<isoline::compiler::x86_64::StepProvider>(step.derive)
                            == isoline::compiler::x86_64::StepProvider::ZeroExtended);
                    machine.slots[std::to_underlying(stepOperands[0].slot)] =
                        bitsOf(machine.slots.at(std::to_underlying(stepOperands[1].slot)).low & 0xFFFF'FFFFU);
                    break;
                case StepKind::Bind: outcome.result = addressOf(stepOperands[1]); break;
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
                    isoline::compiler::machine::evaluate(operation->nodes, *operation->result, variables);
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
                        INFO("facts " << facts.bits()[0] << " index " << index << " bound " << bound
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
                                      operation->nodes, *operation->result, variables));
                        else if (facts.contains(Fact::SpectreGuard))
                            CHECK(outcome.result
                                  == bitsOf(Base + offset)); // the clamped index: base + offset
                    }
    }
}

TEST_CASE("X86_64Steps.captureOldEmissions", "[.capture]")
{
    // Writes, to the file ISOLINE_CAPTURE names, the entries of OldIntegerEmissions for every integer case it
    // lacks, appended to testing/OldIntegerEmissions.inc. It never rewrites a committed entry; every family
    // is steps now, so a case it adds records the rows' output: check it against another reference first.
    auto const path = core::LiveEnvironment {}.get("ISOLINE_CAPTURE");
    if (!path)
        SKIP("ISOLINE_CAPTURE names no file");
    auto out = std::ofstream { *path };
    for (auto const& integer: integerCases())
    {
        if (std::ranges::contains(OldIntegerEmissions, integer.name, &OldEmission::name))
            continue;
        INFO(integer.name);
        auto const selected = selectOf(moduleOf(integer), optionsOf(integer));
        CHECK(selected->statistics.hitsOf(integer.row) == 1);
        out << "    { \"" << integer.name << "\",\n      R\"text(" << textOf(*selected->function)
            << ")text\" },\n";
    }
}

TEST_CASE("X86_64Steps.captureOldGuardEmissions", "[.capture]")
{
    // Writes, to the file ISOLINE_CAPTURE names, the entries of OldGuardEmissions for every access case
    // OldEmissions and OldGuardEmissions lack, appended to testing/OldGuardEmissions.inc. It never rewrites a
    // committed entry; every guard is steps now, so a case it adds records the rows' output: check it against
    // another reference first.
    auto const path = core::LiveEnvironment {}.get("ISOLINE_CAPTURE");
    if (!path)
        SKIP("ISOLINE_CAPTURE names no file");
    auto out = std::ofstream { *path };
    for (auto const& access: accessCases())
    {
        if (findOldEmission(access.name))
            continue;
        INFO(access.name);
        auto const selected = selectOf(moduleOf(access), optionsOf(access));
        CHECK(selected->statistics.hitsOf(access.row) == 1);
        out << "    { \"" << access.name << "\",\n      R\"text(" << textOf(*selected->function)
            << ")text\" },\n";
    }
    for (auto const& guard: guardCases())
    {
        if (findOldEmission(guard.name))
            continue;
        INFO(guard.name);
        auto const selected = selectOf(moduleOf(guard), optionsOf(guard));
        CHECK(selected->statistics.hitsOf(guard.row) >= 1);
        out << "    { \"" << guard.name << "\",\n      R\"text(" << textOf(*selected->function)
            << ")text\" },\n";
    }
    for (auto const& text: textCases())
    {
        if (findOldEmission(text.name))
            continue;
        INFO(text.name);
        auto const selected = selectedOf(text);
        CHECK(selected->statistics.hitsOf(text.row) >= 1);
        out << "    { \"" << text.name << "\",\n      R\"text(" << textOf(*selected->function)
            << ")text\" },\n";
    }
}

TEST_CASE("X86_64Steps.captureOldAccessEmissions", "[.capture]")
{
    // Writes, to the file ISOLINE_CAPTURE names, the entries of oldAccessEmissions() for every access text
    // case the tables lack, appended to testing/OldAccessEmissions.inc. It never rewrites a committed entry;
    // every access row is steps now, so a case it adds records the rows' output: check it against another
    // reference first.
    auto const path = core::LiveEnvironment {}.get("ISOLINE_CAPTURE");
    if (!path)
        SKIP("ISOLINE_CAPTURE names no file");
    auto out = std::ofstream { *path };
    for (auto const& text: accessTextCases())
    {
        if (findOldEmission(text.name))
            continue;
        INFO(text.name);
        auto const selected = selectedOf(text);
        CHECK(selected->statistics.hitsOf(text.row) >= 1);
        out << "    { \"" << text.name << "\",\n      R\"text(" << textOf(*selected->function)
            << ")text\" },\n";
    }
}

TEST_CASE("X86_64Steps.captureOldVectorEmissions", "[.capture]")
{
    // Writes, to the file ISOLINE_CAPTURE names, the entries of oldVectorEmissions() for every vector case it
    // lacks, appended to testing/OldVectorEmissions.inc. It never rewrites a committed entry; every vector
    // row is steps now, so a case it adds records the rows' output: check it against another reference first.
    auto const path = core::LiveEnvironment {}.get("ISOLINE_CAPTURE");
    if (!path)
        SKIP("ISOLINE_CAPTURE names no file");
    auto out = std::ofstream { *path };
    for (auto const& vector: vectorCases())
    {
        auto const name = nameOf(vector);
        if (std::ranges::contains(oldVectorEmissions(), std::string_view { name }, &OldEmission::name))
            continue;
        INFO(name);
        auto const selected = selectedOf(vector);
        CHECK(selected->statistics.hitsOf(vector.row) == 1);
        out << "    { R\"name(" << name << ")name\",\n      R\"text(" << textOf(*selected->function)
            << ")text\" },\n";
    }
}

TEST_CASE("X86_64Steps.vectorConstantEmitsTheOldCode")
{
    // v128.const at SSE2, AVX2 and AVX-512: Pseudo::LoadVectorConstant of its two quadwords into a V128
    // register, whose expansion makes zero, all ones or a load of the module's pool entry (P5b D11).
    checkVectorFamily("constant");
}

TEST_CASE("X86_64Steps.swizzleStubEmitsTheOldCode")
{
    // i8x16.swizzle and i8x16.relaxed_swizzle (both modes) at SSE2, which has no pshufb: both operands split
    // into their quadwords (movq, pshufd 0xEE, movq), VectorSwizzle called per half on the vector's two and
    // the half's indices, and the two values joined (movq, movq, movaps, punpcklqdq).
    checkVectorFamily("swizzle");
}

TEST_CASE("X86_64Steps.shuffleEmitsTheOldCode")
{
    // i8x16.shuffle at every tier, each ShufflePatterns.def generator's lanes, random lanes of one operand
    // and of both, and a constant second operand: the cheapest pattern the tier runs, its form of the
    // operands it chose with its parameter, pshufb's and vpermi2b's indices pool constants, and SSE2's
    // fallback (legacy and VEX) each word not in place made in General registers and inserted.
    checkVectorFamily("shuffle");
}

TEST_CASE("X86_64Steps.floatArithmeticEmitsTheOldCode")
{
    // The scalar float rows of one instruction (#538) at SSE2, SSE4.1, AVX2 and AVX-512: sqrt, the signed
    // conversions, demote, promote and the reinterpretations by Unary; add, sub, mul and div of two
    // registers, of a folded load and of a pool constant (either side of a commuting one), a copy and the
    // two-address form under the legacy encoding, the VEX form of three operands under AVX.
    checkVectorFamily("floatArithmetic");
}

TEST_CASE("X86_64Steps.floatComparisonsEmitTheOldCode")
{
    // f32 and f64 eq, ne, lt, gt, le and ge into an I32 (#538): ucomis of the operands (lt and le
    // exchanged), setcc and movzx; eq and ne each flag of two, and'd or or'd.
    checkVectorFamily("floatCompare");
}

TEST_CASE("X86_64Steps.floatConstantEmitsTheOldCode")
{
    // f32.const and f64.const (#538): +0.0 by Pseudo::LoadVectorConstant of zero, -0.0, any other value and a
    // NaN by movss or movsd of the function's pool entry of its bits.
    checkVectorFamily("floatConstant");
}

TEST_CASE("X86_64Steps.roundingEmitsTheOldCode")
{
    // ceil, floor, trunc and nearest of both widths (#538): roundss or roundsd by its mode from SSE4.1 on
    // (the legacy form under AVX too), below it the FloatRound stub of the operation's code and the operand's
    // bits (movd or movq), its value's bits moved back; the stub's call under System V and the Microsoft x64
    // convention.
    checkVectorFamily("rounding");
}

TEST_CASE("X86_64Steps.floatSignsEmitTheOldCode")
{
    // abs, neg and copysign of both widths (#538): the bits in General registers (movd, movq), the sign
    // cleared, flipped or copied, and back.
    checkVectorFamily("floatSign");
}

TEST_CASE("X86_64Steps.floatMinMaxEmitsTheOldCode")
{
    // min and max of both widths (#538): minss or maxss both ways, or'd or and'd, the NaN case the sum picked
    // by cmovp; and canonicalizeNan of both widths after a Deterministic mode's add and div.
    checkVectorFamily("floatMinMax");
}

TEST_CASE("X86_64Steps.unsignedConversionsEmitTheOldCode")
{
    // f32 and f64 convert_i32_u and convert_i64_u (#538): a u32 zero-extended and converted signed at 64
    // bits; a u64 directly, or as its rounding-preserving half doubled where its sign is set (cmovs on the
    // bits).
    checkVectorFamily("floatConvert");
}

TEST_CASE("X86_64Steps.truncationsEmitTheOldCode")
{
    // The eight trapping and eight saturating truncations (#538): NaN and the bounds trapped, or the
    // conversion's result replaced by cmovs; an unsigned i64's split at 2^63.
    checkVectorFamily("truncation");
}

TEST_CASE("X86_64Steps.vectorFloatEmitsTheOldCode")
{
    // f32x4 and f64x2 relaxed_madd and relaxed_nmadd below FMA (#538): the VectorFusedMultiplyAdd stub per
    // 64-bit half of the operation's code and the three operands' halves, the values joined, under System V
    // and the Microsoft x64 convention; and canonicalizeNanVector after a Deterministic mode's f32x4.add and
    // f64x2.div, legacy SSE and VEX.
    checkVectorFamily("floatVector");
}

TEST_CASE("X86_64Steps.constantEmitsTheOldCode")
{
    // i32.const and i64.const: mov r32, imm32 for what its low 32 bits hold (zero-extended), mov r64, imm32
    // for a negative that sign-extends from 32 bits, else mov r64, imm64; the register noted as the constant.
    checkIntegerFamily("constant");
}

TEST_CASE("X86_64Steps.constantSignExtendsTheLeastThirtyTwoBitValue")
{
    // -2^31, the least i64.const a sign-extended imm32 holds, is mov r64, imm32, as -1 is; 2^31 (the constant
    // family's last case) is past it, and mov r32, imm32 zero-extends it. -2^31 is no case of the family: the
    // old emitters' capture (OldIntegerEmissions) predates it.
    auto const least = int64_t { std::numeric_limits<int32_t>::min() };
    auto const integer = IntegerCase { .family = "constant",
                                       .name = "i64.const -2147483648",
                                       .row = SelectionRowId::I64Const,
                                       .type = 0x7E,
                                       .result = 0x7E,
                                       .body = isoline::binary::testing::i64Const(least) };
    auto const selected = selectOf(moduleOf(integer), optionsOf(integer));
    CHECK(selected->statistics.hitsOf(SelectionRowId::I64Const) == 1);
    CHECK(textOf(*selected->function) == R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RI32 v3:def #-2147483648
  return v3:use #0 #0 #0 #0
constants:
register constants: 0xffffffff80000000
)text");
}

TEST_CASE("X86_64Steps.twoAddressEmitsTheOldCode")
{
    // sub, mul, and, or, xor, the shifts and the rotates of two registers at both widths: mov r64 of operand
    // 0, then the row's form rewriting it with operand 1.
    checkIntegerFamily("binary");
}

TEST_CASE("X86_64Steps.immediateFormsEmitTheOldCode")
{
    // A register and a constant operand: the two-address forms by imm8 where the constant fits a signed
    // byte (at -128, 127 and either side of them) and by imm32 otherwise; imul's three-address form; the
    // shifts and rotates by a count masked to the width (33, 65, 127, -1); rorx left and right (0, the
    // width, past it); and lea [a + constant], negative and at INT32_MAX.
    for (auto const family:
         { "binaryImmediate", "multiplyImmediate", "shiftImmediate", "rotateImmediate", "addImmediate" })
        checkIntegerFamily(family);
}

TEST_CASE("X86_64Steps.compareEmitsTheOldCode")
{
    // The integer comparisons of two registers and of a register and a constant (imm8 at its edges, imm32
    // past them), and the zero tests: cmp or test, setcc, movzx.
    for (auto const family: { "compare", "compareImmediate" })
        checkIntegerFamily(family);
}

TEST_CASE("X86_64Steps.unaryEmitsTheOldCode")
{
    // lzcnt, tzcnt and popcnt at both widths, i32.wrap_i64 and the extensions: the row's form into a General
    // register of its own.
    checkIntegerFamily("unary");
}

TEST_CASE("X86_64Steps.divisionAndBitCountsEmitTheOldCode")
{
    // div_s, div_u, rem_s and rem_u of two registers at both widths, with their trap sites; and clz, ctz and
    // popcnt without LZCNT, BMI1 or POPCNT (i64's popcnt the row that reserves its result's register before
    // its multiplier's constant).
    for (auto const family: { "divide", "bitCount" })
        checkIntegerFamily(family);
}

TEST_CASE("X86_64Steps.divisionByAConstantEmitsTheOldCode")
{
    // i32.div_u and i32.rem_u by a constant, by machine::unsignedDivision32()'s plan: 1 (a shift by 0), 16 (a
    // shift), 3 (a multiply), 7 (one that adds back), 10, 2^31 and 2^32 - 1 (a multiplier past INT32_MAX or
    // not): each as the old emitter's machine function.
    checkIntegerFamily("divideConstant");
}

TEST_CASE("X86_64Steps.remainderByAConstantOfAZeroExtendedDividend")
{
    // A dividend whose high half is known zero (i32.add's lea r32): zeroExtended() returns it as it is, so
    // the remainder is written over a whole copy of it, never over the dividend itself.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { isoline::binary::I32, isoline::binary::I32 },
                            .results = { isoline::binary::I32 } });
    builder.function(0, {}, code({ localGet(0), localGet(1), { 0x6A }, i32Const(7), { 0x70 } }));
    auto const selected = selectOf(builder);
    CHECK(selected->statistics.hitsOf(SelectionRowId::I32RemUConstant) == 1);
    auto const text = textOf(*selected->function);
    INFO(text);
    CHECK(text.contains("  Imul64RRI v5:def v3:use #613566757\n"
                        "  Shr64RI8 v5:usedef #32\n"
                        "  Add64RR v5:usedef v3:use\n"
                        "  Shr64RI8 v5:usedef #3\n"
                        "  Imul32RRI v6:def v5:use #7\n"
                        "  Mov64RR v7:def v3:use\n"
                        "  Sub32RR v7:usedef v6:use\n"));
}

TEST_CASE("X86_64Steps.foldedFormsEmitTheOldCode")
{
    // The rows whose pattern folds an operand's definition: lea [a + b + constant] of an add of an add, lea
    // [other + index × scale] of an add of a shl (either operand), and andn of an and of a not (either
    // operand).
    for (auto const family: { "leaForms", "andNot" })
        checkIntegerFamily(family);
}

TEST_CASE("X86_64Steps.selectEmitsTheOldCode")
{
    // select of integers (whole copies, test, cmovne), of floats (movq out and back), of V128s (the
    // condition's mask, pand, pandn, por: legacy and VEX), and with a comparison folded into it (its cmp or
    // test and its condition).
    checkIntegerFamily("select");
}

TEST_CASE("X86_64Steps.foldedLoadEmitsTheOldCode")
{
    // A two-address operation of a register and the load folded into it, at both widths: the load's memory
    // operand, its fault site's, as the old emitter made it.
    checkIntegerFamily("binaryMemory");
}

TEST_CASE("X86_64Steps.wideArithmeticEmitsTheOldCode")
{
    // i64.add128 and i64.sub128 of registers and of a constant high half (an imm8), and the wide products
    // (imul, mul, and mulx, whose low half's register is made first): each instruction's two results.
    checkIntegerFamily("wide");
}

TEST_CASE("X86_64Steps.checkMemoryClampIsTheTrapCondition")
{
    // CheckMemory's clamp (cmova of the function's 0) selects exactly where its trap is taken, under every
    // combination of the row's facts with SpectreGuard, on the edge values of index and bound, at offsets
    // and spans either side of the displacement's edge and of 2^64 (a saturated end), 32-bit index or 64.
    using isoline::compiler::machine::Fact;
    using isoline::compiler::x86_64::StepRowId;
    constexpr auto Base = uint64_t { 0x10'0000 };
    for (auto const facts: clampedCombinationsOf({ Fact::Index64, Fact::IndexClamp }))
        for (auto const offset: { uint64_t { 0 },
                                  uint64_t { 16 },
                                  uint64_t { 0x7FFF'FFFF },
                                  uint64_t { 0x8000'0000 },
                                  uint64_t { 0xFFFF'FFFF'FFFF'FFF0U } })
            for (auto const span: { uint64_t { 1 }, uint64_t { 8 }, uint64_t { 16 } })
                for (auto const index: GuardEdges)
                    for (auto const bound: GuardEdges)
                    {
                        auto all = facts;
                        if (offset == 0)
                            all = all.with(Fact::OffsetIsZero);
                        if (offset <= 0x7FFF'FFFF)
                            all = all.with(Fact::OffsetFitsDisplacement);
                        if (!isoline::compiler::intermediate::staticEndOverflows(offset, span)
                            && offset + span <= 0x7FFF'FFFF)
                            all = all.with(Fact::EndFitsDisplacement);
                        // A 32-bit memory's offset is below 2^32; an index clamp's bound is at least the
                        // span.
                        if (!all.contains(Fact::Index64) && offset > 0xFFFF'FFFF)
                            continue;
                        if (all.contains(Fact::IndexClamp) && bound < span)
                            continue;
                        INFO("facts " << all.bits()[0] << " offset " << offset << " span " << span
                                      << " index " << index << " bound " << bound);
                        auto const operands = std::array { index, Base, bound };
                        auto const immediates = std::array<uint64_t, 3> { 0, offset, span };
                        auto const outcome = evaluateRow(StepRowId::CheckMemory, all, operands, immediates);
                        CHECK(outcome.clamps == 1);
                        CHECK(outcome.clamped == outcome.trapped);
                    }
}

TEST_CASE("X86_64Steps.addressGuardsEmitTheOldCode")
{
    // inBoundsAddress of an effective offset 0 (the base itself), 116 (a lea) and 0x8000'0000 (mov, mov imm
    // and add); unguardedAddress of an index whose high half is unknown or known zero, at offsets 4 and 16:
    // each function as the C++ emitters selected it.
    for (auto const& guard: guardCases())
    {
        INFO(guard.name);
        auto const selected = selectOf(moduleOf(guard), optionsOf(guard));
        CHECK(selected->statistics.hitsOf(guard.row) >= 1);
        CHECK(textOf(*selected->function) == oldEmissionOf(guard.name));
    }
}

TEST_CASE("X86_64Steps.guardAddressClampIsTheTrapCondition")
{
    // GuardAddress compares and traps on nothing: its dominating check did, whose clamp left its address 0.
    // Its select (test, cmove) keeps that 0 exactly where the address is 0, at offsets that fit a
    // displacement and past one, so that 0 + offset never becomes an address the guest chose; elsewhere
    // address + offset.
    using isoline::compiler::machine::Fact;
    using isoline::compiler::x86_64::StepRowId;
    for (auto const offset: { uint64_t { 4 }, uint64_t { 0x7FFF'FFFF }, uint64_t { 0x9000'0000 } })
        for (auto const address: GuardEdges)
        {
            auto facts = isoline::compiler::machine::Facts { Fact::SpectreGuard };
            if (offset <= 0x7FFF'FFFF)
                facts = facts.with(Fact::OffsetFitsDisplacement);
            INFO("offset " << offset << " address " << address);
            auto const operands = std::array { address };
            auto const immediates = std::array { offset };
            auto const outcome = evaluateRow(StepRowId::GuardAddress, facts, operands, immediates);
            CHECK(outcome.result.low == (address == 0 ? 0 : address + offset));
            // The meaning's clamp (ClampRule::OwnCondition): where its clampWhen holds, its clamped result.
            auto const variables = isoline::compiler::intermediate::testing::memoryGuardVariables(
                isoline::compiler::intermediate::Type::I64, address, 0, 0, offset, 0, 0);
            CHECK(outcome.result.low
                  == isoline::compiler::intermediate::testing::guardOutcomeOf(
                         isoline::compiler::intermediate::Operation::GuardAddress, variables)
                         .value);
        }
}

TEST_CASE("X86_64Steps.tableAndReferenceGuardsEmitTheOldCode")
{
    // checkTable of table.get (a 32-bit and a 64-bit table, table 0 and table 1, Spectre on and off) and of
    // call_indirect (its trap naming the index), call_indirect's loadTableRow, and checkFunctionReference of
    // call_ref of a reference proved not null and of one that may be: each function as the C++ emitters
    // selected it.
    checkTextFamily("table");
}

TEST_CASE("X86_64Steps.arrayGuardsEmitTheOldCode")
{
    // checkArrayIndex of array.get of i32, i8, i64 and v128 elements (the 16-byte one shifted, not scaled),
    // Spectre on and off: each function as the C++ emitters selected it.
    checkTextFamily("array");
}

TEST_CASE("X86_64Steps.alignmentGuardsEmitTheOldCode")
{
    // checkAlignment of atomic loads at offsets whose low bits are 0 (the index tested alone) and not (a lea
    // first), and of a byte, which needs none: each function as the C++ emitters selected it.
    checkTextFamily("alignment");
}

TEST_CASE("X86_64Steps.memoryAccessesEmitTheOldCode")
{
    // Every load and store form (each type, width and extension, a V128's under SSE2 and AVX2, a 64-bit
    // memory's), the stores of a constant, a second memory's base and bound and a shared memory's size,
    // Spectre on and off, every access checked and under the x64-zen5-guard-parity and -capped goldens'
    // layouts: each function as the C++ emitters selected it.
    checkTextFamily("memory");
}

TEST_CASE("X86_64Steps.atomicFamiliesEmitTheOldCode")
{
    // A shared memory's atomic loads, stores and fence, every read-modify-write at every width with its
    // result used (lock xadd, xchg, the compare-exchange loop) and unused (lock add, sub, and, or, xor; of a
    // register and of an imm8), the compare-exchanges, and an unshared memory's read-modify-writes folded
    // into one instruction in memory (StoredReadModifyWrite, of a register and of an imm8): each function as
    // the C++ emitters selected it.
    checkTextFamily("atomic");
}

TEST_CASE("X86_64Steps.referencesEmitTheOldCode")
{
    // ref.null of each heap type, ref.func, ref.is_null, ref.eq, ref.i31, i31.get_s and i31.get_u,
    // any.convert_extern and extern.convert_any, and call_indirect's type identifiers: each function as the
    // C++ emitters selected it.
    checkTextFamily("reference");
}

TEST_CASE("X86_64Steps.tableAccessesEmitTheOldCode")
{
    // table.set, table.get and table.size of a funcref, an externref and a 64-bit table, Spectre on and off:
    // each function as the C++ emitters selected it.
    checkTextFamily("table access");
}

TEST_CASE("X86_64Steps.globalsEmitTheOldCode")
{
    // global.get and global.set of every value type, a reference's two words included: each function as the
    // C++ emitters selected it.
    checkTextFamily("global");
}

TEST_CASE("X86_64Steps.jumpEmitsTheOldCode")
{
    // A jump (#541's E14): jmp to its edge's label, steps(Jump).
    auto const cases = controlTextCases();
    auto const jumps = std::ranges::to<std::vector<TextCase>>(
        std::views::filter(cases, [](TextCase const& text) { return text.row == SelectionRowId::Jump; }));
    auto const old = std::ranges::to<std::vector<OldEmission>>(std::views::filter(
        OldControlEmissions, [](OldEmission const& row) { return row.name.starts_with("jump"); }));
    checkStageSevenCases(jumps, old);
}

TEST_CASE("X86_64Steps.switchEmitsTheOldCode")
{
    // A switch (#541's E14, E15): Pseudo::Switch of its index, two early temporaries, its count of targets
    // (a spread's count), its guard (bounded by the index's range, else clamped under the Spectre guard or
    // branched), and every edge's label spread.
    auto const cases = controlTextCases();
    auto const switches = std::ranges::to<std::vector<TextCase>>(
        std::views::filter(cases, [](TextCase const& text) { return text.row == SelectionRowId::Switch; }));
    auto const old = std::ranges::to<std::vector<OldEmission>>(std::views::filter(
        OldControlEmissions, [](OldEmission const& row) { return row.name.starts_with("switch"); }));
    checkStageSevenCases(switches, old);
}

TEST_CASE("X86_64Steps.entryPollEmitsTheOldCode")
{
    // The FunctionEntry poll (#541's E17): its Entry pseudo-instruction's operand 0 set to 1, emitting
    // nothing.
    auto const cases = controlTextCases();
    auto const polls = std::ranges::to<std::vector<TextCase>>(std::views::filter(
        cases, [](TextCase const& text) { return text.row == SelectionRowId::PollStoredAtEntry; }));
    auto const old = std::ranges::to<std::vector<OldEmission>>(std::views::filter(
        OldControlEmissions, [](OldEmission const& row) { return row.name.starts_with("entry"); }));
    checkStageSevenCases(polls, old);
}

TEST_CASE("X86_64Steps.zeroExtendedEmitsTheOldCode")
{
    // An index or dividend zero-extended (ZeroExtended): itself where its high half is known zero, the
    // block's copy where it made one, else a mov r32 of its own that the block's later readers share.
    checkProviderFamily("zeroExtended", "ZeroExtended");
}

TEST_CASE("X86_64Steps.boundLessEmitsTheOldCode")
{
    // An index-clamped check's bound - size (BoundLess): the one its bound's definition made, the block's, or
    // a lea of its own.
    checkProviderFamily("boundLess", "BoundLess");
}

TEST_CASE("X86_64Steps.checkedArrayEmitsTheOldCode")
{
    // An array checked against its heap once per block (CheckedArray): its offset, half-relative offset, the
    // reach of its header and its length, or the block's.
    checkProviderFamily("checkedArray", "CheckedArray");
}

TEST_CASE("X86_64Steps.foldedComparisonEmitsTheOldCode")
{
    // A comparison folded into its select (FoldedComparison): its cmp, test or ucomis of registers, an
    // immediate or a dispatch row's TypeId, the condition its result is.
    checkProviderFamily("foldedComparison", "FoldedComparison");
}

TEST_CASE("X86_64Steps.tableViewEmitsTheOldCode")
{
    // A table's view (TableView): table 0's from the instance context, any other's through its tables.
    checkProviderFamily("tableView", "TableView");
}

TEST_CASE("X86_64Steps.dispatchRowsEmitsTheOldCode")
{
    // The store's dispatch rows (DispatchRows), through the execution state.
    checkProviderFamily("dispatchRows", "DispatchRows");
}

TEST_CASE("X86_64Steps.controlFamiliesEmitTheOldCode")
{
    // A branch on a register (Pseudo::Branch of it and its two edges), an unconditional trap (no successors,
    // Pseudo::Trap of its code), a trap on a condition in a register (test, a trap site on not-equal), and a
    // branch or trap of a folded comparison (Pseudo::CompareBranch or FloatCompareBranch of its form,
    // condition, operands and edges; its cmp, test or ucomis and a trap site on its condition) are steps
    // (#541's L1).
    using enum SelectionRowId;
    auto const cases = branchTrapTextCases();
    for (auto const& [row, conversion]: { std::pair { Branch, RowConversion::Steps },
                                          std::pair { Trap, RowConversion::Steps },
                                          std::pair { TrapIf, RowConversion::Steps },
                                          std::pair { BranchCompare, RowConversion::Steps },
                                          std::pair { TrapIfCompare, RowConversion::Steps } })
    {
        auto const ofRow = std::ranges::to<std::vector<TextCase>>(
            std::views::filter(cases, [row](TextCase const& text) { return text.row == row; }));
        auto const old = std::ranges::to<std::vector<OldEmission>>(
            std::views::filter(OldBranchTrapEmissions, [&ofRow](OldEmission const& emission) {
                return std::ranges::contains(ofRow, emission.name, &TextCase::name);
            }));
        checkStageSevenCases(ofRow, old, conversion);
    }
}

TEST_CASE("X86_64Steps.pollFamiliesEmitTheOldCode")
{
    // The context values and polls are steps (#541's L2): the step countdown loaded from the execution state,
    // memory 0's base and bound through its view (the block's, loaded the first time), the countdown stored,
    // named to the trap sites after it, and taken past a leaf callee's entry (a copy, sub 1, cmovb back), the
    // interrupt flag's address loaded, and a poll's pseudo-instruction on a copy of the countdown (and the
    // flag's address), its site and the registers its slow path keeps, a call site of one stub word.
    auto const cases = pollTextCases();
    checkStageSevenCases(cases, OldPollEmissions);
}

TEST_CASE("X86_64Steps.bulkMemoryEmitsTheOldCode")
{
    // memory.copy and memory.fill are steps (#541's L7): the destination, source (or value) and count each a
    // copy of the register it is narrowed from (mov r32), then the pseudo-instruction of its memories, the
    // zero its clamps read (the function's under the Spectre guard, else an immediate), its offset span, the
    // three copies and the host convention's clobbers (a shared copy's rdi and rsi defined besides), a call
    // site of one stub word.
    auto const cases = bulkMemoryTextCases();
    checkStageSevenCases(cases, OldBulkMemoryEmissions);
}

TEST_CASE("X86_64Steps.frameFamiliesEmitTheOldCode")
{
    // The frames' selection rows are steps (#541's L3): enter_frame at the entry its Entry
    // pseudo-instruction's charge or check and cost (EntryOperand steps), elsewhere the call depth's and the
    // stack values' sub, each trapping on a borrow, by the cost's 8-bit or 32-bit immediate form or a
    // register, and a frame only checked giving both back at once; leave_frame their add; and return its
    // values in their result registers and the rest stored to the caller's area, of each slot class, then no
    // successors and Pseudo::Return of the registers and the bytes its ret pops.
    auto const cases = frameTextCases();
    checkStageSevenCases(cases, OldFrameEmissions);
}

TEST_CASE("X86_64Steps.callFamiliesEmitTheOldCode")
{
    // The calls' selection rows (#541's L4): a direct call's arguments and results by the internal
    // convention, a host import's, call_indirect's and call_ref's dispatched call, and a runtime stub's call,
    // each a sequence of step rows over the call's lists, as the C++ emitters the record holds selected them.
    auto const cases = callTextCases();
    checkStageSevenCases(cases, OldCallEmissions);
}

TEST_CASE("X86_64Steps.tailCallFamiliesEmitTheOldCode")
{
    // The tail calls' selection rows (#541's L5): return_call's arguments by the internal convention, the
    // caller's result area forwarded, and of an import, return_call_indirect and return_call_ref a dispatched
    // tail call, each a sequence of step rows over the call's lists, as the C++ emitters the record holds
    // selected them.
    auto const cases = tailCallTextCases();
    checkStageSevenCases(cases, OldTailCallEmissions);
}

TEST_CASE("X86_64Steps.exceptionFamiliesEmitTheOldCode")
{
    // The exceptions' selection rows (#541's L6): a throw's payload to the host scratch's cells, the Throw or
    // ThrowReference stub, the throw's exit and its exception edges; a landing pad's caught values from their
    // cells. Each is a sequence of step rows over its lists, the throw's stub call L4's rows, as the C++
    // emitters the record holds selected them.
    auto const cases = exceptionTextCases();
    auto const old = std::span { OldExceptionEmissions }.first(cases.size());
    checkStageSevenCases(cases, old);
}

TEST_CASE("X86_64Steps.stubCallsEmitTheOldCode")
{
    // The stub calls a stub row or a StubCall step makes (#541's L6): each call's words, its result area and
    // its status as the old emitter selected them. Their selection rows stay stub rows (StubRows.def).
    auto const cases = stubCallTextCases();
    auto const old = std::span { OldExceptionEmissions }.subspan(exceptionTextCases().size());
    checkStageSevenCases(cases, old, RowConversion::Pending);
}

TEST_CASE("X86_64Steps.copyArrayInlineEmitsTheOldCode")
{
    // array.copy's inline path (#541's E16): both arrays checked (once per block), their extents, the
    // ranges, the granule and the poll's flags and'd without a branch, the step charged, then the
    // CopyElements stub call of the element offsets and the byte count, its result the flag.
    auto const cases = arrayCopyTextCases();
    checkStageSevenCases(cases, OldArrayCopyEmissions);
}

TEST_CASE("X86_64Steps.garbageCollectionEmitsTheOldCode")
{
    // struct.get and struct.set of every field type (packed ones sign- and zero-extended), array.len,
    // array.get and array.set, array.copy, array.fill and the array inits, struct and array allocations
    // (under System V and the Microsoft x64 convention) and the casts, abstract and concrete, Spectre on and
    // off: each function as the C++ emitters selected it.
    checkTextFamily("gc");
}

TEST_CASE("X86_64Steps.secondFieldAccessReusesTheCheck")
{
    // Review Focus 2 of #528's stages 3 to 7: two struct.gets of one object in one block check the object
    // once. The second takes the first's half-relative offset from the block's memo (CheckedObject) and only
    // extends its reach: one shr of the reference's address, one sub of the half's start, two reach checks.
    auto const cases = textCases();
    auto const twoFields = std::ranges::find(cases, std::string_view { "two fields" }, &TextCase::name);
    REQUIRE(twoFields != cases.end());
    auto const selected = selectedOf(*twoFields);
    auto const text = textOf(*selected->function);
    CHECK(text == oldEmissionOf("two fields"));
    auto const count = [&text](std::string_view needle) {
        auto found = 0;
        auto position = text.find(needle);
        while (position != std::string::npos)
        {
            ++found;
            position = text.find(needle, position + 1);
        }
        return found;
    };
    CHECK(count("Shr64RI8") == 1);
    CHECK(count("Sub32RR") == 1);
    CHECK(count("trap-if #7 #28") == 2);
    CHECK(selected->statistics.hitsOf(SelectionRowId::LoadField) == 2);
}

TEST_CASE("X86_64Steps.checkTableClampIsTheTrapCondition")
{
    // CheckTable's clamp (cmovae of the function's 0) selects exactly where its trap is taken: its row run on
    // a machine function and evaluated, past the trap as a mispredicted branch would run it, on the table
    // guard edges (an i32 index's high half ignored, an i64's not), under every fact combination with
    // SpectreGuard (Index64 by the edge's type, TrapNamesSubject by the code).
    namespace x64 = isoline::compiler::x86_64;
    using isoline::runtime::TrapCode;
    constexpr auto Data = uint64_t { 0x2000'0000 };
    constexpr auto View = uint64_t { 0x1000'0000 };
    for (auto const& edge: isoline::compiler::intermediate::testing::TableGuardEdges)
        for (auto const code: { TrapCode::UndefinedElement, TrapCode::OutOfBoundsTableAccess })
        {
            INFO("index " << edge.index << " size " << edge.size << " code " << static_cast<int>(code));
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto function = MachineFunction { memory };
            auto const block = function.createBlock(isoline::compiler::machine::Hotness::Normal);
            auto const writer = x64::Writer { function, block };
            auto const index = writer.general();
            auto const pointer = x64::testing::checkTable(
                writer,
                x64::testing::TableCheck { .index = index, .indexType = edge.indexType, .code = code });
            auto const read = [&](uint64_t at, uint32_t /*bytes*/) -> uint64_t {
                if (at == x64::testing::TableViewAt)
                    return View;
                return at
                               == View
                                      + isoline::compiler::layoutOf(isoline::compiler::TableViewField::Data)
                                            .offset
                           ? Data
                           : edge.size;
            };
            auto const evaluation =
                x64::testing::evaluate(function, block, { { std::to_underlying(index), edge.index } }, read);
            CHECK(evaluation.misunderstood == 0);
            CHECK(evaluation.trap.has_value()
                  == (edge.outcome == isoline::compiler::intermediate::testing::EdgeOutcome::Traps));
            CHECK((evaluation.valueOf(pointer) == 0) == evaluation.trap.has_value());
        }
}

TEST_CASE("X86_64Steps.checkArrayIndexClampIsTheTrapCondition")
{
    // CheckArrayIndex's clamp (cmovae of the function's 0 into the index) selects exactly where its trap is
    // taken: its row run on a machine function and evaluated past the trap, for every element width (16 bytes
    // shifted, WideElement), on indices whose register's high half holds garbage, at and around the length;
    // the element's address is the heap base itself exactly where the index traps.
    namespace x64 = isoline::compiler::x86_64;
    using isoline::runtime::TrapCode;
    constexpr auto Base = uint64_t { 0x4000'0000 };
    constexpr auto Relative = uint64_t { 0x100 };
    for (auto const width:
         { uint64_t { 1 }, uint64_t { 2 }, uint64_t { 4 }, uint64_t { 8 }, uint64_t { 16 } })
        for (auto const length: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 10 }, uint64_t { 0xFFFF'FFFF } })
            for (auto const index: { uint64_t { 0 },
                                     uint64_t { 9 },
                                     uint64_t { 10 },
                                     uint64_t { 0xFFFF'FFFF'0000'0003 },
                                     uint64_t { 0x0000'0001'FFFF'FFFF },
                                     uint64_t { 0x7FFF'FFFF } })
            {
                INFO("width " << width << " length " << length << " index " << index);
                auto memory = std::pmr::monotonic_buffer_resource {};
                auto function = MachineFunction { memory };
                auto const block = function.createBlock(isoline::compiler::machine::Hotness::Normal);
                auto const writer = x64::Writer { function, block };
                auto const array = x64::testing::GivenArray { .relative = writer.general(),
                                                              .length = writer.general(),
                                                              .base = writer.general(),
                                                              .bound = writer.general() };
                auto const reg = writer.general();
                auto const address = x64::testing::checkArrayIndex(
                    writer, array, reg, width, TrapCode::ArrayOutOfBounds, SpectreGuard::Enabled);
                auto const evaluation =
                    x64::testing::evaluate(function,
                                           block,
                                           { { std::to_underlying(array.relative), Relative },
                                             { std::to_underlying(array.length), length },
                                             { std::to_underlying(array.base), Base },
                                             { std::to_underlying(array.bound), ~uint64_t { 0 } },
                                             { std::to_underlying(reg), index } });
                CHECK(evaluation.misunderstood == 0);
                auto const element = index & 0xFFFF'FFFFU;
                auto const traps = element >= length;
                CHECK((evaluation.trap == TrapCode::ArrayOutOfBounds) == traps);
                CHECK(evaluation.valueOf(address) == (traps ? Base : Base + (element * width)));
            }
}

namespace
{

using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Type;
using isoline::runtime::TrapCode;

/// Checks that CheckMemoryIndex's row, under SpectreGuard, clamps exactly where checkMemoryIndex's meaning
/// traps, on every MemoryIndexGuardEdges row, its high half known zero and not.
void checkMemoryIndexClampsWhereItsMeaningTraps()
{
    using isoline::compiler::intermediate::testing::memoryGuardTraps;
    using isoline::compiler::machine::Fact;
    using isoline::compiler::machine::Facts;
    for (auto const& edge: isoline::compiler::intermediate::testing::MemoryIndexGuardEdges)
        for (auto const facts:
             { Facts { Fact::SpectreGuard }, Facts { Fact::SpectreGuard, Fact::HighHalfZero } })
        {
            if (facts.contains(Fact::HighHalfZero) && (edge.index >> 32U) != 0)
                continue;
            INFO("index " << edge.index << " offset " << edge.offset << " bound " << edge.bound);
            auto const operands = std::array { edge.index, uint64_t { 0x10'0000 }, edge.bound };
            auto const immediates = std::array<uint64_t, 3> { 0, edge.offset, 1 };
            auto const outcome = evaluateRow(
                isoline::compiler::x86_64::StepRowId::CheckMemoryIndex, facts, operands, immediates);
            CHECK(outcome.clamps == 1);
            CHECK(outcome.clamped
                  == memoryGuardTraps(
                      Operation::CheckMemoryIndex, Type::I32, edge.index, edge.bound, edge.offset, 1));
            // What it gives, clamped or not, is the meaning's: base + offset where it clamps.
            auto const expected = isoline::compiler::intermediate::testing::guardOutcomeOf(
                Operation::CheckMemoryIndex,
                isoline::compiler::intermediate::testing::memoryGuardVariables(
                    Type::I32, edge.index, 0x10'0000, edge.bound, edge.offset, 1, 0));
            CHECK(outcome.clamped == expected.clamps);
            CHECK(outcome.result.low == expected.value);
        }
}

/// Checks that CheckMemory's row, under SpectreGuard and with or without an index clamp, clamps exactly where
/// checkMemory's meaning traps, on every MemoryGuardEdges row.
void checkMemoryClampsWhereItsMeaningTraps()
{
    using isoline::compiler::intermediate::testing::memoryGuardTraps;
    using isoline::compiler::machine::Fact;
    for (auto const& edge: isoline::compiler::intermediate::testing::MemoryGuardEdges)
        for (auto const facts: clampedCombinationsOf({ Fact::IndexClamp }))
        {
            auto all = facts;
            if (edge.indexType == Type::I64)
                all = all.with(Fact::Index64);
            if (edge.offset == 0)
                all = all.with(Fact::OffsetIsZero);
            if (edge.offset <= 0x7FFF'FFFF)
                all = all.with(Fact::OffsetFitsDisplacement);
            if (!isoline::compiler::intermediate::staticEndOverflows(edge.offset, edge.size)
                && edge.offset + edge.size <= 0x7FFF'FFFF)
                all = all.with(Fact::EndFitsDisplacement);
            // An index clamp's bound is at least the span (memoryClampOf()).
            if (all.contains(Fact::IndexClamp) && edge.bound < edge.size)
                continue;
            // An index clamp is where offset + size lie within the declared minimum (memoryClampOf()).
            if (all.contains(Fact::IndexClamp)
                && isoline::compiler::intermediate::staticEndOverflows(edge.offset, edge.size))
                continue;
            INFO("facts " << all.bits()[0] << " index " << edge.index << " offset " << edge.offset << " size "
                          << edge.size << " bound " << edge.bound);
            auto const operands = std::array { edge.index, uint64_t { 0x10'0000 }, edge.bound };
            auto const immediates = std::array<uint64_t, 3> { 0, edge.offset, edge.size };
            auto const outcome =
                evaluateRow(isoline::compiler::x86_64::StepRowId::CheckMemory, all, operands, immediates);
            CHECK(outcome.clamps == 1);
            CHECK(
                outcome.clamped
                == memoryGuardTraps(
                    Operation::CheckMemory, edge.indexType, edge.index, edge.bound, edge.offset, edge.size));
            // What it gives is the meaning's: the base where an index clamp clamps, 0 where a pointer clamp
            // does.
            auto const minimum = all.contains(Fact::IndexClamp) ? edge.offset + edge.size : uint64_t { 0 };
            auto const expected = isoline::compiler::intermediate::testing::guardOutcomeOf(
                Operation::CheckMemory,
                isoline::compiler::intermediate::testing::memoryGuardVariables(
                    edge.indexType, edge.index, 0x10'0000, edge.bound, edge.offset, edge.size, minimum));
            CHECK(outcome.result.low == expected.value);
        }
}

/// Checks that checkTable's row, under SpectreGuard, leaves its pointer 0 exactly where checkTable's meaning
/// traps, on every TableGuardEdges row: run on a machine function and evaluated past its trap.
void checkTableClampsWhereItsMeaningTraps()
{
    namespace x64 = isoline::compiler::x86_64;
    constexpr auto Data = uint64_t { 0x2000'0000 };
    constexpr auto View = uint64_t { 0x1000'0000 };
    for (auto const& edge: isoline::compiler::intermediate::testing::TableGuardEdges)
    {
        INFO("index " << edge.index << " size " << edge.size);
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = MachineFunction { memory };
        auto const block = function.createBlock(isoline::compiler::machine::Hotness::Normal);
        auto const writer = x64::Writer { function, block };
        auto const index = writer.general();
        auto const pointer = x64::testing::checkTable(
            writer,
            x64::testing::TableCheck {
                .index = index, .indexType = edge.indexType, .code = TrapCode::UndefinedElement });
        auto const read = [&](uint64_t at, uint32_t /*bytes*/) -> uint64_t {
            if (at == x64::testing::TableViewAt)
                return View;
            return at == View + isoline::compiler::layoutOf(isoline::compiler::TableViewField::Data).offset
                       ? Data
                       : edge.size;
        };
        auto const evaluation =
            x64::testing::evaluate(function, block, { { std::to_underlying(index), edge.index } }, read);
        CHECK(evaluation.misunderstood == 0);
        CHECK((evaluation.valueOf(pointer) == 0)
              == isoline::compiler::intermediate::testing::tableGuardTraps(
                  edge.indexType, edge.index, edge.size));
    }
}

/// Checks that checkArrayIndex's row, under SpectreGuard, forms its element's address from the index 0 (the
/// heap base itself) exactly where checkArrayIndex's meaning traps, else from the index: run on a machine
/// function and evaluated past its trap, on indices whose register's high half holds garbage.
void checkArrayIndexClampsWhereItsMeaningTraps()
{
    namespace x64 = isoline::compiler::x86_64;
    constexpr auto Base = uint64_t { 0x4000'0000 };
    for (auto const length: { uint32_t { 0 }, uint32_t { 1 }, uint32_t { 10 }, uint32_t { 0xFFFF'FFFF } })
        for (auto const index: { uint64_t { 0 },
                                 uint64_t { 9 },
                                 uint64_t { 10 },
                                 uint64_t { 0xFFFF'FFFF'0000'0003 },
                                 uint64_t { 0x0000'0001'FFFF'FFFF } })
        {
            INFO("length " << length << " index " << index);
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto function = MachineFunction { memory };
            auto const block = function.createBlock(isoline::compiler::machine::Hotness::Normal);
            auto const writer = x64::Writer { function, block };
            auto const array = x64::testing::GivenArray { .relative = writer.general(),
                                                          .length = writer.general(),
                                                          .base = writer.general(),
                                                          .bound = writer.general() };
            auto const reg = writer.general();
            auto const address = x64::testing::checkArrayIndex(
                writer, array, reg, 8, TrapCode::ArrayOutOfBounds, SpectreGuard::Enabled);
            auto const evaluation =
                x64::testing::evaluate(function,
                                       block,
                                       { { std::to_underlying(array.relative), 0x100 },
                                         { std::to_underlying(array.length), length },
                                         { std::to_underlying(array.base), Base },
                                         { std::to_underlying(array.bound), ~uint64_t { 0 } },
                                         { std::to_underlying(reg), index } });
            CHECK(evaluation.misunderstood == 0);
            auto const traps = isoline::compiler::intermediate::testing::arrayGuardTraps(index, length);
            // Where it clamps, the meaning's clamped result: the heap base.
            auto variables = isoline::compiler::intermediate::testing::memoryGuardVariables(
                Type::I32, Base, 0, 0, 0, 0, 0);
            variables[isoline::compiler::intermediate::operationVariableOf(2U)] =
                BitVector { .low = index, .width = 64 };
            variables[isoline::compiler::intermediate::operationVariableOf(
                isoline::compiler::intermediate::ImmediateField::Size)] = BitVector { .low = 8, .width = 64 };
            auto const meaning = isoline::compiler::intermediate::meaningOf(Operation::CheckArrayIndex);
            REQUIRE(meaning.has_value());
            auto const clamped =
                isoline::compiler::machine::evaluate(meaning->nodes, *meaning->clampedResult, variables).low;
            CHECK(evaluation.valueOf(address) == (traps ? clamped : Base + ((index & 0xFFFF'FFFFU) * 8)));
        }
}

/// A check that a guard's row clamps exactly where its meaning traps.
struct ClampCheck
{
    Operation operation; ///< The guard.
    void (*check)();     ///< The check.
};

/// Every x86-64 guard row whose meaning clamps on its trap condition, with its check.
constexpr auto ClampChecks = std::to_array<ClampCheck>({
    { .operation = Operation::CheckMemoryIndex, .check = checkMemoryIndexClampsWhereItsMeaningTraps },
    { .operation = Operation::CheckMemory, .check = checkMemoryClampsWhereItsMeaningTraps },
    { .operation = Operation::CheckTable, .check = checkTableClampsWhereItsMeaningTraps },
    { .operation = Operation::CheckArrayIndex, .check = checkArrayIndexClampsWhereItsMeaningTraps },
});

} // namespace

TEST_CASE("X86_64Steps.guardsClampExactlyWhereTheirMeaningsTrap")
{
    // A guard's meaning says its clamp is its trap's condition (ClampRule::OnTrapCondition): each such
    // guard's row, under SpectreGuard, clamps exactly where the meaning's trap condition holds, on its edge
    // rows (intermediate/testing/GuardEdges.hpp). A guard that comes to clamp on its trap has a check here.
    for (auto const& meaning: isoline::compiler::intermediate::OperationMeaningTable)
    {
        if (meaning.clamp != isoline::compiler::intermediate::ClampRule::OnTrapCondition)
            continue;
        CAPTURE(isoline::compiler::intermediate::nameOf(meaning.operation));
        auto const check = std::ranges::find(ClampChecks, meaning.operation, &ClampCheck::operation);
        REQUIRE(check != ClampChecks.end());
        check->check();
    }
}

namespace
{

/// One instruction a row emitted: its opcode, options and operands.
struct EmittedInstruction
{
    uint16_t opcode = 0;
    uint8_t options = 0;
    std::vector<isoline::compiler::machine::MachineOperand> operands;

    [[nodiscard]] bool operator==(EmittedInstruction const&) const = default;
};

/// What a row emitted into its block, what it bound, and the block's edges.
struct RowEmission
{
    std::vector<EmittedInstruction> instructions;
    std::vector<std::optional<isoline::compiler::machine::VirtualRegister>> bound;
    std::size_t edges = 0;

    [[nodiscard]] bool operator==(RowEmission const&) const = default;
};

/// Which way a row emits: through the interpreter, the reference, or through its compiled function.
enum class EmissionPath : uint8_t
{
    Interpreted, ///< emitSteps() of its steps.
    Compiled,    ///< emitStepRow(), its function compiled at build time.
};

/// @return What @p row emits under @p facts through @p path, on a function of its own: four operands,
///         immediates 1 to 4, two successor blocks, the given selection's registers.
[[nodiscard]] RowEmission emissionOf(isoline::compiler::x86_64::StepRowId row,
                                     isoline::compiler::machine::Facts facts,
                                     EmissionPath path)
{
    namespace x64 = isoline::compiler::x86_64;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const edges = std::array { function.createBlock(isoline::compiler::intermediate::Hotness::Normal),
                                    function.createBlock(isoline::compiler::intermediate::Hotness::Normal) };
    auto const writer = x64::Writer { function, block };
    auto const operands =
        std::array { writer.general(), writer.general(), writer.general(), writer.general() };
    auto const immediates = std::array { uint64_t { 1 }, uint64_t { 2 }, uint64_t { 3 }, uint64_t { 4 } };
    auto selection = x64::testing::GivenSelection {
        writer.general(),
        x64::CheckedArrayRegisters {
            .offset = writer.general(), .relative = writer.general(), .length = writer.general() },
        x64::HeapRegisters { .view = writer.general(),
                             .base = writer.general(),
                             .start = writer.general(),
                             .bound = writer.general() },
        x64::CheckedObject {
            .offset = writer.general(), .relative = writer.general(), .reach = 8, .length = std::nullopt }
    };
    auto const inputs = x64::StepInputs { .facts = facts,
                                          .operands = operands,
                                          .immediates = immediates,
                                          .form = x64::Mnemonic::Add64RR,
                                          .alternate = x64::Mnemonic::Sub64RR,
                                          .condition = x64::ConditionCode::Below,
                                          .constant = 3,
                                          .typeValue = 4,
                                          .edges = edges,
                                          .selection = &selection };
    auto const bindings = path == EmissionPath::Compiled ? x64::emitStepRow(writer, row, inputs)
                                                         : x64::emitSteps(writer, x64::stepsOf(row), inputs);
    auto emission = RowEmission {};
    for (auto const index: function.instructions(block))
    {
        auto const& instruction = function.instruction(index);
        auto const instructionOperands = function.operands(index);
        emission.instructions.push_back(
            EmittedInstruction { .opcode = instruction.opcode,
                                 .options = instruction.options,
                                 .operands = { instructionOperands.begin(), instructionOperands.end() } });
    }
    for (auto const slot: std::views::iota(std::size_t { 0 }, isoline::compiler::machine::SlotCount))
        emission.bound.push_back(bindings.registers[slot]);
    emission.edges = function.edges(block).size();
    return emission;
}

/// @return Whether the steps of @p row read only what emissionOf() gives them: register slots, immediates,
///         conditions, edges, clobbers but the host's, memory at a register or the state's fixed fields, the
///         instruction's immediates as they are, and the selection's memory view and poll call site; no loop.
[[nodiscard]] bool readsOnlyGivenInputs(std::span<isoline::compiler::machine::Step const> steps)
{
    using isoline::compiler::machine::Step;
    using isoline::compiler::machine::StepKind;
    using enum isoline::compiler::machine::Slot;
    using isoline::compiler::machine::Role;
    namespace x64 = isoline::compiler::x86_64;
    auto const operandIsGiven = [](isoline::compiler::machine::StepOperand const& operand) {
        if (isoline::compiler::machine::isRegisterSlot(operand.slot))
            return operand.role != Role::Value;
        switch (operand.slot)
        {
            case Immediate: return operand.a == 0;
            case Condition: return operand.value != x64::FoldedConditionValue;
            case Clobber: return operand.a != x64::HostClobber;
            case Edge: return true;
            case InstructionImmediate:
                return static_cast<x64::ImmediateTransform>(operand.b) == x64::ImmediateTransform::Itself;
            case Memory: {
                auto const displacement = x64::rowSteps::displacementOfValue(operand.value);
                // A fixed offset of the call or the iteration is no input emissionOf() gives.
                return displacement.source == 0 && displacement.fixed != x64::FixedOffset::CallResultArea
                       && displacement.fixed != x64::FixedOffset::IterationLocation
                       && x64::rowSteps::scaleOf(operand.value) != x64::PatternScale
                       && x64::rowSteps::scaleOf(operand.value) != x64::TypeValueScale
                       && x64::rowSteps::scaleOf(operand.value) != x64::ImmediateScale;
            }
            default: return false;
        }
    };
    return std::ranges::all_of(steps, [&](Step const& step) {
        switch (step.kind)
        {
            case StepKind::Instruction:
                // A row's own form, not its selection row's (whose arity the given form need not have).
                if (step.form >= isoline::compiler::machine::RowFormFirstValue)
                    return false;
                break;
            case StepKind::Pseudo:
            case StepKind::Trap:
            case StepKind::SetEdges: break;
            case StepKind::Derive:
                if (static_cast<x64::StepProvider>(step.derive) != x64::StepProvider::PollCallSite
                    && static_cast<x64::StepProvider>(step.derive) != x64::StepProvider::MemoryView)
                    return false;
                break;
            default: return false;
        }
        return std::ranges::all_of(std::span(step.operands).first(step.count), operandIsGiven);
    });
}

} // namespace

TEST_CASE("X86_64Steps.compiledRowsEmitWhatTheInterpreterDoes")
{
    // Each row is compiled at build time (#541's stage 7). Every row whose steps read only what emissionOf()
    // gives emits through its compiled function what the interpreter emits of its steps, and binds what it
    // binds, under every combination of the facts its steps name (a spread past 2^10 of them); the others are
    // held to their old emissions by the selector's tests, which run through the compiled rows.
    namespace x64 = isoline::compiler::x86_64;
    using isoline::compiler::machine::Fact;
    auto rows = std::size_t { 0 };
    for (auto const& stepRow: x64::StepRowTable)
    {
        if (!readsOnlyGivenInputs(stepRow.steps) || stepRow.readsAddresses)
            continue;
        ++rows;
        INFO(stepRow.name);
        auto named = std::vector<Fact> {};
        for (auto const value:
             std::views::iota(std::size_t { 0 },
                              std::size_t { std::to_underlying(isoline::compiler::machine::LastFact) } + 1))
            if (stepRow.named.contains(static_cast<Fact>(value)))
                named.push_back(static_cast<Fact>(value));
        auto const combinations =
            std::min<std::size_t>(std::size_t { 1 } << std::min<std::size_t>(named.size(), 20), 1024);
        for (auto const sample: std::views::iota(std::size_t { 0 }, combinations))
        {
            // Every combination below 2^10, else a fixed spread of them.
            auto const bits = named.size() <= 10 ? sample : (sample * 2654435761U) >> 3;
            auto facts = isoline::compiler::machine::Facts {};
            for (auto const position: std::views::iota(std::size_t { 0 }, named.size()))
                if (((bits >> position) & 1U) != 0)
                    facts = facts.with(named[position]);
            CHECK(emissionOf(stepRow.row, facts, EmissionPath::Compiled)
                  == emissionOf(stepRow.row, facts, EmissionPath::Interpreted));
        }
    }
    INFO(rows);
    CHECK(rows >= 6);
}

namespace
{

/// A selection that gives whatever a row asks of it: each register one of its own, each call logged, so
/// that a row's compiled function and the interpreter are held to the same requests (#541's stage 7).
class LoggingSelection final: public isoline::compiler::x86_64::IStepSelection
{
  public:
    LoggingSelection(isoline::compiler::x86_64::Writer const& writer, std::vector<std::string>& log):
        _writer { writer }, _log { log }
    {
    }

    [[nodiscard]] isoline::compiler::machine::MachineOperand foldedLoadAt(std::size_t position) override
    {
        _log.push_back(std::format("folded load {}", position));
        return _writer.at(fresh(), 8);
    }
    [[nodiscard]] isoline::compiler::x86_64::FoldedComparisonRegisters foldedComparisonAt(
        std::size_t position) override
    {
        _log.push_back(std::format("folded comparison {}", position));
        return { .left = fresh(),
                 .right = fresh(),
                 .condition = isoline::compiler::x86_64::ConditionCode::Below };
    }
    [[nodiscard]] isoline::compiler::x86_64::CheckedArrayRegisters checkedArrayOf(
        std::size_t position) override
    {
        _log.push_back(std::format("checked array {}", position));
        return { .offset = fresh(), .relative = fresh(), .length = fresh() };
    }
    void keepCheckedArray(std::size_t position,
                          isoline::compiler::x86_64::CheckedArrayRegisters const& array) override
    {
        _log.push_back(std::format("keep array {} {} {}",
                                   position,
                                   std::to_underlying(array.offset),
                                   std::to_underlying(array.relative)));
    }
    [[nodiscard]] isoline::compiler::machine::VirtualRegister operandRegisterOf(std::size_t position) override
    {
        _log.push_back(std::format("operand {}", position));
        return fresh();
    }
    [[nodiscard]] isoline::compiler::machine::VirtualRegister callStub(
        isoline::compiler::RuntimeStub stub,
        std::span<isoline::compiler::machine::VirtualRegister const> words) override
    {
        _log.push_back(std::format("stub {} of {}", std::to_underlying(stub), words.size()));
        return fresh();
    }
    void setEntryOperand(std::size_t position,
                         isoline::compiler::machine::MachineOperand const& operand) override
    {
        _log.push_back(std::format("entry {} {}", position, operand.index()));
    }
    [[nodiscard]] isoline::compiler::machine::VirtualRegister memoryView() override
    {
        _log.emplace_back("memory view");
        return fresh();
    }
    void trapsStore(isoline::compiler::machine::VirtualRegister countdown) override
    {
        _log.push_back(std::format("traps store {}", std::to_underlying(countdown)));
    }
    void addPollCallSite() override { _log.emplace_back("poll call site"); }
    [[nodiscard]] isoline::compiler::machine::VirtualRegister narrowedRegisterOf(
        std::size_t position) override
    {
        _log.push_back(std::format("narrowed {}", position));
        return fresh();
    }
    [[nodiscard]] int64_t operandConstantOf(std::size_t position) override
    {
        return static_cast<int64_t>(position) + 3;
    }
    [[nodiscard]] isoline::compiler::machine::Convention hostConvention() override
    {
        return isoline::compiler::machine::Convention::SystemV;
    }
    void addCallSite(uint32_t outgoingBytes) override
    {
        _log.push_back(std::format("call site {}", outgoingBytes));
    }
    void addDiscardedSite() override { _log.emplace_back("discarded site"); }
    void setExceptionEdges() override { _log.emplace_back("exception edges"); }
    [[nodiscard]] std::size_t spreadSizeOf(isoline::compiler::machine::SpreadRule /*rule*/) override
    {
        return 2;
    }
    [[nodiscard]] isoline::compiler::x86_64::SpreadElement spreadElementOf(
        isoline::compiler::machine::SpreadRule rule, std::size_t element) override
    {
        _log.push_back(std::format("element {} {}", std::to_underlying(rule), element));
        return { .reg = fresh(),
                 .location = static_cast<int64_t>(element) * 8,
                 .facts =
                     element == 0
                         ? isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::InRegister }
                         : isoline::compiler::machine::Facts { isoline::compiler::machine::Fact::OnStack } };
    }
    [[nodiscard]] isoline::compiler::machine::MachineOperand resultRegisterOperand(
        std::size_t position) override
    {
        _log.push_back(std::format("result register {}", position));
        return _writer.def(fresh());
    }
    [[nodiscard]] uint32_t poppedBytes() override { return 16; }
    [[nodiscard]] isoline::compiler::machine::VirtualRegister resultArea() override
    {
        _log.emplace_back("result area");
        return fresh();
    }
    [[nodiscard]] isoline::compiler::machine::MachineOperand floatConstantAt(std::size_t position) override
    {
        _log.push_back(std::format("float constant {}", position));
        return isoline::compiler::machine::Immediate { .value = static_cast<int64_t>(position) };
    }
    [[nodiscard]] isoline::compiler::x86_64::HeapRegisters heapOf() override
    {
        _log.emplace_back("heap");
        return { .view = fresh(), .base = fresh(), .start = fresh(), .bound = fresh() };
    }
    [[nodiscard]] isoline::compiler::x86_64::CheckedObject checkedObjectOf() override
    {
        _log.emplace_back("checked object");
        return { .offset = fresh(), .relative = fresh(), .reach = 8, .length = fresh() };
    }
    [[nodiscard]] isoline::compiler::machine::MachineOperand accessAt(std::size_t position) override
    {
        _log.push_back(std::format("access {}", position));
        return _writer.at(fresh(), 16);
    }

  private:
    [[nodiscard]] isoline::compiler::machine::VirtualRegister fresh() const { return _writer.general(); }

    isoline::compiler::x86_64::Writer const& _writer;
    std::vector<std::string>& _log;
};

/// @return Whether a step of @p steps takes a form from @p first, below @p last: its selection row's
///         (machine::RowFormFirstValue on), or one the selector chooses (ChosenFormFirst on).
[[nodiscard]] bool takesFormsIn(std::span<isoline::compiler::machine::Step const> steps,
                                uint32_t first,
                                uint32_t last)
{
    return std::ranges::any_of(steps, [&](isoline::compiler::machine::Step const& step) {
        return step.kind == isoline::compiler::machine::StepKind::Instruction && step.form >= first
               && step.form < last;
    });
}

/// @return What @p row emits under @p facts through @p path, of inputs that give whatever a row reads:
///         four operands and their guarded addresses, six immediates, a constant, a type value, two edges, a
///         call of two arguments and a result, and LoggingSelection; its instructions, its bindings and the
///         selection's log.
[[nodiscard]] std::pair<RowEmission, std::vector<std::string>> wideEmissionOf(
    isoline::compiler::x86_64::StepRowId row, isoline::compiler::machine::Facts facts, EmissionPath path)
{
    namespace x64 = isoline::compiler::x86_64;
    using isoline::compiler::intermediate::Type;
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const edges = std::array { function.createBlock(isoline::compiler::intermediate::Hotness::Normal),
                                    function.createBlock(isoline::compiler::intermediate::Hotness::Normal) };
    auto const writer = x64::Writer { function, block };
    auto const operands =
        std::array { writer.general(), writer.general(), writer.general(), writer.general() };
    // The block knows a zero extension of each operand (Fact::ZeroExtensionKnown).
    for (auto const operand: operands)
        writer.zeroExtendedInto(operand, writer.general());
    auto const immediates = std::array<uint64_t, 16> { 1, 2, 4, 8, 2, 4, 1, 2, 4, 8, 1, 2, 4, 8, 1, 2 };
    auto const addresses = std::array<std::optional<x64::GuardedAddress>, 4> {
        x64::GuardedAddress { .base = writer.general(), .index = writer.general(), .displacement = 8 },
        x64::GuardedAddress { .base = writer.general(), .index = std::nullopt, .displacement = 16 },
        x64::GuardedAddress { .base = writer.general(), .index = writer.general(), .displacement = 24 },
        x64::GuardedAddress { .base = writer.general(), .index = std::nullopt, .displacement = 32 },
    };
    auto call = x64::CallSpreads { .arguments = std::pmr::vector<x64::SpreadElement> { &memory },
                                   .results = std::pmr::vector<x64::SpreadElement> { &memory } };
    auto const derives = [&](x64::StepProvider provider) {
        return std::ranges::any_of(x64::stepsOf(row), [&](isoline::compiler::machine::Step const& step) {
            return step.kind == isoline::compiler::machine::StepKind::Derive
                   && static_cast<x64::StepProvider>(step.derive) == provider;
        });
    };
    // A stub's one word where the row stores it (StepProvider::StubWord), else two arguments.
    call.arguments.push_back({ .reg = writer.general(), .location = 0, .type = Type::I64, .position = 0 });
    if (!derives(x64::StepProvider::StubWord))
        call.arguments.push_back(
            { .reg = writer.general(), .location = 8, .type = Type::I32, .position = std::nullopt });
    call.results.push_back({ .reg = std::nullopt, .location = 0, .type = Type::I64, .position = 0 });
    // A stub's status and value where the row reads both (StepProvider::StubResult).
    if (derives(x64::StepProvider::StubResult))
        call.results.push_back({ .reg = std::nullopt, .location = 0, .type = Type::I64, .position = 1 });
    call.pointers = { x64::SpreadElement { .reg = writer.general(), .type = Type::I64, .position = 1 },
                      x64::SpreadElement { .reg = writer.general(), .type = Type::I64, .position = 2 } };
    call.argumentPositions = 3;
    call.resultPositions = call.results.size();
    call.stackArguments = 1;
    call.pointerPosition = 2;
    call.resultAreaOffset = 48;
    call.resultArea = writer.general();
    call.row = writer.general();
    call.context = writer.general();
    call.outgoingBytes = 32;
    call.codeIndex = 5;
    call.poppedBytes = 16;
    auto log = std::vector<std::string> {};
    auto selection = LoggingSelection { writer, log };
    auto const& named = x64::StepRowTable[std::to_underlying(row)];
    auto const inputs =
        x64::StepInputs { .facts = facts,
                          .operands = operands,
                          .immediates = immediates,
                          .addresses = named.readsAddresses
                                           ? std::span<std::optional<x64::GuardedAddress> const> { addresses }
                                           : std::span<std::optional<x64::GuardedAddress> const> {},
                          .sharedLimit = writer.general(),
                          .form = x64::Mnemonic::Add64RR,
                          .alternate = x64::Mnemonic::Sub64RR,
                          .condition = x64::ConditionCode::Below,
                          .chosen = { x64::Mnemonic::Add64RR, x64::Mnemonic::Sub64RR },
                          .constant = 3,
                          .typeValue = 4,
                          .edges = edges,
                          .width = x64::IntegerWidth::Bits64,
                          .scale = 1,
                          .result = x64::ResultClass::General,
                          .selection = &selection,
                          .call = &call };
    auto const bindings = path == EmissionPath::Compiled ? x64::emitStepRow(writer, row, inputs)
                                                         : x64::emitSteps(writer, x64::stepsOf(row), inputs);
    auto emission = RowEmission {};
    for (auto const index: function.instructions(block))
    {
        auto const& instruction = function.instruction(index);
        auto const instructionOperands = function.operands(index);
        emission.instructions.push_back(
            EmittedInstruction { .opcode = instruction.opcode,
                                 .options = instruction.options,
                                 .operands = { instructionOperands.begin(), instructionOperands.end() } });
    }
    for (auto const slot: std::views::iota(std::size_t { 0 }, isoline::compiler::machine::SlotCount))
        emission.bound.push_back(bindings.registers[slot]);
    emission.edges = function.edges(block).size();
    for (auto const& element: call.results)
        log.push_back(std::format("call result {}", element.reg ? std::to_underlying(*element.reg) : 0U));
    return { std::move(emission), std::move(log) };
}

} // namespace

TEST_CASE("X86_64Steps.everyCompiledRowEmitsWhatTheInterpreterDoes")
{
    // Every row's compiled function (#541's stage 7) emits what the interpreter emits of its steps, binds
    // what it binds and asks the selection what it asks, under every combination of the facts it names that
    // can hold (a spread past 2^10 of them; the iteration's facts are each element's), of inputs that give
    // whatever a row reads (LoggingSelection).
    namespace x64 = isoline::compiler::x86_64;
    namespace machine = isoline::compiler::machine;
    using machine::Fact;
    // A row of its selection row's forms (machine::RowFormFirstValue on) or of forms the selector chooses
    // (ChosenFormFirst on, chooseForms()) emits forms whose operands only its selection gives: the selector's
    // tests and the goldens hold those. These are they, by name: a new row skipped is a change of this list.
    auto const skippedRows = std::vector<std::string_view> {
        "TwoAddress",
        "TwoAddressImmediate",
        "ShiftImmediate",
        "ThreeAddressImmediate",
        "RotateLeftImmediate",
        "RotateRightImmediate",
        "LeaImmediate",
        "Compare",
        "CompareImmediate",
        "TestZero",
        "Unary",
        "LeaOfAdd",
        "ScaledAdd",
        "ThreeAddress",
        "CompareSelect",
        "TwoAddressMemory",
        "CarryChain",
        "CarryChainImmediate",
        "WideProduct",
        "WideProductInRegisters",
        "FloatBinary",
        "FloatBinaryMemory",
        "FloatBinaryConstant",
        "FloatBinaryConstantLeft",
        "FloatCompare",
        "FloatCompareSwapped",
        "FloatEqual",
        "FloatNotEqual",
        "RoundCeil",
        "RoundFloor",
        "RoundTruncate",
        "RoundNearest",
        "FloatMinMax32",
        "FloatMinMax64",
        "ConvertU32",
        "Load",
        "Store",
        "StoreImmediate",
        "AtomicStore",
        "AtomicReadModifyWrite",
        "AtomicCompareExchange",
        "AtomicUnusedReadModifyWrite",
        "AtomicUnusedReadModifyWriteImmediate",
        "StoredReadModifyWrite",
        "StoredReadModifyWriteImmediate",
        "LoadGlobal",
        "StoreGlobal",
        "LoadField",
        "StoreField",
        "TrapIfCompare",
    };
    auto skipped = std::vector<std::string_view> {};
    for (auto const& stepRow: x64::StepRowTable)
    {
        INFO(stepRow.name);
        if (takesFormsIn(stepRow.steps, x64::ChosenFormFirst, uint32_t { 0x10000 }))
        {
            skipped.push_back(stepRow.name);
            continue;
        }
        auto named = std::vector<Fact> {};
        for (auto const value:
             std::views::iota(std::size_t { 0 }, std::size_t { std::to_underlying(machine::LastFact) } + 1))
            if (stepRow.named.contains(static_cast<Fact>(value))
                && !machine::IterationFacts.contains(static_cast<Fact>(value)))
                named.push_back(static_cast<Fact>(value));
        auto const combinations =
            std::min<std::size_t>(std::size_t { 1 } << std::min<std::size_t>(named.size(), 20), 1024);
        for (auto const sample: std::views::iota(std::size_t { 0 }, combinations))
        {
            auto const bits = named.size() <= 10 ? sample : (sample * 2654435761U) >> 3;
            auto facts = machine::Facts {};
            for (auto const position: std::views::iota(std::size_t { 0 }, named.size()))
                if (((bits >> position) & 1U) != 0)
                    facts = facts.with(named[position]);
            if (!machine::isPossible(facts, stepRow.named))
                continue;
            CHECK(wideEmissionOf(stepRow.row, facts, EmissionPath::Compiled)
                  == wideEmissionOf(stepRow.row, facts, EmissionPath::Interpreted));
        }
    }
    CHECK(skipped == skippedRows);
}

TEST_CASE("X86_64Steps.physicalRegistersKeepTheirRole")
{
    // A step's physical register is read or written, early or not, as its role says.
    namespace x64 = isoline::compiler::x86_64;
    using namespace x64::rowSteps;
    using isoline::compiler::machine::OperandRole;
    constexpr auto Rows = std::array {
        std::pair { instruction(x64::Mnemonic::Mov64RR,
                                { physicalRegister(x64::Gpr::Rcx, Role::Def), use(Operand0) }),
                    OperandRole::Def },
        std::pair { instruction(x64::Mnemonic::Mov64RR,
                                { physicalRegister(x64::Gpr::Rcx, Role::UseDef), use(Operand0) }),
                    OperandRole::UseDef },
        std::pair { instruction(x64::Mnemonic::Mov64RR,
                                { physicalRegister(x64::Gpr::Rcx, Role::Early), use(Operand0) }),
                    OperandRole::Early },
    };
    for (auto const& [step, role]: Rows)
    {
        INFO(std::to_underlying(role));
        auto memory = std::pmr::monotonic_buffer_resource {};
        auto function = MachineFunction { memory };
        auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
        auto const writer = x64::Writer { function, block };
        auto const operands = std::array { writer.general() };
        std::ignore =
            x64::emitSteps(writer, std::span { &step, 1 }, x64::StepInputs { .operands = operands });
        auto const instructions = function.instructions(block);
        REQUIRE(instructions.size() == 1);
        auto const& written = function.operands(instructions[0]).front();
        auto const* const reg = std::get_if<isoline::compiler::machine::RegisterOperand>(&written);
        REQUIRE(reg != nullptr);
        CHECK(reg->role == role);
    }
}

TEST_CASE("X86_64Steps.spreadLoopsCarryAndLocateTheirElements")
{
    // A loop over a call's list carries the register its body made into the next element's iteration, and
    // gives each element's stack offset as an immediate; a stub call's value is the register it names.
    namespace x64 = isoline::compiler::x86_64;
    using namespace x64::rowSteps;
    namespace machine = isoline::compiler::machine;
    constexpr auto Row = std::array {
        stubCall(isoline::compiler::RuntimeStub::PollSlow, { use(Operand0) }, Slot::General0),
        machine::forEachOperand(machine::SpreadRule::WasmArguments, 0, Slot::General0, Slot::General1),
        instruction(x64::Mnemonic::Imul64RRI,
                    { def(Slot::General1), use(Slot::General0), machine::iterationLocation() }),
        machine::endForEach(),
        instruction(x64::Mnemonic::Mov64RR, { def(Slot::General2), use(Slot::General0) }),
    };
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto function = MachineFunction { memory };
    auto const block = function.createBlock(isoline::compiler::intermediate::Hotness::Normal);
    auto const writer = x64::Writer { function, block };
    auto const operands = std::array { writer.general() };
    auto log = std::vector<std::string> {};
    auto selection = LoggingSelection { writer, log };
    auto call = x64::CallSpreads { .arguments = std::pmr::vector<x64::SpreadElement> { &memory },
                                   .results = std::pmr::vector<x64::SpreadElement> { &memory } };
    for (auto const location: { int64_t { 8 }, int64_t { 24 } })
        call.arguments.push_back({ .reg = writer.general(), .location = location });
    std::ignore = x64::emitSteps(
        writer, Row, x64::StepInputs { .operands = operands, .selection = &selection, .call = &call });
    REQUIRE(log.size() == 1);
    auto const instructions = function.instructions(block);
    REQUIRE(instructions.size() == 3);
    auto const registerAt = [&](std::size_t instruction, std::size_t operand) {
        return std::get<isoline::compiler::machine::RegisterOperand>(
                   function.operands(instructions[instruction])[operand])
            .name;
    };
    CHECK(function.operands(instructions[0])[2]
          == isoline::compiler::machine::MachineOperand {
              isoline::compiler::machine::Immediate { .value = 8 } });
    CHECK(function.operands(instructions[1])[2]
          == isoline::compiler::machine::MachineOperand {
              isoline::compiler::machine::Immediate { .value = 24 } });
    CHECK(registerAt(1, 1) == registerAt(0, 0));
    CHECK(registerAt(2, 1) == registerAt(1, 0));
}

TEST_CASE("X86_64Steps.aRowIsWellFormedAtItsOwnIndexOnly")
{
    namespace x64 = isoline::compiler::x86_64;
    CHECK(x64::stepRowIsWellFormedAt(x64::StepRowTable[1], 1));
    CHECK_FALSE(x64::stepRowIsWellFormedAt(x64::StepRowTable[1], 2));
}

TEST_CASE("X86_64Steps.contextSlotAccessesAreOneMemoryInstruction")
{
    // A get is one load of its width, an i32's of the slot's low half, which zero-extends it; a set is one
    // store of the whole slot, after a mov r32 where the I32's high half may be dirty (a parameter's) and of
    // its own register where a 32-bit write left it zero (i32.add's). None is a fault site (#576).
    namespace machine = isoline::compiler::machine;
    using isoline::compiler::ExecutionStateField;
    using isoline::compiler::layoutOf;
    using enum isoline::runtime::ContextSlotDirection;
    using enum isoline::runtime::ContextSlotWidth;
    struct Case
    {
        std::string_view name;
        isoline::runtime::ContextSlotDirection direction;
        isoline::runtime::ContextSlotWidth width;
        std::string_view wat;
        std::string_view access;  ///< The instruction that reads or writes the slot.
        std::string_view writer;  ///< The one that writes the register it takes or gives.
        std::string_view operand; ///< Its operands, {} for the slot's displacement from r15.
    };
    auto const cases = std::to_array<Case>({
        { "get i32",
          Get,
          Bits32,
          R"((module (import "m" "f" (func $f (result i32))) (func (drop (call $f)))))",
          "Mov32RM",
          "Mov32RM",
          "def [p0.15+-*1+{} x0 f0 m0 c-]" },
        { "get i64",
          Get,
          Bits64,
          R"((module (import "m" "f" (func $f (result i64))) (func (drop (call $f)))))",
          "Mov64RM",
          "Mov64RM",
          "def [p0.15+-*1+{} x0 f0 m0 c-]" },
        { "set i32 of a parameter",
          Set,
          Bits32,
          R"((module (import "m" "f" (func $f (param i32))) (func (param i32) (call $f (local.get 0)))))",
          "Mov64MR",
          "Mov32RR",
          "[p0.15+-*1+{} x0 f0 m0 c-] use" },
        { "set i32 of a 32-bit write",
          Set,
          Bits32,
          R"((module (import "m" "f" (func $f (param i32)))
  (func (param i32) (call $f (i32.add (local.get 0) (local.get 0))))))",
          "Mov64MR",
          "Lea32RM",
          "[p0.15+-*1+{} x0 f0 m0 c-] use" },
        { "set i64",
          Set,
          Bits64,
          R"((module (import "m" "f" (func $f (param i64)))
  (func (param i64) (call $f (i64.add (local.get 0) (local.get 0))))))",
          "Mov64MR",
          "Lea64RM",
          "[p0.15+-*1+{} x0 f0 m0 c-] use" },
    });
    for (auto const& row: cases)
        for (auto const slot: { uint8_t { 0 }, uint8_t { 1 } })
        {
            INFO(row.name << " of slot " << int { slot });
            auto options = SelectionOptions {};
            options.translation.contextSlots =
                isoline::compiler::translation::testing::contextSlotOf(row.direction, row.width, slot);
            auto const bytes = isoline::text::compileText(row.wat, isoline::text::TextLimits {});
            REQUIRE(bytes.has_value());
            auto const selected = selectOf(*bytes, options);
            auto const& function = *selected->function;
            INFO(textOf(function));
            auto const first = layoutOf(ExecutionStateField::ContextSlots).offset;
            auto accesses = std::vector<uint32_t> {};
            for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                for (auto const& operand: function.operands(index))
                    if (auto const* memory = std::get_if<machine::MemoryOperand>(&operand);
                        memory != nullptr && std::cmp_greater_equal(memory->displacement, first))
                        accesses.push_back(index);
            REQUIRE(accesses.size() == 1);
            CHECK(opcodeName(function.instruction(accesses[0]).opcode) == row.access);
            // Its register, spelled by its role alone, and the slot's address.
            auto reg = machine::RegisterName {};
            auto operands = std::string {};
            for (auto const& operand: function.operands(accesses[0]))
            {
                auto const* named = std::get_if<machine::RegisterOperand>(&operand);
                if (named != nullptr)
                    reg = named->name;
                auto const text = textOf(operand);
                operands += (operands.empty() ? "" : " ")
                            + (named != nullptr ? text.substr(text.find(':') + 1) : text);
            }
            auto const displacement = first + (std::size_t { 8 } * slot);
            CHECK(operands == std::vformat(row.operand, std::make_format_args(displacement)));
            auto writers = std::vector<std::string_view> {};
            for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                for (auto const& operand: function.operands(index))
                    if (auto const* named = std::get_if<machine::RegisterOperand>(&operand);
                        named != nullptr && named->name == reg && named->role != machine::OperandRole::Use)
                        writers.push_back(opcodeName(function.instruction(index).opcode));
            CHECK(writers == std::vector { row.writer });
        }
}
