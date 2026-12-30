// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CompiledCodeIndex.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/ReentryLane.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/TypedLane.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ContextSlotLease.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/FloatEnvironment.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/PollGate.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::execution
{

/// Frees an ExecutionState that lineAlignedState() made.
struct LineAlignedDelete
{
    /// Ends @p state and gives its line-aligned storage back.
    /// @param state The state.
    void operator()(compiler::ExecutionState* state) const noexcept
    {
        state->~ExecutionState();
        ::operator delete(state, std::align_val_t { compiler::ExecutionStateAlignment });
    }
};

/// An ExecutionState that owns its storage.
using LineAlignedState = std::unique_ptr<compiler::ExecutionState, LineAlignedDelete>;

/// @p initial, in storage of its own that starts a cache line (compiler::ExecutionStateAlignment), so that
/// where its holder lands never makes a 16-byte access of it straddle two lines (ExecutionState).
/// @param initial What it holds first.
/// @return It.
[[nodiscard]] inline LineAlignedState lineAlignedState(compiler::ExecutionState const& initial)
{
    auto* const storage = ::operator new(sizeof(compiler::ExecutionState),
                                         std::align_val_t { compiler::ExecutionStateAlignment });
    return LineAlignedState { new (storage) compiler::ExecutionState { initial } };
}

namespace testing
{
    struct ExecutorInternals; // execution/testing/CompileOne.hpp
} // namespace testing

/// How a CompiledExecutor runs code. The mode has no default: every caller names it, as CompileConfig's.
struct CompiledExecutorConfig
{
    /// A configuration for code of @p mode.
    /// @param mode The mode of the code it runs.
    /// @param nativeStackBytes The native stack an outermost invocation is granted.
    /// @param guardPageLayout The layout of the store it serves (runtime::Store::guardPageLayout()), which
    ///        the guard-page code it runs must rely on; std::nullopt where the store checks explicitly.
    /// @param preparedThreads The alternate signal stacks of the threads that run its code, which a thread
    ///        resuming it must have prepared (isThreadPrepared()); null where no thread needs preparing.
    /// @param shadowStacks Whether the process runs on a shadow stack (shadowStacks below).
    explicit CompiledExecutorConfig(
        runtime::ExecutionMode mode,
        uint64_t nativeStackBytes = uint64_t { 1 } << 20,
        std::optional<runtime::MemoryLayout> guardPageLayout = std::nullopt,
        std::shared_ptr<platform::IAlternateStack const> preparedThreads = nullptr,
        platform::ShadowStackEnforcement shadowStacks = platform::ShadowStackEnforcement::Enforced) noexcept:
        mode { mode },
        nativeStackBytes { nativeStackBytes },
        guardPageLayout { guardPageLayout },
        preparedThreads { std::move(preparedThreads) },
        shadowStacks { shadowStacks }
    {
    }

    /// The execution mode of the code it runs (CompiledModuleCode::mode()), and of its native stack: in
    /// Deterministic mode the grant must cover requiredNativeStack(), so that a store's static limits always
    /// fire before the native one.
    runtime::ExecutionMode mode;
    /// The native stack an outermost invocation may take below its entry (P5 Decision "Native stack limit
    /// from the real stack"): 1 MiB unless the embedder grants another.
    uint64_t nativeStackBytes;
    /// The layout of the store it serves: guard-page code it prepares an instance of must have been compiled
    /// for exactly this layout (checked), and the store must have it (checked), so that every memory the code
    /// reaches provides what the code relies on. Explicit code runs under any.
    std::optional<runtime::MemoryLayout> guardPageLayout;
    /// The alternate signal stacks of the threads that run its code: guard-page code takes its faults on
    /// them, so compiled code resumed on another thread than the one it suspended on requires that thread
    /// prepared (Engine::prepareThread(), P12 reconciliation item 21); null where no thread needs preparing.
    std::shared_ptr<platform::IAlternateStack const> preparedThreads;
    /// Whether the process runs on a shadow stack (platform::IShadowStackStatus::enforcement()), as its
    /// engine probed it once. Off lets x86-64's typed entries skip the shadow-stack pointer's read
    /// (compiler::ShadowStackSave::Skipped): it reads 0 there, which the slot then holds without it.
    /// Enforced, the default, reads it on every typed call, which is right in every process. Linux enables a
    /// thread's shadow stack only as glibc starts it, and every thread it creates then inherits one; turning
    /// it off later (glibc's permissive mode) is what the trap exit's unwind already allows for.
    platform::ShadowStackEnforcement shadowStacks;
};

/// What x86-64's typed entries do with the shadow-stack pointer in a process of @p shadowStacks
/// (CompiledExecutorConfig::shadowStacks): skip its read where the process runs on no shadow stack, read it
/// otherwise.
/// @param shadowStacks Whether the process runs on a shadow stack.
/// @return The ExecutionState's compiler::ShadowStackSave.
[[nodiscard]] constexpr compiler::ShadowStackSave shadowStackSaveOf(
    platform::ShadowStackEnforcement shadowStacks) noexcept
{
    switch (shadowStacks)
    {
        case platform::ShadowStackEnforcement::Off: return compiler::ShadowStackSave::Skipped;
        case platform::ShadowStackEnforcement::Enforced: return compiler::ShadowStackSave::Read;
    }
    return compiler::ShadowStackSave::Read; // a value no enumerator names: the save that is right anywhere
}

/// Why a CompiledExecutor could not be created.
enum class ExecutorError : uint8_t
{
    /// Deterministic mode, and a grant below requiredNativeStack() of the limits: the native limit could fire
    /// before a static one.
    GrantBelowRequired,
    /// The creating thread's stack bounds are unknown (StackBoundsError::Unavailable): no native stack limit
    /// can be set, so no compiled code could run safely.
    StackBoundsUnavailable,
    /// No compiled backend runs on this host: its architecture has no row of compiler::machine::targetRows().
    NoBackendForHost,
};

/// Whether CompiledExecutor::invoke() checks that code with inline context slot accesses runs under a
/// component thread, whose slots the state then holds.
///
/// It sees the function invoke() enters alone. Not covered: a typed call (TypedLane), which goes past
/// invoke() and does not know its callee's module, a call back through the ReentryLane, and what compiled
/// code calls in another instance. No component call takes the typed lane, and without a thread the state's
/// slots are zero (runtime::ContextSlotLease), never another thread's.
enum class ContextThreadCheck : uint8_t
{
    Skipped,  ///< A release build: the component runtime runs such an instance only under a thread.
    Enforced, ///< A debug build.
};

#ifdef NDEBUG
inline constexpr auto ThisBuildChecksContextThreads = ContextThreadCheck::Skipped; ///< This build's choice.
#else
inline constexpr auto ThisBuildChecksContextThreads = ContextThreadCheck::Enforced; ///< This build's choice.
#endif

/// The frame rule of the backend @p rows offer for @p architecture.
/// @param rows The rows: compiler::machine::targetRows(), or a table a test makes.
/// @param architecture The architecture.
/// @return The rule; nullopt where @p rows offer no backend for it (compiler::machine::offeredTargetRowOf()).
[[nodiscard]] std::optional<compiler::machine::FrameRule> frameRuleOf(
    std::span<compiler::machine::TargetRow const> rows,
    compiler::machine::Architecture architecture) noexcept;

/// The frame rule of the compiled backend of @p architecture: frameRuleOf() of targetRows().
/// @param architecture The architecture.
/// @return The rule; nullopt where the compiled engine offers no backend
/// (compiler::machine::offeredTargetRowOf()).
[[nodiscard]] std::optional<compiler::machine::FrameRule> frameRuleOf(
    compiler::machine::Architecture architecture) noexcept;

/// The frame rule of the compiled backend of this host's architecture.
/// @return The rule; nullopt where no backend is offered (compiler::machine::offeredTargetRowOf()).
[[nodiscard]] std::optional<compiler::machine::FrameRule> hostFrameRule() noexcept;

/// Whether compiled code runs on this host: the compiled engine offers a backend for its architecture
/// (hostFrameRule()) and its float row pins the control register (HostFloatEnvironmentPinning), which code
/// that never writes the register needs. Where it does not, the compiled engine refuses every load
/// (api's EngineUnavailable), and no suite executes compiled code through the engine.
/// @return Whether both hold.
[[nodiscard]] bool hostRunsCompiledCode() noexcept;

/// Whether guard-page code (compiler::BoundsMode::GuardPages) runs on this host: compiled code does
/// (hostRunsCompiledCode()) and its backend's target row offers guard-page code
/// (compiler::machine::offersGuardPages()). Where it does not, a guard-page compile is refused
/// (UnsupportedTarget), and the suites that need guard-page code skip.
/// @return Whether both hold.
[[nodiscard]] bool hostRunsGuardPageCode() noexcept;

/// Whether compiled code runs on a host whose backend's frame rule is @p rule and whose float row is
/// @p pinning: hostRunsCompiledCode()'s decision, of any host.
/// @param rule The frame rule of the backend offered for the host's architecture; nullopt where none is.
/// @param pinning Whether the host's float row pins the control register.
/// @return Whether a backend is offered and the row pins the register.
[[nodiscard]] bool runsCompiledCode(std::optional<compiler::machine::FrameRule> rule,
                                    runtime::FloatEnvironmentPinning pinning) noexcept;

/// Runs compiled code (CompiledModuleCode) behind runtime::ICodeExecutor, with the published contract of
/// every engine: polls at every PollSiteTable site in row order, the callee's entry as FunctionEntry poll →
/// depth check (one count over every invocation in progress) → stack charge, and the same traps, steps and
/// stack values as the reference interpreter.
///
/// A store takes one compiled executor at a time: each keeps the current thread's context slots in its own
/// state (runtime::ContextSlotLease, checked).
///
/// It serves one store: the first it prepares an instance in or invokes in (checked), and keeps that store's
/// ExecutionState, ExecutorRecord and PollGate, shared by the invocations host functions nest
/// (P5 Decision "Per-invocation state"). Each invocation saves {entryStackPointer, faultResume,
/// callDepthLeft, the stack values left at its entry, pending} on its own C++ frame and restores them on both
/// ways out of the trampoline, so that a nested trap gives back the depth and stack its dropped frames held,
/// and the outer invocation's trap exit finds its own entry stack pointer. The first compiled invocation on
/// any stack starts the depth count, which every other carries on from, on every stack (P12 D6). The
/// outermost invocation on the current stack (the store's runtime::ExecutionContext: the thread's own, or a
/// fiber's) sets that stack's native stack limit, max(entry − grant, lowest + StubReserve), stored with the
/// stub reserve folded in (ExecutionState::nativeStackFloor, nativeStackFloorOf()), from the context's range,
/// or from IStackBounds for the thread's own stack only; every entry, nested or not, first checks that the
/// trampoline, its adapter's area and the stub reserve fit above that limit, and refuses the call with
/// Trap{CallStackExhausted} before any poll when they do not (Trap{StackBoundsUnavailable} when an outermost
/// entry's thread does not report its stack bounds). A trap exit gives back its own frames, net of what other
/// stacks gained while this one waited in its host calls (NativeStackState's foreign counts, which the
/// CallHost stub, StackSwitch::MayYield, keeps along with the stack's own fields of the state).
///
/// The embedder's callbacks reached from generated code run on the stack it left: the poll observer
/// (PollSlow) and the memory allocator a memory.grow calls (MemoryGrow) run within the stub reserve
/// (StubReserve; StubStackBudgetBytes for the stub's own frames), and a host function gets whatever stack is
/// left beyond its caller's frames (docs/embedding.md).
///
/// It registers no exception roots: the compiler refuses exnref and tags (P5b), so no compiled frame holds
/// one, and a store sweeps only with no host call in progress.
///
/// An executor is not thread-safe: its store's invocations run on one thread at a time.
class CompiledExecutor final: public runtime::ICodeExecutor
{
  public:
    /// An executor for a store of @p limits.
    /// @param config How it runs code.
    /// @param limits The limits of the store it serves.
    /// @param stackBounds Where the calling thread's stack ends; must outlive the executor.
    /// @return The executor; GrantBelowRequired in Deterministic mode with a grant below
    ///         requiredNativeStack(@p limits); StackBoundsUnavailable when the creating thread's bounds are
    ///         unknown; NoBackendForHost on a host no compiled backend runs on.
    [[nodiscard]] static std::expected<std::unique_ptr<CompiledExecutor>, ExecutorError> create(
        CompiledExecutorConfig config, runtime::StoreLimits const& limits, IStackBounds const& stackBounds);

    CompiledExecutor(CompiledExecutor const&) = delete;
    CompiledExecutor(CompiledExecutor&&) = delete;
    CompiledExecutor& operator=(CompiledExecutor const&) = delete;
    CompiledExecutor& operator=(CompiledExecutor&&) = delete;
    ~CompiledExecutor() override;

    /// The compiled engine, whose instances hold CompiledModuleCode.
    /// @return ExecutionEngine::Compiled.
    [[nodiscard]] runtime::ExecutionEngine engine() const noexcept override;

    /// Invokes a function, within an invocation already open (checked).
    ///
    /// A host function polls at FunctionEntry, then runs through runtime::callHostFunction(), the embedder
    /// its caller; but a `context.get` or `context.set` polls nowhere, its access made by
    /// runtime::callContextSlot(). A module function's arguments go into RawValue cells, the store's budget
    /// is lent, the module's trampoline calls the function's adapter, and the budget is settled again however
    /// it ended.
    ///
    /// Precondition (checked): an invocation is open on @p store; @p store is the one it serves; @p function
    /// is a host function or a function of an instance it prepared; @p args are of its parameter types and
    /// @p results has room for exactly its results.
    /// @param store The store holding it.
    /// @param function Its address.
    /// @param args Its arguments.
    /// @param results Receives its results.
    /// @return Nothing, or how it ended abruptly; before any poll, Trap{StackBoundsUnavailable} when an
    ///         outermost invocation's thread has stack bounds the system does not report, and
    ///         Trap{CallStackExhausted} when the entry does not fit above the native stack limit or, in
    ///         Deterministic mode, when an outermost invocation's thread has less than the grant left.
    [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(
        runtime::Store& store,
        runtime::FuncAddr function,
        std::span<runtime::Value const> const& args,
        std::span<runtime::Value> const& results) override;

    /// Prepares an instance of compiled code: builds its InstanceContext and binds its own functions'
    /// dispatch rows to their code and that context.
    /// Precondition (checked): @p store is the one it serves, and keeps dispatch rows; the instance's code is
    /// CompiledModuleCode of this executor's mode.
    /// @param store The store holding the instance.
    /// @param moduleInstance The instance's address.
    void prepareInstance(runtime::Store& store, uint32_t moduleInstance) noexcept override;

    /// Admits a module of @p code: in Deterministic mode, code that involves a v128
    /// (compiler::CompiledCode::wideValues) needs requiredNativeStack() at the wide rate of @p store's
    /// limits, which create() did not check (P5b Decision D5); every other module is admitted, as create()
    /// checked the narrow rate. Precondition (checked): @p code is the compiled engine's.
    /// @param store The store the instance would be in.
    /// @param code The module's code.
    /// @return Nothing; or NativeGrantBelowRequired, with the grant the code needs and the executor's.
    [[nodiscard]] std::expected<void, runtime::InstantiationError> admitModule(
        runtime::Store const& store, runtime::ModuleCode const* code) const override;

    /// How a typed call reaches @p function: its type's typed entry and the store's lane, made the first time
    /// and kept as long as the executor.
    /// @param store The store holding it.
    /// @param function Its address.
    /// @return The target; null for a host function, one of an instance it did not prepare, or one whose type
    /// has no
    ///         typed entry.
    [[nodiscard]] TypedTarget* typedTarget(runtime::Store& store, runtime::FuncAddr function) override;

    /// How it runs code.
    [[nodiscard]] CompiledExecutorConfig const& config() const noexcept { return _config; }

  private:
    friend struct testing::ExecutorInternals;

    /// One instance as its code runs against it.
    struct InstanceBinding
    {
        std::shared_ptr<CompiledModuleCode const> code;   ///< Its code.
        std::vector<runtime::MemoryView const*> memories; ///< Every memory's view, by memory index.
        std::vector<runtime::TableView const*> tables;    ///< Every table's view, by table index.
        std::vector<runtime::RawValue*> globals;          ///< Every global's cell, by global index.
        compiler::InstanceContext context {};             ///< What r14 points at.
    };

    /// The store it serves, as generated code sees it.
    struct StoreBinding
    {
        StoreBinding(runtime::Store& store, CompiledExecutor& executor);

        runtime::Store* store;
        runtime::PollGate gate;
        /// Every module's code the store's instances run, appended in prepareInstance(): what the stubs that
        /// unwind and each invocation's CompiledRoots walk compiled frames by (P5b D18).
        CompiledCodeIndex codeIndex;
        ExecutorRecord record;
        LineAlignedState state;
        /// Keeps the current thread's context slots in the state, where generated code reaches them.
        runtime::ContextSlotLease contextSlots;
        /// Per instance address, its binding; null for an instance it did not prepare.
        std::vector<std::unique_ptr<InstanceBinding>> instances;
        /// Its invocations of module functions in progress, nested ones too, but for calls back through the
        /// re-entry lane, which run inside one counted (ReentryLane()): only ever compared with zero.
        uint32_t invocations = 0;
        /// The thread's stack bounds, kept across its outermost entries: a store runs on one thread at a
        /// time.
        KnownStackBounds stack;
        /// The fast lane of the store's typed calls, made with the first typed target.
        std::unique_ptr<TypedLane> lane {};
        /// The lane of the calls back from its re-entry callables, made with the first typed target.
        std::unique_ptr<ReentryLane> reentry {};
        /// The typed targets handed out, by function address: a map, whose elements stay where they are.
        std::map<runtime::FuncAddr, TypedTarget> typedTargets {};
    };

    CompiledExecutor(CompiledExecutorConfig config, IStackBounds const& stackBounds) noexcept;

    /// The binding of @p store, made the first time (Require: the store it serves).
    [[nodiscard]] StoreBinding& bindingOf(runtime::Store& store);

    /// invoke() through @p trampoline, or the function's module's own when null.
    [[nodiscard]] std::expected<void, runtime::Abrupt> enter(runtime::Store& store,
                                                             runtime::FuncAddr function,
                                                             std::span<runtime::Value const> args,
                                                             std::span<runtime::Value> results,
                                                             compiler::EntryTrampoline trampoline);

    CompiledExecutorConfig _config;
    IStackBounds const* _stackBounds;
    std::unique_ptr<StoreBinding> _binding;
};

} // namespace isoline::execution
