// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/concurrency/Profile.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

#include <isoline/component/types/TypeArena.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::concurrency
{

namespace
{

    /// Where the value of a function or instance slot comes from, as far as one scope can tell.
    enum class OriginKind : uint8_t
    {
        Defined,  ///< Lifted in the component: its own definitions say what crossing it needs.
        Import,   ///< An import of the root, or a part of one: its host function decides.
        Untraced, ///< Something else, which may pass any import on.
    };

    /// The origin of one slot.
    struct Origin
    {
        OriginKind kind = OriginKind::Untraced; ///< Where it comes from.
        uint32_t import = 0;                    ///< For Import: the root import's index.
    };

    /// Whether @p canon is called `async`: an `async` option, or a set `async` immediate.
    [[nodiscard]] bool isCalledAsync(binary::CanonDefinition const& canon) noexcept
    {
        return std::ranges::contains(
                   canon.options, binary::CanonOptionKind::Async, &binary::CanonOption::kind)
               || binary::storedImmediate(canon, binary::Immediate::Async).value_or(0) != 0;
    }

    /// The demand of every component scope of a validated component, built definition by definition.
    class DemandWalk
    {
      public:
        /// @param validated The component.
        explicit DemandWalk(validate::ValidatedComponent const& validated): _validated { validated } {}

        /// Walks every component scope.
        /// @return The demand.
        [[nodiscard]] ConcurrencyDemand walk()
        {
            for (auto const [scope, component]: core::views::enumerate(_validated.pool.components))
            {
                if (component.kind != binary::ScopeKind::Component)
                    continue;
                _scope = static_cast<uint32_t>(scope);
                _functions.clear();
                _instances.clear();
                for (auto const& definition: component.definitions)
                    std::visit([&](auto const& alternative) { define(alternative); }, definition);
            }
            return std::move(_demand);
        }

      private:
        [[nodiscard]] bool isRoot() const noexcept { return _scope == 0; }

        /// The origins of a sort's slots, for the two sorts the walk traces.
        [[nodiscard]] std::vector<Origin>* originsOf(binary::Sort sort) noexcept
        {
            switch (sort)
            {
                case binary::Sort::Func: return &_functions;
                case binary::Sort::Instance: return &_instances;
                default: return nullptr;
            }
        }

        /// Adds a slot of @p sort with @p origin, if the walk traces the sort.
        void push(binary::Sort sort, Origin origin)
        {
            if (auto* origins = originsOf(sort))
                origins->push_back(origin);
        }

        /// Raises what the lowerings of a function of @p origin need to @p lowering.
        void lowered(Origin origin, ImportLowering lowering)
        {
            if (origin.kind == OriginKind::Defined)
                return;
            Require(origin.kind == OriginKind::Untraced || origin.import < _demand.imports.size());
            auto& recorded =
                origin.kind == OriginKind::Import ? _demand.imports[origin.import] : _demand.untraced;
            recorded = std::max(recorded, lowering);
        }

        void need(ConcurrencyProfile profile) noexcept
        {
            _demand.definitions = std::max(_demand.definitions, profile);
        }

        [[nodiscard]] types::FunctionTypeInfo const& functionType(uint32_t slot) const
        {
            auto const& functions = _validated.scopes[_scope].functions;
            Require(slot < functions.size());
            return _validated.types[functions[slot]];
        }

        void define(binary::ImportDefinition const& import)
        {
            auto origin = Origin {};
            if (isRoot())
            {
                origin = Origin { .kind = OriginKind::Import,
                                  .import = static_cast<uint32_t>(_demand.imports.size()) };
                _demand.imports.push_back(ImportLowering::NotLowered);
            }
            push(import.type.sort, origin);
        }

        void define(binary::AliasDefinition const& alias)
        {
            if (originsOf(alias.sort) == nullptr)
                return;
            // Only an export alias names a function or an instance: an outer alias names a type, a module
            // or a component. A part of an imported instance is that import's.
            Require(alias.target == binary::AliasTarget::Export && alias.instance < _instances.size());
            push(alias.sort, _instances[alias.instance]);
        }

        void define(binary::InstanceDefinition const&) { push(binary::Sort::Instance, Origin {}); }

        void define(binary::ExportDefinition const& definition)
        {
            auto* origins = originsOf(definition.item.sort);
            if (origins == nullptr)
                return;
            Require(definition.item.index < origins->size());
            origins->push_back((*origins)[definition.item.index]);
        }

        void define(binary::CanonDefinition const& canon)
        {
            switch (canon.builtin)
            {
                case binary::CanonBuiltin::Lift: lift(canon); return;
                case binary::CanonBuiltin::Lower: lower(canon); return;
                default:
                    need(builtinProfile(canon.builtin,
                                        isCalledAsync(canon) ? BuiltinCall::Asynchronous
                                                             : BuiltinCall::Synchronous));
                    return;
            }
        }

        /// A lift: `async` with a callback runs on its caller's stack, without one on a fiber; a
        /// synchronous lift of an async type needs the concurrency runtime for its caller's task.
        void lift(binary::CanonDefinition const& canon)
        {
            auto const slot = static_cast<uint32_t>(_functions.size());
            _functions.push_back(Origin { .kind = OriginKind::Defined, .import = 0 });
            auto const hasCallback = std::ranges::contains(
                canon.options, binary::CanonOptionKind::Callback, &binary::CanonOption::kind);
            if (isCalledAsync(canon))
                need(hasCallback ? ConcurrencyProfile::Stackless : ConcurrencyProfile::Stackful);
            else if (functionType(slot).asyncness == binary::Asyncness::Async)
                need(ConcurrencyProfile::Stackless);
        }

        /// A lower: a synchronous one of an async type waits inside core code; the lowering is recorded
        /// against the function's origin, for the host function its import resolves to.
        void lower(binary::CanonDefinition const& canon)
        {
            Require(!canon.immediates.empty() && canon.immediates[0] < _functions.size());
            auto const function = canon.immediates[0];
            auto const isAsync = isCalledAsync(canon);
            if (isAsync)
                need(ConcurrencyProfile::Stackless);
            else if (functionType(function).asyncness == binary::Asyncness::Async)
                need(ConcurrencyProfile::Stackful);
            lowered(_functions[function],
                    isAsync ? ImportLowering::Asynchronous : ImportLowering::Synchronous);
        }

        // Every other definition adds no function or instance slot.
        template <typename Other>
        void define(Other const&) noexcept
        {
        }

        validate::ValidatedComponent const& _validated;
        uint32_t _scope = 0;
        std::vector<Origin> _functions {};
        std::vector<Origin> _instances {};
        ConcurrencyDemand _demand {};
    };

} // namespace

BlockingRow const& blockingRow(binary::CanonBuiltin builtin) noexcept
{
    ISOLINE_PRECONDITION(builtin >= FirstBlockingBuiltin);
    return BlockingTable[static_cast<std::size_t>(builtin) - static_cast<std::size_t>(FirstBlockingBuiltin)];
}

ConcurrencyDemand demandOf(validate::ValidatedComponent const& validated)
{
    return DemandWalk { validated }.walk();
}

ConcurrencyProfile profileOf(ConcurrencyDemand const& demand,
                             std::span<ImportConcurrency const> resolvedImports) noexcept
{
    ISOLINE_PRECONDITION(resolvedImports.size() == demand.imports.size());
    auto profile = demand.definitions;
    auto const raise = [&](ConcurrencyProfile needed) {
        profile = std::max(profile, needed);
    };
    for (auto const [index, resolved]: core::views::enumerate(resolvedImports))
    {
        if (resolved == ImportConcurrency::Synchronous)
            continue;
        // An asynchronous host function needs the concurrency runtime however it is called, and a fiber
        // when a synchronous lowering waits for it, which an untraced one may.
        raise(ConcurrencyProfile::Stackless);
        if (demand.imports[index] == ImportLowering::Synchronous
            || demand.untraced == ImportLowering::Synchronous)
            raise(ConcurrencyProfile::Stackful);
    }
    return profile;
}

ConcurrencyProfile profileOf(validate::ValidatedComponent const& validated,
                             std::span<ImportConcurrency const> resolvedImports)
{
    return profileOf(demandOf(validated), resolvedImports);
}

} // namespace isoline::component::concurrency
