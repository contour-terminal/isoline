// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <map>

#include <isoline/component/api/Linker.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/wit/Resolve.hpp>
#include <isoline/wit/WitError.hpp>

namespace isoline::wit::component
{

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
    ComponentTypeBuilder(Resolve const& resolve, isoline::component::types::TypeArena& arena):
        _resolve { resolve }, _arena { arena }
    {
    }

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

    Resolve const& _resolve;                                                ///< The graph.
    isoline::component::types::TypeArena& _arena;                           ///< Where the types go.
    std::map<TypeId, isoline::component::types::TypeId> _types;             ///< The types built.
    std::map<TypeId, isoline::component::types::ResourceTypeId> _resources; ///< The resources minted.
};

} // namespace isoline::wit::component
