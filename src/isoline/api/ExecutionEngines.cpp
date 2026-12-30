// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/ExecutionEngines.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

#include <isoline/HostTarget.hpp>
#include <isoline/api/RunnableHere.hpp>
#include <isoline/api/detail/PrecompiledCode.hpp>
#include <isoline/binary/AtomicAccess.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CodeMap.hpp>
#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FeatureSupport.hpp>
#include <isoline/compiler/ObserverPolls.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/Profiler.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/NestedInvocationBytes.hpp>
#include <isoline/validate/ValidationError.hpp>

namespace isoline::api::engines
{

namespace
{
    static_assert(ModuleLevel == interpreter::NoFunction, "the API names the same module-level refusal");

    /// Which compile limit each lowering failure but the host's memory is.
    struct FailureLimit
    {
        interpreter::LoweringFailure failure; ///< Why lowering refused.
        CompileLimit limit;                   ///< The limit the API reports.
    };

    constexpr auto FailureLimits = std::to_array<FailureLimit>({
        { .failure = interpreter::LoweringFailure::Budget, .limit = CompileLimit::Budget },
        { .failure = interpreter::LoweringFailure::FrameSlots, .limit = CompileLimit::FrameSlots },
        { .failure = interpreter::LoweringFailure::CodeWords, .limit = CompileLimit::CodeWords },
    });

    /// How Engine::load() reports a module the interpreter refused to lower: the host out of memory as
    /// such, which is not the module's to answer for, and every other refusal as the limit it met.
    [[nodiscard]] LoadError loweringErrorOf(interpreter::LoweringError const& error) noexcept
    {
        auto const limit = std::ranges::find(FailureLimits, error.reason, &FailureLimit::failure);
        if (limit == FailureLimits.end())
            return LoadError { HostMemoryExhausted {} };
        return LoadError { CompileLimitExceeded { .codeIndex = error.codeIndex,
                                                  .requested = error.requested,
                                                  .limit = error.limit,
                                                  .kind = limit->limit } };
    }

    /// What an interpreter's thread needs: one nesting's host stack per invocation a store may nest
    /// (runtime::nestedInvocationBytes()).
    template <runtime::ExecutionEngine Engine>
    [[nodiscard]] uint64_t interpreterStack(EngineConfig const& /*config*/,
                                            runtime::StoreLimits const& limits) noexcept
    {
        constexpr auto Bytes = uint64_t { runtime::nestedInvocationBytes(Engine) };
        static_assert(Bytes > 0, "every interpreter has a nesting row");
        return execution::detail::multiplyAdd(limits.maxNestedInvocations, Bytes, 0);
    }

    /// How a load reports profiler output that cannot be written, whatever the reason.
    [[nodiscard]] LoadError profilerRefusalOf(execution::ProfilerError /*error*/) noexcept
    {
        return LoadError { EngineUnavailable { EngineUnavailableReason::ProfilerUnavailable } };
    }

    /// Tells @p sink of @p code, sealed from @p module's compile, as @p config's profiler output asks.
    [[nodiscard]] std::expected<void, LoadError> recordProfile(validate::ValidatedModule const& module,
                                                               EngineConfig const& config,
                                                               execution::IProfilerSink& sink,
                                                               execution::CompiledModuleCode const& code)
    {
        auto const& compiled = code.compiled();
        auto const map = compiler::codeMapOf(compiled, compiler::functionNamesOf(module.module()));
        auto const sealed = std::span { static_cast<std::byte const*>(code.at(0)), compiled.codeBytes };
        return execution::recordCode(
                   config.profilerOutput,
                   sink,
                   execution::ProfiledCode {
                       .map = map, .sealed = sealed, .architecture = compiled.config.target.architecture })
            .transform_error(&profilerRefusalOf);
    }

    /// Seals a compile's code through an engine's code memory straight from the code buffer, keeping the
    /// outcome for the load to read once the compile returns.
    class CodeMemorySealer final: public compiler::ICodeSealer
    {
      public:
        explicit CodeMemorySealer(execution::ICodeMemory& memory) noexcept: _memory { memory } {}

        void seal(std::span<std::byte const> code, compiler::CompiledCode const& compiled) override
        {
            _sealed = _memory.seal(execution::sealRequestOf(compiled, code));
        }

        /// The sealed code, or why the code memory refused it (Require: seal() ran, as every compiled
        /// module's compile calls it).
        [[nodiscard]] std::expected<std::unique_ptr<execution::ISealedCode>, execution::CodeMemoryError>
        take() noexcept
        {
            ISOLINE_PRECONDITION(_sealed.has_value());
            return std::move(*_sealed);
        }

      private:
        execution::ICodeMemory& _memory;
        std::optional<std::expected<std::unique_ptr<execution::ISealedCode>, execution::CodeMemoryError>>
            _sealed {};
    };

    /// Why the compiled engine cannot run a module whose code could not be sealed or registered, by
    /// CodeMemoryError, in its order.
    constexpr auto UnavailableOfCodeMemoryError = std::to_array<EngineUnavailableReason>({
        EngineUnavailableReason::CodeMemoryRefused, // MapRefused
        EngineUnavailableReason::CodeMemoryRefused, // ProtectRefused
        EngineUnavailableReason::CodeMemoryRefused, // InstructionCacheSyncRefused
        EngineUnavailableReason::CodeMemoryRefused, // ControlFlowGuardRefused
        EngineUnavailableReason::CodeMemoryRefused, // UnwindRegistrationRefused
        EngineUnavailableReason::NoBackendForHost,  // Unavailable
        EngineUnavailableReason::CodeRegistryFull,  // RegistryFull
    });

    static_assert(
        UnavailableOfCodeMemoryError.size()
                == std::to_underlying(execution::LastCodeMemoryError) + std::size_t { 1 }
            && UnavailableOfCodeMemoryError[std::to_underlying(execution::CodeMemoryError::RegistryFull)]
                   == EngineUnavailableReason::CodeRegistryFull,
        "one EngineUnavailableReason per CodeMemoryError, in its order");

    /// The refusal of a load whose code @p error kept from being sealed or registered.
    [[nodiscard]] LoadError unavailableOf(execution::CodeMemoryError error) noexcept
    {
        return LoadError { EngineUnavailable { UnavailableOfCodeMemoryError[std::to_underlying(error)] } };
    }

    /// A compiler of the code for @p target: under the configuration of the engine's @p identity
    /// (compileConfigOf()), the one a load of precompiled code decodes under, within @p arena.
    [[nodiscard]] compiler::Compiler compilerOf(EngineIdentity const& identity,
                                                compiler::machine::ITarget const& target,
                                                runtime::CountingArena& arena,
                                                compiler::CompileCancellation const& cancellation)
    {
        return compiler::Compiler { compileConfigOf(identity), target, arena, cancellation };
    }

    /// The arena a compile under @p config allocates from: LoadLimits::maxCompileBytes of its lowering
    /// memory.
    [[nodiscard]] runtime::CountingArena compileArenaOf(EngineConfig const& config)
    {
        return config.loweringMemory != nullptr
                   ? runtime::CountingArena { config.load.maxCompileBytes, config.loweringMemory }
                   : runtime::CountingArena { config.load.maxCompileBytes, *std::pmr::new_delete_resource() };
    }

    /// The compiled engine's code of @p module for @p target under @p config: compiled within
    /// LoadLimits::maxCompileBytes for its bounds mode and sealed through the engine's code memory straight
    /// from the code buffer, then sealedCodeOf().
    [[nodiscard]] CodeOutcome compileFor(validate::ValidatedModule const& module,
                                         std::span<runtime::ContextSlotImport const> contextSlots,
                                         EngineConfig const& config,
                                         EngineIdentity const& identity,
                                         compiler::machine::ITarget const& target,
                                         std::shared_ptr<execution::IProfilerSink> const& profiler,
                                         compiler::CompileCancellation const& cancellation)
    {
        auto arena = compileArenaOf(config);
        auto const compiler = compilerOf(identity, target, arena, cancellation);
        // Engine's constructor gives every compiled engine one.
        Require(config.codeMemory != nullptr);
        auto sealer = CodeMemorySealer { *config.codeMemory };
        auto compiled = compiler.compile(module, contextSlots, sealer);
        if (!compiled)
            return std::unexpected { loadErrorOf(compiled.error()) };
        return sealer.take()
            .transform_error(&unavailableOf)
            .and_then([&](std::unique_ptr<execution::ISealedCode>&& sealed) {
                return sealedCodeOf(SealedCodeInput {
                    .module = module,
                    .config = config,
                    .code = std::make_shared<compiler::CompiledCode>(std::move(*compiled)),
                    .memory = *config.codeMemory,
                    .sealed = std::move(sealed),
                    .profiler = profiler,
                });
            });
    }

    /// This host's target for @p config's code, the host checked first (checkCompiledHere()); TargetRefused
    /// where the backend refuses the description. The description is @p identity's: the CPU features a
    /// lowering reads (machine::readByLowering()), the ones compileConfigOf() hands the compiler too, which
    /// requires the two to agree.
    [[nodiscard]] std::expected<std::unique_ptr<compiler::machine::ITarget const>, LoadError> hostTargetOf(
        EngineConfig const& config, EngineIdentity const& identity)
    {
        return engines::checkCompiledHere(config).and_then([&] {
            return compiler::machine::createTarget(identity.target).transform_error(&targetRefusalOf);
        });
    }

    /// The compiled engine's code of @p module under @p config: this host's target (hostTargetOf()), the
    /// profiler's sink, then compileFor().
    [[nodiscard]] CodeOutcome compiledCode(validate::ValidatedModule const& module,
                                           std::span<runtime::ContextSlotImport const> contextSlots,
                                           EngineConfig const& config,
                                           EngineIdentity const& identity,
                                           compiler::CompileCancellation const& cancellation)
    {
        return hostTargetOf(config, identity)
            .and_then([&](std::unique_ptr<compiler::machine::ITarget const> const& target) {
                // The profiler's sink first: a host without one refuses before the compile, not after it.
                return profilerSinkOf(config).and_then(
                    [&](std::shared_ptr<execution::IProfilerSink> const& profiler) {
                        return compileFor(
                            module, contextSlots, config, identity, *target, profiler, cancellation);
                    });
            });
    }

    /// Why a CompiledExecutor could not be created, as the store reports it: by ExecutorError, in its order.
    constexpr auto StoreErrorOfExecutorError = std::to_array<StoreError>({
        StoreError::NativeStackTooSmall,    // GrantBelowRequired
        StoreError::StackBoundsUnavailable, // StackBoundsUnavailable
        StoreError::NoBackendForHost,       // NoBackendForHost
    });

    static_assert(
        StoreErrorOfExecutorError.size()
                == std::to_underlying(execution::ExecutorError::NoBackendForHost) + std::size_t { 1 }
            && StoreErrorOfExecutorError[std::to_underlying(execution::ExecutorError::GrantBelowRequired)]
                   == StoreError::NativeStackTooSmall
            && StoreErrorOfExecutorError[std::to_underlying(execution::ExecutorError::StackBoundsUnavailable)]
                   == StoreError::StackBoundsUnavailable,
        "one StoreError per ExecutorError, in its order");

    /// @copydoc StoreErrorOfExecutorError
    [[nodiscard]] StoreError storeErrorOf(execution::ExecutorError error) noexcept
    {
        return StoreErrorOfExecutorError[std::to_underlying(error)];
    }

    constexpr auto Rows = std::to_array<EngineRow>({
        { .engine = runtime::ExecutionEngine::Reference,
          .name = "reference",
          .dispatchRows = runtime::DispatchRows::Omitted,
          // The oracle runs every proposal it validates: shared memories and atomics too, which the API hosts
          // through SharedMemory (P21 Task 10).
          .unrunnable = FeatureSet::none(),
          .admits =
              [](EngineConfig const& config) { return admitsDebugCode(config.engine, config.debugCode); },
          .code = [](validate::ValidatedModule const& /*module*/,
                     std::span<runtime::ContextSlotImport const> /*contextSlots*/,
                     EngineConfig const& /*config*/,
                     EngineIdentity const& /*identity*/,
                     compiler::CompileCancellation const& /*cancellation*/) -> CodeOutcome {
              return nullptr;
          },
          .executor = [](ExecutorRequest const& /*request*/) -> ExecutorOutcome {
              return std::make_unique<reference::ReferenceInterpreter>();
          },
          .threadStack = &interpreterStack<runtime::ExecutionEngine::Reference> },
        { .engine = runtime::ExecutionEngine::Interpreter,
          .name = "interpreter",
          .dispatchRows = runtime::DispatchRows::Omitted,
          // Every proposal it validates: GC since P20 Task 16, which lowers its last instructions.
          .unrunnable = FeatureSet::none(),
          // An engine that lowers for its dispatch runs with it too, which this build must have compiled.
          .admits = [](EngineConfig const& config) { return interpreter::isAvailable(config.dispatch); },
          .code = [](validate::ValidatedModule const& module,
                     std::span<runtime::ContextSlotImport const> /*contextSlots*/,
                     EngineConfig const& config,
                     EngineIdentity const& /*identity*/,
                     compiler::CompileCancellation const& /*cancellation*/) -> CodeOutcome {
              return interpreter::lower(module,
                                        interpreter::LoweringConfig { .mode = config.mode,
                                                                      .dispatch = config.dispatch,
                                                                      .debugCode = config.debugCode },
                                        std::make_shared<runtime::CountingArena>(config.load.maxCompileBytes,
                                                                                 config.loweringMemory))
                  .transform([](std::shared_ptr<interpreter::LoweredModule const> lowered) {
                      return std::shared_ptr<runtime::ModuleCode const> { std::move(lowered) };
                  })
                  .transform_error(&loweringErrorOf);
          },
          .executor = [](ExecutorRequest const& request) -> ExecutorOutcome {
              return std::make_unique<interpreter::Interpreter>(request.config.dispatch,
                                                                request.config.debugCode);
          },
          .threadStack = &interpreterStack<runtime::ExecutionEngine::Interpreter> },
        { .engine = runtime::ExecutionEngine::Compiled,
          .name = "compiled",
          .dispatchRows = runtime::DispatchRows::Kept,
          // It runs every proposal it validates: garbage collection too, compiled since P20b (Task 26).
          .unrunnable = FeatureSet::none(),
          // Every engine refuses exactly the same modules: the compiled one decodes and validates only with
          // features it compiles (P5 Decision "Scope of the compiled language"), or with a Deferred row's,
          // whose modules it refuses by use (compiler::admittedFeatures(): garbage collection before P20b, so
          // that a compiled engine of WebAssembly 3.0 loaded every module of it that did not use GC). In
          // Deterministic mode the engine's own store limits must fit its grant, so that its stores' static
          // limits fire first.
          .admits =
              [](EngineConfig const& config) {
                  // A host without a frame rule has no stack bound to fit.
                  auto const fitsGrant = [&](compiler::machine::FrameRule const& rule) {
                      return config.nativeStackBytes >= execution::requiredNativeStack(
                                 rule, config.store, compiler::machine::WideValues::No);
                  };
                  return admitsDebugCode(config.engine, config.debugCode)
                         && compiler::admittedFeatures().includes(config.features)
                         && (config.mode != runtime::ExecutionMode::Deterministic
                             || execution::hostFrameRule().transform(fitsGrant).value_or(true));
              },
          .code = &compiledCode,
          .executor = [](ExecutorRequest const& request) -> ExecutorOutcome {
              return execution::CompiledExecutor::create(
                         execution::CompiledExecutorConfig {
                             request.config.mode,
                             request.config.nativeStackBytes,
                             guardPageLayoutOf(request.config),
                             // Guard-page code takes its faults on the thread's alternate signal stack: a
                             // thread resuming it must have been prepared (Engine::prepareThread()).
                             request.config.guardPages ? request.alternateStack : nullptr,
                             request.shadowStacks },
                         request.limits,
                         request.stackBounds)
                  .transform([](std::unique_ptr<execution::CompiledExecutor> executor) {
                      return std::unique_ptr<runtime::ICodeExecutor> { std::move(executor) };
                  })
                  .transform_error(&storeErrorOf);
          },
          // In Deterministic mode an outermost invocation refuses a thread with less than its grant left
          // above the stub reserve (CompiledExecutor::enter()), saturated; in Production the native stack
          // limit traps wherever the thread's stack ends, so it needs none.
          .threadStack = [](EngineConfig const& config, runtime::StoreLimits const& /*limits*/) -> uint64_t {
              if (config.mode != runtime::ExecutionMode::Deterministic)
                  return 0;
              return execution::detail::multiplyAdd(1, config.nativeStackBytes, execution::StubReserve);
          } },
    });

    static_assert(std::ranges::all_of(std::views::iota(std::size_t { 0 }, Rows.size()),
                                      [](std::size_t index) {
                                          return std::to_underlying(Rows[index].engine) == index;
                                      }),
                  "the rows are in ExecutionEngine's order");
} // namespace

EngineRow const* rowOf(runtime::ExecutionEngine engine) noexcept
{
    auto const index = static_cast<std::size_t>(std::to_underlying(engine));
    return index < Rows.size() ? &Rows[index] : nullptr;
}

EngineRow const* rowNamed(std::string_view name) noexcept
{
    auto const found = std::ranges::find(Rows, name, &EngineRow::name);
    return found == Rows.end() ? nullptr : &*found;
}

std::optional<runtime::MemoryLayout> guardPageLayoutOf(EngineConfig const& config) noexcept
{
    if (!config.guardPages)
        return std::nullopt;
    return config.guardPages->layout;
}

LoadError targetRefusalOf(compiler::CompileError const& /*error*/) noexcept
{
    return LoadError { EngineUnavailable { EngineUnavailableReason::TargetRefused } };
}

LoadError loadErrorOf(compiler::CompileError const& error) noexcept
{
    switch (error.code)
    {
        case compiler::CompileErrorCode::BudgetExceeded:
            return LoadError { CompileLimitExceeded { .codeIndex = error.function.value_or(ModuleLevel),
                                                      .requested = error.requested,
                                                      .limit = error.limit,
                                                      .kind = CompileLimit::Budget } };
        case compiler::CompileErrorCode::HostMemoryExhausted: return LoadError { HostMemoryExhausted {} };
        default: return LoadError { CompileRefused { error } };
    }
}

std::expected<void, EngineUnavailable> checkCompiledHost(
    EngineConfig const& config,
    std::span<compiler::machine::TargetRow const> rows,
    std::optional<compiler::machine::Architecture> architecture,
    runtime::FloatEnvironmentPinning pinning,
    compiler::machine::CpuFeatures cpu) noexcept
{
    auto const* const row = compiler::machine::offeredTargetRowOf(rows, architecture);
    if (row == nullptr)
        return std::unexpected { EngineUnavailable { EngineUnavailableReason::NoBackendForHost } };
    if (config.guardPages && row->guardPages != compiler::machine::GuardPageOffer::Offered)
        return std::unexpected { EngineUnavailable { EngineUnavailableReason::GuardPagesWithheld } };
    if (pinning != runtime::FloatEnvironmentPinning::Pinned)
        return std::unexpected { EngineUnavailable { EngineUnavailableReason::FloatEnvironmentUnpinned } };
    if (!config.cpuFeatures)
        return std::unexpected { EngineUnavailable { EngineUnavailableReason::CpuFeaturesNotGiven } };
    if (!cpu.containsAll(*config.cpuFeatures))
        return std::unexpected { EngineUnavailable { EngineUnavailableReason::MissingCpuFeatures } };
    return {};
}

std::expected<void, LoadError> checkCompiledHere(EngineConfig const& config) noexcept
{
    auto const hostProbe = execution::HostCpuFeatureProbe {};
    auto const& probe = config.cpuProbe != nullptr ? *config.cpuProbe : hostProbe;
    return checkCompiledHost(config,
                             compiler::machine::targetRows(),
                             HostArchitecture,
                             HostFloatEnvironmentPinning,
                             probe.features())
        .transform_error([](EngineUnavailable unavailable) { return LoadError { unavailable }; });
}

std::expected<std::shared_ptr<execution::IProfilerSink>, LoadError> profilerSinkOf(EngineConfig const& config)
{
    if (config.profilerOutput == execution::ProfilerOutput::None)
        return nullptr;
    if (config.profilerSink != nullptr)
        return config.profilerSink;
    return execution::hostProfilerSink().transform_error(&profilerRefusalOf);
}

CodeOutcome sealedCodeOf(SealedCodeInput input)
{
    auto const& config = input.config;
    auto const guarded = input.code->config.boundsMode == compiler::BoundsMode::GuardPages;
    auto handler = config.guardPages ? config.guardPages->faultHandler : nullptr;
    // CompiledModuleCode requires a handler for guard-page code: refused here, as a value, before any seal.
    if (guarded && handler == nullptr)
        return std::unexpected { LoadError {
            PrecompiledRefused { .reason = PrecompiledRefusal::FaultHandlerMissing } } };
    if (input.sealed == nullptr)
    {
        // The code held in bytes: sealed, and then dropped, as only the sealed copy runs.
        auto sealed = input.memory.seal(execution::sealRequestOf(*input.code, input.code->code));
        if (!sealed)
            return std::unexpected { unavailableOf(sealed.error()) };
        input.sealed = std::move(*sealed);
        std::vector<std::byte> {}.swap(input.code->code);
    }
    return execution::CompiledModuleCode::create(std::move(input.code),
                                                 std::move(input.sealed),
                                                 handler,
                                                 execution::memorySharingOf(input.module.module()))
        .transform_error(&unavailableOf)
        .and_then([&](std::shared_ptr<execution::CompiledModuleCode const> code) -> CodeOutcome {
            if (input.profiler != nullptr)
                if (auto const recorded = recordProfile(input.module, config, *input.profiler, *code);
                    !recorded)
                    return std::unexpected { recorded.error() };
            return std::shared_ptr<runtime::ModuleCode const> { std::move(code) };
        });
}

std::expected<compiler::CompiledCode, LoadError> precompiledCodeOf(
    validate::ValidatedModule const& module,
    std::span<runtime::ContextSlotImport const> contextSlots,
    EngineConfig const& config,
    EngineIdentity const& identity)
{
    return hostTargetOf(config, identity)
        .and_then([&](std::unique_ptr<compiler::machine::ITarget const> const& target)
                      -> std::expected<compiler::CompiledCode, LoadError> {
            auto arena = compileArenaOf(config);
            auto const cancellation = compiler::CompileCancellation {};
            return compilerOf(identity, *target, arena, cancellation)
                .compile(module, contextSlots)
                .transform_error([](compiler::CompileError const& error) { return loadErrorOf(error); });
        });
}

ExecutionEngineChoice bestExecutionEngineFor(std::optional<compiler::machine::Architecture> architecture,
                                             runtime::FloatEnvironmentPinning pinning,
                                             compiler::machine::CpuFeatures cpu) noexcept
{
    auto const compiled = EngineConfig { .features = compiler::compiledFeatures(),
                                         .engine = ExecutionEngine::Compiled,
                                         .cpuFeatures = cpu };
    auto const usable =
        checkCompiledHost(compiled, compiler::machine::targetRows(), architecture, pinning, cpu);
    if (usable)
        return ExecutionEngineChoice { .engine = ExecutionEngine::Compiled,
                                       .compiledUnavailable = std::nullopt };
    return ExecutionEngineChoice { .engine = ExecutionEngine::Interpreter,
                                   .compiledUnavailable = usable.error().reason };
}

bool lacksObserverPolls(EngineIdentity const& identity, binary::Module const& module) noexcept
{
    auto const compiledWithout = engineUseOf(identity.engine).compile == CompileUse::Compiled
                                 && identity.observerPolls == compiler::ObserverPolls::Omitted;
    if (!compiledWithout && identity.debugCode == runtime::DebugCode::Omitted)
        return false;
    return std::ranges::any_of(module.code, [](binary::Function const& function) {
        return std::ranges::any_of(function.body, [](binary::Instruction const& instruction) {
            return binary::pollsAtomic(instruction.opcode);
        });
    });
}

} // namespace isoline::api::engines
