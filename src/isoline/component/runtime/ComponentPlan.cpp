// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/ComponentPlan.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/binary/Decoder.hpp>
#include <isoline/component/runtime/Builtins.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

namespace
{

    /// Whether @p options hold one of @p kind.
    [[nodiscard]] bool hasOption(std::span<binary::CanonOption const> options,
                                 binary::CanonOptionKind kind) noexcept
    {
        return std::ranges::contains(options, kind, &binary::CanonOption::kind);
    }

    /// Whether @p options hold `async`.
    [[nodiscard]] bool withAsync(std::span<binary::CanonOption const> options) noexcept
    {
        return hasOption(options, binary::CanonOptionKind::Async);
    }

    /// The immediates stored in CanonDefinition::immediates (the decoder's rule; binary::Immediate's text).
    constexpr auto StoredImmediates = std::array {
        binary::Immediate::Index,
        binary::Immediate::CoreValueType,
        binary::Immediate::Async,
        binary::Immediate::Shared,
    };

    /// Whether a built-in's @p immediate is stored in CanonDefinition::immediates.
    [[nodiscard]] constexpr bool isStoredImmediate(binary::Immediate immediate) noexcept
    {
        return std::ranges::contains(StoredImmediates, immediate);
    }

    /// Whether the built-in @p step takes `async`: the option, or its Async immediate set (its place among
    /// the stored immediates, from the built-in's CanonBuiltinTable shape).
    [[nodiscard]] bool withAsync(DefineBuiltin const& step) noexcept
    {
        if (withAsync(step.options))
            return true;
        auto const row =
            std::ranges::find(binary::CanonBuiltinTable, step.builtin, &binary::CanonBuiltinRow::builtin);
        ISOLINE_INVARIANT(row != binary::CanonBuiltinTable.end());
        auto stored = std::size_t { 0 };
        for (auto const immediate: row->shape)
        {
            if (immediate == binary::Immediate::Async)
                return stored < step.immediates.size() && step.immediates[stored] != 0;
            if (isStoredImmediate(immediate))
                ++stored;
        }
        return false;
    }

    /// The plan of one component scope of the pool, built definition by definition.
    class PlanBuilder
    {
      public:
        /// @param validated The component.
        /// @param scope The scope planned: a component.
        /// @param ordinals The ordinals of its core modules, in definition order.
        PlanBuilder(validate::ValidatedComponent const& validated,
                    uint32_t scope,
                    std::vector<uint32_t> const& ordinals) noexcept:
            _arena { validated.types }, _info { validated.scopes[scope] }, _ordinals { ordinals }
        {
        }

        /// Plans every definition of @p component.
        /// @param component The scope's definitions.
        /// @return The plan.
        [[nodiscard]] ComponentPlan build(binary::Component const& component)
        {
            _plan.steps.reserve(component.definitions.size());
            for (auto const& definition: component.definitions)
            {
                auto const sort = binary::introducedSort(definition);
                if (!sort)
                    continue;
                auto& count = _plan.slots.bySort[static_cast<std::size_t>(*sort)];
                auto const slot = count;
                ++count;
                std::visit([&](auto const& alternative) { plan(alternative, *sort, slot); }, definition);
            }
            return std::move(_plan);
        }

      private:
        void plan(binary::CoreModuleDefinition const&, binary::Sort, uint32_t slot)
        {
            Require(_nextModule < _ordinals.size());
            _plan.steps.emplace_back(DefineCoreModule { .slot = slot, .ordinal = _ordinals[_nextModule] });
            ++_nextModule;
        }

        void plan(binary::CoreInstanceDefinition const& definition, binary::Sort, uint32_t slot)
        {
            if (auto const* instantiate = std::get_if<binary::CoreInstantiate>(&definition.expression))
            {
                auto step = InstantiateCore { .slot = slot, .module = instantiate->module, .arguments = {} };
                step.arguments.reserve(instantiate->arguments.size());
                for (auto const& argument: instantiate->arguments)
                    step.arguments.push_back(
                        CoreArgument { .name = argument.name, .coreInstance = argument.instance });
                _plan.steps.emplace_back(std::move(step));
                return;
            }
            auto const& inlineExports = std::get<binary::CoreInlineExports>(definition.expression);
            auto step = SynthesizeCoreInstance { .slot = slot, .exports = {} };
            step.exports.reserve(inlineExports.exports.size());
            for (auto const& entry: inlineExports.exports)
                step.exports.push_back(
                    CoreExportSlot { .name = entry.name, .sort = entry.sort, .slot = entry.index });
            _plan.steps.emplace_back(std::move(step));
        }

        void plan(binary::NestedComponent const& nested, binary::Sort, uint32_t slot)
        {
            _plan.steps.emplace_back(DefineComponent { .slot = slot, .plan = nested.index });
        }

        void plan(binary::InstanceDefinition const& definition, binary::Sort, uint32_t slot)
        {
            if (auto const* instantiate = std::get_if<binary::Instantiate>(&definition.expression))
            {
                auto step = InstantiateComponent { .slot = slot,
                                                   .component = instantiate->component,
                                                   .arguments = {} };
                step.arguments.reserve(instantiate->arguments.size());
                for (auto const& argument: instantiate->arguments)
                    step.arguments.push_back(NamedSlot { .name = argument.name, .item = argument.item });
                // By name, so that instantiation finds an import's argument by a binary search.
                std::ranges::sort(step.arguments, std::less<> {}, &NamedSlot::name);
                _plan.steps.emplace_back(std::move(step));
                return;
            }
            auto const& inlineExports = std::get<binary::InlineExports>(definition.expression);
            auto step = SynthesizeInstance { .slot = slot, .exports = {} };
            step.exports.reserve(inlineExports.exports.size());
            for (auto const& entry: inlineExports.exports)
                step.exports.push_back(NamedSlot { .name = entry.name.name, .item = entry.item });
            _plan.steps.emplace_back(std::move(step));
        }

        void plan(binary::AliasDefinition const& alias, binary::Sort sort, uint32_t slot)
        {
            switch (alias.target)
            {
                case binary::AliasTarget::Export:
                    _plan.steps.emplace_back(AliasSlot {
                        .sort = sort,
                        .slot = slot,
                        .source = InstanceExport { .instance = alias.instance, .name = alias.name } });
                    return;
                case binary::AliasTarget::CoreExport:
                    _plan.steps.emplace_back(AliasSlot {
                        .sort = sort,
                        .slot = slot,
                        .source =
                            CoreInstanceExport { .coreInstance = alias.instance, .name = alias.name } });
                    return;
                case binary::AliasTarget::Outer:
                    // A core type is static, and so is a type aliased from outside: validation refuses an
                    // outer alias naming a resource not defined in the component itself, so it names no
                    // runtime resource type. Modules and components keep their values, and an outer 0 type
                    // alias may name the component's own resource.
                    if (sort == binary::Sort::CoreType
                        || (sort == binary::Sort::Type && alias.outerCount > 0))
                        return;
                    _plan.steps.emplace_back(AliasSlot {
                        .sort = sort,
                        .slot = slot,
                        .source = OuterSlot { .count = alias.outerCount, .slot = alias.outerIndex } });
                    return;
            }
        }

        void plan(binary::TypeDefinition const& definition, binary::Sort, uint32_t slot)
        {
            // Only a resource type has a runtime value: each run mints it afresh.
            auto const* resource = std::get_if<binary::ResourceTypeDefinition>(&definition.type);
            if (resource == nullptr)
                return;
            Require(slot < _info.types.size());
            auto const* defined = std::get_if<types::ResourceTypeId>(&_info.types[slot].type);
            Require(defined != nullptr);
            _plan.steps.emplace_back(DefineResourceType {
                .slot = slot, .resource = *defined, .destructor = resource->destructor });
        }

        void plan(binary::CanonDefinition const& canon, binary::Sort, uint32_t slot)
        {
            switch (canon.builtin)
            {
                case binary::CanonBuiltin::Lift:
                    Require(slot < _info.functions.size() && !canon.immediates.empty());
                    _plan.steps.emplace_back(LiftFunction { .slot = slot,
                                                            .coreFunction = canon.immediates[0],
                                                            .type = _info.functions[slot],
                                                            .options = canon.options });
                    return;
                case binary::CanonBuiltin::Lower:
                    Require(!canon.immediates.empty() && canon.immediates[0] < _info.functions.size());
                    _plan.steps.emplace_back(LowerFunction { .slot = slot,
                                                             .function = canon.immediates[0],
                                                             .type = _info.functions[canon.immediates[0]],
                                                             .options = canon.options });
                    return;
                default:
                    _plan.steps.emplace_back(DefineBuiltin { .slot = slot,
                                                             .builtin = canon.builtin,
                                                             .immediates = canon.immediates,
                                                             .options = optionsOf(canon),
                                                             .valueType = valueTypeOf(canon),
                                                             .startType = startTypeOf(canon) });
                    return;
            }
        }

        void plan(binary::ImportDefinition const& import, binary::Sort sort, uint32_t slot)
        {
            auto const index = static_cast<uint32_t>(_plan.imports.size());
            _plan.imports.push_back(
                ImportRequirement { .name = import.name.name, .sort = sort, .slot = slot });
            _plan.steps.emplace_back(ImportSlot { .sort = sort, .slot = slot, .import = index });
        }

        void plan(binary::ExportDefinition const& definition, binary::Sort sort, uint32_t slot)
        {
            auto const index = static_cast<uint32_t>(_plan.exports.size());
            _plan.exports.push_back(ExportBinding {
                .name = definition.name.name, .item = binary::SortIndex { .sort = sort, .index = slot } });
            _plan.steps.emplace_back(ExportSlot {
                .sort = sort, .slot = slot, .source = definition.item.index, .exportIndex = index });
        }

        // A core type is static; a custom section adds no index (introducedSort()), and an export
        // declaration belongs to a type scope, which has no plan.
        void plan(binary::CoreTypeDefinition const&, binary::Sort, uint32_t) noexcept {}
        void plan(binary::CustomDefinition const&, binary::Sort, uint32_t) noexcept {}  // uncovered(no-sort)
        void plan(binary::ExportDeclaration const&, binary::Sort, uint32_t) noexcept {} // uncovered(no-sort)

        /// The canonical options of a built-in: its own, and the memory `waitable-set.wait` and `.poll` name
        /// by an immediate, which they write their event to, as a `memory` option.
        [[nodiscard]] static std::vector<binary::CanonOption> optionsOf(binary::CanonDefinition const& canon)
        {
            auto options = canon.options;
            if (canon.builtin == binary::CanonBuiltin::WaitableSetWait
                || canon.builtin == binary::CanonBuiltin::WaitableSetPoll)
            {
                Require(!canon.immediates.empty());
                options.push_back(binary::CanonOption { .kind = binary::CanonOptionKind::Memory,
                                                        .index = canon.immediates[0] });
            }
            return options;
        }

        /// The start type of a `thread.new-indirect`: the core function type its first immediate names
        /// (validated); none for any other built-in.
        [[nodiscard]] std::optional<isoline::binary::FuncType> startTypeOf(
            binary::CanonDefinition const& canon) const
        {
            if (canon.builtin != binary::CanonBuiltin::ThreadNewIndirect)
                return std::nullopt;
            Require(!canon.immediates.empty() && canon.immediates[0] < _info.coreTypes.size());
            auto const* function =
                std::get_if<types::CoreFunctionTypeId>(&_info.coreTypes[canon.immediates[0]]);
            Require(function != nullptr);
            return _arena[*function];
        }

        /// The value type the built-in @p canon names, resolved in the arena: the stream or future type of a
        /// built-in of BuiltinOperand::EndType (its first immediate, validated), else its `resultlist`'s.
        [[nodiscard]] std::optional<types::TypeId> valueTypeOf(binary::CanonDefinition const& canon) const
        {
            if (builtinHandlerRow(canon.builtin).operand != BuiltinOperand::EndType)
                return valueTypeOf(canon.result);
            Require(!canon.immediates.empty() && canon.immediates[0] < _info.types.size());
            auto const* defined = std::get_if<types::TypeId>(&_info.types[canon.immediates[0]].type);
            Require(defined != nullptr); // validation found a stream or a future type there
            return *defined;
        }

        /// The value type @p type names in the scope, resolved in the arena; none for none.
        [[nodiscard]] std::optional<types::TypeId> valueTypeOf(
            std::optional<binary::ValueTypeRef> const& type) const
        {
            if (!type)
                return std::nullopt;
            if (auto const* primitive = std::get_if<binary::PrimitiveValueType>(&*type))
                return _arena.primitive(types::kindOf(*primitive));
            auto const index = std::get<binary::TypeIndex>(*type).index;
            Require(index < _info.types.size());
            auto const* defined = std::get_if<types::TypeId>(&_info.types[index].type);
            Require(defined != nullptr); // validation found a defined value type there
            return *defined;
        }

        types::TypeArena const& _arena;
        validate::ScopeInfo const& _info;
        std::vector<uint32_t> const& _ordinals;
        std::size_t _nextModule = 0;
        ComponentPlan _plan {};
    };

} // namespace

CanBlock canBlockOf(types::TypeArena const& arena, ComponentPlan const& plan) noexcept
{
    auto const blocks = core::Overloaded {
        [&](LiftFunction const& step) {
            // A stackful lift: its implicit thread may block anywhere. A callback lift returns to its loop.
            return withAsync(step.options) && !hasOption(step.options, binary::CanonOptionKind::Callback);
        },
        [&](LowerFunction const& step) {
            // A synchronous lower of an async-typed function waits for its subtask on the caller's stack.
            return arena[step.type].asyncness == binary::Asyncness::Async && !withAsync(step.options);
        },
        [](DefineBuiltin const& step) {
            auto const& row = BlockingBuiltinTable[static_cast<std::size_t>(step.builtin)];
            return row.blocking == Blocking::May && !withAsync(step);
        },
        [](auto const&) { return false; },
    };
    auto const found =
        std::ranges::any_of(plan.steps, [&](PlanStep const& step) { return std::visit(blocks, step); });
    return found ? CanBlock::Yes : CanBlock::No;
}

ThreadUse threadUseOf(ComponentPlan const& plan) noexcept
{
    auto const reads = [](PlanStep const& step) {
        auto const* const builtin = std::get_if<DefineBuiltin>(&step);
        return builtin != nullptr && std::ranges::contains(ThreadReadingBuiltins, builtin->builtin);
    };
    return std::ranges::any_of(plan.steps, reads) ? ThreadUse::Reads : ThreadUse::None;
}

ComponentRecords fixedRecordsOf(ComponentPlan const& plan) noexcept
{
    auto records =
        ComponentRecords { .instances = 1, .instanceValues = 1, .namedValues = plan.exports.size() };
    for (auto const count: plan.slots.bySort)
        records.slots += count;
    for (auto const& step: plan.steps)
    {
        if (auto const* const core = std::get_if<SynthesizeCoreInstance>(&step))
        {
            records.coreInstances += 1;
            records.coreExports += core->exports.size();
        }
        else if (auto const* const instance = std::get_if<SynthesizeInstance>(&step))
        {
            records.instanceValues += 1;
            records.namedValues += instance->exports.size();
        }
        else if (std::holds_alternative<LowerFunction>(step))
            records.lowered += 1;
        else if (std::holds_alternative<LiftFunction>(step))
            records.lifted += 1;
        else if (std::holds_alternative<DefineBuiltin>(step))
            records.builtins += 1;
        else if (std::holds_alternative<DefineResourceType>(step))
            records.resourceTypes += 1;
    }
    return records;
}

ComponentPlans buildPlans(validate::ValidatedComponent const& validated)
{
    auto const& pool = validated.pool;
    Require(validated.scopes.size() == pool.components.size());

    // The ordinals (D10) are pre-order over nested components, not pool order: each scope's modules,
    // in definition order, get theirs from where the walk met them.
    auto ordinals = std::vector<std::vector<uint32_t>>(pool.components.size());
    for (auto const [ordinal, position]: core::views::enumerate(binary::coreModulePositions(pool)))
        ordinals[position.scope].push_back(static_cast<uint32_t>(ordinal));

    auto plans = ComponentPlans {};
    plans.plans.reserve(pool.components.size());
    for (auto const [scope, component]: core::views::enumerate(pool.components))
    {
        if (component.kind != binary::ScopeKind::Component)
        {
            plans.plans.emplace_back();
            continue;
        }
        auto const index = static_cast<uint32_t>(scope);
        plans.plans.push_back(PlanBuilder { validated, index, ordinals[scope] }.build(component));
        plans.plans.back().canBlock = canBlockOf(validated.types, plans.plans.back());
        plans.plans.back().threadUse = threadUseOf(plans.plans.back());
        plans.plans.back().fixedRecords = fixedRecordsOf(plans.plans.back());
    }
    return plans;
}

} // namespace isoline::component::runtime
