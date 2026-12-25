// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/canonical/Layout.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::component::validate
{

/// One embedded core module as validation sees it: decoded and validated, never compiled (D10).
struct CoreModuleShape
{
    /// The validated module, from the ICoreModuleValidator. validateComponent() drops it once it has read
    /// the module's type, so a ValidatedComponent holds only the type: empty there, and empty for a module
    /// whose function bodies were refused.
    std::shared_ptr<isoline::validate::ValidatedModule const> module;
    /// For a module whose function bodies the core validator refused (bodyRefusal): the decoded module,
    /// whose type validation reads all the same. wasmparser validates a body only once the whole component
    /// has been read, so the component's own errors are reported before it; empty otherwise.
    std::shared_ptr<isoline::binary::Module const> declared {};
    /// Why a function body of the module was refused, reported once the rest of the component validated;
    /// empty for a valid module.
    std::optional<isoline::api::LoadError> bodyRefusal {};
    /// Its type, in the arena of the ValidatedComponent: its imports and exports in canonical core ids.
    types::CoreModuleTypeId type {};
};

/// An entry of a core type index space: a core function type, or a core module type.
using CoreTypeEntry = std::variant<types::CoreFunctionTypeId, types::CoreModuleTypeId>;

/// The index spaces of one scope of the pool, every entry resolved to its type in the arena, built
/// incrementally in definition order as Binary.md has it (an export, import or alias adds an entry to
/// its sort's space). Core tables, memories and globals are held by their types, concrete references
/// in the arena's canonical core ids.
struct ScopeInfo
{
    std::vector<types::TypeIdentity> types {};                ///< Sort type.
    std::vector<CoreTypeEntry> coreTypes {};                  ///< Sort core type.
    std::vector<types::CoreFunctionTypeId> coreFunctions {};  ///< Sort core func.
    std::vector<isoline::binary::TableType> coreTables {};    ///< Sort core table.
    std::vector<isoline::binary::MemoryType> coreMemories {}; ///< Sort core memory.
    std::vector<isoline::binary::GlobalType> coreGlobals {};  ///< Sort core global.
    std::vector<types::CoreFunctionTypeId> coreTags {};       ///< Sort core tag, by its function type.
    std::vector<types::CoreModuleTypeId> coreModules {};      ///< Sort core module.
    std::vector<types::CoreInstanceTypeId> coreInstances {};  ///< Sort core instance.
    std::vector<types::FunctionTypeId> functions {};          ///< Sort func.
    std::vector<types::InstanceTypeId> instances {};          ///< Sort instance.
    std::vector<types::ComponentTypeId> components {};        ///< Sort component.
    /// The lifted functions, by their index of sort func, whose parameters lower through a wide borrow view
    /// of the layouts (canonical::LayoutTable::view()): those of a component that defines `(rep i64)`
    /// resources. A lift missing here lowers through the layouts themselves.
    std::map<uint32_t, uint32_t> liftLayoutViews {};
};

/// What the bounded walks of one validation cost: the work counts tests pin the validator's time
/// bounds by, as ratios between inputs of size n and 2n, never by wall time.
struct ValidationWork
{
    uint64_t coreMatchingSteps =
        0; ///< Charged to maxCoreMatchingSteps: core imports matched, exports measured.
    uint64_t resourceWalkSteps = 0; ///< Types the free-resource walks took up, the ones skipped included.
    uint64_t exportLookupSteps =
        0;                       ///< Export alias lookups, plus the entries their name indices were built of.
    uint64_t subtypingSteps = 0; ///< The validation's TypeRelation steps.
    uint64_t layoutSteps = 0;    ///< The canonical::LayoutTable's steps: each type laid out once.
};

/// A component that passed validation: immutable, shared by every Component, plan and store built
/// from it. Only validateComponent() makes one.
struct ValidatedComponent
{
    binary::ComponentPool pool;     ///< The component as decoded.
    types::TypeArena types;         ///< Every type of every scope of the pool.
    canonical::LayoutTable layouts; ///< The layout of every value type of the arena, by TypeId.
    std::vector<ScopeInfo> scopes;  ///< Per entry of the pool, by its index: its index spaces.
    types::ComponentTypeInfo type;  ///< The root's imports and exports, typed.
    /// @ref type as an entry of the arena, which a TypeRelation compares as a component type (an import
    /// of a component a linker supplies it for); none when the arena refused it a measure past its caps.
    std::optional<types::ComponentTypeId> typeId {};
    std::vector<CoreModuleShape> coreModules; ///< The embedded core modules' types, by ordinal (D10).
    ValidationWork work {};                   ///< What validating it cost.
};

} // namespace isoline::component::validate
