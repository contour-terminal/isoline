// SPDX-License-Identifier: Apache-2.0
#pragma once
// What the two sides of a canonical call are bound by, and how a call fails: shared by the calls, the
// built-ins and the threads that run them, without the store's header.

#include <cstdint>
#include <functional>
#include <optional>
#include <variant>

#include <isoline/api/Extern.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/types/TypeArena.hpp>

namespace isoline::component::runtime
{

class ResourceBindings;

/// How a component call failed: a trap of the canonical ABI or of a core call, or a host function's
/// failure (R13), which the api layer reports as such rather than as a trap. Either locks the store down.
using CallError = std::variant<canonical::Trap, isoline::api::HostFailure>;

/// The arguments of a component call: lifted for it (owned, destroyed once lowered into the callee), or
/// lent by the embedder, which keeps them (R16).
using CallArguments = std::variant<canonical::Values, std::reference_wrapper<canonical::Values const>>;

/// The canonical options of one `canon lift` or `canon lower`, resolved to the core entities of the
/// instance that defines it.
struct ResolvedOptions
{
    std::optional<isoline::api::Memory> memory {};                        ///< `memory`, if given.
    std::optional<isoline::api::Function> realloc {};                     ///< `realloc`, if given.
    std::optional<isoline::api::Function> postReturn {};                  ///< `post-return`, if given.
    canonical::StringEncoding encoding = canonical::StringEncoding::Utf8; ///< `string-encoding`.
    /// The pointer type of `memory`'s addresses (P12 D16); I32 without one.
    canonical::PointerType pointer = canonical::PointerType::I32;
    canonical::AsyncOption abi =
        canonical::AsyncOption::Sync;                  ///< `async`: whether it crosses asynchronously.
    std::optional<isoline::api::Function> callback {}; ///< `callback`, if given: a stackless lift.

    /// The options its core signature depends on (flattenFunction()).
    /// @return Them.
    [[nodiscard]] canonical::AbiOptions abiOptions() const noexcept
    {
        return canonical::AbiOptions { .async = abi,
                                       .callback = callback ? canonical::CallbackOption::Present
                                                            : canonical::CallbackOption::None,
                                       .pointer = pointer };
    }
};

/// What one side of a canonical call is typed in and bound by: the component's arena and layouts, and
/// the instance whose resources its types name.
struct InstanceSide
{
    uint32_t instance = 0;                           ///< The component instance.
    types::TypeArena const* arena = nullptr;         ///< Its component's types; never null.
    canonical::LayoutTable const* layouts = nullptr; ///< Their layouts; never null.
    ResourceBindings const* bindings = nullptr;      ///< Its resource bindings; never null.
};

} // namespace isoline::component::runtime
