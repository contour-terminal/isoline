// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/testing/CompileOne.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/HostTarget.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/ReservedMemoryAllocator.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/testing/DispatchRows.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace isoline::execution::testing
{

namespace
{
    /// The trap codes of translation's numeric checks (NumericRules' NumericCheck): what
    /// withoutNumericChecks() strips the trapIfs of.
    constexpr auto NumericCheckTraps = std::to_array<runtime::TrapCode>({
        runtime::TrapCode::IntegerDivideByZero,
        runtime::TrapCode::IntegerOverflow,
        runtime::TrapCode::InvalidConversionToInteger,
    });

    /// A target that rewrites each function's IR before the target it wraps selects it, when given a
    /// rewrite, and lowers the features it is given, when given some; every other part of code generation is
    /// the wrapped target's.
    class HarnessTarget final: public compiler::machine::ITarget
    {
      public:
        HarnessTarget(std::unique_ptr<compiler::machine::ITarget const> inner,
                      IrRewrite rewrite,
                      std::optional<FeatureSet> lowered):
            _inner { std::move(inner) }, _rewrite { std::move(rewrite) }, _lowered { lowered }
        {
        }

        HarnessTarget(HarnessTarget const&) = delete;
        HarnessTarget(HarnessTarget&&) = delete;
        HarnessTarget& operator=(HarnessTarget const&) = delete;
        HarnessTarget& operator=(HarnessTarget&&) = delete;
        ~HarnessTarget() override = default;

        [[nodiscard]] compiler::machine::TargetDescription const& description() const noexcept override
        {
            return _inner->description();
        }
        [[nodiscard]] compiler::machine::FrameRule frameRule() const noexcept override
        {
            return _inner->frameRule();
        }
        [[nodiscard]] compiler::machine::StackRule stackRule() const noexcept override
        {
            return _inner->stackRule();
        }
        [[nodiscard]] uint64_t codeLimit() const noexcept override { return _inner->codeLimit(); }
        [[nodiscard]] compiler::BranchTargetEnforcement branchTargets() const noexcept override
        {
            return _inner->branchTargets();
        }
        [[nodiscard]] FeatureSet loweredFeatures() const noexcept override
        {
            return _lowered.value_or(_inner->loweredFeatures());
        }
        [[nodiscard]] compiler::machine::ConventionRow const& conventionRow(
            compiler::machine::Convention convention) const override
        {
            return _inner->conventionRow(convention);
        }
        [[nodiscard]] compiler::machine::ConventionRow const& internalConventionRow(
            compiler::machine::ContextReload reload) const noexcept override
        {
            return _inner->internalConventionRow(reload);
        }
        [[nodiscard]] std::span<compiler::machine::PhysicalRegister const> allocatable(
            compiler::machine::RegisterClass registerClass) const noexcept override
        {
            return _inner->allocatable(registerClass);
        }
        [[nodiscard]] compiler::machine::RegisterSet discardedRegisters() const noexcept override
        {
            return _inner->discardedRegisters();
        }
        [[nodiscard]] compiler::machine::RegisterSet unallocatedClobbers() const noexcept override
        {
            return _inner->unallocatedClobbers();
        }
        [[nodiscard]] bool copiesRegister(uint16_t machineOpcode) const noexcept override
        {
            return _inner->copiesRegister(machineOpcode);
        }
        [[nodiscard]] std::span<compiler::machine::OperandConstraint const> constraints(
            uint16_t machineOpcode) const override
        {
            return _inner->constraints(machineOpcode);
        }
        [[nodiscard]] std::expected<compiler::machine::MachineFunction, compiler::CompileError> select(
            compiler::intermediate::Function const& function,
            compiler::machine::SelectionContext const& context) const override
        {
            // The Compiler hands its own function over, which it holds mutable (selectFunction()); select()
            // sees it const by the interface alone.
            if (_rewrite)
                _rewrite(const_cast<compiler::intermediate::Function&>(function));
            return _inner->select(function, context);
        }
        [[nodiscard]] std::expected<void, compiler::CompileError> encode(
            compiler::machine::MachineFunction const& function,
            compiler::machine::FrameLayout const& frame,
            compiler::machine::ModuleLabels const& labels,
            compiler::machine::CodeBuffer& buffer,
            compiler::intermediate::IInterruption const& interruption) const override
        {
            return _inner->encode(function, frame, labels, buffer, interruption);
        }
        [[nodiscard]] std::expected<void, compiler::CompileError> emitEntryAdapter(
            binary::FuncType const& type, compiler::machine::CodeBuffer& buffer) const override
        {
            return _inner->emitEntryAdapter(type, buffer);
        }
        [[nodiscard]] uint64_t entryAdapterAreaBytes(binary::FuncType const& type) const override
        {
            return _inner->entryAdapterAreaBytes(type);
        }
        void emitEntryTrampoline(compiler::machine::CodeBuffer& buffer,
                                 compiler::machine::CodeLabel trapExit) const override
        {
            _inner->emitEntryTrampoline(buffer, trapExit);
        }

        void emitTypedEntry(binary::FuncType const& type,
                            compiler::machine::CodeBuffer& buffer,
                            compiler::machine::CodeLabel trapExit) const override
        {
            _inner->emitTypedEntry(type, buffer, trapExit);
        }

        void emitHostAdapter(std::span<compiler::intermediate::Type const> parameters,
                             std::span<compiler::intermediate::Type const> results,
                             compiler::machine::CodeBuffer& buffer,
                             compiler::machine::CodeLabel label) const override
        {
            _inner->emitHostAdapter(parameters, results, buffer, label);
        }

        [[nodiscard]] bool hasTypedEntry(binary::FuncType const& type) const override
        {
            return _inner->hasTypedEntry(type);
        }

      private:
        std::unique_ptr<compiler::machine::ITarget const> _inner;
        IrRewrite _rewrite;
        std::optional<FeatureSet> _lowered;
    };

    /// The rounding mode a store set up by @p options switches through: its own, else the C library's.
    [[nodiscard]] runtime::IRoundingMode* roundingModeOf(InstanceOptions const& options) noexcept
    {
        return options.roundingMode != nullptr ? options.roundingMode : &runtime::libraryRoundingMode();
    }

    /// The layout guard-page code of @p config relies on; std::nullopt for explicit code.
    [[nodiscard]] std::optional<runtime::MemoryLayout> guardPageLayoutOf(
        compiler::CompileConfig const& config) noexcept
    {
        if (config.boundsMode != compiler::BoundsMode::GuardPages)
            return std::nullopt;
        return config.layout;
    }

    /// The allocator of code of @p config: guard-page memories reserved in @p virtualMemory with its layout,
    /// or the heap's.
    [[nodiscard]] std::unique_ptr<runtime::IMemoryAllocator> allocatorOf(
        compiler::CompileConfig const& config, platform::IVirtualMemory& virtualMemory)
    {
        if (auto const layout = guardPageLayoutOf(config))
            return std::make_unique<runtime::ReservedMemoryAllocator>(virtualMemory, *layout);
        return std::make_unique<runtime::HeapMemoryAllocator>();
    }
} // namespace

std::shared_ptr<validate::ValidatedModule const> moduleOf(std::string_view wat)
{
    auto const bytes = text::compileText(wat, text::TextLimits {});
    Require(bytes.has_value());
    auto loaded = validate::ValidatedModule::load(*bytes,
                                                  FeatureSet::all(),
                                                  binary::DecodeLimits {},
                                                  validate::BodyOrder::InSectionOrder,
                                                  FeatureSet::none());
    Require(loaded.has_value());
    return std::move(*loaded);
}

compiler::CompileConfig configFor(compiler::machine::Architecture architecture,
                                  runtime::ExecutionMode mode,
                                  compiler::machine::CpuFeatures features)
{
    return compiler::CompileConfig { compiler::machine::TargetDescription { .architecture = architecture,
                                                                            .abi = HostOperatingSystemAbi,
                                                                            .features = features },
                                     mode,
                                     compiler::SpectreGuard::Enabled };
}

compiler::CompileConfig hostConfig(runtime::ExecutionMode mode, compiler::machine::CpuFeatures features)
{
    auto const* const offered = compiler::machine::offeredTargetRowOf(HostArchitecture);
    return configFor(
        offered != nullptr ? offered->architecture : compiler::machine::Architecture::X64, mode, features);
}

compiler::CompileConfig guardConfig(runtime::ExecutionMode mode, runtime::MemoryLayout layout)
{
    auto const host = hostConfig(mode, {});
    return compiler::CompileConfig {
        host.target, mode, host.spectre, host.limits, compiler::BoundsMode::GuardPages, layout
    };
}

compiler::CompileConfig compileOnlyGuardConfig(runtime::ExecutionMode mode, runtime::MemoryLayout layout)
{
    auto const host = guardConfig(mode, layout);
    if (compiler::machine::offersGuardPages(host.target.architecture))
        return host;
    auto const rows = compiler::machine::targetRows();
    auto const offering = std::ranges::find(
        rows, compiler::machine::GuardPageOffer::Offered, &compiler::machine::TargetRow::guardPages);
    Require(offering != rows.end());
    auto const other = configFor(offering->architecture, mode, {});
    return compiler::CompileConfig {
        other.target, mode, other.spectre, other.limits, compiler::BoundsMode::GuardPages, layout
    };
}

bool hostRuns(compiler::machine::Architecture architecture) noexcept
{
    return HostArchitecture == architecture;
}

void withoutNumericChecks(compiler::intermediate::Function& function)
{
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
    {
        auto const& instruction = function.instruction(index);
        if (instruction.operation != compiler::intermediate::Operation::TrapIf)
            continue;
        auto const code = static_cast<runtime::TrapCode>(function.immediates(instruction.immediates)[0]);
        if (std::ranges::contains(NumericCheckTraps, code))
            function.remove(index);
    }
}

std::expected<std::shared_ptr<CompiledModuleCode const>, compiler::CompileError> compileModule(
    validate::ValidatedModule const& module,
    compiler::CompileConfig const& config,
    std::shared_ptr<FaultHandler> const& handler,
    ICodeMemory* memory,
    IrRewrite rewrite,
    std::optional<FeatureSet> lowered,
    std::span<runtime::ContextSlotImport const> contextSlots)
{
    auto created = compiler::machine::createTarget(config.target);
    if (!created)
        return std::unexpected { created.error() };
    auto target = std::move(*created);
    if (rewrite || lowered)
        target = std::make_unique<HarnessTarget const>(std::move(target), std::move(rewrite), lowered);
    auto arena = runtime::CountingArena { uint64_t { 4 } << 30, *std::pmr::new_delete_resource() };
    auto const cancellation = compiler::CompileCancellation {};
    auto const compiler = compiler::Compiler { config, *target, arena, cancellation };
    auto compiled = compiler.compile(module, contextSlots);
    if (!compiled)
        return std::unexpected { compiled.error() };
    auto sealed =
        CompiledModuleCode::create(std::make_shared<compiler::CompiledCode const>(std::move(*compiled)),
                                   memory != nullptr ? *memory : systemCodeMemory(),
                                   handler,
                                   memorySharingOf(module.module()));
    Require(sealed.has_value());
    return std::move(*sealed);
}

std::expected<std::unique_ptr<CompiledInstance>, compiler::CompileError> CompiledInstance::create(
    std::shared_ptr<validate::ValidatedModule const> module,
    compiler::CompileConfig const& config,
    InstanceOptions options,
    IrRewrite rewrite)
{
    auto code = compileModule(*module,
                              config,
                              options.faultHandler,
                              options.codeMemory,
                              std::move(rewrite),
                              options.lowered,
                              options.contextSlots);
    if (!code)
        return std::unexpected { code.error() };
    return std::unique_ptr<CompiledInstance> { new CompiledInstance {
        std::move(module), std::move(*code), std::move(options) } };
}

std::unique_ptr<CompiledInstance> CompiledInstance::fromCode(
    std::shared_ptr<validate::ValidatedModule const> module,
    std::shared_ptr<CompiledModuleCode const> code,
    InstanceOptions options)
{
    return std::unique_ptr<CompiledInstance> { new CompiledInstance {
        std::move(module), std::move(code), std::move(options) } };
}

CompiledInstance::CompiledInstance(std::shared_ptr<validate::ValidatedModule const> module,
                                   std::shared_ptr<CompiledModuleCode const> code,
                                   InstanceOptions options):
    _module { std::move(module) },
    _code { std::move(code) },
    _options { std::move(options) },
    _allocator { allocatorOf(_code->compiled().config, _virtualMemory) },
    _store { _options.limits,
             runtime::StoreServices {
                 .allocator = *_allocator,
                 .guardPageLayout = guardPageLayoutOf(_code->compiled().config),
                 .pollObserver = _options.observer,
                 .roundingMode = roundingModeOf(_options),
                 .dispatchRows = runtime::testing::keptDispatchRows(_options.limits.maxFunctionInstances) } }
{
    auto const& bounds = _options.bounds != nullptr ? *_options.bounds : _threadBounds;
    auto const* const row = compiler::machine::targetRowOf(_code->compiled().config.target.architecture);
    Require(row != nullptr); // the code compiled for it
    auto const grant = _options.nativeStackBytes.value_or(
        requiredNativeStack(row->frameRule, _store.limits(), _code->compiled().wideValues));
    auto const config = CompiledExecutorConfig { _code->mode(), grant, _store.guardPageLayout() };
    if (hostFrameRule())
    {
        auto executor = CompiledExecutor::create(config, _store.limits(), bounds);
        Require(executor.has_value());
        _executor = std::move(*executor);
    }
    else
    {
        // The engine offers no backend on this host: the tests that get here run the code of a backend it
        // withholds on its own host (arm64's until P6 Task 13), or call stubs directly and run no generated
        // code.
        _executor = ExecutorInternals::createOnAnyHost(config, bounds);
    }
    auto const imports = _options.imports ? _options.imports(_store) : std::vector<runtime::ExternValue> {};
    auto const instantiated = runtime::instantiate(_store, *_executor, _module, _code, imports);
    Require(instantiated.has_value());
    _instance = *instantiated;
    if (_options.interruption == Interruption::Pending)
        _store.interrupter()->interrupt();
}

compiler::ExecutionState const& CompiledInstance::state() const noexcept
{
    return ExecutorInternals::state(*_executor, const_cast<runtime::Store&>(_store));
}

compiler::InstanceContext const& CompiledInstance::context() const noexcept
{
    return ExecutorInternals::context(*_executor, const_cast<runtime::Store&>(_store), _instance);
}

ExecutorRecord& CompiledInstance::record() noexcept
{
    return ExecutorInternals::record(*_executor, _store);
}

std::expected<std::vector<runtime::FuncAddr>, compiler::CompileError> CompiledInstance::instantiateBeside(
    std::shared_ptr<validate::ValidatedModule const> const& module, std::vector<runtime::ExternValue> imports)
{
    return instantiateBeside(module, _code->compiled().config, std::move(imports));
}

std::expected<std::vector<runtime::FuncAddr>, compiler::CompileError> CompiledInstance::instantiateBeside(
    std::shared_ptr<validate::ValidatedModule const> const& module,
    compiler::CompileConfig const& config,
    std::vector<runtime::ExternValue> imports)
{
    auto code =
        compileModule(*module, config, _options.faultHandler, _options.codeMemory, {}, _options.lowered);
    if (!code)
        return std::unexpected { code.error() };
    _besideCode.push_back(*code);
    auto const instantiated = runtime::instantiate(_store, *_executor, module, *code, imports);
    Require(instantiated.has_value());
    return _store.moduleInstance(*instantiated).functions;
}

runtime::FuncAddr CompiledInstance::addressOf(uint32_t codeIndex) const
{
    auto const& instance = _store.moduleInstance(_instance);
    auto const imported = instance.functions.size() - _module->module().functions.size();
    return instance.functions.at(imported + codeIndex);
}

void CompiledInstance::lent(
    std::function<void(compiler::ExecutionState&, compiler::InstanceContext const&)> const& work)
{
    auto const scope = runtime::InvocationScope { _store };
    auto& state = ExecutorInternals::state(*_executor, _store);
    auto& record = ExecutorInternals::record(*_executor, _store);
    auto& gate = ExecutorInternals::gate(*_executor, _store);
    record.lent = gate.lend();
    state.stepsLeft = record.lent.steps;
    state.stackValuesLeft = record.lent.stackValues;
    state.callDepthLeft = _store.limits().maxCallDepth;
    state.pending = {};
    work(state, context());
    gate.settle(record.lent,
                runtime::Lease { .steps = state.stepsLeft, .stackValues = state.stackValuesLeft });
}

std::expected<std::vector<runtime::Value>, runtime::Abrupt> CompiledInstance::call(
    uint32_t codeIndex, std::span<runtime::Value const> arguments)
{
    return invoke(addressOf(codeIndex), arguments);
}

std::expected<std::vector<runtime::Value>, runtime::Abrupt> CompiledInstance::invoke(
    runtime::FuncAddr address, std::span<runtime::Value const> arguments)
{
    auto results = std::vector<runtime::Value>(_store.functionType(address).results.size());
    auto const invoked = runtime::invokeChecked(_store, *_executor, address, arguments, results);
    if (!invoked.outcome)
        return std::unexpected { invoked.outcome.error() };
    return results;
}

std::expected<std::vector<runtime::Value>, runtime::Abrupt> CompiledInstance::callThrough(
    compiler::EntryTrampoline entry, uint32_t codeIndex, std::span<runtime::Value const> arguments)
{
    auto const address = addressOf(codeIndex);
    auto results = std::vector<runtime::Value>(_store.functionType(address).results.size());
    auto const scope = runtime::InvocationScope { _store };
    auto const entered =
        ExecutorInternals::enterThrough(*_executor, _store, address, arguments, results, entry);
    if (!entered)
        return std::unexpected { entered.error() };
    return results;
}

ReferenceRun runReference(std::shared_ptr<validate::ValidatedModule const> const& module,
                          uint32_t codeIndex,
                          std::span<runtime::Value const> arguments,
                          InstanceOptions const& options)
{
    auto allocator = runtime::HeapMemoryAllocator {};
    auto store = runtime::Store { options.limits,
                                  runtime::StoreServices { .allocator = allocator,
                                                           .pollObserver = options.observer,
                                                           .roundingMode = roundingModeOf(options) } };
    auto interpreter = reference::ReferenceInterpreter {};
    auto const imports = options.imports ? options.imports(store) : std::vector<runtime::ExternValue> {};
    auto const instantiated = runtime::instantiate(store, interpreter, module, imports);
    Require(instantiated.has_value());
    auto const& instance = store.moduleInstance(*instantiated);
    auto const imported = instance.functions.size() - module->module().functions.size();
    auto const address = instance.functions[imported + codeIndex];
    auto results = std::vector<runtime::Value>(store.functionType(address).results.size());
    if (options.interruption == Interruption::Pending)
        store.interrupter()->interrupt();
    auto const invoked = runtime::invokeChecked(store, interpreter, address, arguments, results);
    auto run = ReferenceRun { .outcome = std::vector<runtime::Value> {},
                              .steps = store.used(runtime::Limit::Steps),
                              .collections = store.completedCollections() };
    if (invoked.outcome)
        run.outcome = std::move(results);
    else
        run.outcome = std::unexpected { invoked.outcome.error() };
    return run;
}

} // namespace isoline::execution::testing
