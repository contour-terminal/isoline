// SPDX-License-Identifier: Apache-2.0
//
// component.h: linkers, component stores, instances and synchronous calls.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Call.hpp>
#include <isoline/c/detail/ComponentErrorRows.hpp>
#include <isoline/c/detail/ComponentHandles.hpp>
#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/detail/ErrorRows.hpp>
#include <isoline/c/detail/Module.hpp>
#include <isoline/c/detail/ReentrancyRows.hpp>
#include <isoline/c/detail/StoreContext.hpp>
#include <isoline/c/detail/Trap.hpp>
#include <isoline/c/isoline.h>

namespace componentApi = isoline::component::api;
namespace detail = isoline::c::detail;

namespace isoline::c::detail
{

namespace
{
    /// What a C store gives its C++ store as the embedder's state: the way back from a host function's
    /// context to the C store.
    class CStoreState final: public component::api::IEmbedderState
    {
      public:
        /// @param wrapped The state of WASI's host functions (wasi.h); null for a plain store.
        CStoreState(ComponentStoreContext& context,
                    std::unique_ptr<component::api::IEmbedderState> wrapped) noexcept:
            _context { &context }, _wrapped { std::move(wrapped) }
        {
        }

        /// The C store.
        [[nodiscard]] auto context() const noexcept -> ComponentStoreContext* { return _context; }

        /// The WASI context a WASI store's host functions ask for; null for a plain store.
        [[nodiscard]] auto wrapped() noexcept -> component::api::IEmbedderState* override
        {
            return _wrapped.get();
        }

      private:
        ComponentStoreContext* _context; ///< Owns the store, so it outlives this state.
        std::unique_ptr<component::api::IEmbedderState> _wrapped; ///< WASI's state; null for a plain store.
    };
} // namespace

auto ComponentStoreContext::of(component::api::ComponentStore& store) noexcept -> ComponentStoreContext*
{
    auto const* const state = dynamic_cast<CStoreState const*>(store.embedderState());
    return state == nullptr ? nullptr : state->context();
}

auto ComponentStoreContext::parkHostError(ErrorPtr error) -> uint32_t
{
    auto const token = _nextErrorToken;
    _parkedErrors.emplace_back(token, std::move(error));
    _nextErrorToken = token == UINT32_MAX ? 1 : token + 1;
    return token;
}

auto ComponentStoreContext::takeHostError(uint32_t token) noexcept -> ErrorPtr
{
    auto const found = std::ranges::find(_parkedErrors, token, &std::pair<uint32_t, ErrorPtr>::first);
    if (found == _parkedErrors.end())
        return nullptr;
    auto error = std::move(found->second);
    _parkedErrors.erase(found);
    return error;
}

auto ComponentStoreContext::create(std::shared_ptr<EngineState const> engine,
                                   component::ComponentLimits const& limits,
                                   std::shared_ptr<component::api::IStoreWaker> waker)
    -> std::expected<std::shared_ptr<ComponentStoreContext>, isoline_error_t*>
{
    return create(std::move(engine), limits, std::move(waker), nullptr, nullptr);
}

auto ComponentStoreContext::create(std::shared_ptr<EngineState const> engine,
                                   component::ComponentLimits const& limits,
                                   std::shared_ptr<component::api::IStoreWaker> waker,
                                   std::shared_ptr<WasiHostState> host,
                                   std::unique_ptr<component::api::IEmbedderState> wasiContext)
    -> std::expected<std::shared_ptr<ComponentStoreContext>, isoline_error_t*>
{
    // The store's constructor requires limits that let it make a thread: refused here with their text.
    if (auto const accepted = component::checkStoreLimits(limits); !accepted)
        return std::unexpected { newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, accepted.error()) };
    auto allocator = engine->engine.defaultMemoryAllocator();
    auto context = std::shared_ptr<ComponentStoreContext> { new ComponentStoreContext {
        std::move(engine), std::move(allocator) } };
    context->_wasiHost = std::move(host);
    context->_store = std::make_unique<component::api::ComponentStore>(
        context->_engine->engine,
        *context->_allocator,
        component::api::ComponentConfig { .limits = limits },
        component::api::StoreEmbedding { .embedderState =
                                             std::make_unique<CStoreState>(*context, std::move(wasiContext)),
                                         .waker = std::move(waker),
                                         .observer = nullptr });
    return context;
}

auto ComponentStoreContext::ownerOf(component::api::ComponentFunction const& function) -> ValuesOwner
{
    auto const found = std::ranges::find(_functions, function);
    if (found != _functions.end())
        return static_cast<ValuesOwner>(found - _functions.begin()) + 1;
    _functions.push_back(function);
    return _functions.size();
}

} // namespace isoline::c::detail

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// A STORE_DELETED error.
auto storeDeleted() noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the component store is deleted");
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

} // namespace

namespace isoline::c::detail
{
namespace
{

    /// How a failed component call reaches C: as a trap of a C failure, or, refused before anything ran, as
    /// an error.
    enum class CallEnd : uint8_t
    {
        Trap,  ///< The call ended abruptly: a trap of cFailure.
        Error, ///< The call was refused: an error of code.
    };

    /// One ComponentCallFailure's row.
    struct ComponentCallFailureRow
    {
        componentApi::ComponentCallFailure failure; ///< The failure; equal to the row's index.
        CallEnd end;                                ///< How it reaches C.
        isoline_call_failure_t cFailure;            ///< For a trap, its C failure.
        isoline::api::CallFailure callFailure;      ///< For a trap, the core API's nearest failure.
        isoline_error_code_t code;                  ///< For an error, its code.
    };

    /// Every ComponentCallFailure, in enumerator order.
    constexpr auto ComponentCallFailureRows = std::to_array<ComponentCallFailureRow>({
        { componentApi::ComponentCallFailure::Trap,
          CallEnd::Trap,
          ISOLINE_CALL_FAILURE_TRAP,
          isoline::api::CallFailure::Trap,
          0 },
        { componentApi::ComponentCallFailure::Interrupted,
          CallEnd::Trap,
          ISOLINE_CALL_FAILURE_INTERRUPTED,
          isoline::api::CallFailure::Interrupted,
          0 },
        { componentApi::ComponentCallFailure::HostFailure,
          CallEnd::Trap,
          ISOLINE_CALL_FAILURE_HOST_FAILURE,
          isoline::api::CallFailure::HostFailure,
          0 },
        { componentApi::ComponentCallFailure::LockedDown,
          CallEnd::Trap,
          ISOLINE_CALL_FAILURE_LOCKED_DOWN,
          isoline::api::CallFailure::Trap,
          0 },
        { componentApi::ComponentCallFailure::ArgumentMismatch,
          CallEnd::Error,
          0,
          isoline::api::CallFailure::ArgumentMismatch,
          ISOLINE_ERROR_VALUE_TYPE_MISMATCH },
        { componentApi::ComponentCallFailure::ForeignFunction,
          CallEnd::Error,
          0,
          isoline::api::CallFailure::ForeignHandle,
          ISOLINE_ERROR_FOREIGN_STORE },
        { componentApi::ComponentCallFailure::StoreDeleted,
          CallEnd::Error,
          0,
          isoline::api::CallFailure::StoreDeleted,
          ISOLINE_ERROR_STORE_DELETED },
        { componentApi::ComponentCallFailure::Instantiating,
          CallEnd::Error,
          0,
          isoline::api::CallFailure::ArgumentMismatch,
          ISOLINE_ERROR_REENTRANT_CALL },
        { componentApi::ComponentCallFailure::ResourceExhausted,
          CallEnd::Trap,
          ISOLINE_CALL_FAILURE_TRAP,
          isoline::api::CallFailure::Trap,
          0 },
        { componentApi::ComponentCallFailure::LoopReentered,
          CallEnd::Error,
          0,
          isoline::api::CallFailure::ArgumentMismatch,
          ISOLINE_ERROR_REENTRANT_CALL },
        { componentApi::ComponentCallFailure::NotResolved,
          CallEnd::Error,
          0,
          isoline::api::CallFailure::ArgumentMismatch,
          ISOLINE_ERROR_INVALID_ARGUMENT },
        { componentApi::ComponentCallFailure::Cancelled,
          CallEnd::Trap,
          ISOLINE_CALL_FAILURE_CANCELLED,
          isoline::api::CallFailure::Trap,
          0 },
        { componentApi::ComponentCallFailure::NoRoomForArguments,
          CallEnd::Error,
          0,
          isoline::api::CallFailure::ArgumentMismatch,
          ISOLINE_ERROR_VALUE_BUDGET_EXCEEDED },
    });
    static_assert(
        [] {
            auto index = std::size_t { 0 };
            for (auto const& row: ComponentCallFailureRows)
                if (static_cast<std::size_t>(row.failure) != index++)
                    return false;
            return index == static_cast<std::size_t>(componentApi::LastComponentCallFailure) + 1;
        }(),
        "ComponentCallFailureRows: one row per ComponentCallFailure, in enumerator order");

} // namespace
} // namespace isoline::c::detail

namespace
{

/// The message of a failed call: a C host function's own error's, which @p context parked under the host
/// failure's code; else the call error's.
auto messageOf(detail::ComponentStoreContext& context, componentApi::ComponentCallError const& error)
    -> std::string
{
    auto const* const failure = std::get_if<isoline::api::HostFailure>(&error.detail);
    if (error.failure == componentApi::ComponentCallFailure::HostFailure && failure != nullptr
        && failure->kind == isoline::runtime::HostFailureKind::Embedder)
        if (auto const parked = context.takeHostError(failure->code))
            return std::format("{}: {}", error.message(), parked->message);
    return error.message();
}

} // namespace

auto detail::endOfCall(detail::ComponentStoreContext& context,
                       componentApi::ComponentCallError const& error,
                       wasm_trap_t** outTrap) -> isoline_error_t*
{
    auto const& row = ComponentCallFailureRows[static_cast<std::size_t>(error.failure)];
    if (row.end == CallEnd::Error)
        return detail::newError(row.code, 0, error.message());
    auto const state = std::make_shared<detail::TrapState const>(
        detail::TrapState { .message = detail::terminated(messageOf(context, error)),
                            .callFailure = row.callFailure,
                            .failure = row.cFailure });
    auto trap = detail::TrapPtr { std::make_unique<wasm_trap_t>(state).release() };
    if (outTrap == nullptr)
        return detail::errorOfTrap(std::move(trap));
    *outTrap = trap.release();
    return nullptr;
}

// --- linkers -------------------------------------------------------------------

isoline_error_t* ISOLINE_CALL isoline_component_linker_new(isoline_component_options_t const* options,
                                                           isoline_component_linker_t** outLinker) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outLinker == nullptr)
                return invalid("isoline_component_linker_new: the out pointer is NULL");
            auto const config = options == nullptr ? componentApi::ComponentConfig {} : options->config;
            *outLinker = std::make_unique<isoline_component_linker_t>(
                             isoline_component_linker_t { componentApi::Linker { config } })
                             .release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_component_linker_define_module(isoline_component_linker_t* linker,
                                                                     char const* name,
                                                                     size_t nameLength,
                                                                     wasm_module_t const* module) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (linker == nullptr || module == nullptr || (name == nullptr && nameLength != 0))
                return invalid("isoline_component_linker_define_module: an argument is NULL");
            auto const path = nameLength == 0 ? std::string {} : std::string { name, nameLength };
            if (auto defined = linker->linker.defineModule(path, module->module()); !defined)
                return invalid(defined.error().message());
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_component_linker_delete(isoline_component_linker_t* linker) noexcept
{
    delete linker;
}

// --- stores --------------------------------------------------------------------

isoline_error_t* ISOLINE_CALL
isoline_component_store_options_new(isoline_component_store_options_t** outOptions) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outOptions == nullptr)
                return invalid("isoline_component_store_options_new: the out pointer is NULL");
            *outOptions = std::make_unique<isoline_component_store_options_t>().release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_component_store_options_delete(isoline_component_store_options_t* options) noexcept
{
    delete options;
}

isoline_error_t* ISOLINE_CALL isoline_component_store_options_set_limit(
    isoline_component_store_options_t* options, isoline_component_limit_t limit, uint64_t value) noexcept
{
    if (options == nullptr)
        return invalid("isoline_component_store_options_set_limit: the options are NULL");
    auto const* const row = detail::componentLimitRow(limit);
    if (row == nullptr)
        return detail::newError(ISOLINE_ERROR_UNKNOWN_OPTION, 0, "no component limit has that number");
    if (value > row->maximum)
        return invalid("the value is past the limit's width");
    row->set(options->limits, value);
    return nullptr;
}

isoline_error_t* ISOLINE_CALL isoline_component_store_new(wasm_engine_t* engine,
                                                          isoline_component_store_options_t const* options,
                                                          isoline_component_store_t** outStore) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (engine == nullptr || outStore == nullptr)
                return invalid("isoline_component_store_new: an argument is NULL");
            auto const limits = options == nullptr ? isoline::component::ComponentLimits {} : options->limits;
            auto context = detail::ComponentStoreContext::create(
                engine->state, limits, options == nullptr ? nullptr : options->waker);
            if (!context)
                return context.error();
            *outStore =
                std::make_unique<isoline_component_store_t>(isoline_component_store_t { *std::move(context) })
                    .release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_component_store_delete(isoline_component_store_t* store) noexcept
{
    if (store == nullptr)
        return;
    // Every later entry is refused; a call in progress holds the context, so the C++ store ends once the
    // outermost call returns, never while it is busy.
    store->context->markDeleted();
    delete store;
}

isoline_interrupt_handle_t* ISOLINE_CALL
isoline_component_store_interrupt_handle(isoline_component_store_t const* store) noexcept
{
    return detail::boundary(
        [&]() -> isoline_interrupt_handle_t* {
            if (store == nullptr || store->context->isDeleted())
                return nullptr;
            auto const& interrupter = store->context->store().interrupter();
            return std::make_unique<isoline_interrupt_handle_t>(interrupter, interrupter.get()).release();
        },
        [] { return static_cast<isoline_interrupt_handle_t*>(nullptr); });
}

isoline_lockdown_state_t ISOLINE_CALL
isoline_component_store_lockdown_state(isoline_component_store_t const* store) noexcept
{
    if (store == nullptr || store->context->isDeleted() || store->context->store().isLockedDown())
        return ISOLINE_STORE_LOCKED_DOWN;
    return ISOLINE_STORE_LIVE;
}

// --- instances -----------------------------------------------------------------

isoline_error_t* ISOLINE_CALL
isoline_component_instantiate(isoline_component_store_t* store,
                              isoline_component_t const* component,
                              isoline_component_linker_t const* linker,
                              isoline_component_instance_t** outInstance) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (store == nullptr || component == nullptr || linker == nullptr || outInstance == nullptr)
                return invalid("isoline_component_instantiate: an argument is NULL");
            auto const context = detail::lockContext(store->context);
            if (!context)
                return storeDeleted();
            if (detail::reentryOutcome(detail::Reentry::ComponentInstantiate)
                    == detail::ReentryOutcome::Refused
                && context->isRunning())
                return detail::newError(
                    ISOLINE_ERROR_REENTRANT_CALL,
                    0,
                    "a component store instantiates nothing from inside one of its calls");
            // WASI's definitions serve the WasiContext of a store of their host alone.
            if (linker->wasiHost != nullptr && linker->wasiHost != context->wasiHost())
                return detail::newError(
                    ISOLINE_ERROR_WASI_SETUP,
                    0,
                    "the linker defines the WASI of a host that does not serve this store: "
                    "make the store with isoline_component_store_new_wasi() of that host");
            // A start function runs guest code: the thread is prepared as for a call.
            if (context->isDrivenElsewhere())
                return detail::drivenElsewhereError();
            auto const thread = context->engine().engine.prepareThread();
            if (!thread)
                return detail::makeError(thread.error());
            auto const scope = detail::ComponentStoreContext::EntryScope { *context };
            auto instance = context->store().instantiate(component->component, linker->linker);
            if (!instance)
                return detail::makeError(instance.error());
            *outInstance =
                std::make_unique<isoline_component_instance_t>(
                    isoline_component_instance_t { .context = context, .instance = *std::move(instance) })
                    .release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_component_instance_delete(isoline_component_instance_t* instance) noexcept
{
    delete instance;
}

isoline_error_t* ISOLINE_CALL isoline_component_instance_func(isoline_component_instance_t const* instance,
                                                              char const* path,
                                                              size_t pathLength,
                                                              isoline_component_func_t** outFunc) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (instance == nullptr || outFunc == nullptr || (path == nullptr && pathLength != 0))
                return invalid("isoline_component_instance_func: an argument is NULL");
            auto const context = detail::lockContext(instance->context);
            if (!context)
                return storeDeleted();
            auto const name = pathLength == 0 ? std::string_view {} : std::string_view { path, pathLength };
            auto function = instance->instance.function(name);
            if (!function)
                return storeDeleted();
            if (!*function)
                return invalid("the instance exports no function at that path");
            auto const owner = context->ownerOf(**function);
            *outFunc = std::make_unique<isoline_component_func_t>(
                           isoline_component_func_t { .context = context,
                                                      .instance = instance->instance,
                                                      .function = **function,
                                                      .owner = owner })
                           .release();
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_component_func_delete(isoline_component_func_t* func) noexcept
{
    delete func;
}

// --- calls ---------------------------------------------------------------------

isoline_error_t* ISOLINE_CALL isoline_component_func_arguments(
    isoline_component_func_t const* func, isoline_component_value_builder_t** outBuilder) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (func == nullptr || outBuilder == nullptr)
                return invalid("isoline_component_func_arguments: an argument is NULL");
            auto const context = detail::lockContext(func->context);
            auto const* const type = func->function.type();
            auto const* const arena = func->function.types();
            if (!context || type == nullptr || arena == nullptr)
                return storeDeleted();
            auto roots = std::vector<isoline::component::types::TypeId> {};
            roots.reserve(type->params.size());
            for (auto const& [name, param]: type->params)
                roots.push_back(param);
            // The arena is the store's: the builder keeps the store's state alive while it lives.
            auto builder = detail::newValueBuilder(
                context, *arena, roots, context->store().runtime().liveBytes(), func->owner);
            builder->store = context;
            *outBuilder = builder.release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL isoline_component_func_call(isoline_component_func_t const* func,
                                                          isoline_component_values_t const* arguments,
                                                          isoline_component_values_t** outResults,
                                                          wasm_trap_t** outTrap) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (func == nullptr || outResults == nullptr)
                return invalid("isoline_component_func_call: an argument is NULL");
            *outResults = nullptr;
            if (outTrap != nullptr)
                *outTrap = nullptr;
            // Held for the whole call: a store deleted by one of its host functions ends after it returns.
            auto const context = detail::lockContext(func->context);
            if (!context)
                return storeDeleted();
            if (arguments == nullptr)
                return invalid("isoline_component_func_call: the arguments are NULL");
            if (arguments->owner != func->owner)
                return detail::newError(
                    ISOLINE_ERROR_VALUE_TYPE_MISMATCH, 0, "the arguments were built for another function");
            if (context->isDrivenElsewhere())
                return detail::drivenElsewhereError();
            auto const thread = context->engine().engine.prepareThread();
            if (!thread)
                return detail::makeError(thread.error());
            auto const scope = detail::ComponentStoreContext::EntryScope { *context };
            auto instance = func->instance;
            auto results = instance.call(func->function, arguments->values());
            if (!results)
                return detail::endOfCall(*context, results.error(), outTrap);
            auto values = detail::newValues(*std::move(results), detail::NoValuesOwner);
            values->store = context;
            *outResults = values.release();
            return nullptr;
        },
        outOfMemory);
}
