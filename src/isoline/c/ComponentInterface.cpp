// SPDX-License-Identifier: Apache-2.0
//
// component.h: host interfaces read from the host's own WIT, their functions bound to C callbacks and their
// resources to C resource types, defined in a linker whole; and the own a host function returns.
#include <isoline/c/detail/ComponentInterface.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/isoline.h>
#include <isoline/wit/component/ComponentTypes.hpp>

namespace componentApi = isoline::component::api;
namespace detail = isoline::c::detail;
namespace wit = isoline::wit;

namespace isoline::c::detail
{

auto CallbackComponentFunction::call(component::api::HostComponentContext& host,
                                     component::canonical::Values const& args,
                                     component::canonical::ValueBuilder& results) noexcept
    -> std::expected<void, isoline::api::HostFailure>
{
    auto const failed = [](uint32_t code) {
        return std::unexpected { isoline::api::HostFailure {
            .kind = runtime::HostFailureKind::Embedder, .code = code, .mismatch = std::nullopt } };
    };
    return boundary(
        [&]() -> std::expected<void, isoline::api::HostFailure> {
            auto* const context = ComponentStoreContext::of(host.store());
            if (context == nullptr)
                return failed(0);
            auto const arguments = lendValues(args);
            arguments->store = context->weak_from_this();
            auto const builder = lendValueBuilder(results);
            builder->store = arguments->store;
            auto caller = isoline_component_caller_t { .host = &host, .context = context };
            auto* const error = _callback(&caller, arguments.get(), builder.get());
            if (error == nullptr)
                return {};
            return failed(context->parkHostError(ErrorPtr { error }));
        },
        [&] { return failed(0); });
}

} // namespace isoline::c::detail

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// A WIT error saying @p message, at @p position when it has one.
auto witError(std::string_view message,
              std::optional<isoline::text::SourcePosition> position = std::nullopt) noexcept
    -> isoline_error_t*
{
    if (!position)
        return detail::newError(ISOLINE_ERROR_WIT, 0, message);
    return detail::newError(ISOLINE_ERROR_WIT,
                            0,
                            message,
                            detail::SourcePosition { .line = position->line, .column = position->column });
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

/// The name the host's WIT text is read under, which messages name.
constexpr auto WitFileName = std::string_view { "host.wit" };

/// The text of @p length bytes at @p text; empty for none.
auto textOf(char const* text, std::size_t length) -> std::string_view
{
    return length == 0 ? std::string_view {} : std::string_view { text, length };
}

/// The name of function @p id in its instance, as a linker spells it: `f`, `[method]r.f`, ...
auto linkerNameOf(wit::Resolve const& resolve, wit::FunctionId id) -> std::string
{
    auto const& function = resolve.functionAt(id);
    auto const resourceName = function.resource ? resolve.typeAt(*function.resource).name : std::string {};
    switch (function.kind)
    {
        case wit::ast::FunctionKind::Freestanding: break;
        case wit::ast::FunctionKind::Method: return std::format("[method]{}.{}", resourceName, function.name);
        case wit::ast::FunctionKind::Static: return std::format("[static]{}.{}", resourceName, function.name);
        case wit::ast::FunctionKind::Constructor: return "[constructor]" + resourceName;
    }
    return function.name;
}

/// The type @p id names, aliases followed.
auto definitionOf(wit::Resolve const& resolve, wit::TypeId id) -> wit::TypeId
{
    while (resolve.typeAt(id).kind == wit::TypeKind::Alias)
        id = resolve.typeAt(id).children.front();
    return id;
}

/// Fills @p interfaceHandle's functions and resources from its resolved WIT.
void collectItems(isoline_component_interface_t& interfaceHandle)
{
    auto const& resolve = *interfaceHandle.resolve;
    auto const& interface = resolve.interfaceAt(interfaceHandle.interface);
    for (auto const function: interface.functions)
        interfaceHandle.functions.emplace(linkerNameOf(resolve, function),
                                          detail::InterfaceFunction { .function = function });
    for (auto const typeId: interface.types)
    {
        auto const& type = resolve.typeAt(typeId);
        auto const definition = definitionOf(resolve, typeId);
        if (resolve.typeAt(definition).kind != wit::TypeKind::Resource)
            continue;
        auto const origin = type.kind == wit::TypeKind::Resource ? detail::ResourceOrigin::Defined
                                                                 : detail::ResourceOrigin::Used;
        interfaceHandle.resources.emplace(
            type.name, detail::InterfaceResource { .definition = definition, .origin = origin });
        if (origin == detail::ResourceOrigin::Defined)
            for (auto const function: type.functions)
                interfaceHandle.functions.emplace(linkerNameOf(resolve, function),
                                                  detail::InterfaceFunction { .function = function });
    }
}

/// The WIT error @p error, positioned in the host's text.
auto witErrorOf(wit::WitError const& error) noexcept -> isoline_error_t*
{
    return detail::boundary([&] { return witError(wit::describe(error), error.position); }, outOfMemory);
}

/// Defines @p body at @p path of @p linker, with @p type: as a synchronous host function or an asynchronous
/// one, by what it is. Throws std::bad_alloc.
auto defineBody(componentApi::Linker& linker,
                std::string const& path,
                componentApi::FunctionTypeSpec const& type,
                detail::InterfaceFunctionBody const& body) -> std::expected<void, componentApi::LinkerError>
{
    struct Define
    {
        componentApi::Linker& linker;
        std::string const& path;
        componentApi::FunctionTypeSpec const& type;

        auto operator()(std::monostate /*unbound*/) const -> std::expected<void, componentApi::LinkerError>
        {
            return {}; // checked bound before anything is defined
        }
        auto operator()(std::shared_ptr<detail::CallbackComponentFunction> const& function) const
            -> std::expected<void, componentApi::LinkerError>
        {
            return linker.defineFunction(path, type, function);
        }
        auto operator()(std::shared_ptr<detail::CallbackAsyncComponentFunction> const& function) const
            -> std::expected<void, componentApi::LinkerError>
        {
            return linker.defineAsyncFunction(path, type, function);
        }
    };
    return std::visit(Define { .linker = linker, .path = path, .type = type }, body);
}

/// Binds the function @p name of @p interfaceHandle to a @p Body over @p callback, for the C entry @p entry:
/// its context finalized unless the binding takes it.
template <typename Body, typename Function>
auto bindFunction(std::string_view entry,
                  isoline_component_interface_t* interfaceHandle,
                  char const* name,
                  std::size_t nameLength,
                  Function callback,
                  void* context,
                  void(ISOLINE_CALL* finalizer)(void*)) noexcept -> isoline_error_t*
{
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (interfaceHandle == nullptr || callback == nullptr || (name == nullptr && nameLength != 0))
                return invalid(std::format("{}: an argument is NULL", entry));
            auto const found = interfaceHandle->functions.find(textOf(name, nameLength));
            if (found == interfaceHandle->functions.end())
                return witError(std::format(
                    "the interface {} has no function {}", interfaceHandle->name, textOf(name, nameLength)));
            if (!std::holds_alternative<std::monostate>(found->second.body))
                return invalid(std::format("the function {} is bound already", found->first));
            found->second.body = std::make_shared<Body>(callback, context, std::move(finalize));
            return nullptr;
        },
        outOfMemory);
}

} // namespace

// --- interfaces ----------------------------------------------------------------

isoline_error_t* ISOLINE_CALL
isoline_component_interface_new(char const* witText,
                                size_t witLength,
                                char const* interfaceName,
                                size_t interfaceNameLength,
                                isoline_component_interface_t** outInterface) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outInterface == nullptr || (witText == nullptr && witLength != 0)
                || (interfaceName == nullptr && interfaceNameLength != 0))
                return invalid("isoline_component_interface_new: an argument is NULL");
            *outInterface = nullptr;
            // Checked before a byte is copied: the reader's own cap, so that a hostile length asks for
            // nothing.
            auto const limits = wit::WitLimits {};
            if (witLength > limits.maxSourceBytes)
                return witError(std::format(
                    "{}: the WIT text is larger than {} bytes", WitFileName, limits.maxSourceBytes));
            auto const name = std::string { textOf(interfaceName, interfaceNameLength) };
            auto const package = wit::PackageSource {
                .files = { wit::SourceFile { .path = std::string { WitFileName },
                                             .text = std::string { textOf(witText, witLength) } } }
            };
            auto resolved = wit::resolve(std::span { &package, 1 }, wit::GateConfig {}, limits);
            if (!resolved)
                return witErrorOf(resolved.error());
            auto const interface = resolved->findInterface(name);
            if (!interface)
                return witError(std::format("the WIT holds no interface {}", name));
            auto result = std::make_unique<isoline_component_interface_t>(isoline_component_interface_t {
                .resolve = std::make_shared<wit::Resolve const>(*std::move(resolved)),
                .interface = *interface,
                .name = name,
                .functions = {},
                .resources = {} });
            collectItems(*result);
            *outInterface = result.release();
            return nullptr;
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL
isoline_component_interface_bind_func(isoline_component_interface_t* interfaceHandle,
                                      char const* name,
                                      size_t nameLength,
                                      isoline_component_func_callback_t callback,
                                      void* context,
                                      void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    return bindFunction<detail::CallbackComponentFunction>("isoline_component_interface_bind_func",
                                                           interfaceHandle,
                                                           name,
                                                           nameLength,
                                                           callback,
                                                           context,
                                                           finalizer);
}

isoline_error_t* ISOLINE_CALL
isoline_component_interface_bind_async_func(isoline_component_interface_t* interfaceHandle,
                                            char const* name,
                                            size_t nameLength,
                                            isoline_component_async_func_callback_t start,
                                            void* context,
                                            void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    return bindFunction<detail::CallbackAsyncComponentFunction>("isoline_component_interface_bind_async_func",
                                                                interfaceHandle,
                                                                name,
                                                                nameLength,
                                                                start,
                                                                context,
                                                                finalizer);
}

isoline_error_t* ISOLINE_CALL
isoline_component_interface_bind_resource(isoline_component_interface_t* interfaceHandle,
                                          char const* name,
                                          size_t nameLength,
                                          isoline_component_resource_type_t const* type) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (interfaceHandle == nullptr || type == nullptr || (name == nullptr && nameLength != 0))
                return invalid("isoline_component_interface_bind_resource: an argument is NULL");
            auto const found = interfaceHandle->resources.find(textOf(name, nameLength));
            if (found == interfaceHandle->resources.end())
                return witError(std::format(
                    "the interface {} has no resource {}", interfaceHandle->name, textOf(name, nameLength)));
            if (found->second.type)
                return invalid(std::format("the resource {} is bound already", found->first));
            found->second.type = type->type;
            return nullptr;
        },
        outOfMemory);
}

void ISOLINE_CALL isoline_component_interface_delete(isoline_component_interface_t* interfaceHandle) noexcept
{
    delete interfaceHandle;
}

isoline_error_t* ISOLINE_CALL isoline_component_linker_define_interface(
    isoline_component_linker_t* linker, isoline_component_interface_t const* interfaceHandle) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (linker == nullptr || interfaceHandle == nullptr)
                return invalid("isoline_component_linker_define_interface: an argument is NULL");
            // Every item is checked before anything is defined.
            auto bound = std::map<wit::TypeId, componentApi::HostResourceType> {};
            for (auto const& [name, resource]: interfaceHandle->resources)
            {
                if (!resource.type)
                    return witError(
                        std::format("the resource {} of {} is not bound", name, interfaceHandle->name));
                bound.emplace(resource.definition, *resource.type);
            }
            for (auto const& [name, function]: interfaceHandle->functions)
                if (std::holds_alternative<std::monostate>(function.body))
                    return witError(
                        std::format("the function {} of {} is not bound", name, interfaceHandle->name));
            auto binding = wit::component::LinkerResourceBinding { linker->linker, std::move(bound) };
            auto builder = wit::component::ComponentTypeBuilder { *interfaceHandle->resolve,
                                                                  linker->linker.types(),
                                                                  &binding };
            auto specs = std::vector<std::pair<std::string, componentApi::FunctionTypeSpec>> {};
            specs.reserve(interfaceHandle->functions.size());
            for (auto const& [name, function]: interfaceHandle->functions)
            {
                auto spec = builder.function(function.function);
                if (!spec)
                    return witErrorOf(spec.error());
                specs.emplace_back(std::format("{}#{}", interfaceHandle->name, name), *std::move(spec));
            }
            for (auto const& [name, resource]: interfaceHandle->resources)
                if (resource.origin == detail::ResourceOrigin::Defined)
                    if (auto defined = linker->linker.defineResource(
                            std::format("{}#{}", interfaceHandle->name, name), *resource.type);
                        !defined)
                        return invalid(defined.error().message());
            auto spec = specs.begin();
            for (auto const& [name, function]: interfaceHandle->functions)
            {
                if (auto defined = defineBody(linker->linker, spec->first, spec->second, function.body);
                    !defined)
                    return invalid(defined.error().message());
                ++spec;
            }
            return nullptr;
        },
        outOfMemory);
}

// --- resources -----------------------------------------------------------------

isoline_error_t* ISOLINE_CALL
isoline_component_resource_type_new(char const* name,
                                    size_t nameLength,
                                    isoline_resource_destroy_callback_t destroy,
                                    void* context,
                                    void(ISOLINE_CALL* finalizer)(void*),
                                    isoline_component_resource_type_t** outType) noexcept
{
    // Finalizes the context unless the type takes it.
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (outType == nullptr || (name == nullptr && nameLength != 0))
                return invalid("isoline_component_resource_type_new: an argument is NULL");
            auto destructor =
                std::make_shared<detail::CallbackResourceDestructor>(destroy, context, std::move(finalize));
            *outType =
                std::make_unique<isoline_component_resource_type_t>(
                    isoline_component_resource_type_t {
                        .type = componentApi::HostResourceType { std::string { textOf(name, nameLength) },
                                                                 std::move(destructor) } })
                    .release();
            return nullptr;
        },
        outOfMemory);
}

isoline_component_resource_type_t* ISOLINE_CALL
isoline_component_resource_type_copy(isoline_component_resource_type_t const* type) noexcept
{
    return detail::boundary(
        [&]() -> isoline_component_resource_type_t* {
            if (type == nullptr)
                return nullptr;
            return std::make_unique<isoline_component_resource_type_t>(*type).release();
        },
        [] { return static_cast<isoline_component_resource_type_t*>(nullptr); });
}

void ISOLINE_CALL isoline_component_resource_type_delete(isoline_component_resource_type_t* type) noexcept
{
    delete type;
}

isoline_error_t* ISOLINE_CALL isoline_component_new_own(isoline_component_caller_t* caller,
                                                        isoline_component_resource_type_t const* type,
                                                        uint32_t representation,
                                                        uint32_t* outResourceType) noexcept
{
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (caller == nullptr || type == nullptr || outResourceType == nullptr)
                return invalid("isoline_component_new_own: an argument is NULL");
            auto own = caller->host->newOwn(type->type, representation);
            if (!own)
                return invalid(std::format("no instantiation of the store imported the resource type {}: {}",
                                           type->type.name(),
                                           own.error().message()));
            *outResourceType = own->type.value;
            return nullptr;
        },
        outOfMemory);
}
