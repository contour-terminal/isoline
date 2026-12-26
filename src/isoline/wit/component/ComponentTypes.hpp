// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <map>
#include <optional>

#include <isoline/component/api/Linker.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitError.hpp>

namespace isoline::wit::component
{

/// How a WIT resource the host implements becomes the resource type a linker already knows it by (the P17b
/// amendment's resource binding): so that a host function built from WIT checks the guest's handles against
/// the host's own HostResourceType, not a fresh resource of the arena.
class IResourceBinding
{
  public:
    virtual ~IResourceBinding() = default;

    /// The arena the handle types it gives are interned in: the builder's (checked).
    [[nodiscard]] virtual isoline::component::types::TypeArena const& arena() const noexcept = 0;

    /// The handle type of a WIT resource, if it is bound.
    /// @param resource A WIT resource's definition, aliases followed.
    /// @param kind ValueKind::Own or ValueKind::Borrow.
    /// @return None when @p resource is not bound, which the builder mints a resource for; else its handle
    ///         type, or why it could not be made.
    [[nodiscard]] virtual std::optional<WitResult<isoline::component::types::TypeId>> handle(
        TypeId resource, isoline::component::types::ValueKind kind) = 0;

  protected:
    IResourceBinding() = default;
    IResourceBinding(IResourceBinding const&) = default;
    IResourceBinding& operator=(IResourceBinding const&) = default;
    IResourceBinding(IResourceBinding&&) = default;
    IResourceBinding& operator=(IResourceBinding&&) = default;
};

/// The resource binding of a linker: each bound WIT resource is a HostResourceType, whose handle types the
/// linker makes (Linker::ownType(), Linker::borrowType()), in the linker's arena.
class LinkerResourceBinding final: public IResourceBinding
{
  public:
    /// @param linker The linker the host functions are defined in; outlives the binding.
    /// @param resources The host's resource type of each bound WIT resource, by its definition.
    LinkerResourceBinding(isoline::component::api::Linker& linker,
                          std::map<TypeId, isoline::component::api::HostResourceType> resources):
        _linker { linker }, _resources { std::move(resources) }
    {
    }

    /// The linker's arena.
    [[nodiscard]] isoline::component::types::TypeArena const& arena() const noexcept override
    {
        return _linker.types();
    }

    /// @copydoc IResourceBinding::handle
    [[nodiscard]] std::optional<WitResult<isoline::component::types::TypeId>> handle(
        TypeId resource, isoline::component::types::ValueKind kind) override;

  private:
    isoline::component::api::Linker& _linker;                               ///< Makes the types.
    std::map<TypeId, isoline::component::api::HostResourceType> _resources; ///< The bound resources.
};

/// Builds the component-model types of resolved WIT in a TypeArena: the seam between WIT and P11's types,
/// which the wasm-tools oracle checks and the generated bindings define host functions with.
///
/// Each WIT resource becomes one resource type of the arena, minted on first use, so that every
/// interface naming it (through `use`, `own`, `borrow` or the resource itself) names the one type. A
/// resource named as a value is an `own` of it, as in WIT. Types are built with an explicit post-order
/// stack and memoized, so no type is built twice and nothing recurses over WIT structure.
class ComponentTypeBuilder
{
  public:
    /// A builder over @p resolve, interning into @p arena; both must outlive it.
    ComponentTypeBuilder(Resolve const& resolve, isoline::component::types::TypeArena& arena) noexcept:
        ComponentTypeBuilder { resolve, arena, nullptr }
    {
    }

    /// A builder over @p resolve, interning into @p arena, that asks @p binding for the handle types of the
    /// resources it binds (every `own`, `borrow`, resource named as a value and method `self`) and mints
    /// the rest; all three must outlive it.
    /// @param binding The binding; none when null. Precondition (checked): its arena is @p arena.
    ComponentTypeBuilder(Resolve const& resolve,
                         isoline::component::types::TypeArena& arena,
                         IResourceBinding* binding) noexcept;

    /// The component value type of a WIT type.
    /// @param root A type of the graph.
    /// @return Its value type, or `UnsupportedFeature` naming the arena's cap it exceeds.
    [[nodiscard]] WitResult<isoline::component::types::TypeId> type(TypeId root);

    /// The component function type of a WIT function: a method takes `self: borrow<resource>` first,
    /// a constructor without a result returns `own<resource>`.
    /// @param id A function of the graph.
    /// @return Its type, as a linker defines host functions with.
    [[nodiscard]] WitResult<isoline::component::api::FunctionTypeSpec> function(FunctionId id);

    /// The resource type a WIT resource is.
    /// @param resource A resource type of the graph, or an alias of one.
    /// @return Its resource type, minted on first use; `TypeMismatch` when @p resource is no resource.
    [[nodiscard]] WitResult<isoline::component::types::ResourceTypeId> resource(TypeId resource);

  private:
    /// Follows aliases to the type they name.
    [[nodiscard]] TypeId underlying(TypeId type) const;

    /// Builds one type whose parts are built.
    [[nodiscard]] WitResult<isoline::component::types::TypeId> build(TypeId id);

    /// The handle type of @p kind of the resource @p resource names, made by the binding when it binds it,
    /// else over a minted resource.
    [[nodiscard]] WitResult<isoline::component::types::TypeId> handle(
        TypeId resource, isoline::component::types::ValueKind kind);

    Resolve const& _resolve;                                                ///< The graph.
    isoline::component::types::TypeArena& _arena;                           ///< Where the types go.
    IResourceBinding* _binding;                                             ///< The bound resources; or none.
    std::map<TypeId, isoline::component::types::TypeId> _types;             ///< The types built.
    std::map<TypeId, isoline::component::types::ResourceTypeId> _resources; ///< The resources minted.
};

} // namespace isoline::wit::component
