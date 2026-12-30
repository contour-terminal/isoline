// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/Contracts.hpp>
#include <isoline/Features.hpp>
#include <isoline/api/EngineIdentity.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/cache/Digest.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/Profiler.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/DispatchRows.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>

namespace isoline::api
{

/// The limits loading a module enforces: one on its size, those decoding enforces, and the compile budget
/// of the interpreter and the compiled engine.
///
/// They decide whether a module loads, not what its code is, so they are no part of EngineIdentity.
struct LoadLimits
{
    /// The most bytes a module may have; a larger one is refused (ModuleTooLarge) before a byte of it
    /// is decoded. 64 MiB by default.
    uint64_t maxModuleBytes = uint64_t { 64 } << 20;

    /// The implementation limits of decoding and validation.
    DecodeLimits decode {};

    /// The most bytes the interpreter may hold at once while it lowers a module, or the compiled engine
    /// while it compiles one, its code included; a module that needs more is refused
    /// (CompileLimitExceeded) at the first byte past it. 256 MiB by default, a quarter of Contour's helper
    /// data limit. The reference engine lowers nothing, so it ignores this limit.
    uint64_t maxCompileBytes = uint64_t { 256 } << 20;

    /// Two sets of limits are equal when every limit is.
    bool operator==(LoadLimits const&) const = default;
};

/// How a compiled engine's code leaves its bounds checks to guard pages (spec §7): opt-in, and never
/// automatic. The engine's code relies on every memory being laid out as @p layout says, and the embedder's
/// fault handler turns a guest's out-of-bounds access, which then faults, into its trap.
struct GuardPageMode
{
    /// The reservation and guard every linear memory has: the guard a non-zero multiple of the page size
    /// and at most runtime::MaximumGuardBytes, the reservation a multiple of the page size (checked).
    runtime::MemoryLayout layout {};
    /// The process's fault handler (execution::FaultHandler::install()), which every guard-mode engine
    /// shares (checked: not null).
    std::shared_ptr<execution::FaultHandler> faultHandler = nullptr;
};

/// Everything an Engine is: what it accepts, how it runs code, and the limits of what it loads and of
/// the stores it makes. Fixed at construction.
struct EngineConfig
{
    /// The proposals modules are decoded and validated with. It must be closed over every enabled
    /// feature's prerequisites (FeatureSet::checkPrerequisites()); FeatureSet::withPrerequisites()
    /// closes a set.
    FeatureSet features = FeatureSet::wasm3();

    /// The engine that runs modules' code: the interpreter by default. The compiled engine
    /// (ExecutionEngine::Compiled) compiles the WebAssembly language subset compiler::compiledFeatures()
    /// names, which features must lie within (checked), and needs cpuFeatures.
    ExecutionEngine engine = ExecutionEngine::Interpreter;

    /// The dispatch the interpreter lowers code for and runs it with: one of availableDispatches(), the
    /// fastest by default. The reference engine ignores it.
    Dispatch dispatch = bestDispatch();

    /// Whether the interpreter lowers modules to debug code, which a store with a debugger
    /// (StoreOptions::debugger) needs: it can stop before every instruction, and runs slower than
    /// production code, with the same results, traps and steps. Omitted by default; Emitted needs
    /// ExecutionEngine::Interpreter (checked). Part of the engine's identity, so a module of debug code never
    /// runs in a store of a production engine, nor the other way round. Debug code has no observer-only poll
    /// sites: a store with a poll observer refuses a module that has one (InstantiateError's
    /// ObserverPollsMissing). It takes more memory to lower: a module near LoadLimits::maxCompileBytes may
    /// exceed it as debug code alone.
    DebugCode debugCode = DebugCode::Omitted;

    /// How that code computes what the specification leaves nondeterministic.
    ExecutionMode mode = ExecutionMode::Production;

    /// The garbage collector of every store of the engine, chosen at its construction (D4): the Cheney
    /// copying collector by default; CollectorKind::None never reclaims, the floor for short-lived stores.
    CollectorKind collector = CollectorKind::Copying;

    /// The limits loading a module enforces.
    LoadLimits load {};

    /// The caps of every store made for this engine, unless the store overrides them
    /// (StoreOptions::limits).
    StoreLimits store {};

    /// What the interpreter allocates a module's lowered code from, through a budget of
    /// LoadLimits::maxCompileBytes; the global heap when null. The lowered code shares its ownership, so
    /// it lives as long as any module, or any instance in any store, that holds code lowered into it.
    std::shared_ptr<std::pmr::memory_resource> loweringMemory = nullptr;

    /// The CPU features the compiled engine's code may use, named by the embedder, never assumed: none
    /// by default, and a compiled engine given none refuses every load
    /// (EngineUnavailable{CpuFeaturesNotGiven}). A load checks them against the running CPU (cpuProbe)
    /// and refuses code that needs one the CPU lacks (EngineUnavailable{MissingCpuFeatures}) rather than
    /// meet an illegal instruction. The interpreters ignore them.
    std::optional<compiler::machine::CpuFeatures> cpuFeatures {};

    /// The compiled engine's caps on one module's input (compiler::CompileLimits), past which it refuses
    /// a module (CompileRefused); the published defaults unless narrowed. The interpreters ignore them.
    compiler::CompileLimits compile {};

    /// Whether the compiled engine's code clamps checked addresses under misspeculation: Enabled by
    /// default, as Wasmtime's dynamic heaps are. The interpreters ignore it.
    compiler::SpectreGuard spectre = compiler::SpectreGuard::Enabled;

    /// Whether each of those clamps is followed by a speculation barrier (arm64's csdb): None by default, the
    /// select alone, as Cranelift emits it. AfterClamp, for a host that runs untrusted code, also has every
    /// call through a dispatch row load the row's context, whatever rowContextEntry says: on x86-64 that is
    /// all it does. Part of the engine's identity. The interpreters ignore it, and so does
    /// SpectreGuard::Disabled.
    compiler::SpeculationBarrier speculationBarrier = compiler::SpeculationBarrier::None;

    /// How the compiled engine's calls and tail calls through a dispatch row (call_indirect, call_ref and
    /// their tail forms) enter the row's context: SameInstanceKept by default, which keeps a
    /// same-instance caller's; AlwaysLoaded loads it every time, and so leaves no speculation window across
    /// instances, as SpeculationBarrier::AfterClamp does whatever this says (ruling
    /// docs/design/rulings/p5b/2026-12-17-same-instance-context-kept-by-default.md). Part of the engine's
    /// identity. The interpreters ignore it.
    compiler::RowContextEntry rowContextEntry = compiler::RowContextEntry::SameInstanceKept;

    /// Whether the compiled engine's code has the poll sites a store polls only when it has a poll observer
    /// (P21 D10: the Atomic poll before every threads instruction but a wait). Omitted by default, which
    /// production code pays nothing for; a store with a poll observer then refuses a module that has such a
    /// site (InstantiateError's ObserverPollsMissing). Part of the engine's identity. The interpreters
    /// ignore it.
    compiler::ObserverPolls observerPolls = compiler::ObserverPolls::Omitted;

    /// Where the compiled engine seals its code for running, once per module; when null, the one
    /// codeMemoryFactory builds over virtualMemory, once, in the engine's constructor. Must be usable from
    /// every thread loading on the engine. The interpreters ignore it.
    std::shared_ptr<execution::ICodeMemory> codeMemory = nullptr;

    /// What builds the compiled engine's code memory when codeMemory is null; when null, the system's
    /// (execution::makeSystemCodeMemory()). Where it refuses, every load reports why: EngineUnavailable
    /// {NoBackendForHost} for a platform without code memory (CodeMemoryError::Unavailable), else
    /// {CodeMemoryRefused}. The interpreters ignore it.
    execution::CodeMemoryFactory codeMemoryFactory = nullptr;

    /// What tells the compiled engine the running CPU's features, against which a load checks
    /// cpuFeatures; when null, CPUID's (execution::HostCpuFeatureProbe). The interpreters ignore it.
    std::shared_ptr<execution::ICpuFeatureProbe const> cpuProbe = nullptr;

    /// Where the stack of the thread that creates a store, or invokes in one, ends: what the compiled
    /// engine sets its native stack limit from, and what Store::create() checks a store's nesting
    /// against; when null, the system's (execution::ThreadStackBounds).
    std::shared_ptr<execution::IStackBounds const> stackBounds = nullptr;

    /// The native stack an outermost invocation of compiled code may take below its entry: 1 MiB by
    /// default. In Deterministic mode it must cover execution::requiredNativeStack() of the store's
    /// limits (checked for EngineConfig::store at the engine's construction, and for a store's own limits
    /// by Store::create()), so that a store's static limits always fire before the native one, and the
    /// invoking thread must have as much stack left. Those checks take the narrow rate (WideValues::No); a
    /// module whose code involves a v128 needs the wide figure, and Store::instantiate() refuses it with
    /// NativeGrantBelowRequired when the grant falls short. The interpreters ignore it.
    uint64_t nativeStackBytes = uint64_t { 1 } << 20;

    /// What the compiled engine tells a profiler of each module's code once sealed (execution/Profiler.hpp):
    /// nothing by default; a perf map or a jitdump, its regions named as the code map names them. The
    /// interpreters, whose code no profiler sees apart from theirs, ignore it.
    execution::ProfilerOutput profilerOutput = execution::ProfilerOutput::None;

    /// Where that output goes; when null, the host's files (execution::hostProfilerSink()), which only Linux
    /// has: elsewhere, and wherever the sink refuses a record, a load asking for output is refused
    /// (EngineUnavailable{ProfilerUnavailable}). Called from every thread loading on the engine.
    std::shared_ptr<execution::IProfilerSink> profilerSink = nullptr;

    /// Guard pages in place of explicit bounds checks: the compiled engine only (checked), and only where
    /// the embedder asks. Empty, the default, checks every access explicitly and installs nothing.
    std::optional<GuardPageMode> guardPages {};

    /// The alternate signal stack prepareThread() maps for a thread that has none, in guard mode on
    /// POSIX: 64 KiB by default, and at least four times the system's minimum whatever is asked.
    uint64_t alternateSignalStackBytes = uint64_t { 64 } << 10;

    /// The address space the engine reserves from, and whose page size guard mode's layout is checked
    /// against; when null, the system's (platform::SystemVirtualMemory).
    std::shared_ptr<platform::IVirtualMemory> virtualMemory = nullptr;

    /// The threads' alternate signal stacks prepareThread() reads and installs; when null, the system's
    /// (platform::makeSystemAlternateStack()).
    std::shared_ptr<platform::IAlternateStack> alternateStack = nullptr;

    /// How many of its stores' dispatch-row reservations the engine keeps for its next stores, and how they
    /// are scrubbed for them (runtime::DispatchRowPool): what spares a per-request store the reservation and
    /// its release. Only an engine whose stores keep the rows (the compiled engine) uses it. No part of the
    /// identity: it decides where a store's rows come from, not what code runs.
    ///
    /// The cost: the reservations it keeps count against the process's address-space limit (RLIMIT_AS)
    /// until a store takes them or the engine ends, up to maxIdleBytes (512 MiB by default, four tables of
    /// the default StoreLimits::maxFunctionInstances). A host under a tight RLIMIT_AS lowers it, or sets
    /// maxIdleTables to 0 to keep none. maxIdleTables is at most runtime::MaxIdleDispatchRowTables (checked).
    runtime::DispatchRowPoolLimits dispatchRowPool {};

    /// The longest a guest's memory.atomic.wait parks, in a store that parks in slices (its own
    /// SystemWaitEnvironment, StoreOptions::waitEnvironment null, on a host without the futex row, which a
    /// store's own parks on elsewhere), before it re-checks whether the store was interrupted: what bounds
    /// the time from Store::interrupt() to the wait's end where no wake seam exists (D7). 1 ms by default,
    /// which keeps an interrupt's p99 within 10 ms. Positive (checked). No part of the identity: it decides
    /// when a parked wait sees an interrupt, not what code runs.
    std::chrono::nanoseconds waitInterruptSlice = DefaultWaitInterruptSlice;

    /// How long a guest's memory.atomic.wait spins before it first blocks, in a store that parks on its own
    /// futex (StoreOptions::waitEnvironment null, on a host with the futex row): a count of the CPU's
    /// spin-wait hint (ParkSpin, whose time per count varies about 2-10x between cores). A notify landing
    /// within the spin wakes the wait with no system call on either side; a wait not notified that soon burns
    /// its core for the spin first. DefaultParkSpin, none, blocks at once. No part of the identity: it
    /// decides how a parked wait sleeps, not what code runs.
    ParkSpin parkSpin = DefaultParkSpin;

    /// What a module this configuration loads depends on: the engine, the mode, the features and, for
    /// the interpreter alone, the dispatch and debugCode, for the compiled engine alone the target (this
    /// host's architecture and ABI, and cpuFeatures), the Spectre guard, the compile limits and the
    /// guard-page layout; not the limits of loading or of stores. Computed by identityOf(), as an embedder
    /// computes it without an engine.
    /// @return The identity of an engine of this configuration.
    [[nodiscard]] EngineIdentity identity() const noexcept;

    /// The inputs identity() turns into the identity: the one place an EngineConfig becomes them, which
    /// chooseEngine() shares.
    /// @return The identity's inputs, as this configuration sets them.
    [[nodiscard]] IdentityInputs identityInputs() const noexcept;
};

/// The engine bestExecutionEngine() chose, and why.
struct ExecutionEngineChoice
{
    ExecutionEngine engine = ExecutionEngine::Interpreter; ///< The engine: Compiled or Interpreter.
    /// Why the compiled engine cannot run here, when it was passed over (engineUnavailableRow() words it);
    /// none when it was chosen.
    std::optional<EngineUnavailableReason> compiledUnavailable;

    /// Two choices are equal when their engines and reasons are.
    bool operator==(ExecutionEngineChoice const&) const = default;
};

/// The fastest engine this host runs: the compiled engine where it has a backend, otherwise the interpreter,
/// which runs everywhere.
///
/// It checks exactly what a compiled load checks first, for an EngineConfig of compiledFeatures() whose
/// cpuFeatures are the running CPU's own (HostCpuFeatureProbe): that the target table has a backend for this
/// host's architecture (else NoBackendForHost). As the CPU features are the probed CPU's, none can be
/// missing.
///
/// It deliberately checks nothing that depends on a module or on the embedder's configuration, which a load
/// of the chosen engine reports instead: the CPU features the embedder's own EngineConfig::cpuFeatures name
/// (MissingCpuFeatures where it names one the CPU lacks) and what one module's code needs of them, the
/// backend accepting this host's calling convention (TargetRefused), executable memory (CodeMemoryRefused)
/// and profiler output (ProfilerUnavailable).
/// @return The engine, with the reason the compiled one was passed over.
[[nodiscard]] ExecutionEngineChoice bestExecutionEngine() noexcept;

/// Whether the compiled engine can run on this host under @p config, asked before any engine, key or cache
/// exists: exactly what a compiled load, a precompile and a load of precompiled code check first. That the
/// target table has a backend for this host's architecture (NoBackendForHost), the host's float
/// environment, and that the CPU, as EngineConfig::cpuProbe reports it (the running CPU's where it names
/// none), has the features EngineConfig::cpuFeatures names (MissingCpuFeatures). Unlike
/// bestExecutionEngine() it answers for @p config's own probe and features. It checks nothing that depends
/// on a module, which a load reports instead.
/// @param config The engine's configuration.
/// @return Nothing where a compiled engine of @p config runs here; otherwise why not.
[[nodiscard]] std::expected<void, LoadError> checkCompiledHere(EngineConfig const& config) noexcept;

/// Why parseExecutionEngine() refused a name.
enum class EngineNameError : uint8_t
{
    Unknown, ///< No engine has that name.
};

/// The engine command lines and configuration files name @p name: reference, interpreter or compiled.
/// @param name The name, as executionEngineName() spells it.
/// @return The engine; Unknown for a name no engine has.
[[nodiscard]] std::expected<ExecutionEngine, EngineNameError> parseExecutionEngine(
    std::string_view name) noexcept;

/// The name of @p engine, which parseExecutionEngine() reads back.
/// @param engine An ExecutionEngine enumerator (checked).
/// @return Its name: reference, interpreter or compiled.
[[nodiscard]] std::string_view executionEngineName(ExecutionEngine engine) noexcept;

/// Why Engine::prepareThread() could not make the calling thread ready to run guest code.
enum class PrepareError : uint8_t
{
    Unavailable, ///< What the engine needs of a thread (a signal stack, a guard) could not be set up.
    AlternateStackRefused, ///< The system refused to install the thread's alternate signal stack.
};

/// The last PrepareError enumerator; it must name whichever enumerator is listed last above. The C API's
/// error rows (c/detail/ErrorRows.hpp) hold one row per enumerator up to it.
inline constexpr auto LastPrepareError = PrepareError::AlternateStackRefused;

/// What an engine sets up on one thread to run its code there, implemented by the engines that need
/// any (a compiled engine's signal stack); its destructor releases it. Interpreters have none.
class IThreadResource
{
  public:
    virtual ~IThreadResource() = default;
};

/// What Engine::prepareThread() set up on the calling thread, owned by the embedder: the thread may
/// run the engine's guest code while it lives, and destroying it releases what it holds.
///
/// It is move-only, as what it holds belongs to one thread. Keep it on the thread it prepared, and
/// destroy it there after that thread's last call into guest code. A token of an interpreter holds
/// nothing.
///
/// Tokens nest. A thread may hold any number at once, of one engine and of several: each prepares the
/// thread on its own, and destroying one, in any order, leaves the thread prepared for every token
/// still alive. That is a contract for every engine whose tokens hold something (a compiled engine's
/// signal stack or guard): a resource set up by an earlier token, or shared by several, is released
/// only when the last token needing it goes. Contract.threadPreparationNests holds every engine to it.
class ThreadPreparation
{
  public:
    /// A token that holds nothing: what an engine that needs nothing of a thread returns.
    ThreadPreparation() = default;

    /// A token that owns @p resource, released when the token is destroyed.
    /// @param resource What the engine set up on the thread (checked: not null).
    explicit ThreadPreparation(std::unique_ptr<IThreadResource> resource) noexcept;

    /// Whether the token holds nothing, as an interpreter's does.
    /// @return Whether it owns no thread resource.
    [[nodiscard]] bool empty() const noexcept { return _resource == nullptr; }

  private:
    std::unique_ptr<IThreadResource> _resource; ///< What the engine set up; null for an interpreter's.
};

/// The core module's bytes for an object of an embedded core module (P11's ICoreModuleLoader::load has
/// them); empty for an object of a core module, which carries its own.
struct CallerModuleBytes
{
    std::span<std::byte const> bytes; ///< The bytes; not referenced after the call they are passed to.
};

/// What Engine::precompileWithProof() hands back beside the payload: the engine's word that it decoded and
/// validated the module the payload was compiled from, together with the module it validated.
///
/// It lets the process that compiled a module load the object it sealed of it without decoding and
/// validating that module a second time (Engine::loadPrecompiled() with a proof, isoline#58). Only an
/// Engine makes one, so no caller forges one from bytes; it never crosses a process boundary, and an object
/// from the cache or a trusted channel, for which none exists, is validated in full. It names the module
/// (its hash), the engine identity and the load limits it was validated under, and the load refuses a proof
/// any of which differs from the object's or the loading engine's (ValidationProofMismatch). Cheap to copy:
/// every copy shares the one validated module.
///
/// **Copy-only.** It declares its copies and no moves, so a `std::move` copies: there is no moved-from proof
/// that keeps its hash, identity and limits but has lost its module, which every comparison would pass and
/// the load would then dereference (#177 review). The load refuses a proof without a module all the same.
class ValidationProof
{
  public:
    /// The passkey of the constructor: only an Engine constructs a proof.
    class Key
    {
        Key() = default;
        friend class Engine;
    };

    /// The proof that an engine of @p identity, loading under @p limits, validated @p module.
    /// @param key The passkey only an Engine has.
    /// @param module The module, decoded and validated (checked: not null).
    /// @param moduleHash The hash of the bytes it was decoded from (cache::hashModule()).
    /// @param identity The identity of the engine that validated it.
    /// @param limits The load limits it was validated under.
    ValidationProof(Key key,
                    std::shared_ptr<validate::ValidatedModule const> module,
                    cache::Digest const& moduleHash,
                    EngineIdentity const& identity,
                    LoadLimits const& limits);

    /// Copies the proof: both share the one validated module.
    ValidationProof(ValidationProof const&) = default;

    /// Copies @p other's proof: both share the one validated module.
    /// @return This proof.
    ValidationProof& operator=(ValidationProof const&) = default;

    ~ValidationProof() = default;

    /// The hash of the module's bytes (cache::hashModule()).
    /// @return The hash.
    [[nodiscard]] cache::Digest const& moduleHash() const noexcept { return _moduleHash; }

    /// The identity of the engine that validated the module.
    /// @return The identity.
    [[nodiscard]] EngineIdentity const& identity() const noexcept { return _identity; }

    /// The load limits the module was validated under.
    /// @return The limits.
    [[nodiscard]] LoadLimits const& limits() const noexcept { return _limits; }

  private:
    friend class Engine;
    friend struct testing::ModuleAccess;

    std::shared_ptr<validate::ValidatedModule const> _module; ///< The validated module; never null.
    cache::Digest _moduleHash;                                ///< Its bytes' hash.
    EngineIdentity _identity;                                 ///< The validating engine's identity.
    LoadLimits _limits;                                       ///< The limits it was validated under.
};

/// What Engine::precompileWithProof() makes of a module: its object payload, and the proof that the engine
/// validated the module, which a load of the object sealed of it in this process passes on.
struct PrecompiledModule
{
    std::vector<std::byte> payload; ///< The object payload, as Engine::precompile() returns it.
    ValidationProof proof;          ///< That the engine validated the module.
};

/// The entry point of the embedding API: it loads modules, under a configuration fixed at construction.
///
/// An engine holds no state but its configuration, so loading is const and may run on any number of
/// threads at once, as long as its EngineConfig::loweringMemory may be allocated from on any of them (the
/// global heap's may). The modules it loads stay valid after it is gone; each carries the
/// engine's identity, which decides which stores may instantiate it.
class Engine
{
  public:
    /// An engine of @p config.
    /// @param config Its configuration. Its feature set must be closed (checked: an unclosed set is a
    ///               programming error of the embedder; FeatureSet::withPrerequisites() closes one).
    ///               Its engine must be an ExecutionEngine enumerator (checked), and the interpreter's
    ///               dispatch one this build compiled (isAvailable(), checked); debug code is the
    ///               interpreter's alone (checked). The compiled engine's
    ///               features must lie within compiler::admittedFeatures() (checked: every engine refuses
    ///               the same modules, a Deferred row's by use), and in Deterministic mode, on a host with a
    ///               compiled backend, its nativeStackBytes must cover execution::requiredNativeStack() of
    ///               config.store (checked). In guard mode, its engine must be the compiled one, its fault
    ///               handler not null, and its layout's guard and reservation whole pages of its virtual
    ///               memory (GuardPageMode, checked). Its waitInterruptSlice must be positive (checked).
    explicit Engine(EngineConfig config) noexcept
        ISOLINE_PRE(config.features.checkPrerequisites().has_value());

    /// The configuration it was constructed with.
    /// @return The configuration.
    [[nodiscard]] EngineConfig const& config() const noexcept { return _config; }

    /// What a module this engine loads depends on: its configuration's identity (EngineConfig::identity()),
    /// computed once, at construction. Its modules, its stores and its components read it here.
    /// @return The identity.
    [[nodiscard]] EngineIdentity const& identity() const noexcept { return _identity; }

    /// Loads a module: checks its size, then decodes and validates it with the engine's features and
    /// decode limits; the interpreter then lowers it, and the compiled engine compiles and seals it, once,
    /// for every store that instantiates it, within LoadLimits::maxCompileBytes.
    ///
    /// Imports are described, never resolved: a module loads whatever it imports. Nothing is thrown:
    /// the host running out of memory is a HostMemoryExhausted refusal.
    /// @param bytes The module's bytes, from the magic number on; not referenced after the call.
    /// @return The module, or why it was refused: ModuleTooLarge before a byte is decoded, else the
    ///         first decode or validation error, else CompileLimitExceeded where lowering or compiling
    ///         it would exceed the compile budget; for the compiled engine, EngineUnavailable where it
    ///         cannot run code here (no backend for the host, no CPU features given, a feature the CPU
    ///         lacks, executable memory refused, in guard mode the fault handler's registry full) and
    ///         CompileRefused where the compiler refuses the module.
    ///         isImplementationLimit() tells a refusal a raised limit would lift, and requiredFeature()
    ///         one a feature would.
    [[nodiscard]] std::expected<Module, LoadError> load(std::span<std::byte const> bytes) const noexcept;

    /// load(), which another thread may cancel through @p cancellation: the compiled engine's compile polls
    /// it, at least every 65'536 instructions of a function's work and once per function, so that a cancel()
    /// ends the load within a bounded amount of work (docs/compiler.md, "Cancelling a compile"). A load
    /// cancelled before or while it compiles is refused CompileRefused, its error's code
    /// CompileErrorCode::Cancelled; one that finished compiling first returns its module. The interpreters'
    /// loads, linear in the module's size, do not poll it.
    /// @param bytes The module's bytes, from the magic number on; not referenced after the call.
    /// @param cancellation What cancels it; outlives the call.
    /// @return As load().
    [[nodiscard]] std::expected<Module, LoadError> load(std::span<std::byte const> bytes,
                                                        LoadCancellation const& cancellation) const noexcept;

    /// load() of a component's core module whose function imports @p contextSlots every instance binds to
    /// `canon context.get` or `context.set`: the compiled engine makes each direct call of one a load or a
    /// store of the slot, and Store::instantiate() refuses an instance that binds one otherwise
    /// (LinkErrorCode::ContextSlotMismatch). Every other engine only records the list. The other overloads
    /// mean the empty list, for which every import is an ordinary one.
    ///
    /// The same bytes loaded with another list are another module: whoever keeps loaded modules keys them by
    /// the list too (Module::contextSlots()).
    /// @param bytes The module's bytes, from the magic number on; not referenced after the call.
    /// @param contextSlots The list, which component::api::Component::load() hands its loader: ascending by
    ///                     function, without repeats, each a function import of its access's type. Not
    ///                     referenced after the call.
    /// @param cancellation What cancels it; outlives the call.
    /// @return As load(); or ContextSlotImportsRefused, on every engine, for a list that does not fit the
    ///         module, once the module is validated.
    [[nodiscard]] std::expected<Module, LoadError> load(
        std::span<std::byte const> bytes,
        std::span<runtime::ContextSlotImport const> contextSlots,
        LoadCancellation const& cancellation) const noexcept;

    /// Compiles @p moduleBytes into an object payload (object::encodePayload()): checks, decodes, validates
    /// and compiles it as load() does, for the engine's identity, and holds the code; nothing is sealed or
    /// run. The key holder seals the payload with its own key, source, module bytes and identity (P8 D11).
    /// @param moduleBytes The core module's bytes; not referenced after the call.
    /// @return The payload; PrecompiledRefused{NotCompiledEngine} on an engine other than the compiled one;
    ///         otherwise what load() refuses the module with.
    [[nodiscard]] std::expected<std::vector<std::byte>, LoadError> precompile(
        std::span<std::byte const> moduleBytes) const noexcept;

    /// precompile(), handing back beside the payload the proof that this engine validated @p moduleBytes:
    /// what the process that seals the payload passes to loadPrecompiled() so that the object's load does not
    /// decode and validate the module again.
    /// @param moduleBytes The core module's bytes; not referenced after the call. They are read twice, once
    /// to
    ///        validate and once to hash, so they must not change during the call: the proof binds the hash.
    /// @return The payload and the proof; refused as precompile() refuses.
    [[nodiscard]] std::expected<PrecompiledModule, LoadError> precompileWithProof(
        std::span<std::byte const> moduleBytes) const noexcept;

    /// precompileWithProof() for a list of context slot imports, as load() takes one: the payload records
    /// it, and only a loadPrecompiled() that asks for the same list loads it. The key holder names the list
    /// in the object's source (cache::CoreModuleSource::contextSlots).
    /// @param moduleBytes The core module's bytes, as the other overload's.
    /// @param contextSlots The list, as load()'s.
    /// @return As the other overload's; or ContextSlotImportsRefused, as load() refuses the list.
    [[nodiscard]] std::expected<PrecompiledModule, LoadError> precompileWithProof(
        std::span<std::byte const> moduleBytes,
        std::span<runtime::ContextSlotImport const> contextSlots) const noexcept;

    /// Loads the code of @p object, which the key holder verified (D11), re-checking every assumption the
    /// code rests on (rule 5, D10) in order: the compiled engine (NotCompiledEngine), this build
    /// (WrongBuild), the engine's identity (IdentityMismatch), the host and the CPU (EngineUnavailable, as
    /// load()), the module's bytes (UnexpectedModuleBytes, ModuleTooLarge), the payload (PayloadMalformed),
    /// the module's hash (ModuleBytesMismatch), the context slot imports the code was compiled for
    /// (ContextSlotsMismatch), the module's validity (the validator's error), the
    /// code's structure (StructureInvalid), the artifact caps on its functions' code
    /// (CompileRefused{ArtifactTooLarge}, which rely on the structure's offsets) and a fault handler for
    /// guard-page code (FaultHandlerMissing); only then is the code sealed, through the
    /// route load() seals compiled code by, so that it runs as a fresh load's would.
    /// @param object The verified object.
    /// @param caller For an object of an embedded core module, that module's bytes; empty otherwise.
    /// @param contextSlots The context slot imports the module is wanted with, as load()'s: code compiled for
    ///                     any other list is refused, so that the caller compiles it again.
    /// @return The module, or why the object was refused.
    [[nodiscard]] std::expected<Module, LoadError> loadPrecompiled(
        cache::VerifiedObject const& object,
        CallerModuleBytes caller,
        std::span<runtime::ContextSlotImport const> contextSlots = {}) const noexcept;

    /// loadPrecompiled() of an object this process sealed of a module an engine validated moments earlier
    /// (precompileWithProof()): every check runs as in the other overload, but the module's validity, which
    /// @p proof vouches for, is not decoded and validated again; the module the proof holds is used instead.
    /// A proof of another module than the object's (its hash), of an engine of another identity or of other
    /// load limits than this one's is refused (ValidationProofMismatch) where the validation would run.
    ///
    /// No overload takes a proof for a cache::TrustedChannelObject: such an object crossed a process
    /// boundary, and the process loading it never validated its module.
    /// @param object The verified object.
    /// @param proof What precompileWithProof() returned beside the object's payload.
    /// @param caller As the other overload's.
    /// @param contextSlots As the other overload's.
    /// @return As the other overload's, or ValidationProofMismatch.
    [[nodiscard]] std::expected<Module, LoadError> loadPrecompiled(
        cache::VerifiedObject const& object,
        ValidationProof const& proof,
        CallerModuleBytes caller,
        std::span<runtime::ContextSlotImport const> contextSlots = {}) const noexcept;

    /// loadPrecompiled() for a process that received the object's bytes over the embedder's verified channel
    /// (spec §14 rule 7, D11), holding no key.
    /// @param object The object, structure-checked by cache::acceptFromTrustedChannel().
    /// @param caller As the other overload's.
    /// @param contextSlots As the other overload's.
    /// @return As the other overload's.
    [[nodiscard]] std::expected<Module, LoadError> loadPrecompiled(
        cache::TrustedChannelObject const& object,
        CallerModuleBytes caller,
        std::span<runtime::ContextSlotImport const> contextSlots = {}) const noexcept;

    /// Makes the calling thread ready to run guest code of this engine. A thread calls it before its
    /// first call into guest code and keeps the token while it runs any.
    ///
    /// Interpreters need nothing of a thread, nor does explicit mode: their token holds nothing and the
    /// call cannot fail. In guard mode on POSIX it gives a thread without an alternate signal stack one
    /// (EngineConfig::alternateSignalStackBytes, with a guard below), which the token owns; a thread with
    /// one a signal frame fits keeps it, a thread with a smaller one has it replaced until the last token
    /// goes and then put back exactly, and Windows needs none.
    ///
    /// It may be called again on a thread already prepared, by this engine or another: tokens nest (see
    /// ThreadPreparation), and the thread stays prepared while any of them lives.
    /// @return The token, or why the thread could not be prepared: Unavailable when the stack's memory could
    ///         not be mapped, AlternateStackRefused when the system refused it.
    [[nodiscard]] std::expected<ThreadPreparation, PrepareError> prepareThread() const noexcept;

    /// The bytes of inaccessible guard every linear memory must have past its end for this engine's
    /// code, which runtime::IMemoryAllocator must provide.
    ///
    /// Explicit bounds checks need none; guard mode needs its layout's guard (GuardPageMode::layout), what
    /// an embedder providing its own memories forwards. memoryRequirements() tells what one memory needs.
    /// @return The guard size in bytes; 0 for explicit bounds checks.
    [[nodiscard]] uint64_t requiredGuardBytes() const noexcept;

    /// What a memory of @p type needs from its allocator under this engine's bounds mode: the guard past its
    /// end and how far from its base every address must stay inaccessible unless in bounds
    /// (runtime::memoryRequirementsFor() of the engine's layout).
    /// @param type The memory's type.
    /// @return {0, 0} in explicit mode and for a memory64 or custom-page memory; the layout's guard, and for
    /// a
    ///         memory whose checks the layout elides its reservation and guard as the reach, in guard mode.
    [[nodiscard]] runtime::MemoryRequirements memoryRequirements(
        binary::MemoryType const& type) const noexcept;

    /// An allocator whose memories meet every memoryRequirements() of this engine: the heap's in explicit
    /// mode; in guard mode, memories reserved with the engine's layout in its address space
    /// (runtime::ReservedMemoryAllocator), which never move. A store references its allocator, so the
    /// embedder keeps it for as long as the stores it allocates for.
    /// @return The allocator.
    /// @throws std::bad_alloc When the host has no memory for it.
    [[nodiscard]] std::unique_ptr<IMemoryAllocator> defaultMemoryAllocator() const;

    /// The threads' alternate signal stacks this engine prepares (prepareThread()), and which its compiled
    /// code, resumed on another thread than the one it suspended on, requires that thread to have prepared.
    /// @return EngineConfig::alternateStack, or the system's where that is null.
    [[nodiscard]] std::shared_ptr<platform::IAlternateStack> const& alternateStack() const noexcept
    {
        return _alternateStack;
    }

    /// Whether this process runs on a shadow stack, as the engine probed it once at its construction
    /// (platform::makeSystemShadowStackStatus()): what its compiled stores' typed entries do with the
    /// shadow-stack pointer (execution::CompiledExecutorConfig::shadowStacks).
    /// @return The process's enforcement.
    [[nodiscard]] platform::ShadowStackEnforcement shadowStacks() const noexcept { return _shadowStacks; }

    /// What reserves the shared memories of this engine's stores, and those SharedMemory::create() makes for
    /// it unless given another: runtime::ReservedSharedMemoryAllocator over the engine's virtual memory
    /// (EngineConfig::virtualMemory). Every reservation keeps that memory alive, so a shared memory may
    /// outlive the engine.
    /// @return The allocator; never null.
    [[nodiscard]] std::shared_ptr<runtime::ISharedMemoryAllocator> const& sharedMemoryAllocator()
        const noexcept
    {
        return _sharedMemoryAllocator;
    }

    /// The address space of this engine: EngineConfig::virtualMemory, or the system's where it names none.
    /// What its stores reserve their dispatch rows in (runtime::DispatchRowTable).
    /// @return It; never null.
    [[nodiscard]] std::shared_ptr<platform::IVirtualMemory> const& virtualMemory() const noexcept
    {
        return _virtualMemory;
    }

    /// Where its stores take their dispatch rows from, and return them to as they end: in virtualMemory(),
    /// bounded by EngineConfig::dispatchRowPool. Shared by every copy of the engine, and safe to use from
    /// any thread.
    /// @return It; never null.
    [[nodiscard]] runtime::DispatchRowPool& dispatchRowPool() const noexcept { return *_dispatchRowPool; }

  private:
    /// The module of @p bytes: its size checked, then decoded and validated with the engine's features and
    /// decode limits. What load(), precompile() and loadPrecompiled() share.
    /// @param bytes The module's bytes.
    /// @return The module; or ModuleTooLarge, or the first decode or validation error.
    /// @throws std::bad_alloc When the host has no memory for it.
    [[nodiscard]] std::expected<std::shared_ptr<validate::ValidatedModule const>, LoadError> validated(
        std::span<std::byte const> bytes) const;

    /// The module @p proof vouches for, when it is the module of @p moduleHash and was validated by an engine
    /// that validates as this one does: of this engine's identity, under its load limits.
    /// @param proof What precompileWithProof() returned.
    /// @param moduleHash The hash of the module the object's code was compiled from.
    /// @return The proof's module; ValidationProofMismatch otherwise.
    [[nodiscard]] std::expected<std::shared_ptr<validate::ValidatedModule const>, LoadError> provenModule(
        ValidationProof const& proof, cache::Digest const& moduleHash) const;

    /// What every loadPrecompiled() overload forwards to.
    /// @param object The object's fields.
    /// @param proof The proof that this engine validated the object's module; null to validate it in full.
    /// @param caller The caller's module bytes.
    /// @param contextSlots The context slot imports asked for.
    /// @return As loadPrecompiled().
    [[nodiscard]] std::expected<Module, LoadError> loadObject(
        cache::ObjectView const& object,
        ValidationProof const* proof,
        CallerModuleBytes caller,
        std::span<runtime::ContextSlotImport const> contextSlots) const noexcept;

    EngineConfig _config;
    EngineIdentity _identity;                                   ///< _config's identity, computed once.
    std::shared_ptr<platform::IVirtualMemory> _virtualMemory;   ///< The config's, or the system's.
    std::shared_ptr<platform::IAlternateStack> _alternateStack; ///< The config's, or the system's.
    platform::ShadowStackEnforcement _shadowStacks;             ///< The process's, probed once.
    /// Reserves shared memories in _virtualMemory.
    std::shared_ptr<runtime::ISharedMemoryAllocator> _sharedMemoryAllocator;
    /// Keeps its stores' dispatch rows in _virtualMemory between stores.
    std::shared_ptr<runtime::DispatchRowPool> _dispatchRowPool;
};

} // namespace isoline::api
