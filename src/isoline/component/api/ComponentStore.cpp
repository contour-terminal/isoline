// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/api/ComponentStore.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/StoreDetail.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/PassedValues.hpp>
#include <isoline/component/validate/Names.hpp>
#include <isoline/component/validate/Subtyping.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::api
{

using detail::checkArguments;
using detail::fromRuntime;
using detail::hold;
using detail::isBusyState;
using detail::pendingOr;
using detail::release;

namespace
{

    /// The text of a host failure's kind.
    [[nodiscard]] std::string_view hostFailureText(isoline::api::HostFailureKind kind) noexcept
    {
        switch (kind)
        {
            case isoline::api::HostFailureKind::Embedder: return "embedder failure";
            case isoline::api::HostFailureKind::ResultMismatch: return "results not of the function's type";
            case isoline::api::HostFailureKind::ArgumentMismatch: return "arguments not of their types";
            case isoline::api::HostFailureKind::LeafReentry:
                return "a call into the store with its budget lent";
        }
        return "host failure"; // uncovered(exhaustive-switch)
    }

    [[nodiscard]] ComponentCallError argumentMismatch(canonical::ValueErrorCode code,
                                                      std::string path,
                                                      std::string detail)
    {
        return callError(
            ComponentCallFailure::ArgumentMismatch,
            canonical::ValueError { .code = code, .path = std::move(path), .detail = std::move(detail) });
    }

    /// Process-unique store serials, as TypeArena ids are: never reused, so a handle of a store gone
    /// never matches a store made later.
    [[nodiscard]] uint64_t nextSerial() noexcept
    {
        static auto next = std::atomic<uint64_t> { 1 };
        return next.fetch_add(1, std::memory_order_relaxed);
    }

    using HostOwnKey = std::pair<uint32_t, uint64_t>;

    /// Makes the live-bytes budget hold HostOwnEntryBytes per entry of the host's owns table: it charges
    /// what entries were added, refusing when the budget is full, and releases what entries were removed.
    [[nodiscard]] bool settleEntryCharge(StoreState& state, std::size_t entries) noexcept
    {
        auto& budget = *state.runtime.liveBytes();
        if (entries < state.chargedEntries)
            budget.release((state.chargedEntries - entries) * HostOwnEntryBytes);
        else if (entries > state.chargedEntries
                 && !budget.charge((entries - state.chargedEntries) * HostOwnEntryBytes))
            return false;
        state.chargedEntries = entries;
        return true;
    }

    /// Counts @p owns in the store's table, past any cap.
    void holdUnchecked(StoreState& state, std::span<ResourceValue const> owns)
    {
        for (auto const& own: owns)
            ++state.hostOwns[HostOwnKey { own.type.value, own.rep }];
        state.hostOwnCount += owns.size();
    }

    /// The runtime's view of a linker's host function in one store.
    class LinkedFunction final: public runtime::IHostCallee, public runtime::IDirectHostCallee
    {
      public:
        LinkedFunction(StoreState& state,
                       std::shared_ptr<IHostComponentFunction> function,
                       std::optional<uint64_t> maxCallBytes,
                       HostContextPermit permit) noexcept:
            _permit { permit },
            _state { &state },
            _function { std::move(function) },
            _direct { _function->direct() },
            _maxCallBytes { maxCallBytes }
        {
        }

        [[nodiscard]] std::optional<uint64_t> maxArgumentBytes() const noexcept override
        {
            return _maxCallBytes;
        }

        [[nodiscard]] std::expected<void, isoline::api::HostFailure> call(
            runtime::ComponentStore&,
            canonical::Values const& args,
            canonical::ValueBuilder& results) noexcept override
        {
            // The store's ComponentStore cannot move while a call runs on a thread (checked there); it can
            // while a call is blocked on a fiber, so context.store() names where the store is now. The owns
            // lifted into the arguments left the guest's table: the host holds them (R12).
            if (auto held = detail::holdArguments(*_state, args); !held)
                return held;
            auto context = HostComponentContext { *_state, _permit };
            return _function->call(context, args, results);
        }

        void argumentEndsSettled(runtime::ComponentStore&,
                                 std::span<canonical::EndValue const> unreturned) noexcept override
        {
            // The ends the function was passed are held until its call settled: it may adopt one until then.
            detail::dropUnclaimed(*_state, unreturned);
        }

        [[nodiscard]] runtime::IDirectHostCallee* directFor(
            types::TypeArena const& arena, types::FunctionTypeInfo const& type) noexcept override
        {
            return _direct != nullptr && _direct->takes(arena, type) ? this : nullptr;
        }

        [[nodiscard]] std::expected<void, runtime::CallError> call(
            runtime::DirectHostCall& call) noexcept override
        {
            // directFor() gave this route only for a function that has one.
            auto context = HostComponentContext { *_state, _permit };
            return _direct->call(context, call);
        }

        [[nodiscard]] std::expected<void, isoline::api::HostFailure> checkResults(
            runtime::ComponentStore&, canonical::Values const& results) noexcept override
        {
            return detail::releaseResults(*_state, results);
        }

      private:
        HostContextPermit _permit; ///< What lets it make its calls' contexts from the state.
        StoreState* _state;
        std::shared_ptr<IHostComponentFunction> _function;
        /// The function's direct route (IHostComponentFunction::direct()), asked once; null for none.
        IDirectHostComponentFunction* _direct;
        std::optional<uint64_t> _maxCallBytes; ///< Its FunctionTypeSpec::maxCallBytes.
    };

    /// Whether the borrow @p value the host passes names a live resource: one of a host-implemented type (its
    /// representation is the host's business), or of a guest-implemented one while the host holds an own of
    /// it. A borrow kept past its own's drop, or one built by hand, would hand the guest a representation it
    /// freed. The host is never lent a borrow of a guest-implemented type: a host function's types name only
    /// the linker's resources, which a store binds to host-implemented types.
    [[nodiscard]] bool isLiveBorrow(StoreState const& state,
                                    runtime::ComponentStore& store,
                                    ResourceValue const& value)
    {
        return std::holds_alternative<runtime::HostImplementor>(store.resources().types()[value.type])
               || hostHoldsIn(state, value) > 0;
    }

    /// Whether every handle of @p args is of the runtime resource type its type names in @p side: what
    /// lowering would trap on (WrongResource) otherwise; and every borrow of a guest-implemented type
    /// alive (isLiveBorrow()). Values whose types hold no handle are skipped.
    [[nodiscard]] std::expected<void, ComponentCallError> checkHandles(StoreState const& state,
                                                                       runtime::ComponentStore& store,
                                                                       runtime::InstanceSide const& side,
                                                                       canonical::Values const& args)
    {
        auto const& arena = *side.arena;
        auto pending = std::vector<std::pair<std::size_t, canonical::ValueView>> {};
        for (auto const root: std::views::iota(std::size_t { 0 }, args.rootCount()))
            pending.emplace_back(root, args.root(root));
        while (!pending.empty())
        {
            auto const [root, view] = pending.back();
            pending.pop_back();
            auto const& type = arena[view.type()];
            if (type.handles == types::HandleContent::None)
                continue;
            if (type.kind == types::ValueKind::Own || type.kind == types::ValueKind::Borrow)
            {
                auto const value = view.resource();
                auto const expected = (*side.bindings)[*type.resource];
                if (!store.resources().types().contains(value.type) || value.type != expected)
                    return std::unexpected { argumentMismatch(
                        canonical::ValueErrorCode::TypeMismatch,
                        std::format("[{}]", root),
                        std::format("a handle of resource type {}, where {} is expected",
                                    value.type.value,
                                    expected.value)) };
                if (type.kind == types::ValueKind::Borrow && !isLiveBorrow(state, store, value))
                    return std::unexpected { argumentMismatch(
                        canonical::ValueErrorCode::TypeMismatch,
                        std::format("[{}]", root),
                        std::format("a borrow of resource {} of type {}, which the host holds no own of",
                                    value.rep,
                                    value.type.value)) };
                continue;
            }
            for (auto const child: view.children())
                pending.emplace_back(root, child);
        }
        return {};
    }

    /// Finds the entry of @p exports that @p name asks for: the one of that exact name, else the one of the
    /// highest compatible version of the interface (validate::highestCompatibleName()), as Linker matches an
    /// import with its definition.
    /// @param exports The exports, a range of entries whose names @p nameOf reads.
    /// @param name An export name, one segment of a path.
    /// @param nameOf Reads an entry's name as a std::string_view into the entry.
    /// @return The entry; the range's end when there is none.
    template <std::ranges::forward_range Exports, typename NameOf>
    [[nodiscard]] auto findExport(Exports const& exports, std::string_view name, NameOf nameOf)
    {
        auto const exact = std::ranges::find(exports, name, nameOf);
        if (exact != std::ranges::end(exports))
            return exact;
        auto names = std::vector<std::string_view> {};
        std::ranges::transform(exports, std::back_inserter(names), nameOf);
        auto const compatible = validate::highestCompatibleName(name, names, ComponentFeatureSet::wasi03());
        return compatible ? std::ranges::find(exports, *compatible, nameOf) : exact;
    }

    /// The type of the function a component exports at @p path (ComponentInstance::function()'s paths),
    /// in its arena: what a host function it re-exports is called as.
    [[nodiscard]] types::FunctionTypeId exportedFunctionType(validate::ValidatedComponent const& validated,
                                                             std::string_view path)
    {
        auto const& arena = validated.types;
        Require(validated.typeId.has_value()); // an instance's component has its type
        auto const* exports = &arena[*validated.typeId].exports;
        auto type = std::optional<types::ExternType> {};
        for (auto const segment: std::views::split(path, PathSeparator))
        {
            if (type)
                exports = &arena[std::get<types::InstanceTypeId>(*type)].exports;
            auto const name = std::string_view { segment.begin(), segment.end() };
            auto const found =
                findExport(*exports, name, [](types::NamedExtern const& entry) -> std::string_view {
                    return entry.name.str();
                });
            Require(found != exports->end()); // the instance exports what its type does
            type = found->type;
        }
        return std::get<types::FunctionTypeId>(*type);
    }

    /// The ends among @p values the host does not hold yet: what holding them adds to its count.
    [[nodiscard]] std::size_t unheldEnds(StoreState& state, canonical::Values const& values) noexcept
    {
        auto& ends = state.runtime.ends();
        return static_cast<std::size_t>(
            std::ranges::count_if(values.ends(), [&ends](canonical::EndValue end) {
                auto const* const found = ends.find(end);
                return found != nullptr && !found->hostHold().has_value();
            }));
    }

    /// The host holds the ends among @p values for no handle (hold 0): one it held already, by a handle or
    /// not, is held for none now, so that no handle made before it reached a guest claims it afterwards.
    void holdEnds(StoreState& state, canonical::Values const& values) noexcept
    {
        auto& ends = state.runtime.ends();
        for (auto const end: values.ends())
            if (auto* const found = ends.find(end); found != nullptr)
                found->holdForHost(0);
    }

    /// The host holds @p owns now, and @p ends more ends beside them: each own is counted in the store's
    /// table, within maxHostOwns (with the ends) and the live-bytes budget, or none is.
    [[nodiscard]] std::expected<void, canonical::Trap> holdBeside(StoreState& state,
                                                                  std::span<ResourceValue const> owns,
                                                                  std::size_t ends)
    {
        if (state.hostOwnCount + state.runtime.ends().hostHeld() + owns.size() + ends
            > state.limits.maxHostOwns)
            return std::unexpected { canonical::trapOf(canonical::TrapCode::HostOwns,
                                                       state.limits.maxHostOwns) };
        auto fresh = std::set<HostOwnKey> {};
        for (auto const& own: owns)
            if (auto const key = HostOwnKey { own.type.value, own.rep }; !state.hostOwns.contains(key))
                fresh.insert(key);
        if (!settleEntryCharge(state, std::max(state.chargedEntries, state.hostOwns.size() + fresh.size())))
            return std::unexpected { canonical::trapOf(canonical::TrapCode::LiveValueBytes,
                                                       state.runtime.liveBytes()->limit()) };
        holdUnchecked(state, owns);
        return {};
    }
} // namespace

namespace detail
{

    /// The call error a runtime call failed with: a trap (Interrupted for the interrupter, R13) or a host
    /// failure.
    ComponentCallError fromRuntime(runtime::CallError error)
    {
        return std::visit(core::Overloaded {
                              [](canonical::Trap trap) {
                                  auto const failure = trap.code == canonical::TrapCode::Interrupted
                                                           ? ComponentCallFailure::Interrupted
                                                           : ComponentCallFailure::Trap;
                                  return callError(failure, std::move(trap));
                              },
                              [](isoline::api::HostFailure failure) {
                                  return callError(ComponentCallFailure::HostFailure, failure);
                              },
                          },
                          std::move(error));
    }

    /// The host holds @p owns now: each is counted in the store's table, within maxHostOwns and the
    /// live-bytes budget, or none is.
    [[nodiscard]] std::expected<void, canonical::Trap> hold(StoreState& state,
                                                            std::span<ResourceValue const> owns)
    {
        return holdBeside(state, owns, 0);
    }

    std::expected<void, canonical::Trap> holdResults(StoreState& state,
                                                     canonical::Values const& results,
                                                     types::HandleContent handles)
    {
        auto const ends = types::holds(handles, types::HandleContent::End) ? unheldEnds(state, results) : 0;
        if (types::holds(handles, types::HandleContent::Own))
        {
            if (auto held = holdBeside(state, runtime::ownsOf(results), ends); !held)
                return held;
        }
        else if (state.hostOwnCount + state.runtime.ends().hostHeld() + ends > state.limits.maxHostOwns)
            return std::unexpected { canonical::trapOf(canonical::TrapCode::HostOwns,
                                                       state.limits.maxHostOwns) };
        if (types::holds(handles, types::HandleContent::End))
            holdEnds(state, results);
        return {};
    }

    /// The host gives up @p owns: each must be held (as often as it occurs), else nothing is taken.
    [[nodiscard]] std::expected<void, canonical::ValueError> release(StoreState& state,
                                                                     std::span<ResourceValue const> owns)
    {
        auto wanted = std::map<HostOwnKey, uint32_t> {};
        for (auto const& own: owns)
            ++wanted[HostOwnKey { own.type.value, own.rep }];
        for (auto const& [key, count]: wanted)
            if (auto const held = state.hostOwns.find(key);
                held == state.hostOwns.end() || held->second < count)
                return std::unexpected { canonical::ValueError {
                    .code = canonical::ValueErrorCode::TypeMismatch,
                    .path = {},
                    .detail = std::format("an own of resource type {} rep {} the host does not hold",
                                          key.first,
                                          key.second) } };
        for (auto const& [key, count]: wanted)
        {
            auto const held = state.hostOwns.find(key);
            held->second -= count;
            if (held->second == 0)
                state.hostOwns.erase(held);
        }
        state.hostOwnCount -= owns.size();
        std::ignore = settleEntryCharge(state, state.hostOwns.size()); // a release never fails
        return {};
    }

    /// A HostFailure standing for the failure a host callee recorded in StoreState::pendingFailure.
    [[nodiscard]] isoline::api::HostFailure pendingMarker() noexcept
    {
        return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                           .code = 0,
                                           .mismatch = std::nullopt };
    }

    /// @p error, or the failure a host callee of the call recorded instead (StoreState::pendingFailure). A
    /// call that ends as the store unwinds leaves it alone: it is of the call whose failure locked the store
    /// down, which takes it once the unwind is done (D13).
    [[nodiscard]] ComponentCallError pendingOr(StoreState& state, ComponentCallError error)
    {
        if (!state.pendingFailure || state.runtime.scheduler().isUnwinding())
            return error;
        auto pending = std::move(*state.pendingFailure);
        state.pendingFailure.reset();
        return pending;
    }

    /// Whether @p args fit the parameters of @p type in @p side: its arena, one root per parameter, each of
    /// the parameter's type, every handle of its resource type.
    [[nodiscard]] std::expected<void, ComponentCallError> checkArguments(StoreState const& state,
                                                                         runtime::ComponentStore& store,
                                                                         ComponentLimits const& limits,
                                                                         runtime::InstanceSide const& side,
                                                                         types::FunctionTypeId type,
                                                                         canonical::Values const& args)
    {
        auto const& arena = *side.arena;
        auto const& params = arena[type].params;
        if (args.arena() != arena.id())
            return std::unexpected { argumentMismatch(
                canonical::ValueErrorCode::TypeMismatch, {}, "arguments built in another type arena") };
        if (args.rootCount() != params.size())
            return std::unexpected { argumentMismatch(
                canonical::ValueErrorCode::Unbalanced,
                {},
                std::format("expected {} arguments, given {}", params.size(), args.rootCount())) };
        for (auto const [index, param]: core::views::enumerate(params))
        {
            auto const given = args.root(index).type();
            if (given == param.second)
                continue;
            // Two definitions of one structure are two TypeIds; equality is structural.
            auto relation = validate::TypeRelation { arena, arena, validate::ResourceMapping {}, limits };
            if (auto equal = relation.isEqual(given, param.second); !equal)
                return std::unexpected { argumentMismatch(canonical::ValueErrorCode::TypeMismatch,
                                                          std::format("[{}]", index),
                                                          std::move(equal.error().message)) };
        }
        return checkHandles(state, store, side, args);
    }

    std::expected<void, isoline::api::HostFailure> holdArguments(StoreState& state,
                                                                 canonical::Values const& args)
    {
        auto const owns = runtime::ownsOf(args);
        if (auto held = hold(state, owns); !held)
        {
            // The owns left the guest's table and the host cannot hold them: the store destroys the host
            // resources among them as it locks down (D13), and the call fails ResourceExhausted.
            state.runtime.resources().adoptOrphans(owns);
            state.pendingFailure =
                callError(ComponentCallFailure::ResourceExhausted, std::move(held.error()));
            return std::unexpected { pendingMarker() };
        }
        // The ends lifted into the arguments left the guest's table too: the host holds them (P12 D11), to
        // adopt and pipe, hand on or close, within maxHostOwns, as the owns; each end is charged as it is
        // made. Past the cap, no one holds them: they are dropped, their writers told.
        if (state.hostOwnCount + state.runtime.ends().hostHeld() + unheldEnds(state, args)
            > state.limits.maxHostOwns)
        {
            for (auto const end: args.ends())
                dropEnd(state, end);
            state.pendingFailure =
                callError(ComponentCallFailure::ResourceExhausted,
                          canonical::trapOf(canonical::TrapCode::HostOwns, state.limits.maxHostOwns));
            return std::unexpected { pendingMarker() };
        }
        holdEnds(state, args);
        return {};
    }

    void dropEnd(StoreState& state, canonical::EndValue end) noexcept
    {
        if (auto* const found = state.runtime.ends().find(end);
            found != nullptr && !found->owner().has_value() && found->state() == runtime::EndState::Idle)
            found->dropUnchecked();
    }

    void dropUnclaimed(StoreState& state, std::span<canonical::EndValue const> unreturned) noexcept
    {
        auto& ends = state.runtime.ends();
        for (auto const end: unreturned)
            // Adopted (a handle's hold), or gone from the host already: not the store's to drop.
            if (auto const* const found = ends.find(end); found != nullptr && found->hostHold() == 0)
                dropEnd(state, end);
    }

    std::expected<void, isoline::api::HostFailure> releaseResults(StoreState& state,
                                                                  canonical::Values const& results)
    {
        if (!release(state, runtime::ownsOf(results)))
            return std::unexpected { isoline::api::HostFailure {
                .kind = isoline::api::HostFailureKind::ArgumentMismatch,
                .code = 0,
                .mismatch = std::nullopt } };
        return {};
    }

} // namespace detail

std::string ComponentCallError::message() const
{
    auto const& row = componentCallFailureRow(failure);
    auto const detailText =
        std::visit(core::Overloaded {
                       [](std::monostate) { return std::string {}; },
                       [](canonical::Trap const& trap) { return trap.message(); },
                       [](isoline::api::HostFailure const& host) {
                           return std::format("{} {}", hostFailureText(host.kind), host.code);
                       },
                       [](canonical::ValueError const& value) { return value.message(); },
                   },
                   detail);
    if (detailText.empty())
        return std::string { row.text };
    return std::format("{}: {}", row.text, detailText);
}

ComponentCallError callError(ComponentCallFailure failure, ComponentCallDetail detail)
{
    Require(detail.index() == componentCallFailureRow(failure).detail);
    return ComponentCallError { .failure = failure, .detail = std::move(detail) };
}

HostResourceType::HostResourceType(std::string name, std::shared_ptr<IHostResourceDestructor> destructor):
    _identity { std::make_shared<HostResourceIdentity const>(
        HostResourceIdentity { .name = std::move(name) }) },
    _destructor { std::move(destructor) }
{
}

HostResourceType HostResourceType::objectBacked(std::string name)
{
    auto objects = std::make_shared<HostObjectTable>();
    auto type = HostResourceType { std::move(name), objects };
    type._objects = std::move(objects);
    return type;
}

HostComponentContext::HostComponentContext(ComponentStore& store) noexcept: _state { store._state.get() }
{
    ISOLINE_PRECONDITION(_state != nullptr);
}

ComponentStore& HostComponentContext::store() noexcept
{
    return *_state->owner;
}

std::expected<ResourceValue, canonical::Trap> HostComponentContext::newOwn(HostResourceType const& type,
                                                                           uint32_t rep) const
{
    return _state->owner->hostResource(type, rep, canonical::Ownership::Own);
}

std::expected<void, ComponentCallError> HostComponentContext::drop(ResourceValue value) const noexcept
{
    return _state->owner->drop(value);
}

types::FunctionTypeInfo const* ComponentFunction::type() const noexcept
{
    if (_alive.expired())
        return nullptr;
    return &(*_arena)[_type];
}

ComponentInstance::ComponentInstance(StoreState& state,
                                     uint64_t serial,
                                     uint32_t instance,
                                     Component const& component) noexcept:
    _state { &state },
    _alive { state.alive },
    _serial { serial },
    _instance { instance },
    _component { component }
{
}

std::optional<runtime::SlotValue> ComponentInstance::exportAt(StoreState& state, std::string_view path) const
{
    auto& store = state.runtime;
    auto exports = store.exportsOf(_instance);
    auto value = std::optional<runtime::SlotValue> {};
    for (auto const segment: std::views::split(path, PathSeparator))
    {
        auto const name = std::string_view { segment.begin(), segment.end() };
        if (value)
        {
            auto const* instance = std::get_if<runtime::InstanceRef>(&*value);
            if (instance == nullptr)
                return std::nullopt;
            exports = store.exportsOf(*instance);
        }
        auto const found = findExport(
            exports, name, [](runtime::NamedValue const& entry) -> std::string_view { return entry.name; });
        if (found == exports.end())
            return std::nullopt;
        value = found->value;
    }
    return value;
}

bool ComponentFunction::operator==(ComponentFunction const& other) const noexcept
{
    return _serial == other._serial
           && std::visit(
               core::Overloaded {
                   [](runtime::LiftedRef mine, runtime::LiftedRef theirs) {
                       return mine.index == theirs.index;
                   },
                   []<typename Callee>(std::shared_ptr<Callee> const& mine,
                                       std::shared_ptr<Callee> const& theirs) { return mine == theirs; },
                   [](auto const&, auto const&) { return false; },
               },
               _function,
               other._function);
}

std::expected<std::optional<ComponentFunction>, ComponentCallError> ComponentInstance::function(
    std::string_view path) const
{
    auto* const state = live();
    if (state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto const value = exportAt(*state, path);
    if (!value)
        return std::optional<ComponentFunction> {};
    auto const* function = std::get_if<runtime::ComponentFunction>(&*value);
    if (function == nullptr)
        return std::optional<ComponentFunction> {};
    if (auto const* lifted = std::get_if<runtime::LiftedRef>(function))
    {
        auto const& definition = state->runtime.lifted(*lifted);
        return ComponentFunction { _serial, _alive, *lifted, definition.side, definition.type };
    }
    // A host function re-exported: called in the types the instance exports it with, its resources bound
    // as the instance binds them.
    auto const& validated = _component.validated();
    auto const side = runtime::InstanceSide { .instance = _instance,
                                              .arena = &validated.types,
                                              .layouts = &validated.layouts,
                                              .bindings = &state->runtime.bindings(_instance) };
    return ComponentFunction { _serial, _alive, *function, side, exportedFunctionType(validated, path) };
}

std::expected<std::optional<isoline::api::Module>, ComponentCallError> ComponentInstance::module(
    std::string_view path) const
{
    auto* const state = live();
    if (state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto const value = exportAt(*state, path);
    if (auto const* module = value ? std::get_if<isoline::api::Module>(&*value) : nullptr)
        return *module;
    return std::optional<isoline::api::Module> {};
}

std::expected<std::optional<HostResourceType>, ComponentCallError> ComponentInstance::resource(
    std::string_view path) const
{
    auto* const state = live();
    if (state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto const value = exportAt(*state, path);
    auto const* type = value ? std::get_if<canonical::ResourceTypeIndex>(&*value) : nullptr;
    if (type == nullptr)
        return std::optional<HostResourceType> {};
    auto const& implementor = state->runtime.resources().types()[*type];
    if (auto const* host = std::get_if<runtime::HostImplementor>(&implementor))
        return HostResourceType { host->identity, host->destructor };
    if (auto const found = state->guestResourceTypes.find(type->value);
        found != state->guestResourceTypes.end())
        return found->second;
    return state->guestResourceTypes.emplace(type->value, HostResourceType { std::string { path }, nullptr })
        .first->second;
}

std::expected<canonical::Values, ComponentCallError> ComponentInstance::call(
    ComponentFunction const& function, canonical::Values const& args) noexcept
{
    auto* const state = live();
    if (state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    if (function._serial != _serial)
        return std::unexpected { callError(ComponentCallFailure::ForeignFunction) };
    auto& store = state->runtime;
    if (store.state() == runtime::StoreState::LockedDown)
        return std::unexpected { callError(ComponentCallFailure::LockedDown) };
    if (auto checked = checkArguments(*state, store, state->limits, function._side, function._type, args);
        !checked)
        return std::unexpected { std::move(checked.error()) };
    auto const handles = (*function._side.arena)[function._type].handles;
    auto const passesOwns = types::holds(handles, types::HandleContent::Own);
    // The owns passed go to the guest's table: the host must hold each, and holds it no more.
    if (passesOwns)
        if (auto released = release(*state, runtime::ownsOf(args)); !released)
            return std::unexpected { callError(ComponentCallFailure::ArgumentMismatch,
                                               std::move(released.error())) };
    // In flight from here, whatever the call reaches: a callee that never starts, or whose lowering fails,
    // leaves the host holding them again (StoreState::returned()), and a host function re-exported holds them
    // as its arguments (LinkedFunction::call()).
    auto arguments = runtime::PassedValues { store, std::cref(args), handles, runtime::OwnHolder::Host };
    auto results = std::optional<runtime::PassedValues> {};
    auto start = [&]() -> std::expected<runtime::PassedValues, runtime::CallError> {
        return std::move(arguments);
    };
    auto resolve = [&](runtime::PassedValues values) -> std::expected<void, runtime::CallError> {
        results.emplace(std::move(values));
        return {};
    };
    if (auto called = runtime::callComponentFunction(
            store, function._function, function._side, function._type, start, resolve);
        !called)
    {
        if (results)
        {
            // It returned and failed after (its post-return, the rest of an async task): nobody has the owns
            // it returned, and the records its lockdown released are released again, with them (D13).
            results.reset();
            store.unwindIfLockedDown();
        }
        return std::unexpected { pendingOr(*state, fromRuntime(std::move(called.error()))) };
    }
    // The owns and the ends returned left the guest's table: the host holds them (R12, P12 D11: an end for
    // no handle, to adopt), or, past its caps, the store locks down, as the row says, and destroys their host
    // resources with the records it releases (D13).
    if (types::holds(handles, types::HandleContent::Own | types::HandleContent::End))
        if (auto held = detail::holdResults(*state, results->values(), handles); !held)
        {
            results.reset();
            store.lockDown();
            store.unwindIfLockedDown();
            return std::unexpected { callError(ComponentCallFailure::ResourceExhausted,
                                               std::move(held.error())) };
        }
    return results->take();
}

std::optional<runtime::DirectPlan> ComponentInstance::planDirect(ComponentFunction const& function,
                                                                 canonical::CoreSignature const& signature,
                                                                 std::size_t scratchBuffers)
{
    auto* const state = live();
    auto const* const lifted = std::get_if<runtime::LiftedRef>(&function._function);
    if (state == nullptr || function._serial != _serial || lifted == nullptr)
        return std::nullopt;
    auto plan = runtime::directPlanOf(state->runtime, *lifted, signature);
    if (plan)
        state->runtime.scratch().reserve(scratchBuffers);
    return plan;
}

std::expected<runtime::ComponentStore*, ComponentCallFailure> ComponentInstance::directStore(
    ComponentFunction const& function, runtime::DirectPlan const& plan) const noexcept
{
    auto* const state = live();
    if (state == nullptr)
        return std::unexpected { ComponentCallFailure::StoreDeleted };
    if (function._serial != _serial)
        return std::unexpected { ComponentCallFailure::ForeignFunction };
    auto& store = state->runtime;
    if (store.state() == runtime::StoreState::LockedDown)
        return std::unexpected { ComponentCallFailure::LockedDown };
    // The plan names the function it was made for, which it calls without looking it up again.
    auto const* const lifted = std::get_if<runtime::LiftedRef>(&function._function);
    ISOLINE_PRECONDITION(lifted != nullptr && plan.store() == &store && plan.lifted().index == lifted->index);
    return &store;
}

ComponentCallError ComponentInstance::directFailure(runtime::CallError error) const noexcept
{
    auto* const state = live();
    ISOLINE_INVARIANT(state != nullptr); // the call ran in it
    // The call locked the store down and is no longer counted: the outermost entry unwinds the threads left
    // blocked (D13). Here, on the cold side of the caller's one test of the outcome (D19).
    state->runtime.unwindIfLockedDown();
    return pendingOr(*state, fromRuntime(std::move(error)));
}

std::expected<canonical::ValueBuilder, ComponentCallError> ComponentInstance::argumentsFor(
    ComponentFunction const& function) const
{
    auto* const state = live();
    if (state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    if (function._serial != _serial)
        return std::unexpected { callError(ComponentCallFailure::ForeignFunction) };
    auto params = std::vector<types::TypeId> {};
    for (auto const& param: (*function._arena)[function._type].params)
        params.push_back(param.second);
    return std::expected<canonical::ValueBuilder, ComponentCallError> {
        std::in_place, *function._arena, params, state->runtime.liveBytes()
    };
}

std::optional<canonical::ResourceTypeIndex> ComponentInstance::resourceTypeOf(
    ComponentFunction const& function, types::TypeId handle) const
{
    auto* const state = live();
    if (state == nullptr || function._serial != _serial)
        return std::nullopt;
    auto const& side = function._side;
    auto const& type = (*side.arena)[handle];
    if (!type.resource)
        return std::nullopt;
    return (*side.bindings)[*type.resource];
}

std::optional<canonical::ResourceTypeIndex> ComponentInstance::hostResourceTypeOf(
    HostResourceType const& type) const
{
    auto* const state = live();
    if (state == nullptr)
        return std::nullopt;
    return state->runtime.hostResourceTypeOf(*type.identity());
}

uint32_t ComponentInstance::hostHolds(ResourceValue const& own) const noexcept
{
    auto* const state = live();
    return state == nullptr ? 0 : hostHoldsIn(*state, own);
}

uint32_t hostHoldsIn(StoreState const& state, ResourceValue const& own) noexcept
{
    auto const held = state.hostOwns.find(std::pair { own.type.value, own.rep });
    return held == state.hostOwns.end() ? 0 : held->second;
}

std::size_t ComponentStore::pendingCallCount() const noexcept
{
    return _state == nullptr ? 0 : _state->pendingCalls.size();
}

uint32_t ComponentStore::hostHolds(ResourceValue const& own) const noexcept
{
    return _state == nullptr ? 0 : hostHoldsIn(*_state, own);
}

bool ComponentInstance::belongsTo(ComponentStore const& store) const noexcept
{
    return store._state != nullptr && store._state->serial == _serial;
}

StoreState::StoreState(isoline::api::Engine const& engine,
                       isoline::api::IMemoryAllocator& allocator,
                       ComponentConfig const& config,
                       isoline::api::IPollObserver* observer,
                       std::shared_ptr<IStoreWaker> waker):
    runtime { engine,
              allocator,
              runtime::ComponentStoreConfig { .limits = config.limits,
                                              .observer = observer,
                                              .debugger = config.debugger,
                                              .hostOwns = this,
                                              .fiberStacks = nullptr,
                                              .concurrency = config.concurrency,
                                              .collector = {},
                                              .waker = std::move(waker) } },
    serial { nextSerial() },
    engine { engine.identity() },
    limits { config.limits }
{
}

StoreState::~StoreState()
{
    // Teardown begins: every handle's alive-token expires, so an instance or a function a host destructor
    // reaches refuses (StoreDeleted); the ComponentStore no longer names this state, so the store refuses
    // too.
    alive.reset();
    // A call that returned may have left threads blocked, some in a host function's frames, which may name
    // any record here: they unwind first, while all of it lives, and the guests' records go with them (D13),
    // as at a lockdown. A store its lockdown released has nothing left to do here.
    runtime.lockDown();
    runtime.unwindIfLockedDown();
    // The embedder's calls go next, with what they still hold in flight (their arguments, their untaken
    // results): its owns go back to who passed them, the host's into the table destroyed below.
    std::exchange(pendingCalls, {}).clear();
    // The owns the host still holds are destroyed once each, as a guest table's were: a host type's
    // destructor runs, and no guest code (R12, D6). The table is moved out first, so nothing a destructor
    // does reaches the nodes the loop walks.
    auto const held = std::exchange(hostOwns, {});
    hostOwnCount = 0;
    auto const& types = runtime.resources().types();
    for (auto const& [key, count]: held)
    {
        auto const type = canonical::ResourceTypeIndex { key.first };
        auto const* const host = std::get_if<runtime::HostImplementor>(&types[type]);
        if (host == nullptr || host->destructor == nullptr)
            continue;
        for ([[maybe_unused]] auto const each: std::views::iota(uint32_t { 0 }, count))
            host->destructor->destroy(runtime::hostRepresentation(key.second));
    }
    runtime.liveBytes()->release(chargedEntries * HostOwnEntryBytes);
}

void StoreState::returned(std::span<canonical::ResourceValue const> owns) noexcept
{
    // They were held before the call took them: they are held again past the caps, and their entries are
    // charged as far as the budget lets (settleEntryCharge() keeps the charge exact either way).
    holdUnchecked(*this, owns);
    std::ignore = settleEntryCharge(*this, hostOwns.size());
}

ComponentStore::ComponentStore(isoline::api::Engine const& engine,
                               isoline::api::IMemoryAllocator& allocator,
                               ComponentConfig const& config,
                               isoline::api::IPollObserver* observer):
    ComponentStore {
        engine, allocator, config, StoreEmbedding { .embedderState = {}, .waker = {}, .observer = observer }
    }
{
}

ComponentStore::ComponentStore(isoline::api::Engine const& engine,
                               isoline::api::IMemoryAllocator& allocator,
                               ComponentConfig const& config,
                               std::unique_ptr<IEmbedderState> embedderState,
                               isoline::api::IPollObserver* observer):
    ComponentStore { engine,
                     allocator,
                     config,
                     StoreEmbedding {
                         .embedderState = std::move(embedderState), .waker = {}, .observer = observer } }
{
}

ComponentStore::ComponentStore(isoline::api::Engine const& engine,
                               isoline::api::IMemoryAllocator& allocator,
                               ComponentConfig const& config,
                               StoreEmbedding embedding):
    _state { std::make_unique<StoreState>(
        engine, allocator, config, embedding.observer, std::move(embedding.waker)) }
{
    _state->owner = this;
    _state->embedderState = std::move(embedding.embedderState);
}

std::expected<ComponentStore, isoline::api::StoreError> ComponentStore::create(
    isoline::api::Engine const& engine,
    isoline::api::IMemoryAllocator& allocator,
    ComponentConfig const& config,
    std::unique_ptr<IEmbedderState> embedderState,
    isoline::api::IPollObserver* observer)
{
    auto const options =
        isoline::api::StoreOptions { .limits = {}, .observer = observer, .debugger = config.debugger };
    return isoline::api::Store::checkDebugger(engine, options).transform([&] {
        return ComponentStore { engine, allocator, config, std::move(embedderState), observer };
    });
}

bool detail::isBusyState(StoreState const& state) noexcept
{
    // A call on one of its fibers counts in no activeCalls(): the thread running is what tells it.
    return state.runtime.activeCalls() != 0 || state.runtime.currentThread() != nullptr;
}

ComponentStore::ComponentStore(ComponentStore&& other) noexcept
{
    auto const* const incoming = other._state.get();
    ISOLINE_PRECONDITION(incoming == nullptr || !isBusyState(*incoming));
    _state = std::move(other._state);
    if (_state != nullptr)
        _state->owner = this;
}

ComponentStore& ComponentStore::operator=(ComponentStore&& other) noexcept
{
    if (this == &other)
        return *this;
    auto const* const incoming = other._state.get();
    auto const* const outgoing = _state.get();
    ISOLINE_PRECONDITION(incoming == nullptr || !isBusyState(*incoming));
    ISOLINE_PRECONDITION(outgoing == nullptr || !isBusyState(*outgoing));
    // The old state is torn down while this store already names none: what its host destructors call on the
    // store is refused (StoreDeleted), never run on the state being destroyed or on the one taking its place.
    _state.reset();
    _state = std::move(other._state);
    if (_state != nullptr)
        _state->owner = this;
    return *this;
}

ComponentStore::~ComponentStore()
{
    // Destroyed inside one of its own calls (a host function, a destructor, a direct call's lower or lift),
    // the store would free the state that call returns into.
    ISOLINE_PRECONDITION(!isBusy());
    // reset() empties _state before it destroys the state, so a host destructor calling the store during
    // teardown is refused (StoreDeleted) rather than reach a state being destroyed.
    _state.reset();
}

std::shared_ptr<isoline::api::Interrupter> const& ComponentStore::interrupter() const noexcept
{
    static auto const none = std::shared_ptr<isoline::api::Interrupter> {};
    if (_state == nullptr)
        return none;
    return _state->runtime.coreStore().interrupter();
}

uint64_t ComponentStore::used(isoline::api::Limit limit) const noexcept
{
    return _state == nullptr ? 0 : _state->runtime.coreStore().used(limit);
}

std::weak_ptr<canonical::LiveBytesBudget const> ComponentStore::liveValues() const noexcept
{
    return _state == nullptr ? std::weak_ptr<canonical::LiveBytesBudget const> {}
                             : _state->runtime.liveBytes();
}

std::expected<ResourceValue, canonical::Trap> ComponentStore::hostResource(HostResourceType const& type,
                                                                           uint32_t rep,
                                                                           canonical::Ownership ownership)
{
    if (_state == nullptr)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::StoreDeleted) };
    // As every way into the store: not from a direct call's lowering or lifting (CallerCode).
    _state->runtime.requireOutsideCallerCode();
    auto const bound = _state->runtime.hostResourceTypeOf(*type.identity());
    if (!bound)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::WrongResource, rep) };
    auto const value = ResourceValue { .type = *bound, .rep = rep, .ownership = ownership };
    if (ownership == canonical::Ownership::Own)
        if (auto held = hold(*_state, std::span { &value, 1 }); !held)
            return std::unexpected { std::move(held.error()) };
    return value;
}

bool ComponentStore::isBusy() const noexcept
{
    return _state != nullptr && isBusyState(*_state);
}

std::vector<GuestThread> ComponentStore::threads() const
{
    return _state == nullptr ? std::vector<GuestThread> {} : _state->runtime.guestThreads();
}

std::string ComponentStore::trapMessage() const
{
    auto const* const trap = _state == nullptr ? nullptr : _state->runtime.stoppedTrap();
    return trap == nullptr ? std::string {} : trap->message();
}

bool ComponentStore::isLockedDown() const noexcept
{
    // A store that is gone runs no guest code again.
    if (_state == nullptr)
        return true;
    return _state->runtime.state() == runtime::StoreState::LockedDown;
}

std::shared_ptr<runtime::IHostCallee> ComponentStore::hostCallee(
    StoreState& state, std::shared_ptr<IHostComponentFunction> function, std::optional<uint64_t> maxCallBytes)
{
    return std::make_shared<LinkedFunction>(state, std::move(function), maxCallBytes, HostContextPermit {});
}

std::expected<ComponentInstance, InstantiateComponentError> ComponentStore::instantiate(
    Component const& component, Linker const& linker) noexcept
{
    // The API boundary: resolving and instantiating allocate, and the host running out of memory is a
    // refusal, never an exception in the embedder's lap.
    if (_state == nullptr)
        // A store that is gone, or tearing down under a host destructor, takes no instantiation: as a call
        // re-entering the store, it is refused before the first step.
        return std::unexpected { InstantiateComponentError {
            runtime::InstantiationFailure { .kind = runtime::InstantiationFailureKind::Reentrant } } };
    try
    {
        if (component.engine() != _state->engine)
            return std::unexpected { InstantiateComponentError { isoline::api::EngineMismatch {} } };
        auto resolution = linker.resolveFor(component, _state.get());
        if (resolution.refusal)
            return std::unexpected { std::move(*resolution.refusal) };
        auto root = _state->runtime.instantiate(component.code(), resolution.imports);
        // A host callee's ResourceExhausted during a start function is the instantiation's failure. One
        // pending while the store is busy is another entry's: that of the call this instantiation was refused
        // in, or of the one whose lockdown ran the host destructor that asked for it.
        if (!isBusyState(*_state))
            _state->pendingFailure.reset();
        if (!root)
            return std::unexpected { InstantiateComponentError { std::move(root.error()) } };
        return ComponentInstance { *_state, _state->serial, *root, component };
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(host-memory)
        return std::unexpected { InstantiateComponentError { runtime::InstantiationFailure {
            .kind = runtime::InstantiationFailureKind::HostMemoryExhausted } } };
    }
    // uncovered-end(host-memory)
    catch (std::length_error const&)
    {
        // uncovered-begin(host-memory)
        return std::unexpected { InstantiateComponentError { runtime::InstantiationFailure {
            .kind = runtime::InstantiationFailureKind::HostMemoryExhausted } } };
    }
    // uncovered-end(host-memory)
}

std::expected<void, ComponentCallError> ComponentStore::drop(ResourceValue value) noexcept
{
    if (_state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto& store = _state->runtime;
    // As every way into the store: not from a direct call's lowering or lifting (CallerCode), whose host
    // destructor or guest one could reach the memory the call views.
    store.requireOutsideCallerCode();
    if (store.state() == runtime::StoreState::Instantiating)
        return std::unexpected { callError(ComponentCallFailure::Instantiating) };
    if (value.ownership != canonical::Ownership::Own)
        return std::unexpected { argumentMismatch(
            canonical::ValueErrorCode::TypeMismatch, {}, "a borrow, which only its lender drops") };
    auto const& types = store.resources().types();
    if (!types.contains(value.type))
        return std::unexpected { argumentMismatch(
            canonical::ValueErrorCode::TypeMismatch,
            {},
            std::format("resource type {} is not of the store", value.type.value)) };
    auto const* const guestType = std::get_if<runtime::GuestImplementor>(&types[value.type]);
    if (guestType != nullptr && store.state() == runtime::StoreState::LockedDown)
        return std::unexpected { callError(ComponentCallFailure::LockedDown) };
    if (auto released = detail::release(*_state, std::span { &value, 1 }); !released)
        return std::unexpected { callError(ComponentCallFailure::ArgumentMismatch,
                                           std::move(released.error())) };
    return std::visit(
        core::Overloaded {
            [&](runtime::HostImplementor const& host) -> std::expected<void, ComponentCallError> {
                // Host code only: a host resource is destroyed even in a locked-down store.
                if (host.destructor != nullptr)
                    host.destructor->destroy(runtime::hostRepresentation(value.rep));
                return {};
            },
            [&](runtime::GuestImplementor const& guest) -> std::expected<void, ComponentCallError> {
                if (!guest.destructor)
                    return {};
                auto destroyed = store.callGuestDestructor(guest, guest.componentInstance, value.rep);
                if (!destroyed)
                {
                    // A trap in guest code locks the store down (D6), as `resource.drop`'s would: as its
                    // failure's row says.
                    auto error =
                        pendingOr(*_state, fromRuntime(runtime::CallError { std::move(destroyed.error()) }));
                    if (componentCallFailureRow(error.failure).effect == StoreEffect::LocksDown)
                    {
                        store.lockDown();
                        store.unwindIfLockedDown();
                    }
                    return std::unexpected { std::move(error) };
                }
                return {};
            },
        },
        types[value.type]);
}

std::expected<ResourceValue, canonical::Trap> ComponentStore::newObject(HostResourceType const& type,
                                                                        std::unique_ptr<IHostObject> object)
{
    Require(type.objects() != nullptr && object != nullptr);
    if (_state == nullptr)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::StoreDeleted) };
    auto& objects = *type.objects();
    auto const rep = objects.insert(*_state, std::move(object));
    auto own = std::expected<ResourceValue, canonical::Trap> {};
    try
    {
        own = hostResource(type, rep, canonical::Ownership::Own);
    }
    catch (...)
    {
        // uncovered-begin(object-bad-alloc)
        objects.destroy(rep);
        throw;
    }
    // uncovered-end(object-bad-alloc)
    if (!own)
        // No own names it: the object goes with the refusal.
        objects.destroy(rep);
    return own;
}

IHostObject* ComponentStore::object(HostResourceType const& type, uint32_t rep) noexcept
{
    if (_state == nullptr || type.objects() == nullptr)
        return nullptr;
    return type.objects()->find(*_state, rep);
}

std::expected<std::unique_ptr<IHostObject>, canonical::Trap> ComponentStore::release(
    HostResourceType const& type, uint32_t rep)
{
    Require(type.objects() != nullptr);
    if (_state == nullptr)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::StoreDeleted) };
    _state->runtime.requireOutsideCallerCode();
    auto const bound = _state->runtime.hostResourceTypeOf(*type.identity());
    if (!bound)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::WrongResource, rep) };
    auto const value = ResourceValue { .type = *bound, .rep = rep, .ownership = canonical::Ownership::Own };
    // Only the last own the host holds moves the object: another would name a destroyed one.
    if (hostHolds(value) != 1 || type.objects()->find(*_state, rep) == nullptr)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::UnknownHandle, rep) };
    if (auto released = detail::release(*_state, std::span { &value, 1 }); !released)
        // uncovered-begin(own-just-found)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::UnknownHandle, rep) };
    // uncovered-end(own-just-found)
    return type.objects()->take(*_state, rep);
}

} // namespace isoline::component::api
