// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string_view>
#include <variant>

#include <isoline/binary/Module.hpp>
#include <isoline/meta/EnumRows.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::execution
{
struct TypedTarget;
}

namespace isoline::runtime
{

/// Why an import could not be bound.
///
/// The enumerators are the rows of LinkErrorTable, in the same order; adding an error is adding an
/// enumerator here and a row there.
enum class LinkErrorCode : uint8_t
{
    UnknownImport, ///< No external value was supplied for it.
    /// The value supplied is of another kind, or its type does not match; or it is a memory without the
    /// guard and reach guard-page code relies on under the store's layout (Store::providesGuardPageLayout()).
    IncompatibleImportType,
    /// The module's code takes it for a context slot access (ModuleCode::contextSlots()), and the function
    /// supplied is not that access.
    ContextSlotMismatch,
};

/// The last LinkErrorCode enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastLinkErrorCode = LinkErrorCode::ContextSlotMismatch;

/// One link error: its code and the message the spec test suite expects for it.
struct LinkErrorRow
{
    LinkErrorCode code;           ///< The error; equal to the row's index.
    std::string_view specMessage; ///< The spec suite's message, which assert_unlinkable matches.
};

/// Every link error, one row each, in LinkErrorCode order.
inline constexpr auto LinkErrorTable = std::to_array<LinkErrorRow>({
    { .code = LinkErrorCode::UnknownImport, .specMessage = "unknown import" },
    { .code = LinkErrorCode::IncompatibleImportType, .specMessage = "incompatible import type" },
    // The spec suite has no such error: Isoline's own.
    { .code = LinkErrorCode::ContextSlotMismatch,
      .specMessage = "context slot import bound to another function" },
});

static_assert(meta::firstMisplacedRow<LastLinkErrorCode>(LinkErrorTable, &LinkErrorRow::code)
                  == meta::NoMisplacedRow,
              "LinkErrorTable must hold one row per LinkErrorCode, at the index of its enumerator");

/// The message the spec test suite expects for @p code.
/// @param code The error to describe.
/// @return Its row's message in LinkErrorTable.
[[nodiscard]] constexpr std::string_view specMessage(LinkErrorCode code) noexcept
{
    return LinkErrorTable[static_cast<std::size_t>(code)].specMessage;
}

/// The message an allocation failure is reported with. The spec suite has none: the spec's
/// interpreter never runs out, so this is Isoline's own.
/// @return "out of memory".
[[nodiscard]] constexpr std::string_view specMessage(AllocationFailure const& /*failure*/) noexcept
{
    return "out of memory";
}

/// A failure to bind the imports: what went wrong, and at which import.
struct LinkError
{
    /// Builds an error; both fields are required, so one that forgets its code does not compile.
    /// @param code What went wrong.
    /// @param importIndex The import it is reported at.
    constexpr LinkError(LinkErrorCode code, uint32_t importIndex) noexcept:
        code { code }, importIndex { importIndex }
    {
    }

    LinkErrorCode code;   ///< What went wrong.
    uint32_t importIndex; ///< The index of the import in the module's import section.

    bool operator==(LinkError const&) const = default;
};

/// A module whose code needs more native stack than its executor grants an invocation, in Deterministic mode,
/// where the store's static limits must fire before the native one (P5b Decision D5): code that involves a
/// v128 takes the wide rate (execution::requiredNativeStack() with WideValues::Yes), and a grant that covers
/// only the narrow one runs scalar modules alone. Refused before anything is allocated
/// (ICodeExecutor::admitModule()).
struct NativeGrantBelowRequired
{
    uint64_t required = 0; ///< The grant the module's code needs.
    uint64_t granted = 0;  ///< The grant an invocation has.

    /// Equal when both name the same figures.
    bool operator==(NativeGrantBelowRequired const&) const = default;
};

/// Why instantiation failed: an import did not bind, the instance would exceed one of the store's
/// limits, the store could not allocate a memory or table, the executor's native grant does not cover the
/// module's code, initialization trapped, the start
/// function threw an exception it did not catch, or a host function it called failed.
using InstantiationError = std::
    variant<LinkError, LimitExceeded, AllocationFailure, NativeGrantBelowRequired, Trap, Thrown, HostFailure>;

/// Executes code: the start function for instantiation, and every function an invocation reaches.
///
/// Implemented by each engine's executor; instantiation only decides what runs and in which order.
/// Constant expressions are not code it executes: instantiation evaluates them itself
/// (runtime::evaluateConstantExpression()), alike for every engine.
class ICodeExecutor
{
  public:
    virtual ~ICodeExecutor() = default;

    /// The engine it is the executor of; it runs only module instances whose code (ModuleInstance::code)
    /// is that engine's, which instantiate() checks.
    /// @return The engine.
    [[nodiscard]] virtual ExecutionEngine engine() const noexcept = 0;

    /// Invokes a function, within an invocation already open (InvocationScope: runtime::invokeChecked()
    /// or runtime::instantiate() opened it; checked).
    ///
    /// What every engine must do, so that the limits cut off at the same point in all of them: poll
    /// the store (Store::poll()) at every PollSiteTable site, in the order its rows state; count the call
    /// depth (StoreLimits::maxCallDepth) across every invocation of the store in progress, so that a
    /// host function invoking Wasm again nests within the depth of the call that reached it; charge every
    /// frame's static cost through Store::chargeFrame() at its entry (validate::ValidatedModule::
    /// frameCost() for a Wasm frame, hostFrameCost() for a host frame), after the FunctionEntry poll
    /// and the maxCallDepth check, and give it back through Store::releaseFrame() however the frame
    /// ends; and reach guest code only from here.
    /// @param store The store holding it.
    /// @param function Its address.
    /// @param args Its arguments, matching its parameter types, already in stored form: every null its
    ///             hierarchy's bottom (isStoredForm()), as runtime::invokeChecked() makes them. A caller that
    ///             bypasses invokeChecked() (a compiled engine's own entry, say) must normalize them first
    ///             (normalizeNulls()).
    /// @param results Receives its results; sized to its result types.
    /// @return Nothing, or how execution ended abruptly: the trap, or the exception it threw and no
    ///         handler caught.
    [[nodiscard]] virtual std::expected<void, Abrupt> invoke(Store& store,
                                                             FuncAddr function,
                                                             std::span<Value const> const& args,
                                                             std::span<Value> const& results) = 0;

    /// How a typed call (api::TypedCall) reaches @p function without invoke(): what only an engine of
    /// generated code has. Kept by the executor, so that it stands as long as the store.
    /// @param store The store holding it.
    /// @param function Its address.
    /// @return The target; null, the default, where every call of it goes through invoke().
    [[nodiscard]] virtual execution::TypedTarget* typedTarget(Store& /*store*/, FuncAddr /*function*/)
    {
        return nullptr;
    }

    /// Prepares a new instance of code of its engine for running: what an executor that runs code
    /// through the store's dispatch rows does to bind its instance's functions (Store::bindDispatch()).
    /// runtime::instantiate() calls it once per instance, once the instance is in the store with its
    /// functions, tags and globals, and before any table is written (an initializer's fill, the active
    /// element segments) or the start function runs. So a segment that traps midway, leaving the
    /// instance's functions in an imported table that other instances call through, leaves the
    /// instance prepared.
    ///
    /// It runs in instantiation's noexcept phase, where running out of memory terminates. The default
    /// prepares nothing, as an executor that runs code through its own lookups needs.
    /// @param store The store holding the instance.
    /// @param moduleInstance The instance's address.
    virtual void prepareInstance(Store& /*store*/, uint32_t /*moduleInstance*/) noexcept {}

    /// Whether it runs a new instance of @p code in @p store: what an executor whose bound depends on the
    /// code refuses (the compiled executor refuses a module that involves a v128 when its Deterministic grant
    /// covers only the narrow rate: NativeGrantBelowRequired). runtime::instantiate() asks it before anything
    /// is allocated, beside the store's demand check, so a refusal leaves nothing behind. The default admits
    /// every module.
    /// @param store The store the instance would be in.
    /// @param code The module's code, of its engine; null for the reference engine.
    /// @return Nothing; or why the module is refused.
    [[nodiscard]] virtual std::expected<void, InstantiationError> admitModule(
        Store const& /*store*/, ModuleCode const* /*code*/) const
    {
        return {};
    }
};

/// Instantiates a module, as the WebAssembly 3.0 spec's instantiate does (Execution, Modules).
///
/// It checks the imports (their count, kinds and types, limits by subtyping, and that each one @p code takes
/// for a context slot access is bound to it: ModuleCode::contextSlots()), allocates the
/// module's functions, tags, tables, memories and globals (evaluating the globals' initializers in order),
/// evaluates the element segments, then initializes the tables and memories in segment order, as
/// table.init and memory.init followed by elem.drop and data.drop would; declarative element
/// segments are dropped too. The first segment that is out of bounds traps; the segments before it
/// stay written, and the instance stays in the store. Last, it runs the start function.
///
/// Before anything is allocated or interned, the instance and everything it defines (its memories and
/// tables, by count and by their minimum bytes and elements; the types the store does not hold yet;
/// its tags) are checked against what is left of the store's limits (Store::checkInstanceDemand), so
/// a limit refusal (LimitExceeded) leaves no instance, memory, table, type or tag behind; imported
/// entities claim nothing. Just before, @p executor admits the code (ICodeExecutor::admitModule()), whose
/// refusal (NativeGrantBelowRequired) leaves nothing behind either. Tables and memories are allocated before
/// the instance is added to the store, so an AllocationFailure leaves no instance behind, and the tables and
/// memories allocated before the failing one are released (Store::releaseTrailing), their bytes and elements
/// returned to the store's budgets, so a retry gets its quota back. A trap from an element segment (an
/// interrupt while its items are evaluated, or one out of bounds), or later, leaves the instance in the
/// store, as the spec's partial instantiation does; constant expressions themselves never trap.
///
/// Instantiation is one invocation (InvocationScope) with a RefusalScope of its own. Its polls charge the
/// outermost invocation's step budget: a fresh one when instantiation is the outermost outside any
/// SharedInvocationScope, the held one when it is the outermost inside one, and the caller's when a host
/// function instantiates. Its start function, nested in it, shares that budget, and the start
/// function's refused grows stay in its RefusalScope. Past StoreLimits::maxNestedInvocations it traps with
/// CallStackExhausted.
///
/// It runs in two steps. The first prepares (the TypeIds, the imports' check, the demand check, the
/// instance to be) and changes nothing in the store: running out of memory there throws std::bad_alloc
/// (or std::length_error) out of instantiate(), the store as it was, for the embedding API to refuse.
/// The second changes the store and is noexcept: the store is not exception-safe midway through a
/// change, so running out of memory there terminates, as it does in invokeChecked().
///
/// Constant expressions (the globals' and tables' initializers, the element segments' items, the
/// segments' offsets) are evaluated by runtime::evaluateConstantExpression(), never by @p executor.
///
/// The instance keeps @p module, and its module is @p module's, sharing its ownership; it keeps
/// @p code likewise. @p code is code of @p executor's engine, null being the reference engine's,
/// and the reference engine's is always null: non-null code never claims ExecutionEngine::Reference
/// (both checked: a contract violation otherwise). Every external value in @p imports names an entity of
/// @p store (checked), and there are no more of them than the module has imports (checked).
/// @param store The store to allocate in.
/// @param executor Runs the start function, and later every function of the instance.
/// @param module The validated module (checked: not null).
/// @param code The code @p executor's engine made of @p module; null for the reference engine.
/// @param imports The external values its imports bind to, in import order.
/// @return The address of the new module instance, or why instantiation failed.
[[nodiscard]] std::expected<uint32_t, InstantiationError> instantiate(
    Store& store,
    ICodeExecutor& executor,
    std::shared_ptr<validate::ValidatedModule const> module,
    std::shared_ptr<ModuleCode const> code,
    std::span<ExternValue const> imports);

/// Instantiates a module for the reference engine, which runs the validated module itself and needs no
/// code: instantiate() with null code, so @p executor must be the reference engine's (checked).
/// @param store The store to allocate in.
/// @param executor Runs the start function, and later every function of the instance.
/// @param module The validated module (checked: not null).
/// @param imports The external values its imports bind to, in import order.
/// @return The address of the new module instance, or why instantiation failed.
[[nodiscard]] std::expected<uint32_t, InstantiationError> instantiate(
    Store& store,
    ICodeExecutor& executor,
    std::shared_ptr<validate::ValidatedModule const> module,
    std::span<ExternValue const> imports);

/// What instantiateReporting() ended with: the instance or the error, and the grows instantiation was
/// refused.
struct InstantiationOutcome
{
    /// The address of the new module instance, or why instantiation failed.
    std::expected<uint32_t, InstantiationError> instance;
    /// Instantiation's own first refused memory.grow and table.grow, those of its start function,
    /// never those of an invocation nested in it: why a start function that gave up after a -1 gave up.
    GrowthRecord refusedGrowth;
};

/// Instantiates a module as instantiate() does, and reports the grows its RefusalScope recorded, as
/// invokeChecked() reports a call's.
/// @param store The store to allocate in.
/// @param executor Runs the start function, and later every function of the instance.
/// @param module The validated module (checked: not null).
/// @param code The code @p executor's engine made of @p module; null for the reference engine (checked).
/// @param imports The external values its imports bind to, in import order.
/// @return The instance or the error, and the refused grows; none when instantiation was refused
///         before it began (past StoreLimits::maxNestedInvocations).
[[nodiscard]] InstantiationOutcome instantiateReporting(
    Store& store,
    ICodeExecutor& executor,
    std::shared_ptr<validate::ValidatedModule const> module,
    std::shared_ptr<ModuleCode const> code,
    std::span<ExternValue const> imports);

} // namespace isoline::runtime
