// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/Forwarding.hpp>

#include <core/Overloaded.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/runtime/ComponentPlan.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/Forwarders.hpp>

namespace isoline::component::runtime
{

namespace
{
    using isoline::binary::ExternKind;
    using CoreModule = isoline::binary::Module;

    /// One row of SortsOfKinds: a core extern kind and the sorts a plan names its entities by.
    struct KindSorts
    {
        ExternKind kind;
        binary::Sort sort;         ///< The sort of its slots (AliasSlot::sort).
        binary::CoreSort coreSort; ///< The sort a synthesized core instance exports it as.
    };

    /// The kinds whose entities a forwarded import follows: the function, and the table it calls through.
    constexpr auto SortsOfKinds = std::to_array<KindSorts>({
        { .kind = ExternKind::Func, .sort = binary::Sort::CoreFunc, .coreSort = binary::CoreSort::Func },
        { .kind = ExternKind::Table, .sort = binary::Sort::CoreTable, .coreSort = binary::CoreSort::Table },
    });

    /// The row of SortsOfKinds whose @p Field is @p value; none for a kind or sort it does not follow.
    template <auto Field, typename T>
    [[nodiscard]] KindSorts const* followed(T value) noexcept
    {
        auto const row = std::ranges::find(SortsOfKinds, value, Field);
        return row == SortsOfKinds.end() ? nullptr : &*row;
    }

    /// An entity a core instance defines: the instance's slot, and the entity's index in its module.
    struct Origin
    {
        uint32_t instance = 0;
        uint32_t index = 0;

        auto operator<=>(Origin const&) const = default;
    };

    /// No core instance: the instance an instance of unknown code is charged to (Taints::all()), as it
    /// spares no table.
    constexpr auto NoInstance = std::numeric_limits<uint32_t>::max();

    /// A function or table a synthesized core instance exports, and where it is defined: none when the plan
    /// cannot tell.
    struct ExportOrigin
    {
        std::string_view name;
        ExternKind kind = ExternKind::Func;
        std::optional<Origin> origin;
    };

    /// The work of a component's forwarding, and the steps it may take (PlannedForwarding::steps).
    class Work
    {
      public:
        explicit Work(uint64_t budget) noexcept: _budget { budget } {}

        void charge(uint64_t steps) noexcept { _steps += steps; }

        /// Charges a search of @p count sorted entries for @p name.
        void chargeSearch(std::string_view name, std::size_t count) noexcept
        {
            charge(1 + ((name.size() / 64) * std::bit_width(count)));
        }

        [[nodiscard]] bool isExhausted() const noexcept { return _steps > _budget; }
        [[nodiscard]] uint64_t steps() const noexcept { return _steps; }

      private:
        uint64_t _budget;
        uint64_t _steps = 0;
    };

    /// What the forwarding reads of one core module, gathered once whatever instantiates it.
    struct ModuleFacts
    {
        std::vector<uint32_t> functionImports; ///< Its function imports, as indices into Module::imports.
        std::vector<uint32_t> tableImports;    ///< Its table imports, as indices into Module::imports.
        std::vector<isoline::binary::Export const*> exports; ///< Its function and table exports, by name.
        std::vector<uint32_t> exportedTables;                ///< The tables it exports, ascending.
        std::optional<std::vector<uint32_t>> writtenTables;  ///< runtime::writtenTables(), once asked for.
        /// runtime::forwarderOf(), by code index, once asked for.
        std::map<uint32_t, std::optional<isoline::runtime::Forwarder>> forwarders;
    };

    /// The component's core modules and their facts, each gathered on first use and charged once.
    class Modules
    {
      public:
        Modules(std::span<CoreModule const* const> modules, Work& work):
            _modules { modules }, _facts(modules.size()), _work { work }
        {
        }

        [[nodiscard]] CoreModule const& module(uint32_t ordinal) const noexcept
        {
            ISOLINE_PRECONDITION(ordinal < _modules.size() && _modules[ordinal] != nullptr);
            return *_modules[ordinal];
        }

        [[nodiscard]] ModuleFacts& facts(uint32_t ordinal)
        {
            auto& facts = _facts.at(ordinal);
            if (!facts)
                facts = gather(module(ordinal));
            return *facts;
        }

        /// Whether code of module @p ordinal writes its table @p table.
        [[nodiscard]] bool writes(uint32_t ordinal, uint32_t table)
        {
            auto& facts = this->facts(ordinal);
            if (!facts.writtenTables)
            {
                for (auto const& function: module(ordinal).code)
                    _work.charge(function.body.size());
                facts.writtenTables = isoline::runtime::writtenTables(module(ordinal));
            }
            return std::ranges::binary_search(*facts.writtenTables, table);
        }

        /// The forwarder function @p codeIndex of module @p ordinal is, if it is one.
        [[nodiscard]] std::optional<isoline::runtime::Forwarder> forwarder(uint32_t ordinal,
                                                                           uint32_t codeIndex)
        {
            auto& forwarders = facts(ordinal).forwarders;
            if (auto const known = forwarders.find(codeIndex); known != forwarders.end())
                return known->second;
            _work.charge(1 + module(ordinal).code.at(codeIndex).body.size());
            auto const forwarder = isoline::runtime::forwarderOf(module(ordinal), codeIndex);
            forwarders.emplace(codeIndex, forwarder);
            return forwarder;
        }

      private:
        [[nodiscard]] ModuleFacts gather(CoreModule const& module)
        {
            _work.charge(module.imports.size() + module.exports.size());
            auto facts = ModuleFacts {};
            for (auto const [index, import]: core::views::enumerate(module.imports))
            {
                if (import.kind == ExternKind::Func)
                    facts.functionImports.push_back(static_cast<uint32_t>(index));
                else if (import.kind == ExternKind::Table)
                    facts.tableImports.push_back(static_cast<uint32_t>(index));
            }
            for (auto const& entry: module.exports)
            {
                if (followed<&KindSorts::kind>(entry.kind) != nullptr)
                    facts.exports.push_back(&entry);
                if (entry.kind == ExternKind::Table)
                    facts.exportedTables.push_back(entry.index);
            }
            std::ranges::sort(facts.exports, {}, &isoline::binary::Export::name);
            std::ranges::sort(facts.exportedTables);
            return facts;
        }

        std::span<CoreModule const* const> _modules;
        std::vector<std::optional<ModuleFacts>> _facts; ///< By ordinal.
        Work& _work;
    };

    /// The tables a plan's instances other than their owner may change: each one named, and every table
    /// but those of at most one instance.
    class Taints
    {
      public:
        void one(Origin table) { _tables.push_back(table); }

        /// Every table, but those @p by defines (NoInstance: every table).
        void all(uint32_t by) noexcept
        {
            if (!_allBy)
                _allBy = by;
            else if (*_allBy != by)
                _allBy = NoInstance;
        }

        /// Sorts the named tables, before isTainted() asks.
        void seal(Work& work)
        {
            work.charge(_tables.size());
            std::ranges::sort(_tables);
        }

        [[nodiscard]] bool isTainted(Origin table) const noexcept
        {
            return (_allBy && *_allBy != table.instance) || std::ranges::binary_search(_tables, table);
        }

      private:
        std::vector<Origin> _tables;
        std::optional<uint32_t> _allBy; ///< Who tainted every table, NoInstance for more than one.
    };

    /// Whose code a core instance runs, as far as a plan knows.
    enum class InstanceCode : uint8_t
    {
        Unknown,     ///< An instance imported or aliased, or of a core module the plan does not define.
        Module,      ///< An instance of a core module the plan defines.
        Synthesized, ///< A synthesized instance: no code, only the entities it gathers.
    };

    /// What a plan's forwarding knows of one core instance slot.
    struct Instance
    {
        InstanceCode code = InstanceCode::Unknown;
        std::optional<uint32_t> ordinal; ///< Its module's, for InstanceCode::Module; none otherwise.
        /// A synthesized instance's function and table exports, by name. An instance of a module has none of
        /// its own: its exports are its module's (ModuleFacts::exports), resolved through the origins below,
        /// so what the proof holds grows with the instances plus the exports, never with their product.
        std::vector<ExportOrigin> exports;
        std::vector<std::optional<Origin>> functions; ///< Each function it imports, where it is defined.
        std::vector<std::optional<Origin>> tables;    ///< Each table it imports, where it is defined.
    };

    /// A function import a forwarder fills, and the table the forwarder calls through.
    struct Candidate
    {
        ForwardedImport import;
        Origin table;
    };

    /// The forwarding of one plan: one pass over its steps, then one over its candidates.
    class PlanForwarding
    {
      public:
        PlanForwarding(ComponentPlan const& plan, Modules& modules, Work& work):
            _plan { plan },
            _modules { modules },
            _work { work },
            _moduleSlots(plan.slots[binary::Sort::CoreModule]),
            _instances(plan.slots[binary::Sort::CoreInstance])
        {
            _work.charge(_moduleSlots.size() + _instances.size());
            for (auto const [index, row]: core::views::enumerate(SortsOfKinds))
            {
                _aliases.at(index).resize(plan.slots[row.sort]);
                _work.charge(_aliases.at(index).size());
            }
        }

        /// The forwarded imports, in slot order of their core instances, then import order; none when the
        /// work ran out.
        [[nodiscard]] std::optional<std::vector<ForwardedImport>> imports()
        {
            for (auto const& step: _plan.steps)
            {
                std::visit(
                    core::Overloaded {
                        [this](DefineCoreModule const& define) {
                            _moduleSlots.at(define.slot) = define.ordinal;
                        },
                        [this](InstantiateCore const& instantiate) { this->instantiate(instantiate); },
                        [this](SynthesizeCoreInstance const& synthesize) { this->synthesize(synthesize); },
                        [this](AliasSlot const& alias) { this->alias(alias); },
                        [](auto const&) {},
                    },
                    step);
                if (_work.isExhausted())
                    return std::nullopt;
            }
            for (auto const leaked: _leaked)
                taintExports(leaked);
            _taints.seal(_work);
            auto found = std::vector<ForwardedImport> {};
            for (auto const& candidate: _candidates)
            {
                _work.charge(1);
                if (isSealed(candidate.table))
                    found.push_back(candidate.import);
            }
            if (_work.isExhausted())
                return std::nullopt;
            return found;
        }

      private:
        /// Where the entity of @p kind core instance @p instance exports as @p name is defined.
        [[nodiscard]] std::optional<Origin> exported(uint32_t instance,
                                                     std::string_view name,
                                                     ExternKind kind)
        {
            auto const& source = _instances.at(instance);
            if (source.code == InstanceCode::Module)
            {
                auto const& exports = _modules.facts(*source.ordinal).exports;
                _work.chargeSearch(name, exports.size());
                auto const found = std::ranges::lower_bound(
                    exports, name, {}, [](isoline::binary::Export const* entry) -> std::string_view {
                        return entry->name;
                    });
                if (found == exports.end() || (*found)->name != name || (*found)->kind != kind)
                    return std::nullopt; // uncovered(validated-export)
                return originOf(instance, (*found)->kind, (*found)->index);
            }
            auto const& exports = source.exports;
            _work.chargeSearch(name, exports.size());
            auto const found = std::ranges::lower_bound(exports, name, {}, &ExportOrigin::name);
            if (found == exports.end() || found->name != name || found->kind != kind)
                return std::nullopt;
            return found->origin;
        }

        void instantiate(InstantiateCore const& step)
        {
            auto& instance = _instances.at(step.slot);
            _work.charge(step.arguments.size());
            auto const ordinal = _moduleSlots.at(step.module);
            if (!ordinal)
            {
                // Unknown code: whatever its arguments export, it may write or export again.
                for (auto const& argument: step.arguments)
                    _leaked.push_back(argument.coreInstance);
                return;
            }
            instance.code = InstanceCode::Module;
            instance.ordinal = ordinal;
            // The arguments by name, so each import finds its own in O(log n) (ComponentStore's run()).
            auto arguments = std::vector<std::pair<std::string_view, uint32_t>> {};
            arguments.reserve(step.arguments.size());
            for (auto const& argument: step.arguments)
                arguments.emplace_back(argument.name, argument.coreInstance);
            std::ranges::sort(arguments);
            auto const& module = _modules.module(*ordinal);
            auto const& facts = _modules.facts(*ordinal);
            auto const importOrigin = [&](uint32_t importIndex, ExternKind kind) -> std::optional<Origin> {
                auto const& import = module.imports[importIndex];
                auto const moduleName = isoline::binary::importModuleOf(module, import);
                _work.chargeSearch(moduleName, arguments.size());
                auto const argument = std::ranges::lower_bound(
                    arguments, moduleName, {}, &std::pair<std::string_view, uint32_t>::first);
                if (argument == arguments.end() || argument->first != moduleName)
                    return std::nullopt; // uncovered(validated)
                return exported(argument->second, import.name, kind);
            };
            auto functions = std::vector<std::optional<Origin>> {};
            functions.reserve(facts.functionImports.size());
            for (auto const importIndex: facts.functionImports)
                functions.push_back(importOrigin(importIndex, ExternKind::Func));
            instance.tables.reserve(facts.tableImports.size());
            for (auto const importIndex: facts.tableImports)
                instance.tables.push_back(importOrigin(importIndex, ExternKind::Table));
            taintImportedTables(step.slot);
            for (auto const [function, origin]: core::views::enumerate(functions))
                if (origin)
                    propose(step.slot, static_cast<uint32_t>(function), *origin);
            instance.functions = std::move(functions);
        }

        /// Where the entity of @p kind with index @p index in the module of instance @p slot is defined: an
        /// import's origin, or the instance itself.
        [[nodiscard]] std::optional<Origin> originOf(uint32_t slot, ExternKind kind, uint32_t index) const
        {
            auto const& instance = _instances.at(slot);
            auto const& imported = kind == ExternKind::Func ? instance.functions : instance.tables;
            if (index < imported.size())
                return imported[index];
            return Origin { .instance = slot, .index = index };
        }

        /// Taints each table instance @p slot imports that its module writes or exports: one it cannot name,
        /// every table but its own.
        void taintImportedTables(uint32_t slot)
        {
            auto const& instance = _instances.at(slot);
            auto const& facts = _modules.facts(*instance.ordinal);
            for (auto const [index, origin]: core::views::enumerate(instance.tables))
            {
                auto const table = static_cast<uint32_t>(index);
                if (!std::ranges::binary_search(facts.exportedTables, table)
                    && !_modules.writes(*instance.ordinal, table))
                    continue;
                if (origin)
                    _taints.one(*origin);
                else
                    _taints.all(slot);
            }
        }

        /// Records function import @p function of instance @p slot, filled from @p callee, when the callee is
        /// a forwarder whose table the plan can name.
        void propose(uint32_t slot, uint32_t function, Origin callee)
        {
            // An origin is always an instance of a module the plan defines.
            auto const& owner = _instances.at(callee.instance);
            auto const& facts = _modules.facts(*owner.ordinal);
            auto const imported = static_cast<uint32_t>(facts.functionImports.size());
            auto const forwarder = _modules.forwarder(*owner.ordinal, callee.index - imported);
            if (!forwarder)
                return;
            auto const table = originOf(callee.instance, ExternKind::Table, forwarder->table);
            if (table)
                _candidates.push_back(
                    Candidate { .import = { .coreInstance = slot, .function = function }, .table = *table });
        }

        void synthesize(SynthesizeCoreInstance const& step)
        {
            auto& instance = _instances.at(step.slot);
            instance.code = InstanceCode::Synthesized;
            _work.charge(step.exports.size());
            for (auto const& entry: step.exports)
                if (auto const* const row = followed<&KindSorts::coreSort>(entry.sort))
                    instance.exports.push_back(ExportOrigin {
                        .name = entry.name, .kind = row->kind, .origin = aliasOrigin(*row, entry.slot) });
            std::ranges::sort(instance.exports, {}, &ExportOrigin::name);
        }

        void alias(AliasSlot const& step)
        {
            auto const* const source = std::get_if<CoreInstanceExport>(&step.source);
            auto const* const row = followed<&KindSorts::sort>(step.sort);
            if (source == nullptr || row == nullptr)
                return;
            auto const index = static_cast<std::size_t>(row - SortsOfKinds.data());
            _aliases[index].at(step.slot) = exported(source->coreInstance, source->name, row->kind);
        }

        /// Where the slot @p slot of @p row's sort is defined, when it aliases a core instance's export.
        [[nodiscard]] std::optional<Origin> aliasOrigin(KindSorts const& row, uint32_t slot) const
        {
            auto const index = static_cast<std::size_t>(&row - SortsOfKinds.data());
            return _aliases[index].at(slot);
        }

        /// Taints the tables instance @p slot exports, which code the plan does not know received: each it
        /// names, and every table when it cannot name one.
        void taintExports(uint32_t slot)
        {
            auto const& instance = _instances.at(slot);
            if (instance.code == InstanceCode::Unknown)
            {
                _taints.all(NoInstance);
                return;
            }
            if (instance.code == InstanceCode::Module)
            {
                auto const& tables = _modules.facts(*instance.ordinal).exportedTables;
                _work.charge(tables.size());
                for (auto const table: tables)
                    taintTable(originOf(slot, ExternKind::Table, table));
                return;
            }
            _work.charge(instance.exports.size());
            for (auto const& entry: instance.exports)
                if (entry.kind == ExternKind::Table)
                    taintTable(entry.origin);
        }

        /// Taints the table defined at @p origin, every table when the plan cannot name it.
        void taintTable(std::optional<Origin> origin)
        {
            if (origin)
                _taints.one(*origin);
            else
                _taints.all(NoInstance);
        }

        /// Whether no core code can change @p table once the plan has run: its module writes it with no
        /// instruction, and no other instance may.
        [[nodiscard]] bool isSealed(Origin table)
        {
            auto const& owner = _instances.at(table.instance);
            return !_taints.isTainted(table) && !_modules.writes(*owner.ordinal, table.index);
        }

        ComponentPlan const& _plan;
        Modules& _modules;
        Work& _work;
        std::vector<std::optional<uint32_t>> _moduleSlots; ///< Core module slot -> ordinal.
        std::vector<Instance> _instances;                  ///< By core instance slot.
        std::array<std::vector<std::optional<Origin>>, SortsOfKinds.size()> _aliases; ///< Per row, by slot.
        std::vector<uint32_t> _leaked;      ///< Instances handed to modules of unknown code.
        std::vector<Candidate> _candidates; ///< In slot order, then import order.
        Taints _taints;
    };
} // namespace

PlannedForwarding planForwarding(ComponentPlans const& plans,
                                 std::span<isoline::binary::Module const* const> modules,
                                 uint64_t budget)
{
    auto work = Work { budget };
    auto catalog = Modules { modules, work };
    auto forwarding = PlannedForwarding {};
    forwarding.imports.reserve(plans.plans.size());
    for (auto const& plan: plans.plans)
    {
        auto imports = PlanForwarding { plan, catalog, work }.imports();
        if (!imports)
        {
            // Out of work: forwarding is only ever a saving, so no plan forwards anything.
            forwarding.imports.assign(plans.plans.size(), {});
            forwarding.steps = work.steps();
            return forwarding;
        }
        forwarding.imports.push_back(std::move(*imports));
    }
    forwarding.steps = work.steps();
    return forwarding;
}

} // namespace isoline::component::runtime
