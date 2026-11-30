// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/component/runtime/ComponentPlan.hpp>

namespace isoline::component::runtime
{

// A component's forwarded imports: wit-component's shim (and any core instance like it) fills a function
// import of the main module with a forwarder (runtime/Forwarders.hpp), a function that calls one element of
// its own table, because the function the element will hold is lowered with the main module's memory and
// so exists only once the main module does; the fixup module fills the table afterwards. Every call of such
// an import runs the forwarder: a frame, a poll and a call_indirect more than the call it makes.
//
// Once no core code can change the table any more, the forwarder always makes the same call, and the import
// is bound to the element's function itself when the plan's run ends (ComponentStore). The plan proves it
// from the core modules' code, never from the producer's names: the table is defined by a module of the
// component that writes it with no instruction (runtime::writtenTables()), and every other core instance the
// plan hands the table to (an argument naming the instance, or a synthesized instance of an alias of its
// export) imports it into a module of the component that neither writes nor exports it. A core module the
// component imports or aliases from outside has unknown code: an instance of one that might receive the
// table, or a forwarder whose table it might hold, forwards nothing.
//
// The bytes are untrusted, so the proof is linear in them: one forward pass over each plan's steps resolves
// every function and table a core instance imports or exports to where it is defined, as each instance is
// defined, from the sorted origins of the instances before it, with no recursion. An instance of a core
// module keeps only where its imports are defined and finds its exports through its module's, so what the
// proof holds grows with the instances plus the exports, never with their product. Each core module's code is
// scanned once, for the tables it writes, and only when a table it writes matters. Its work is charged to
// what validation left of ComponentLimits::maxCoreMatchingSteps; a proof that would take more forwards
// nothing, as forwarding only ever saves a frame.

/// A function import of a core instance of a plan that a forwarder fills whose table no core code can change
/// once the plan has run.
struct ForwardedImport
{
    uint32_t coreInstance = 0; ///< The importing core instance's slot (InstantiateCore::slot).
    uint32_t function = 0;     ///< The import's function index in its module.

    bool operator==(ForwardedImport const&) const = default;
};

/// The forwarded imports of a component's plans, and the work proving them took.
struct PlannedForwarding
{
    /// Per plan index, its forwarded imports, in slot order of their core instances, then import order; each
    /// empty when the work exceeded its budget.
    std::vector<std::vector<ForwardedImport>> imports;
    /// The work charged: one step per import, export, argument, alias and slot resolved, per instruction a
    /// module's scan reads, per forwarder recognized and per table proven, and one per 64 bytes of a name
    /// times the depth of each search that compares it.
    uint64_t steps = 0;
};

/// The forwarded imports of each plan.
/// @param plans The plans.
/// @param modules The component's decoded core modules, by ordinal (DefineCoreModule::ordinal); each
///        must be valid, its imports and exports of the shape the component validated.
/// @param budget The steps the proof may take; past them, no plan forwards any import.
/// @return Per plan index, its forwarded imports, and the steps taken.
/// @throws std::bad_alloc When they cannot be stored.
[[nodiscard]] PlannedForwarding planForwarding(ComponentPlans const& plans,
                                               std::span<isoline::binary::Module const* const> modules,
                                               uint64_t budget);

} // namespace isoline::component::runtime
