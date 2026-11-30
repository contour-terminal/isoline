// SPDX-License-Identifier: Apache-2.0
#include <isoline/validate/ValidatedModule.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeError.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/validate/ValidationError.hpp>
#include <isoline/validate/Validator.hpp>

namespace isoline::validate
{

namespace
{
    /// The static stack cost of each of @p module's functions (ValidatedModule::frameCost()).
    /// @param module The module.
    /// @param shape Its functions' frame shapes, one per code section entry (checked).
    /// @return The costs, by code index.
    [[nodiscard]] std::vector<uint64_t> frameCostsOf(binary::Module const& module, ModuleShape const& shape)
    {
        Require(shape.functions.size() == module.code.size());
        auto costs = std::vector<uint64_t> {};
        costs.reserve(module.code.size());
        for (auto const index: std::views::iota(std::size_t { 0 }, module.code.size()))
        {
            auto const& function = module.code[index];
            auto const& frame = shape.functions[index];
            costs.push_back(uint64_t { module.funcType(function.typeIndex).params.size() }
                            + function.localCount + frame.maxOperands + frame.maxLabels + 1);
        }
        return costs;
    }

    /// The index of the first GC instruction of @p instructions, if they hold one.
    [[nodiscard]] std::optional<uint32_t> firstGarbageCollectionInstruction(
        std::span<binary::Instruction const> instructions) noexcept
    {
        auto const found = std::ranges::find_if(instructions, [](binary::Instruction const& instruction) {
            return binary::opcodeInfo(instruction.opcode).proposal == Feature::GarbageCollection;
        });
        if (found == instructions.end())
            return std::nullopt;
        return static_cast<uint32_t>(found - instructions.begin());
    }

    /// Refuses a valid module that holds a GC instruction, in a body or a constant expression, which no
    /// engine executes yet: UnsupportedGarbageCollection at the first body instruction, or outside every
    /// body for a constant expression. P20 Task 11 evaluates GC's constant expressions, Task 12 gives the
    /// reference interpreter GC and Task 15 the fast interpreter; this goes once they have.
    /// @param module A module validateModule() accepted.
    /// @return Nothing, or the refusal.
    [[nodiscard]] std::expected<void, ValidationError> refuseGarbageCollectionInstructions(
        binary::Module const& module)
    {
        auto const refusal = [](uint32_t function, uint32_t instruction) {
            return std::unexpected { ValidationError {
                ValidationErrorCode::UnsupportedGarbageCollection, function, instruction } };
        };
        auto const importedFunctions = static_cast<uint32_t>(
            std::ranges::count(module.imports, binary::ExternKind::Func, &binary::Import::kind));
        for (auto const [index, function]: core::views::enumerate(module.code))
            if (auto const instruction = firstGarbageCollectionInstruction(function.body))
                return refusal(importedFunctions + static_cast<uint32_t>(index), *instruction);
        auto expressions = std::vector<std::span<binary::Instruction const>> {};
        for (auto const& global: module.globals)
            expressions.emplace_back(global.init);
        for (auto const& table: module.tables)
            expressions.emplace_back(table.init);
        for (auto const& segment: module.elements)
        {
            expressions.emplace_back(segment.offset);
            if (auto const* items = std::get_if<std::vector<binary::ConstExpr>>(&segment.items))
                expressions.insert(expressions.end(), items->begin(), items->end());
        }
        for (auto const& segment: module.data)
            expressions.emplace_back(segment.offset);
        if (std::ranges::any_of(expressions, [](std::span<binary::Instruction const> expression) {
                return firstGarbageCollectionInstruction(expression).has_value();
            }))
            return refusal(NoFunction, NoInstruction);
        return {};
    }
} // namespace

ValidatedModule::ValidatedModule(Key /*key*/, binary::Module module, FeatureSet features, ModuleShape shape):
    _module { std::move(module) },
    _features { features },
    _shape { std::move(shape) },
    _frameCosts { frameCostsOf(_module, _shape) }
{
}

std::expected<std::shared_ptr<ValidatedModule const>, ModuleError> ValidatedModule::load(
    std::span<std::byte const> bytes, FeatureSet features, binary::DecodeLimits const& limits)
{
    return load(bytes, features, limits, BodyOrder::InSectionOrder);
}

std::expected<std::shared_ptr<ValidatedModule const>, ModuleError> ValidatedModule::load(
    std::span<std::byte const> bytes,
    FeatureSet features,
    binary::DecodeLimits const& limits,
    BodyOrder order)
{
    using Result = std::expected<std::shared_ptr<ValidatedModule const>, ModuleError>;
    return binary::decodeModule(bytes, features, limits)
        .transform_error([](binary::DecodeError const& error) { return ModuleError { error }; })
        .and_then([features, &limits, order](binary::Module module) -> Result {
            auto shape = validateModule(module, features, limits, order);
            if (!shape)
                return std::unexpected { ModuleError { std::move(shape.error()) } };
            if (auto const executable = refuseGarbageCollectionInstructions(module); !executable)
                return std::unexpected { ModuleError { executable.error() } };
            return std::make_shared<ValidatedModule const>(
                Key {}, std::move(module), features, std::move(*shape));
        });
}

FrameShape ValidatedModule::frameShape(uint32_t codeIndex) const
{
    Require(codeIndex < _shape.functions.size());
    return _shape.functions[codeIndex];
}

std::shared_ptr<binary::Module const> ValidatedModule::moduleOf(
    std::shared_ptr<ValidatedModule const> const& validated)
{
    Require(validated != nullptr);
    return { validated, &validated->_module };
}

} // namespace isoline::validate
