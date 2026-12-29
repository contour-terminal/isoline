// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/ContextSlotImports.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <ranges>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

namespace
{

    using isoline::runtime::ContextSlotAccess;
    using isoline::runtime::ContextSlotDirection;
    using isoline::runtime::ContextSlotImport;
    using isoline::runtime::ContextSlotWidth;

    /// The access the built-in @p step makes; none for one that is no context access.
    [[nodiscard]] std::optional<ContextSlotAccess> accessOf(DefineBuiltin const& step) noexcept
    {
        auto const isGet = step.builtin == binary::CanonBuiltin::ContextGet;
        if (!isGet && step.builtin != binary::CanonBuiltin::ContextSet)
            return std::nullopt;
        // Its immediates: the core type and the slot (validated).
        ISOLINE_INVARIANT(step.immediates.size() == 2);
        auto const isWide =
            static_cast<binary::CoreValueKind>(step.immediates[0]) == binary::CoreValueKind::I64;
        return ContextSlotAccess { .direction = isGet ? ContextSlotDirection::Get : ContextSlotDirection::Set,
                                   .width = isWide ? ContextSlotWidth::Bits64 : ContextSlotWidth::Bits32,
                                   .slot = static_cast<uint8_t>(step.immediates[1]) };
    }

    /// Names and what each is, ordered by name.
    template <typename T>
    using ByName = std::vector<std::pair<std::string_view, T>>;

    /// The value of @p name in @p entries; none when it is not there.
    template <typename T>
    [[nodiscard]] std::optional<T> find(ByName<T> const& entries, std::string_view name) noexcept
    {
        auto const found =
            std::ranges::lower_bound(entries, name, {}, &std::pair<std::string_view, T>::first);
        if (found == entries.end() || found->first != name)
            return std::nullopt;
        return found->second;
    }

    /// The context accesses a core instance exports. Empty for an instantiated module's, whose exports are
    /// its own functions as far as this analysis goes.
    using ContextExports = ByName<ContextSlotAccess>;

    /// A function import every instantiation seen so far binds to @ref access.
    struct Candidate
    {
        uint32_t function;        ///< Its index in the module's function index space.
        std::string_view name;    ///< Its field name.
        ContextSlotAccess access; ///< What it is bound to.
    };

    /// The candidates of one import module name, which one core instance supplies together.
    struct ImportGroup
    {
        std::vector<Candidate> candidates {};
        /// The core instance slots the candidates were held to, so each is looked at once.
        std::unordered_set<uint32_t> checked {};
    };

    /// Whether every place that can instantiate a module is known.
    enum class Instantiators : uint8_t
    {
        Known,   ///< Only the steps of its own plan name it.
        Unknown, ///< It left its plan: it is listed with nothing.
    };

    /// What is known about one core module.
    struct ModuleImports
    {
        Instantiators instantiators = Instantiators::Known;
        /// Its candidates per import module name; none before its first instantiation.
        std::optional<ByName<ImportGroup>> groups {};
    };

    /// The pass over the plans. A module's defining plan is the only one whose steps know its ordinal:
    /// every other way to it goes through a step that makes its instantiators unknown.
    class Analysis
    {
      public:
        Analysis(validate::ValidatedComponent const& validated, ComponentPlans const& plans):
            _validated { validated },
            _plans { plans },
            _modules(validated.coreModules.size()),
            _ordinals(plans.plans.size()),
            _parents(plans.plans.size(), 0)
        {
        }

        [[nodiscard]] std::vector<std::vector<ContextSlotImport>> run()
        {
            // Pool order is pre-order: a component's plan comes after the one defining it.
            for (auto const [index, plan]: core::views::enumerate(_plans.plans))
            {
                _plan = static_cast<uint32_t>(index);
                _ordinals[_plan].resize(plan.slots[binary::Sort::CoreModule]);
                _functions.assign(plan.slots[binary::Sort::CoreFunc], std::nullopt);
                _instances.assign(plan.slots[binary::Sort::CoreInstance], {});
                for (auto const& step: plan.steps)
                    std::visit([&](auto const& alternative) { visit(alternative); }, step);
            }
            auto lists = std::vector<std::vector<ContextSlotImport>> {};
            lists.reserve(_modules.size());
            for (auto const& module: _modules)
                lists.push_back(listOf(module));
            return lists;
        }

      private:
        // One handler per PlanStep alternative, with no catch-all: a new step must say what it does here.

        void visit(DefineCoreModule const& step) { _ordinals[_plan][step.slot] = step.ordinal; }

        void visit(DefineComponent const& step) { _parents[step.plan] = _plan; }

        void visit(InstantiateCore const& step)
        {
            auto const ordinal = _ordinals[_plan][step.module];
            // An unknown module was imported or aliased from where it was made to leave its plan.
            if (!ordinal || _modules[*ordinal].instantiators == Instantiators::Unknown)
                return;
            auto arguments = ByName<uint32_t> {};
            arguments.reserve(step.arguments.size());
            for (auto const& argument: step.arguments)
                arguments.emplace_back(argument.name, argument.coreInstance);
            std::ranges::sort(arguments);
            auto& groups = _modules[*ordinal].groups;
            if (groups)
                narrow(*groups, arguments);
            else
                groups = candidatesOf(*ordinal, arguments);
        }

        void visit(SynthesizeCoreInstance const& step)
        {
            auto& exports = _instances[step.slot];
            for (auto const& entry: step.exports)
                if (entry.sort == binary::CoreSort::Func && _functions[entry.slot])
                    exports.emplace_back(entry.name, *_functions[entry.slot]);
            std::ranges::sort(exports, {}, &std::pair<std::string_view, ContextSlotAccess>::first);
        }

        void visit(DefineBuiltin const& step)
        {
            if (auto const access = accessOf(step))
                _functions[step.slot] = access;
        }

        void visit(AliasSlot const& step)
        {
            if (auto const* outer = std::get_if<OuterSlot>(&step.source))
            {
                if (step.sort != binary::Sort::CoreModule)
                    return;
                auto plan = _plan;
                for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, outer->count))
                    plan = _parents[plan];
                leaves(plan, outer->slot);
            }
            else if (auto const* exported = std::get_if<CoreInstanceExport>(&step.source))
            {
                if (step.sort == binary::Sort::CoreFunc)
                    _functions[step.slot] = find(_instances[exported->coreInstance], exported->name);
            }
        }

        void visit(ExportSlot const& step)
        {
            if (step.sort == binary::Sort::CoreModule)
                leaves(_plan, step.source);
        }

        void visit(InstantiateComponent const& step) { leave(step.arguments); }

        void visit(SynthesizeInstance const& step) { leave(step.exports); }

        // What these define supplies no core module and no context access.
        void visit(ImportSlot const&) noexcept {}
        void visit(LowerFunction const&) noexcept {}
        void visit(LiftFunction const&) noexcept {}
        void visit(DefineResourceType const&) noexcept {}

        /// The module in @p slot of @p plan, if known, may be instantiated where this pass does not see.
        void leaves(uint32_t plan, uint32_t slot) noexcept
        {
            if (auto const ordinal = _ordinals[plan][slot])
                _modules[*ordinal].instantiators = Instantiators::Unknown;
        }

        void leave(std::vector<NamedSlot> const& slots) noexcept
        {
            for (auto const& named: slots)
                if (named.item.sort == binary::Sort::CoreModule)
                    leaves(_plan, named.item.index);
        }

        /// The imports of module @p ordinal that its first instantiation, with @p arguments, binds to a
        /// context access.
        [[nodiscard]] ByName<ImportGroup> candidatesOf(uint32_t ordinal,
                                                       ByName<uint32_t> const& arguments) const
        {
            auto const& type = _validated.types[_validated.coreModules[ordinal].type];
            auto groups = std::map<std::string_view, ImportGroup> {};
            auto function = uint32_t { 0 };
            for (auto const& import: type.imports)
            {
                if (import.type.kind != isoline::binary::ExternKind::Func)
                    continue;
                auto const instance = find(arguments, import.module.str());
                ISOLINE_INVARIANT(instance.has_value());
                if (auto const access = find(_instances[*instance], import.name.str()))
                {
                    auto& group = groups[import.module.str()];
                    group.candidates.push_back(
                        Candidate { .function = function, .name = import.name.str(), .access = *access });
                    group.checked.insert(*instance);
                }
                ++function;
            }
            auto result = ByName<ImportGroup> {};
            result.reserve(groups.size());
            for (auto& [name, group]: groups)
                result.emplace_back(name, std::move(group));
            return result;
        }

        /// Drops the candidates that the instantiation with @p arguments binds to anything else. Each core
        /// instance is looked at once per group, which keeps the pass linear however often it instantiates.
        void narrow(ByName<ImportGroup>& groups, ByName<uint32_t> const& arguments) const
        {
            for (auto& [name, group]: groups)
            {
                auto const instance = find(arguments, name);
                ISOLINE_INVARIANT(instance.has_value());
                if (!group.checked.insert(*instance).second)
                    continue;
                std::erase_if(group.candidates, [&](Candidate const& candidate) {
                    return find(_instances[*instance], candidate.name) != candidate.access;
                });
            }
            // A group with nothing left costs later instantiations nothing.
            std::erase_if(groups, [](auto const& entry) { return entry.second.candidates.empty(); });
        }

        /// The list of one module: what is left of its candidates, ascending by function.
        [[nodiscard]] static std::vector<ContextSlotImport> listOf(ModuleImports const& module)
        {
            auto list = std::vector<ContextSlotImport> {};
            if (module.instantiators == Instantiators::Unknown || !module.groups)
                return list;
            for (auto const& [name, group]: *module.groups)
                for (auto const& candidate: group.candidates)
                    list.push_back(
                        ContextSlotImport { .function = candidate.function, .access = candidate.access });
            std::ranges::sort(list, {}, &ContextSlotImport::function);
            return list;
        }

        validate::ValidatedComponent const& _validated;
        ComponentPlans const& _plans;
        std::vector<ModuleImports> _modules;                         ///< By ordinal.
        std::vector<std::vector<std::optional<uint32_t>>> _ordinals; ///< By plan and core module slot.
        std::vector<uint32_t> _parents;                              ///< By plan: the plan defining it.
        uint32_t _plan = 0;                                          ///< The plan being walked.
        std::vector<std::optional<ContextSlotAccess>> _functions {}; ///< Its core function slots.
        std::vector<ContextExports> _instances {};                   ///< Its core instance slots.
    };

} // namespace

std::vector<std::vector<isoline::runtime::ContextSlotImport>> contextSlotImportsOf(
    validate::ValidatedComponent const& validated, ComponentPlans const& plans)
{
    return Analysis { validated, plans }.run();
}

} // namespace isoline::component::runtime
