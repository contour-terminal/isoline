// SPDX-License-Identifier: Apache-2.0
#pragma once
// Which function imports of a component's core modules every instantiation binds to one `context.get` or
// `context.set`, so that the module's compiled code may access the context slot itself
// (docs/superpowers/specs/2026-12-29-context-slot-intrinsics-design.md, "Which imports qualify").

#include <vector>

#include <isoline/component/runtime/ComponentPlan.hpp>
#include <isoline/component/validate/ValidatedComponent.hpp>
#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::component::runtime
{

/// The context slot imports of every core module of a component, in one pass over its plans.
///
/// An import is listed only if every place that can instantiate its module binds it to the same built-in,
/// slot and type, straight or through core instances of inline exports. A module that is exported, supplied
/// to a component instantiation or to an instance of inline exports, or reached by an outer alias, is listed
/// with nothing, as is one never instantiated. What is left out stays an ordinary import.
///
/// The work is not linear in the plans' size: one core instance supplying G import module names with K
/// functions each costs G*K lookups each time a new one is instantiated with. It is at most one lookup per
/// import per instantiation, which validation has walked already and charged to
/// ComponentLimits::maxCoreMatchingSteps.
/// @param validated The component.
/// @param plans Its plans (buildPlans()).
/// @return One list per core module, by ordinal.
/// @throws std::bad_alloc When they cannot be stored.
[[nodiscard]] std::vector<std::vector<isoline::runtime::ContextSlotImport>> contextSlotImportsOf(
    validate::ValidatedComponent const& validated, ComponentPlans const& plans);

} // namespace isoline::component::runtime
