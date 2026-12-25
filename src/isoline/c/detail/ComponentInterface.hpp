// SPDX-License-Identifier: Apache-2.0
//
// What component.h's host interfaces are (plan P17b, Task 4, D9): one interface of a host's resolved WIT, its
// functions bound to C callbacks (over IHostComponentFunction, or IAsyncHostComponentFunction for async.h's)
// and its resources to C resource types (over HostResourceType and an IHostResourceDestructor that calls the
// C destroy callback). A callback's context is finalized when its C++ object ends: once the interface, and
// every linker and store that defined it, let go.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>

#include <isoline/c/async.h>
#include <isoline/c/component.h>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/wit/Resolve.hpp>

namespace isoline::c::detail
{

/// A host resource type's destructor: the C destroy callback, its context finalized when the type's last copy
/// ends.
class CallbackResourceDestructor final: public component::runtime::IHostResourceDestructor
{
  public:
    /// @param destroy The C callback; null for nothing to destroy.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackResourceDestructor(isoline_resource_destroy_callback_t destroy,
                               void* context,
                               Finalizer finalizer) noexcept:
        _destroy { destroy }, _context { context }, _finalizer { std::move(finalizer) }
    {
    }

    /// Calls the C callback with @p rep.
    void destroy(uint32_t rep) noexcept override
    {
        if (_destroy != nullptr)
            _destroy(_context, rep);
    }

  private:
    isoline_resource_destroy_callback_t _destroy; ///< The C callback, or null.
    void* _context;                               ///< What it is called with.
    Finalizer _finalizer;                         ///< Finalizes the context last.
};

/// A host function whose body is a C callback (isoline_component_func_callback_t): its arguments and results
/// are lent to the callback as C values and a C builder, and an error it returns ends the call as a host
/// failure whose message the caller receives (the C store parks the error under the failure's code).
class CallbackComponentFunction final: public component::api::IHostComponentFunction
{
  public:
    /// @param callback The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackComponentFunction(isoline_component_func_callback_t callback,
                              void* context,
                              Finalizer finalizer) noexcept:
        _callback { callback, context }, _finalizer { std::move(finalizer) }
    {
    }

    /// @copydoc component::api::IHostComponentFunction::call
    [[nodiscard]] auto call(component::api::HostComponentContext& host,
                            component::canonical::Values const& args,
                            component::canonical::ValueBuilder& results) noexcept
        -> std::expected<void, isoline::api::HostFailure> override;

  private:
    Callback<isoline_error_t*,
             isoline_component_caller_t*,
             isoline_component_values_t const*,
             isoline_component_value_builder_t*>
        _callback;        ///< The C callback.
    Finalizer _finalizer; ///< Finalizes its context last.
};

/// An asynchronous host function whose start is a C callback (isoline_component_async_func_callback_t): its
/// arguments are lent to the callback as C values, and its completion handed over as a counted
/// isoline_host_completion_t, which any thread settles (async.h).
class CallbackAsyncComponentFunction final: public component::api::IAsyncHostComponentFunction
{
  public:
    /// @param start The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackAsyncComponentFunction(isoline_component_async_func_callback_t start,
                                   void* context,
                                   Finalizer finalizer) noexcept:
        _start { start, context }, _finalizer { std::move(finalizer) }
    {
    }

    /// @copydoc component::api::IAsyncHostComponentFunction::start
    [[nodiscard]] auto start(component::api::HostComponentContext& host,
                             component::canonical::Values args,
                             std::shared_ptr<component::api::IHostCompletion> completion) noexcept
        -> std::expected<void, isoline::api::HostFailure> override;

  private:
    Callback<void, isoline_component_caller_t*, isoline_component_values_t const*, isoline_host_completion_t*>
        _start;           ///< The C callback.
    Finalizer _finalizer; ///< Finalizes its context last.
};

/// What a function of an interface is bound to: nothing yet, a synchronous C callback, or an asynchronous
/// one.
using InterfaceFunctionBody = std::variant<std::monostate,
                                           std::shared_ptr<CallbackComponentFunction>,
                                           std::shared_ptr<CallbackAsyncComponentFunction>>;

/// A function of an interface: its WIT function, and the body bound to it.
struct InterfaceFunction
{
    wit::FunctionId function;      ///< Its WIT function.
    InterfaceFunctionBody body {}; ///< Its body; std::monostate while unbound.
};

/// Where an interface's resource is defined.
enum class ResourceOrigin : uint8_t
{
    Used,    ///< Another interface defines it; this one names it through `use`.
    Defined, ///< The interface defines it: the linker defines it, and its functions, under the interface.
};

/// A resource of an interface: its WIT definition, whether the interface owns it, and the type bound to it.
struct InterfaceResource
{
    wit::TypeId definition = 0;                              ///< Its definition, aliases followed.
    ResourceOrigin origin = ResourceOrigin::Used;            ///< Whether the interface defines it.
    std::optional<component::api::HostResourceType> type {}; ///< Its host type; none while unbound.
};

} // namespace isoline::c::detail

/// An interface of a host's WIT (component.h): the resolved package and the items bound.
struct isoline_component_interface_t
{
    std::shared_ptr<isoline::wit::Resolve const> resolve; ///< The resolved package.
    isoline::wit::InterfaceId interface = 0;              ///< The interface.
    std::string name;                                     ///< Its qualified name, the linker path it defines.
    /// Its functions, the resources' included, by their names in the instance (`f`, `[method]r.f`, ...).
    std::map<std::string, isoline::c::detail::InterfaceFunction, std::less<>> functions;
    /// Its resources, by their names in the interface.
    std::map<std::string, isoline::c::detail::InterfaceResource, std::less<>> resources;
};

/// The store a host function runs in (component.h), for one callback.
struct isoline_component_caller_t
{
    isoline::component::api::HostComponentContext* host; ///< The C++ call's context.
    isoline::c::detail::ComponentStoreContext* context;  ///< The C store.
};

/// A host resource type (component.h): copies share its identity.
struct isoline_component_resource_type_t
{
    isoline::component::api::HostResourceType type; ///< The type.
};
