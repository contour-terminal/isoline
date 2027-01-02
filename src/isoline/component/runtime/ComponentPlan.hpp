// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <isoline/component/binary/Component.hpp>
#include <isoline/component/runtime/RecordBytes.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/ValidatedComponent.hpp>

namespace isoline::component::runtime
{

// One plan per component definition (D1): the definitions of one entry of the pool, as linear steps,
// every reference resolved to a slot of that definition's own index spaces. A slot of sort s and index i
// holds what entry i of the index space of s holds at run time, so a step names its operands by the
// indices the component's own definitions use. Nothing is inlined across component definitions: a
// nested component is a slot holding its plan, and instantiating it runs that plan, so plans are
// linear in the component however often it instantiates its children.
//
// Slots of sort CoreType and Value are never filled: core types are static, and values are refused
// before validation (🪙). A type slot holds a runtime resource type when the entry is a resource, and
// nothing otherwise; only the definitions that can name a resource have a step (an outer alias of a type
// from an enclosing component never can).

/// The slots of a plan: per sort, the entries of that index space, equal to the counts validation
/// made (validate::ScopeInfo).
struct SlotCounts
{
    std::array<uint32_t, binary::SortCount> bySort {}; ///< Per binary::Sort, by its value.

    /// The slots of one sort.
    /// @param sort The sort.
    /// @return Their count.
    [[nodiscard]] uint32_t operator[](binary::Sort sort) const noexcept
    {
        return bySort[static_cast<std::size_t>(sort)];
    }

    /// Two counts are equal when every sort's is.
    bool operator==(SlotCounts const&) const = default;
};

/// An embedded core module: the slot holds the module of its ordinal (D10), loaded once per Component.
struct DefineCoreModule
{
    uint32_t slot = 0;    ///< The core module slot defined.
    uint32_t ordinal = 0; ///< The module's ordinal, pre-order over the pool.
};

/// A nested component: the slot holds its plan together with the slots of the plan run defining it,
/// which the nested plan's outer aliases read (OuterSlot).
struct DefineComponent
{
    uint32_t slot = 0; ///< The component slot defined.
    uint32_t plan = 0; ///< The plan's index in ComponentPlans, which is its pool index.
};

/// An import: the slot holds what instantiation supplies for import @ref import of the plan.
struct ImportSlot
{
    binary::Sort sort = binary::Sort::Func; ///< The sort of the slot defined.
    uint32_t slot = 0;                      ///< The slot defined.
    uint32_t import = 0;                    ///< The import's index in ComponentPlan::imports.
};

/// One argument of a core instantiation: an import module name and the core instance supplying it.
struct CoreArgument
{
    std::string name;          ///< The import module name.
    uint32_t coreInstance = 0; ///< The core instance slot supplying it.
};

/// `(core instance (instantiate m arg*))`: instantiates the core module in a slot.
struct InstantiateCore
{
    uint32_t slot = 0;                      ///< The core instance slot defined.
    uint32_t module = 0;                    ///< The core module slot instantiated.
    std::vector<CoreArgument> arguments {}; ///< The arguments, in encoded order.
};

/// One export of a synthesized core instance: a core definition of this plan, by name.
struct CoreExportSlot
{
    std::string name;                               ///< The export's name.
    binary::CoreSort sort = binary::CoreSort::Func; ///< The sort exported.
    uint32_t slot = 0;                              ///< The slot of that sort exported.
};

/// A core instance of inline exports: no module runs, the slots are gathered under names.
struct SynthesizeCoreInstance
{
    uint32_t slot = 0;                      ///< The core instance slot defined.
    std::vector<CoreExportSlot> exports {}; ///< The exports, in encoded order.
};

/// `canon lift`: a component function calling a core function through the canonical ABI.
struct LiftFunction
{
    uint32_t slot = 0;                           ///< The function slot defined.
    uint32_t coreFunction = 0;                   ///< The core function slot lifted.
    types::FunctionTypeId type {};               ///< Its component function type, in the arena.
    std::vector<binary::CanonOption> options {}; ///< Its options; their indices are slots of their sorts.
};

/// `canon lower`: a core function calling a component function through the canonical ABI.
struct LowerFunction
{
    uint32_t slot = 0;                           ///< The core function slot defined.
    uint32_t function = 0;                       ///< The function slot lowered.
    types::FunctionTypeId type {};               ///< That function's type, in the arena.
    std::vector<binary::CanonOption> options {}; ///< Its options; their indices are slots of their sorts.
};

/// Any other canonical built-in (`resource.new`, `task.return`, …): a core function.
struct DefineBuiltin
{
    uint32_t slot = 0;                                                ///< The core function slot defined.
    binary::CanonBuiltin builtin = binary::CanonBuiltin::ResourceNew; ///< The built-in.
    /// Its immediates, as CanonDefinition stores them; a type index is a type slot.
    std::vector<uint32_t> immediates {};
    std::vector<binary::CanonOption> options {}; ///< Its options; their indices are slots of their sorts.
    /// The value type its `resultlist` names, resolved in the arena: `task.return`'s result, if any.
    std::optional<types::TypeId> valueType {};
    /// The core function type its core type index names: `thread.new-indirect`'s start type.
    std::optional<isoline::binary::FuncType> startType {};
};

/// A resource type definition: each run mints a fresh runtime resource type (D5).
struct DefineResourceType
{
    uint32_t slot = 0;                     ///< The type slot defined.
    types::ResourceTypeId resource {};     ///< The resource the validator gave the definition.
    std::optional<uint32_t> destructor {}; ///< Its destructor's core function slot, if any.
};

/// An alias source: an export of a component instance in a slot.
struct InstanceExport
{
    uint32_t instance = 0; ///< The instance slot.
    std::string name;      ///< The export's name.
};

/// An alias source: an export of a core instance in a slot.
struct CoreInstanceExport
{
    uint32_t coreInstance = 0; ///< The core instance slot.
    std::string name;          ///< The export's name.
};

/// An alias source: a slot of this plan or of an enclosing one (`alias outer n`), which the definition
/// reaches through the component values it was defined in: each DefineComponent's value keeps the slots
/// of the plan run that defined it, so an outer alias reads them wherever the component is instantiated.
struct OuterSlot
{
    uint32_t count = 0; ///< The enclosing definitions to count outward; 0 is this plan's own slots.
    uint32_t slot = 0;  ///< The slot there, of the alias's sort.
};

/// Where an alias takes its value from.
using AliasSource = std::variant<InstanceExport, CoreInstanceExport, OuterSlot>;

/// An alias: the slot holds the value of its source.
struct AliasSlot
{
    binary::Sort sort = binary::Sort::Func; ///< The sort of the slot defined.
    uint32_t slot = 0;                      ///< The slot defined.
    AliasSource source;                     ///< Where the value comes from.
};

/// A named slot: an argument of a component instantiation, or an export of a synthesized instance.
struct NamedSlot
{
    std::string name;       ///< The name.
    binary::SortIndex item; ///< The slot named.
};

/// `(instance (instantiate c arg*))`: runs the plan of the component in a slot with these arguments.
///
/// The component is a slot, not a plan, as it may be imported or aliased; a nested component's slot
/// holds its own plan.
struct InstantiateComponent
{
    uint32_t slot = 0;                   ///< The instance slot defined.
    uint32_t component = 0;              ///< The component slot instantiated.
    std::vector<NamedSlot> arguments {}; ///< The arguments, ordered by name (byte-wise), for lookups.
};

/// An instance of inline exports: no component runs, the slots are gathered under names.
struct SynthesizeInstance
{
    uint32_t slot = 0;                 ///< The instance slot defined.
    std::vector<NamedSlot> exports {}; ///< The exports, in encoded order.
};

/// An export: it adds an entry to its sort's index space, holding the value it exports.
struct ExportSlot
{
    binary::Sort sort = binary::Sort::Func; ///< The sort exported.
    uint32_t slot = 0;                      ///< The slot defined.
    uint32_t source = 0;                    ///< The slot exported.
    uint32_t exportIndex = 0;               ///< The export's index in ComponentPlan::exports.
};

/// One step of a plan, each defining one slot.
using PlanStep = std::variant<DefineCoreModule,
                              DefineComponent,
                              ImportSlot,
                              InstantiateCore,
                              SynthesizeCoreInstance,
                              LowerFunction,
                              LiftFunction,
                              DefineBuiltin,
                              DefineResourceType,
                              AliasSlot,
                              InstantiateComponent,
                              SynthesizeInstance,
                              ExportSlot>;

/// An import of a plan, which instantiation supplies by name.
struct ImportRequirement
{
    std::string name;                       ///< The import's name.
    binary::Sort sort = binary::Sort::Func; ///< Its sort.
    uint32_t slot = 0;                      ///< The slot it fills.
};

/// An export of a plan: a name and the slot it exports.
struct ExportBinding
{
    std::string name;       ///< The export's name.
    binary::SortIndex item; ///< The slot exported (the entry the export added).
};

/// Whether an instance of a component may block on a stack (P12 D2): decided once, at load, from its
/// definitions, so that one that cannot keeps the synchronous path, with no fiber and no scheduler.
enum class CanBlock : uint8_t
{
    No,  ///< None of its definitions blocks on a stack: its calls run on their caller's.
    Yes, ///< One may: its calls run on fibers of their own.
};

/// Whether an instance of a component reads the thread its code runs on (`context.get`, `context.set`,
/// `thread.index`): decided once, at load, so that only the calls of one that does run under a thread record
/// of their own where a call could do without (the direct route, which keeps none).
enum class ThreadUse : uint8_t
{
    None,  ///< None of its definitions reads its thread.
    Reads, ///< One does.
};

/// The canonical built-ins that read the current thread (ThreadUse::Reads). A new one is a row.
inline constexpr auto ThreadReadingBuiltins = std::to_array<binary::CanonBuiltin>({
    binary::CanonBuiltin::ContextGet,
    binary::CanonBuiltin::ContextSet,
    binary::CanonBuiltin::ThreadIndex,
});

/// Whether a canonical built-in may block the stack that calls it (P12 D2, reconciliation items 14 and
/// 23). A built-in taking `async` (an immediate, or the option) blocks only without it.
enum class Blocking : uint8_t
{
    Never, ///< It returns without suspending.
    May,   ///< It may suspend its thread, or makes a thread that needs a fiber of its own.
};

/// One row of BlockingBuiltinTable.
struct BlockingRow
{
    binary::CanonBuiltin builtin; ///< The built-in.
    Blocking blocking;            ///< Whether it may block.
};

/// Every canonical built-in, in enumerator order, with whether it may block (D2): `waitable-set.wait`, the
/// stream and future copies and cancels and `subtask.cancel` without `async`, the `thread.*` built-ins that
/// suspend or yield, and those that make a stackful thread (`thread.new-indirect`, the 🧵② spawns). `lift`
/// and `lower` are decided by canBlockOf() from their types and options. A new blocking built-in is a row.
inline constexpr auto BlockingBuiltinTable = std::to_array<BlockingRow>({
    { .builtin = binary::CanonBuiltin::Lift, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::Lower, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ResourceNew, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ResourceDrop, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ResourceRep, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::BackpressureInc, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::BackpressureDec, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::TaskReturn, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::TaskCancel, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ContextGet, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ContextSet, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::SubtaskCancel, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::SubtaskDrop, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::StreamNew, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::StreamRead, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::StreamWrite, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::StreamCancelRead, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::StreamCancelWrite, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::StreamDropReadable, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::StreamDropWritable, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::StreamForward, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::FutureNew, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::FutureRead, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::FutureWrite, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::FutureCancelRead, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::FutureCancelWrite, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::FutureDropReadable, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::FutureDropWritable, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::FutureForward, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ErrorContextNew, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ErrorContextDebugMessage, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ErrorContextDrop, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::WaitableSetNew, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::WaitableSetWait, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::WaitableSetPoll, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::WaitableSetDrop, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::WaitableJoin, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ThreadIndex, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ThreadNewIndirect, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadResumeLater, .blocking = Blocking::Never },
    { .builtin = binary::CanonBuiltin::ThreadSuspend, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadYield, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadSuspendThenResume, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadYieldThenResume, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadSuspendThenPromote, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadYieldThenPromote, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadSpawnRef, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadSpawnIndirect, .blocking = Blocking::May },
    { .builtin = binary::CanonBuiltin::ThreadAvailableParallelism, .blocking = Blocking::Never },
});

static_assert(
    [] {
        auto expected = std::size_t { 0 };
        for (auto const& row: BlockingBuiltinTable)
        {
            if (static_cast<std::size_t>(row.builtin) != expected)
                return false;
            ++expected;
        }
        return expected == static_cast<std::size_t>(binary::LastCanonBuiltin) + 1;
    }(),
    "BlockingBuiltinTable must hold one row per CanonBuiltin, in enumerator order");

/// The plan of one entry of the pool. A type scope's plan is empty: it defines no runtime values.
struct ComponentPlan
{
    std::vector<PlanStep> steps {};            ///< In definition order.
    SlotCounts slots {};                       ///< Its index spaces' sizes.
    std::vector<ImportRequirement> imports {}; ///< Its imports, in definition order.
    std::vector<ExportBinding> exports {};     ///< Its exports, in definition order.
    /// Whether an instance of it may block (canBlockOf()); a nested component's plan decides its own.
    CanBlock canBlock = CanBlock::No;
    /// Whether an instance of it reads its thread (threadUseOf()); a nested component's plan decides its own.
    ThreadUse threadUse = ThreadUse::None;
    /// What an instance of it keeps whatever it is given (fixedRecordsOf()); a nested component's plan counts
    /// its own.
    ComponentRecords fixedRecords {};
};

/// Every plan of a validated component, by pool index: the root's is 0.
struct ComponentPlans
{
    std::vector<ComponentPlan> plans {}; ///< One per entry of the pool.
};

/// Whether an instance of @p plan may block on a stack (P12 D2), in one pass over its steps: a stackful
/// async lift (`async` without `callback`), a synchronous lower of an async-typed function, or a built-in
/// whose BlockingBuiltinTable row is Blocking::May and whose definition does not take `async` (its Async
/// immediate, or the option). A callback lift and an async lower alone never block: a callback's core
/// call returns to its loop, and an async lower returns the subtask's status (reconciliation item 14). A
/// nested component's steps are its own plan's, not this one's.
/// @param arena The arena of the plan's function types.
/// @param plan The plan.
/// @return Yes when one of its steps may block.
[[nodiscard]] CanBlock canBlockOf(types::TypeArena const& arena, ComponentPlan const& plan) noexcept;

/// Whether an instance of @p plan reads its thread: a built-in of ThreadReadingBuiltins among its steps. A
/// nested component's steps are its own plan's, not this one's.
/// @param plan The plan.
/// @return Reads when one of its steps is such a built-in.
[[nodiscard]] ThreadUse threadUseOf(ComponentPlan const& plan) noexcept;

/// What an instance of @p plan keeps whatever it is given, in one pass over its steps: all but its core
/// module instances, whose exports are the module's, and its bound resources. A nested component's steps are
/// its own plan's, not this one's.
/// @param plan The plan, its slots and exports in place.
/// @return The records, which an instance's frame is charged for.
[[nodiscard]] ComponentRecords fixedRecordsOf(ComponentPlan const& plan) noexcept;

/// The plans of a validated component: one per entry of its pool, each definition a step or none, so
/// O(definitions) in time and memory whatever the component instantiates.
///
/// Infallible after validation: every index a definition names is in bounds, and every outer alias
/// reaches an enclosing component (validateComponent()).
/// @param validated The component.
/// @return Its plans.
/// @throws std::bad_alloc When they cannot be stored.
[[nodiscard]] ComponentPlans buildPlans(validate::ValidatedComponent const& validated);

} // namespace isoline::component::runtime
