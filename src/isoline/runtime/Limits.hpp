// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include <isoline/binary/Types.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace isoline::runtime
{

/// The resources a store caps, each at construction (StoreLimits) and each refused by name.
///
/// The enumerators are the rows of LimitTable, in the same order; adding a limit is adding an
/// enumerator here, a field to StoreLimits and a row there.
enum class Limit : uint8_t
{
    CallDepth,         ///< Wasm frames in progress at once; past it, CallStackExhausted.
    StackValues,       ///< The static costs of the frames in progress; past it, CallStackExhausted.
    NestedInvocations, ///< Invocations in progress at once, host-nested ones included.
    MemoryBytes,       ///< The bytes of every memory of the store together.
    TableElements,     ///< The elements of every table of the store together.
    Memories,          ///< The memories of the store.
    Tables,            ///< The tables of the store.
    Instances,         ///< The module instances of the store.
    Exceptions,        ///< The exceptions the store holds; past it, ExceptionLimitExceeded.
    ExceptionValues,   ///< The payload values of those exceptions together.
    Types,             ///< The interned function types, weighted 1 + params + results each.
    Tags,              ///< The tags of the store.
    /// The steps of the outermost invocation on the thread's own stack (a fiber's invocations charge the host
    /// entry that resumed them); past it, StepLimitExceeded.
    Steps,
    Functions,   ///< The functions of the store, host functions and module instances' alike.
    GcHeapBytes, ///< The bytes the GC heap reserves, both halves; past it, AllocationLimitExceeded.
    HostRoots,   ///< The GC references the host owns at once (D9).
    /// The bytes of the records of the store's module instances and of what they define (InstanceBytes.hpp).
    InstanceBytes,
};

/// The last Limit enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastLimit = Limit::InstanceBytes;

/// The limits a store keeps to, fixed at its construction: everything a guest may claim of the host's
/// stack and memory. Every count and size here caps the whole store, all its instances together, so
/// that a module of many memories or tables cannot multiply a per-entity cap.
struct StoreLimits
{
    /// How many Wasm frames may be live at once before a call traps with CallStackExhausted.
    ///
    /// The scope is part of the cross-engine contract: the depth counts the Wasm frames of every
    /// invocation of the store in progress, on every stack, suspended fibers' included, not of one. A host
    /// function that invokes Wasm again (HostContext::invoke(), or an instantiation's start function) nests
    /// within the depth of the call that reached it, so Wasm → host → Wasm recursion is cut at the same call
    /// in every engine. Host frames take no depth (maxNestedInvocations bounds them).
    uint32_t maxCallDepth = 10'000;

    /// The stack values the frames in progress may cost together, host-nested invocations' included, on every
    /// stack, suspended fibers' too, before a call traps with CallStackExhausted. The charge is counted in
    /// values, the same in every engine; what a value takes in bytes is each engine's own:
    /// reference::ValueBytes on the reference interpreter's stacks (a runtime::Value, its size the standard
    /// library's variant's), and on the interpreter's slot chunks at most interpreter::SlotBytesPerValue,
    /// which docs/interpreter.md's chunk bound ("Calls, frames and the slot stack") scales by a constant
    /// factor. The default, 4 Mi values, is tens of MiB on the reference engine.
    ///
    /// A Wasm frame costs validate::ValidatedModule::frameCost(), params + locals + its most operands +
    /// its deepest label nesting + 1, and a host frame hostFrameCost(), params + results + 1: static
    /// costs, so the call that exhausts the stack is the same in every engine (the deterministic stack
    /// limit). The + 1 charges a frame that holds nothing, so that (func $r (call $r)) is not free.
    ///
    /// The order at a callee entry is part of that contract: first the FunctionEntry poll (the
    /// interrupt, then one step), then, for a Wasm callee, the depth (maxCallDepth), then this charge.
    /// So a call refused for its stack has cost its step, and a call that would exceed both the step
    /// budget and the stack traps with StepLimitExceeded. A tail call gives its caller's charge back
    /// before it charges the callee's.
    uint64_t maxStackValues = uint64_t { 1 } << 22;

    /// How many invocations may be in progress at once per stack (ExecutionContext): the outermost on one
    /// stack and those host functions nest within it; a fiber's are its own count. Each nesting takes host
    /// stack (a few frames, kilobytes under sanitizers), so this keeps Wasm → host → Wasm recursion from
    /// overflowing it; one more traps with CallStackExhausted. 100 leaves a wide margin: under ASan an 8 MiB
    /// stack overflowed at about 240 nestings, and a release build's nesting takes 1–2 KB. Every
    /// HostContext::invoke() is one more, so a component-model call crossing N core instances through host
    /// adapters nests N + 1.
    uint32_t maxNestedInvocations = 100;

    /// The bytes all memories of the store may hold together. A shared memory counts its effective maximum,
    /// charged once: its declared maximum clamped to what is left, less the minimum bytes of the memories its
    /// instance defines after it (D4), so that an instance whose demand fits never fails on a later memory.
    uint64_t maxMemoryBytes = uint64_t { 1 } << 32;

    /// The elements all tables of the store may hold together.
    uint64_t maxTableElements = 10'000'000;

    /// How many memories the store may hold.
    uint32_t maxMemories = 10'000;

    /// How many tables the store may hold.
    uint32_t maxTables = 100'000;

    /// How many module instances the store may hold.
    ///
    /// It counts instances, not their size, which maxInstanceBytes bounds: a component instantiates its core
    /// modules as often as it likes.
    uint32_t maxInstances = 10'000;

    /// How many exceptions the store may hold at once; a throw past it traps with ExceptionLimitExceeded.
    /// An allocation on a full arena first collects (PollSite::Collection) and reclaims what no
    /// root reaches; escaped exceptions are never reclaimed, so this bounds those a guest may pin.
    uint32_t maxExceptions = 65'536;

    /// How many payload values the exceptions together may hold; a throw past it traps with
    /// ExceptionLimitExceeded.
    uint64_t maxExceptionValues = uint64_t { 1 } << 20;

    /// The type units the store's interned types may take together: each type, interned once however many
    /// modules use it, takes its params and results (a function type), its fields (a struct type) or 1 (an
    /// array type), plus its supertype display's depth + 1 TypeIds (Store::typeUnits()), so a wide or a
    /// deep type costs what it holds. A display is at most binary::MaxSubtypeDepth + 1 TypeIds long.
    uint64_t maxTypes = 1'000'000;

    /// How many tags the store may hold.
    uint32_t maxTags = 1'000'000;

    /// How many steps the outermost invocation may take, the invocations nested in it included: what
    /// each poll's PollSiteTable row charges (stepsCharged()). Poll sites are
    /// Wasm-level places, so the same module, inputs and limits exhaust the budget at the same point
    /// in every engine, in both execution modes. Past it, StepLimitExceeded. Every outermost
    /// invocation, and every outermost instantiation, starts a fresh budget, but for the calls and
    /// instantiations made in a SharedInvocationScope opened outside every call, which share its budget,
    /// start functions included; an instantiation a host
    /// function makes is nested in the call that reached the host, and shares its budget. An import bound
    /// past its forwarder (Store::bindForwarder()) is called without the forwarder's poll at entry, so each
    /// of its calls takes one step fewer than the same call through the forwarder. The default is no limit.
    uint64_t maxSteps = std::numeric_limits<uint64_t>::max();

    /// How many functions the store may hold: the host functions defined in it and every instance's own.
    /// Instantiation checks an instance's against what is left before it changes the store, as it checks
    /// the types. A store whose code calls through dispatch rows (the compiled engine's) reserves address
    /// space for this many at its creation (runtime::DispatchRowTable): 24 bytes each, 96 MiB by default,
    /// committed only as functions are added, a page per 170 of them.
    uint32_t maxFunctionInstances = 4'194'304;
    /// How many bytes the GC heap may reserve at once, both semispaces included (D4): a collection's peak
    /// never exceeds it, so a guest holds at most half of it live. Past it, an allocation traps with
    /// AllocationLimitExceeded, and an instantiation's is refused. At most
    /// garbagecollection::MaxHeapBytes, two halves of the u32 offset range.
    uint64_t maxGcHeapBytes = uint64_t { 1 } << 30;

    /// How many GC references the host may own at once (D9): each a slot of the store's root table. At most
    /// MaxHostRoots, the slot index's bits in a handle.
    uint32_t maxHostRoots = 65'536;

    /// How many bytes the records of the store's module instances may take: each instance's index spaces,
    /// element segments (16 bytes an item), data views and exports, and one record for every function, table,
    /// memory, global, tag and type of the store, a host's as well (InstanceBytes.hpp), but neither a
    /// memory's bytes nor a table's elements, which have limits of their own; and, of a component store, what
    /// it keeps of its component instances (component/runtime/RecordBytes.hpp). An upper bound, the same in
    /// every engine and on every platform, that only grows: no instance is removed, and a dropped segment is
    /// not taken off. Instantiation checks an instance's before it takes any of it.
    uint64_t maxInstanceBytes = uint64_t { 1 } << 30;
};

/// The most host roots a store may allow (StoreLimits::maxHostRoots): 2^20, the slot index's bits in a
/// handle (D9).
inline constexpr auto MaxHostRoots = uint32_t { 1 } << 20;

/// The static stack cost of a host function's frame, charged against StoreLimits::maxStackValues
/// while it runs: params + results + 1.
/// @param type The host function's type.
/// @return Its cost in stack values.
[[nodiscard]] constexpr uint64_t hostFrameCost(binary::FuncType const& type) noexcept
{
    return uint64_t { type.params.size() } + type.results.size() + 1;
}

/// What one shared memory is made with (runtime::SharedLinearMemory), fixed at its creation: the limits that
/// belong to the memory rather than to any one store, since several stores on several threads use it. Each
/// field is a row of SharedMemoryLimitTable.
struct SharedMemoryOptions
{
    /// The most bytes a shared memory the embedder creates may reach (D4's clamp of its maximum). It does not
    /// cap a store's own, which only what is left of the store's StoreLimits::maxMemoryBytes caps, so that a
    /// memory64 maximum past 4 GiB stands under a budget that holds it. 4 GiB by default.
    uint64_t maxBytes = uint64_t { 1 } << 32;
    /// The most agents that may wait on one shared memory at once; past it, a wait traps with
    /// WaiterLimitExceeded. It bounds notify's critical section.
    uint32_t maxWaiters = 65'536;
};

/// The limits of a shared memory (SharedMemoryOptions), each refused by name.
///
/// The enumerators are the rows of SharedMemoryLimitTable, in the same order; adding one is adding an
/// enumerator here, a field to SharedMemoryOptions and a row there.
enum class SharedMemoryLimit : uint8_t
{
    Waiters, ///< The agents waiting on the memory at once; past it, WaiterLimitExceeded.
    Bytes,   ///< The most bytes the memory may reach, which clamps its maximum.
};

/// The last SharedMemoryLimit enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastSharedMemoryLimit = SharedMemoryLimit::Bytes;

/// One row of SharedMemoryLimitTable: a limit, its name and the option that sets it.
struct SharedMemoryLimitRow
{
    SharedMemoryLimit limit; ///< The limit; equal to the row's index.
    std::string_view name;   ///< Its name in a refusal's message: "waiters".
    std::string_view field; ///< The SharedMemoryOptions member that sets it, which value reads: "maxWaiters".
    uint64_t (*value)(SharedMemoryOptions const& options) noexcept; ///< Reads its value from the options.
};

/// Every shared memory limit, one row each, in SharedMemoryLimit order.
inline constexpr auto SharedMemoryLimitTable = std::to_array<SharedMemoryLimitRow>({
    { .limit = SharedMemoryLimit::Waiters,
      .name = "waiters",
      .field = "maxWaiters",
      .value = [](SharedMemoryOptions const& options) noexcept -> uint64_t { return options.maxWaiters; } },
    { .limit = SharedMemoryLimit::Bytes,
      .name = "shared memory bytes",
      .field = "maxBytes",
      .value = [](SharedMemoryOptions const& options) noexcept -> uint64_t { return options.maxBytes; } },
});

static_assert(
    meta::firstMisplacedRow<LastSharedMemoryLimit>(SharedMemoryLimitTable, &SharedMemoryLimitRow::limit)
        == meta::NoMisplacedRow,
    "SharedMemoryLimitTable must hold one row per SharedMemoryLimit, at the index of its enumerator");

/// The value @p options gives @p limit.
/// @param options The options.
/// @param limit The limit to read.
/// @return Its value, widened to 64 bits.
[[nodiscard]] constexpr uint64_t limitValue(SharedMemoryOptions const& options,
                                            SharedMemoryLimit limit) noexcept
{
    return SharedMemoryLimitTable[static_cast<std::size_t>(limit)].value(options);
}

/// One row of LimitTable: a limit, its name and what it counts.
struct LimitRow
{
    Limit limit;            ///< The limit; equal to the row's index.
    std::string_view name;  ///< Its name in a refusal's message: "memory bytes".
    std::string_view unit;  ///< What it counts: "bytes".
    std::string_view field; ///< The StoreLimits member that sets it, which value reads: "maxMemoryBytes".
    uint64_t (*value)(StoreLimits const& limits) noexcept; ///< Reads its value from a StoreLimits.
};

/// Every limit, one row each, in Limit order.
inline constexpr auto LimitTable = std::to_array<LimitRow>({
    { .limit = Limit::CallDepth,
      .name = "call depth",
      .unit = "frames",
      .field = "maxCallDepth",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxCallDepth; } },
    { .limit = Limit::StackValues,
      .name = "stack values",
      .unit = "values",
      .field = "maxStackValues",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxStackValues; } },
    { .limit = Limit::NestedInvocations,
      .name = "nested invocations",
      .unit = "invocations",
      .field = "maxNestedInvocations",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxNestedInvocations; } },
    { .limit = Limit::MemoryBytes,
      .name = "memory bytes",
      .unit = "bytes",
      .field = "maxMemoryBytes",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxMemoryBytes; } },
    { .limit = Limit::TableElements,
      .name = "table elements",
      .unit = "elements",
      .field = "maxTableElements",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxTableElements; } },
    { .limit = Limit::Memories,
      .name = "memories",
      .unit = "memories",
      .field = "maxMemories",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxMemories; } },
    { .limit = Limit::Tables,
      .name = "tables",
      .unit = "tables",
      .field = "maxTables",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxTables; } },
    { .limit = Limit::Instances,
      .name = "instances",
      .unit = "module instances",
      .field = "maxInstances",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxInstances; } },
    { .limit = Limit::Exceptions,
      .name = "exceptions",
      .unit = "exceptions",
      .field = "maxExceptions",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxExceptions; } },
    { .limit = Limit::ExceptionValues,
      .name = "exception values",
      .unit = "values",
      .field = "maxExceptionValues",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxExceptionValues; } },
    { .limit = Limit::Types,
      .name = "types",
      .unit = "type units",
      .field = "maxTypes",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxTypes; } },
    { .limit = Limit::Tags,
      .name = "tags",
      .unit = "tags",
      .field = "maxTags",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxTags; } },
    { .limit = Limit::Steps,
      .name = "steps",
      .unit = "steps",
      .field = "maxSteps",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxSteps; } },
    { .limit = Limit::Functions,
      .name = "functions",
      .unit = "functions",
      .field = "maxFunctionInstances",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxFunctionInstances; } },
    { .limit = Limit::GcHeapBytes,
      .name = "GC heap bytes",
      .unit = "bytes",
      .field = "maxGcHeapBytes",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxGcHeapBytes; } },
    { .limit = Limit::HostRoots,
      .name = "host roots",
      .unit = "roots",
      .field = "maxHostRoots",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxHostRoots; } },
    { .limit = Limit::InstanceBytes,
      .name = "instance bytes",
      .unit = "bytes",
      .field = "maxInstanceBytes",
      .value = [](StoreLimits const& limits) noexcept -> uint64_t { return limits.maxInstanceBytes; } },
});

static_assert(meta::firstMisplacedRow<LastLimit>(LimitTable, &LimitRow::limit) == meta::NoMisplacedRow,
              "LimitTable must hold one row per Limit, at the index of its enumerator");

/// The value @p limits gives @p limit.
/// @param limits The limits.
/// @param limit The limit to read.
/// @return Its value, widened to 64 bits.
[[nodiscard]] constexpr uint64_t limitValue(StoreLimits const& limits, Limit limit) noexcept
{
    return LimitTable[static_cast<std::size_t>(limit)].value(limits);
}

/// Why the store refused storage: to allocate a memory or table, or to grow one.
///
/// The enumerators are the rows of RefusalTable, in the same order.
enum class Refusal : uint8_t
{
    TypeMaximum, ///< Past the type's maximum, or what its address type can reach.
    Limit,       ///< Past the store's limit (StoreLimits) of all memories' bytes or all tables' elements.
    HostMemory,  ///< The host ran out of memory.
    Guard,       ///< The embedder's memory has too small a guard region, or too small a tail.
    Embedder,    ///< The embedder's allocator refused it.
};

/// The last Refusal enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastRefusal = Refusal::Embedder;

/// One row of RefusalTable: a refusal and how it reads.
struct RefusalRow
{
    Refusal refusal;       ///< The refusal; equal to the row's index.
    std::string_view text; ///< How it reads: "above the store's limit".
};

/// Every refusal, one row each, in Refusal order.
inline constexpr auto RefusalTable = std::to_array<RefusalRow>({
    { .refusal = Refusal::TypeMaximum, .text = "above the type's maximum" },
    { .refusal = Refusal::Limit, .text = "above the store's limit" },
    { .refusal = Refusal::HostMemory, .text = "out of host memory" },
    { .refusal = Refusal::Guard, .text = "guard too small" },
    { .refusal = Refusal::Embedder, .text = "refused by the embedder" },
});

static_assert(meta::firstMisplacedRow<LastRefusal>(RefusalTable, &RefusalRow::refusal)
                  == meta::NoMisplacedRow,
              "RefusalTable must hold one row per Refusal, at the index of its enumerator");

/// How @p refusal reads.
/// @param refusal The refusal.
/// @return Its row's text in RefusalTable.
[[nodiscard]] constexpr std::string_view describe(Refusal refusal) noexcept
{
    return RefusalTable[static_cast<std::size_t>(refusal)].text;
}

/// A store limit an allocation or an instantiation would exceed; nothing was allocated for it.
struct LimitExceeded
{
    Limit limit; ///< The limit.

    /// Equal when both name the same limit.
    bool operator==(LimitExceeded const&) const = default;
};

/// How @p exceeded reads.
/// @param exceeded The limit exceeded.
/// @return "<name> limit exceeded", as "memory bytes limit exceeded".
[[nodiscard]] inline std::string describe(LimitExceeded const& exceeded)
{
    return std::format("{} limit exceeded", LimitTable[static_cast<std::size_t>(exceeded.limit)].name);
}

/// Why the store could not allocate a memory, a table or a function's dispatch row, beyond a limit it caps.
struct AllocationFailure
{
    binary::ExternKind kind; ///< Memory, Table or Func.
    Refusal reason;          ///< Why.

    /// Equal when both name the same kind and reason.
    bool operator==(AllocationFailure const&) const = default;
};

/// What lowered a shared memory's maximum below the one its type declares (D4): a shared memory reserves
/// its maximum once, so a maximum the host cannot hold is clamped at creation rather than refused, and a
/// grow past the clamp fails as memory.grow may.
///
/// The enumerators are the rows of MaximumClampTable, in the same order.
enum class MaximumClamp : uint8_t
{
    None,       ///< The declared maximum, or what its address type reaches, stands.
    Budget,     ///< The bytes left to its creator: the store's StoreLimits::maxMemoryBytes, or
                ///< SharedMemoryOptions::maxBytes.
    Reservable, ///< The address space the host can reserve (ISharedMemoryAllocator::reservableBytes()).
};

/// The last MaximumClamp enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastMaximumClamp = MaximumClamp::Reservable;

/// One row of MaximumClampTable: a clamp, the refusal of a grow past it, and how it reads.
struct MaximumClampRow
{
    MaximumClamp clamp;    ///< The clamp; equal to the row's index.
    Refusal growRefusal;   ///< Why a grow past the clamped maximum is refused.
    std::string_view text; ///< How it reads: "clamped to the bytes left".
};

/// Every clamp, one row each, in MaximumClamp order.
inline constexpr auto MaximumClampTable = std::to_array<MaximumClampRow>({
    { .clamp = MaximumClamp::None, .growRefusal = Refusal::TypeMaximum, .text = "not clamped" },
    { .clamp = MaximumClamp::Budget, .growRefusal = Refusal::Limit, .text = "clamped to the bytes left" },
    { .clamp = MaximumClamp::Reservable,
      .growRefusal = Refusal::HostMemory,
      .text = "clamped to the reservable address space" },
});

static_assert(meta::firstMisplacedRow<LastMaximumClamp>(MaximumClampTable, &MaximumClampRow::clamp)
                  == meta::NoMisplacedRow,
              "MaximumClampTable must hold one row per MaximumClamp, at the index of its enumerator");

/// The first refused grow of a scope, per kind, for the embedder: a refused table.grow never masks a
/// later memory refusal.
///
/// One trivially copyable word, a byte per field: every checked invocation saves, clears and restores its
/// store's record (RefusalScope) and reports a copy of it (InvocationResult), so that each of those copies is
/// one load and one store rather than one per field (issue #44). A field's byte is its enumerator plus one,
/// and 0 when it holds none, so that a zeroed record is an empty one.
class GrowthRecord
{
  private:
    // The helpers first: a constant expression may construct a record (GrowthRecord(Fields const&)) only
    // where they are defined before the constructor that calls them.
    /// The fields, by the byte of the word each takes.
    enum class Field : uint8_t
    {
        Memory,
        Table,
        SharedMaximum,
    };

    /// The bits of @p field's byte within the word.
    [[nodiscard]] static constexpr unsigned shiftOf(Field field) noexcept
    {
        return std::to_underlying(field) * 8U;
    }

    /// The byte @p value takes as @p field, in its place: its enumerator plus one, or 0 for none (a clamp of
    /// MaximumClamp::None included).
    template <typename Enum>
    [[nodiscard]] static constexpr uint32_t byteOf(Field field, std::optional<Enum> value) noexcept
    {
        if constexpr (std::is_same_v<Enum, MaximumClamp>)
            if (value == MaximumClamp::None)
                value.reset();
        return value ? uint32_t { std::to_underlying(*value) + 1U } << shiftOf(field) : 0U;
    }

    /// @p field's value.
    template <typename Enum>
    [[nodiscard]] constexpr std::optional<Enum> read(Field field) const noexcept
    {
        auto const byte = static_cast<uint8_t>(_word >> shiftOf(field));
        if (byte == 0)
            return std::nullopt;
        return static_cast<Enum>(byte - 1);
    }

    /// Sets @p field's byte to @p byte (byteOf()) unless it holds one already.
    constexpr void recordFirst(Field field, uint32_t byte) noexcept
    {
        if (static_cast<uint8_t>(_word >> shiftOf(field)) == 0)
            _word |= byte;
    }

  public:
    /// A record's fields, written whole: what GrowthRecord(Fields const&) makes a record of.
    struct Fields
    {
        std::optional<Refusal> memory; ///< The first refused memory.grow's reason, if any.
        std::optional<Refusal> table;  ///< The first refused table.grow's reason, if any.
        /// The first shared memory of the scope created with a maximum below its declared one: the clamp
        /// note (D4), Budget or Reservable, if any. MaximumClamp::None is none.
        std::optional<MaximumClamp> sharedMaximum;
    };

    /// An empty record: no refusal, no clamp.
    constexpr GrowthRecord() noexcept = default;

    /// A record of @p fields.
    /// @param fields What it holds.
    explicit constexpr GrowthRecord(Fields const& fields) noexcept:
        _word { byteOf<Refusal>(Field::Memory, fields.memory) | byteOf<Refusal>(Field::Table, fields.table)
                | byteOf<MaximumClamp>(Field::SharedMaximum, fields.sharedMaximum) }
    {
    }

    /// The first refused memory.grow's reason.
    /// @return It; nullopt when none was refused.
    [[nodiscard]] constexpr std::optional<Refusal> memory() const noexcept
    {
        return read<Refusal>(Field::Memory);
    }

    /// The first refused table.grow's reason.
    /// @return It; nullopt when none was refused.
    [[nodiscard]] constexpr std::optional<Refusal> table() const noexcept
    {
        return read<Refusal>(Field::Table);
    }

    /// The clamp of the scope's first shared memory created with a maximum below its declared one (D4).
    /// @return Budget or Reservable; nullopt when none was clamped.
    [[nodiscard]] constexpr std::optional<MaximumClamp> sharedMaximum() const noexcept
    {
        return read<MaximumClamp>(Field::SharedMaximum);
    }

    /// Records a refused memory.grow, unless one is recorded already: the first refusal stands.
    /// @param refusal Why it was refused.
    constexpr void recordMemory(Refusal refusal) noexcept
    {
        recordFirst(Field::Memory, byteOf<Refusal>(Field::Memory, refusal));
    }

    /// Records a refused table.grow, unless one is recorded already: the first refusal stands.
    /// @param refusal Why it was refused.
    constexpr void recordTable(Refusal refusal) noexcept
    {
        recordFirst(Field::Table, byteOf<Refusal>(Field::Table, refusal));
    }

    /// Records a shared memory's clamped maximum, unless one is recorded already: the first clamp stands.
    /// @param clamp What clamped it; MaximumClamp::None records nothing.
    constexpr void recordSharedMaximum(MaximumClamp clamp) noexcept
    {
        recordFirst(Field::SharedMaximum, byteOf<MaximumClamp>(Field::SharedMaximum, clamp));
    }

    /// Equal when both name the same refusals and clamp.
    bool operator==(GrowthRecord const&) const = default;

  private:
    uint32_t _word = 0; ///< The fields, a byte each, at shiftOf() their Field.
};

static_assert(std::is_trivially_copyable_v<GrowthRecord> && sizeof(GrowthRecord) == sizeof(uint32_t),
              "a GrowthRecord is copied as one word");
static_assert(std::to_underlying(LastRefusal) < std::numeric_limits<uint8_t>::max()
                  && std::to_underlying(LastMaximumClamp) < std::numeric_limits<uint8_t>::max(),
              "every Refusal and MaximumClamp, plus one, fits a GrowthRecord's byte");

/// What one instantiation will claim of the store's limits beyond the instance itself: its defined
/// (not imported) memories and tables, their declared minimum sizes, the types it interns anew, its tags,
/// functions and globals, and its own bytes.
struct InstanceDemand
{
    std::size_t memories = 0;   ///< The memories it defines.
    std::size_t tables = 0;     ///< The tables it defines.
    uint64_t memoryBytes = 0;   ///< Their minimum bytes together, saturated at 2^64 - 1.
    uint64_t tableElements = 0; ///< Their minimum elements together, saturated at 2^64 - 1.
    uint64_t typeUnits = 0;     ///< The type units of the types the store does not hold yet.
    std::size_t tags = 0;       ///< The tags it defines.
    std::size_t functions = 0;  ///< The functions it defines.
    std::size_t types = 0;      ///< The types the store does not hold yet.
    std::size_t globals = 0;    ///< The globals it defines.
    uint64_t ownBytes = 0;      ///< What it takes beside their records (instanceBytesOf()).
};

/// Why the store did not allocate a memory, a table or a function: a limit it caps, or another refusal.
using AllocationError = std::variant<LimitExceeded, AllocationFailure>;

} // namespace isoline::runtime
