// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/Engine.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/api/RunnableHere.hpp>
#include <isoline/api/detail/PrecompiledCode.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/cache/BuildIdentity.hpp>
#include <isoline/cache/CacheKey.hpp>
#include <isoline/cache/Envelope.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/execution/AlternateSignalStack.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/object/Payload.hpp>
#include <isoline/object/Structure.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/ShadowStackStatus.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/ReservedMemoryAllocator.hpp>
#include <isoline/runtime/ReservedSharedMemoryAllocator.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::api
{

// Every IdentityInputs field is one EngineConfig::identity() sets, from the EngineConfig member of its
// type: the arity check refuses a field added to IdentityInputs until a row below names it, and the
// identity sets it.
static_assert(
    [] {
        [[maybe_unused]] auto const [engine,
                                     mode,
                                     features,
                                     spectre,
                                     compileLimits,
                                     target,
                                     guardLayout,
                                     dispatch,
                                     observerPolls,
                                     speculationBarrier,
                                     rowContextEntry,
                                     debugCode] = IdentityInputs {};
        return true;
    }(),
    "IdentityInputs has exactly the fields EngineConfig::identity() sets");
static_assert(std::is_same_v<decltype(IdentityInputs::engine), decltype(EngineConfig::engine)>);
static_assert(std::is_same_v<decltype(IdentityInputs::mode), decltype(EngineConfig::mode)>);
static_assert(std::is_same_v<decltype(IdentityInputs::features), decltype(EngineConfig::features)>);
static_assert(std::is_same_v<decltype(IdentityInputs::spectre), decltype(EngineConfig::spectre)>);
static_assert(std::is_same_v<decltype(IdentityInputs::compileLimits), decltype(EngineConfig::compile)>);
static_assert(std::is_same_v<decltype(IdentityInputs::target), compiler::machine::TargetDescription>,
              "the host's architecture and ABI, and EngineConfig::cpuFeatures");
static_assert(std::is_same_v<decltype(IdentityInputs::guardLayout),
                             decltype(engines::guardPageLayoutOf(std::declval<EngineConfig const&>()))>);
static_assert(std::is_same_v<decltype(IdentityInputs::dispatch), decltype(EngineConfig::dispatch)>);
static_assert(std::is_same_v<decltype(IdentityInputs::observerPolls), decltype(EngineConfig::observerPolls)>);
static_assert(
    std::is_same_v<decltype(IdentityInputs::speculationBarrier), decltype(EngineConfig::speculationBarrier)>);
static_assert(
    std::is_same_v<decltype(IdentityInputs::rowContextEntry), decltype(EngineConfig::rowContextEntry)>);
static_assert(std::is_same_v<decltype(IdentityInputs::debugCode), decltype(EngineConfig::debugCode)>);

IdentityInputs EngineConfig::identityInputs() const noexcept
{
    // The engine's own inputs, as an embedder computes them without it: the host's architecture and ABI, the
    // CPU features named (none is the empty set: such an engine loads nothing), and the layout named.
    return IdentityInputs {
        .engine = engine,
        .mode = mode,
        .features = features,
        .spectre = spectre,
        .compileLimits = compile,
        .target = hostTarget(cpuFeatures.value_or(compiler::machine::CpuFeatures {})),
        .guardLayout = engines::guardPageLayoutOf(*this),
        .dispatch = dispatch,
        .observerPolls = observerPolls,
        .speculationBarrier = speculationBarrier,
        .rowContextEntry = rowContextEntry,
        .debugCode = debugCode,
    };
}

EngineIdentity EngineConfig::identity() const noexcept
{
    return identityOf(identityInputs());
}

std::expected<void, LoadError> checkCompiledHere(EngineConfig const& config) noexcept
{
    return engines::checkCompiledHere(config);
}

ExecutionEngineChoice bestExecutionEngine() noexcept
{
    return engines::bestExecutionEngineFor(
        HostArchitecture, HostFloatEnvironmentPinning, execution::HostCpuFeatureProbe {}.features());
}

std::expected<ExecutionEngine, EngineNameError> parseExecutionEngine(std::string_view name) noexcept
{
    auto const* const row = engines::rowNamed(name);
    if (row == nullptr)
        return std::unexpected { EngineNameError::Unknown };
    return row->engine;
}

std::string_view executionEngineName(ExecutionEngine engine) noexcept
{
    auto const* const row = engines::rowOf(engine);
    ISOLINE_PRECONDITION(row != nullptr);
    return row->name;
}

namespace
{
    /// A thread's alternate signal stack, owned by a ThreadPreparation token, shared with every other token
    /// of the same thread.
    class SignalStackResource final: public IThreadResource
    {
      public:
        explicit SignalStackResource(std::shared_ptr<execution::AlternateSignalStack> stack) noexcept:
            _stack { std::move(stack) }
        {
        }

      private:
        std::shared_ptr<execution::AlternateSignalStack> _stack;
    };

    /// What prepareThread() reports for each refusal of the alternate signal stack, at its index.
    constexpr auto PrepareErrorTable = std::to_array<PrepareError>({
        PrepareError::Unavailable,           // AlternateSignalStackError::MapRefused
        PrepareError::AlternateStackRefused, // AlternateSignalStackError::InstallRefused
    });

    static_assert(
        PrepareErrorTable.size()
            == std::size_t { std::to_underlying(execution::AlternateSignalStackError::InstallRefused) } + 1,
        "PrepareErrorTable holds one row per AlternateSignalStackError");
    /// Guard-page memories reserved in an engine's address space, which it keeps for as long as the
    /// allocator lives: runtime::ReservedMemoryAllocator, owning what that one references.
    class ReservedMemories final: public IMemoryAllocator
    {
      public:
        ReservedMemories(std::shared_ptr<platform::IVirtualMemory> virtualMemory,
                         runtime::MemoryLayout layout):
            _virtualMemory { std::move(virtualMemory) }, _reserved { *_virtualMemory, layout }
        {
        }

        [[nodiscard]] std::expected<std::unique_ptr<runtime::ILinearMemory>, runtime::Refusal> allocate(
            runtime::MemoryRequest const& request) noexcept override
        {
            return _reserved.allocate(request);
        }

      private:
        std::shared_ptr<platform::IVirtualMemory>
            _virtualMemory;                         ///< Outlives every memory, as the allocator does.
        runtime::ReservedMemoryAllocator _reserved; ///< Reserves in it.
    };

    /// A code memory its factory refused to build (EngineConfig::codeMemoryFactory): every seal fails with
    /// why, so that each load reports it as it would a refused seal.
    class RefusedCodeMemory final: public execution::ICodeMemory
    {
      public:
        explicit RefusedCodeMemory(execution::CodeMemoryError error) noexcept: _error { error } {}

        [[nodiscard]] std::expected<std::unique_ptr<execution::ISealedCode>, execution::CodeMemoryError> seal(
            execution::SealRequest const& /*request*/) override
        {
            return std::unexpected { _error };
        }

      private:
        execution::CodeMemoryError _error; ///< Why the factory refused it.
    };

    /// The code memory of a compiled engine whose configuration names none: what @p factory (the system's
    /// when null) builds over @p virtualMemory, once per engine, before any lock-down; or one that refuses
    /// every seal with why it could not be built.
    [[nodiscard]] std::shared_ptr<execution::ICodeMemory> codeMemoryOver(
        execution::CodeMemoryFactory const& factory, std::shared_ptr<platform::IVirtualMemory> virtualMemory)
    {
        auto memory = factory ? factory(std::move(virtualMemory))
                              : execution::makeSystemCodeMemory(std::move(virtualMemory));
        if (!memory)
            return std::make_shared<RefusedCodeMemory>(memory.error());
        return std::move(*memory);
    }
} // namespace

Engine::Engine(EngineConfig config) noexcept:
    _config { std::move(config) },
    _identity { _config.identity() },
    _virtualMemory { _config.virtualMemory != nullptr ? _config.virtualMemory
                                                      : std::make_shared<platform::SystemVirtualMemory>() },
    _alternateStack {
        _config.alternateStack != nullptr
            ? _config.alternateStack
            : std::shared_ptr<platform::IAlternateStack> { platform::makeSystemAlternateStack() }
    },
    _shadowStacks { platform::makeSystemShadowStackStatus()->enforcement() },
    _sharedMemoryAllocator { std::make_shared<runtime::ReservedSharedMemoryAllocator>(_virtualMemory) },
    _dispatchRowPool { std::make_shared<runtime::DispatchRowPool>(_virtualMemory, _config.dispatchRowPool) }
{
    ISOLINE_PRECONDITION(_config.features.checkPrerequisites().has_value());
    ISOLINE_PRECONDITION(engines::rowOf(_config.engine) != nullptr);
    ISOLINE_PRECONDITION(engines::rowOf(_config.engine)->admits(_config));
    if (_config.engine == ExecutionEngine::Compiled && _config.codeMemory == nullptr)
        _config.codeMemory = codeMemoryOver(_config.codeMemoryFactory, _virtualMemory);
    // Guard mode (Decisions, "How the embedder picks"): every invalid combination a precondition, never a
    // quiet fallback to explicit checks.
    if (_config.guardPages)
    {
        auto const& mode = *_config.guardPages;
        auto const pageSize = _virtualMemory->pageSize();
        ISOLINE_INVARIANT(_config.engine == ExecutionEngine::Compiled);
        ISOLINE_INVARIANT(mode.faultHandler != nullptr);
        ISOLINE_INVARIANT(mode.layout.guardBytes != 0 && mode.layout.guardBytes % pageSize == 0);
        ISOLINE_INVARIANT(mode.layout.guardBytes <= runtime::MaximumGuardBytes);
        ISOLINE_INVARIANT(mode.layout.reservationBytes % pageSize == 0);
        // The handler reads a faulting guest's state from the registers its roles name, and the engine's code
        // pins them where the host target's roles say: a handler of other roles would read host registers.
        auto const* const target = compiler::machine::targetRowOf(HostArchitecture);
        ISOLINE_INVARIANT(target == nullptr || mode.faultHandler->roles() == target->registerRoles);
    }
    ISOLINE_PRECONDITION(_config.waitInterruptSlice.count() > 0);
}

ThreadPreparation::ThreadPreparation(std::unique_ptr<IThreadResource> resource) noexcept:
    _resource { std::move(resource) }
{
    ISOLINE_PRECONDITION(_resource != nullptr);
}

std::expected<Module, LoadError> Engine::load(std::span<std::byte const> bytes) const noexcept
{
    auto const cancellation = LoadCancellation {};
    return load(bytes, cancellation);
}

std::expected<Module, LoadError> Engine::load(std::span<std::byte const> bytes,
                                              LoadCancellation const& cancellation) const noexcept
{
    return load(bytes, std::span<runtime::ContextSlotImport const> {}, cancellation);
}

namespace
{
    /// A refusal of precompiled code for @p reason.
    [[nodiscard]] std::unexpected<LoadError> refusedFor(
        PrecompiledRefusal reason, std::optional<object::PayloadError> payload = std::nullopt)
    {
        return std::unexpected { LoadError { PrecompiledRefused { .reason = reason, .payload = payload } } };
    }

    /// Runs @p load at the API boundary: the host running out of memory is a refusal, never an exception in
    /// the embedder's lap.
    template <typename Load>
    [[nodiscard]] auto atTheBoundary(Load const& load) noexcept -> decltype(load())
    {
        try
        {
            return load();
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { LoadError { HostMemoryExhausted {} } };
        }
        catch (std::length_error const&)
        {
            // A container asked for more than its max_size(): a memory refusal, as std::bad_alloc is.
            return std::unexpected { LoadError { HostMemoryExhausted {} } };
        }
    }

    /// Nothing while @p contextSlots are context slot imports of @p module; ContextSlotImportsRefused
    /// otherwise.
    [[nodiscard]] std::expected<void, LoadError> checkContextSlots(
        validate::ValidatedModule const& module, std::span<runtime::ContextSlotImport const> contextSlots)
    {
        if (compiler::translation::areContextSlotImports(module.module(), contextSlots))
            return {};
        return std::unexpected { LoadError { ContextSlotImportsRefused {} } };
    }

    /// Nothing while a module of @p bytes is within @p limits' maxModuleBytes; ModuleTooLarge otherwise.
    [[nodiscard]] std::expected<void, LoadError> checkModuleSize(uint64_t bytes, LoadLimits const& limits)
    {
        if (bytes <= limits.maxModuleBytes)
            return {};
        return std::unexpected { LoadError {
            ModuleTooLarge { .bytes = bytes, .limit = limits.maxModuleBytes } } };
    }
} // namespace

std::expected<std::shared_ptr<validate::ValidatedModule const>, LoadError> Engine::validated(
    std::span<std::byte const> bytes) const
{
    if (auto const fits = checkModuleSize(bytes.size(), _config.load); !fits)
        return std::unexpected { fits.error() };
    return validate::ValidatedModule::load(bytes,
                                           _config.features,
                                           _config.load.decode,
                                           validate::BodyOrder::InSectionOrder,
                                           engines::rowOf(_config.engine)->unrunnable,
                                           _config.debugCode == DebugCode::Emitted
                                               ? binary::InstructionOffsets::Recorded
                                               : binary::InstructionOffsets::Omitted)
        .transform_error([](validate::ModuleError error) {
            return std::visit([](auto alternative) { return LoadError { std::move(alternative) }; },
                              std::move(error));
        });
}

std::expected<Module, LoadError> Engine::load(std::span<std::byte const> bytes,
                                              std::span<runtime::ContextSlotImport const> contextSlots,
                                              LoadCancellation const& cancellation) const noexcept
{
    return atTheBoundary([&] {
        return validated(bytes).and_then(
            [&](std::shared_ptr<validate::ValidatedModule const> module) -> std::expected<Module, LoadError> {
                if (auto const fits = checkContextSlots(*module, contextSlots); !fits)
                    return std::unexpected { fits.error() };
                return engines::rowOf(_config.engine)
                    ->code(*module, contextSlots, _config, _identity, cancellation)
                    .transform([&](std::shared_ptr<runtime::ModuleCode const> code) {
                        return Module { Module::Key {},
                                        std::move(module),
                                        _identity,
                                        std::move(code),
                                        { contextSlots.begin(), contextSlots.end() } };
                    });
            });
    });
}

ValidationProof::ValidationProof(Key /*key*/,
                                 std::shared_ptr<validate::ValidatedModule const> module,
                                 cache::Digest const& moduleHash,
                                 EngineIdentity const& identity,
                                 LoadLimits const& limits):
    _module { std::move(module) }, _moduleHash { moduleHash }, _identity { identity }, _limits { limits }
{
    Require(_module != nullptr);
}

std::expected<std::vector<std::byte>, LoadError> Engine::precompile(
    std::span<std::byte const> moduleBytes) const noexcept
{
    return precompileWithProof(moduleBytes).transform([](PrecompiledModule precompiled) {
        return std::move(precompiled.payload);
    });
}

std::expected<PrecompiledModule, LoadError> Engine::precompileWithProof(
    std::span<std::byte const> moduleBytes) const noexcept
{
    return precompileWithProof(moduleBytes, {});
}

std::expected<PrecompiledModule, LoadError> Engine::precompileWithProof(
    std::span<std::byte const> moduleBytes,
    std::span<runtime::ContextSlotImport const> contextSlots) const noexcept
{
    if (_config.engine != ExecutionEngine::Compiled)
        return refusedFor(PrecompiledRefusal::NotCompiledEngine);
    return atTheBoundary([&] {
        return validated(moduleBytes)
            .and_then([&](std::shared_ptr<validate::ValidatedModule const> module)
                          -> std::expected<PrecompiledModule, LoadError> {
                if (auto const fits = checkContextSlots(*module, contextSlots); !fits)
                    return std::unexpected { fits.error() };
                return engines::precompiledCodeOf(*module, contextSlots, _config, _identity)
                    .transform([&](compiler::CompiledCode const& code) {
                        auto const moduleHash = cache::hashModule(moduleBytes);
                        return PrecompiledModule {
                            .payload = object::encodePayload(code, moduleHash),
                            .proof = ValidationProof { ValidationProof::Key {},
                                                       std::move(module),
                                                       moduleHash,
                                                       _identity,
                                                       _config.load },
                        };
                    });
            });
    });
}

std::expected<Module, LoadError> Engine::loadPrecompiled(
    cache::VerifiedObject const& object,
    CallerModuleBytes caller,
    std::span<runtime::ContextSlotImport const> contextSlots) const noexcept
{
    return loadObject(object.view(), nullptr, caller, contextSlots);
}

std::expected<Module, LoadError> Engine::loadPrecompiled(
    cache::VerifiedObject const& object,
    ValidationProof const& proof,
    CallerModuleBytes caller,
    std::span<runtime::ContextSlotImport const> contextSlots) const noexcept
{
    return loadObject(object.view(), &proof, caller, contextSlots);
}

std::expected<Module, LoadError> Engine::loadPrecompiled(
    cache::TrustedChannelObject const& object,
    CallerModuleBytes caller,
    std::span<runtime::ContextSlotImport const> contextSlots) const noexcept
{
    return loadObject(object.view(), nullptr, caller, contextSlots);
}

std::expected<std::shared_ptr<validate::ValidatedModule const>, LoadError> Engine::provenModule(
    ValidationProof const& proof, cache::Digest const& moduleHash) const
{
    // A proof without its module (it cannot be moved from, but it must never be dereferenced) is refused like
    // any other that does not vouch for this load.
    if (proof._module == nullptr || proof._moduleHash != moduleHash || proof._identity != _identity
        || proof._limits != _config.load)
        return refusedFor(PrecompiledRefusal::ValidationProofMismatch);
    return proof._module;
}

std::expected<Module, LoadError> Engine::loadObject(
    cache::ObjectView const& object,
    ValidationProof const* proof,
    CallerModuleBytes caller,
    std::span<runtime::ContextSlotImport const> contextSlots) const noexcept
{
    // Rule 5 (D10), cheapest first, and nothing sealed until every check has passed.
    if (_config.engine != ExecutionEngine::Compiled)
        return refusedFor(PrecompiledRefusal::NotCompiledEngine);
    if (object.build != cache::buildIdentity())
        return refusedFor(PrecompiledRefusal::WrongBuild);
    // The identity before anything is decoded: the payload is decoded under the configuration it names.
    if (object.identity != _identity)
        return refusedFor(PrecompiledRefusal::IdentityMismatch);
    if (auto const host = engines::checkCompiledHere(_config); !host)
        return std::unexpected { host.error() };
    // A core module's object carries its bytes; an embedded one's caller holds them (D10).
    auto const* const core = std::get_if<cache::CoreModuleSource>(&object.source);
    if (core != nullptr && !caller.bytes.empty())
        return refusedFor(PrecompiledRefusal::UnexpectedModuleBytes);
    auto const moduleBytes = core != nullptr ? object.moduleBytes : caller.bytes;
    if (auto const fits = checkModuleSize(moduleBytes.size(), _config.load); !fits)
        return std::unexpected { fits.error() };
    return atTheBoundary([&]() -> std::expected<Module, LoadError> {
        auto decoded =
            object::decodePayload(object.payload, compileConfigOf(_identity), object::PayloadLimits {});
        if (!decoded)
            return refusedFor(PrecompiledRefusal::PayloadMalformed, decoded.error());
        // The code's module: for a core module the envelope's, whose hash the envelope's verification
        // checked; for an embedded one the caller's, hashed here. Either way the payload's must match.
        auto const moduleHash = core != nullptr ? core->moduleHash : cache::hashModule(moduleBytes);
        if (decoded->moduleHash != moduleHash)
            return refusedFor(PrecompiledRefusal::ModuleBytesMismatch);
        // Code compiled for one list of context slot imports never runs where another was asked for.
        if (!std::ranges::equal(decoded->code.contextSlots, contextSlots))
            return refusedFor(PrecompiledRefusal::ContextSlotsMismatch);
        // The module's validity: what the proof vouches for, when it is of this module and of an engine that
        // validates as this one does (its identity names the features, its limits the decode limits);
        // otherwise, and for every object without a proof, decoded and validated here.
        auto module = proof == nullptr ? validated(moduleBytes) : provenModule(*proof, moduleHash);
        if (!module)
            return std::unexpected { std::move(module.error()) };
        if (auto const structure = object::checkStructure(decoded->code, **module, _identity.target);
            !structure)
            return refusedFor(PrecompiledRefusal::StructureInvalid, structure.error());
        // The compile's artifact caps (P5), one per function: checked once the structure check has placed
        // the offsets, the unwind table included.
        if (auto const capped = compiler::checkArtifactCaps(decoded->code, (*module)->module()); !capped)
            return std::unexpected { LoadError { CompileRefused { capped.error() } } };
        // Engine's constructor gives every compiled engine a code memory; the one loaded code is sealed in.
        Require(_config.codeMemory != nullptr);
        return engines::profilerSinkOf(_config)
            .and_then([&](std::shared_ptr<execution::IProfilerSink> profiler) {
                return engines::sealedCodeOf(engines::SealedCodeInput {
                    .module = **module,
                    .config = _config,
                    .code = std::make_shared<compiler::CompiledCode>(std::move(decoded->code)),
                    .memory = *_config.codeMemory,
                    .sealed = nullptr,
                    .profiler = std::move(profiler),
                });
            })
            .transform([&](std::shared_ptr<runtime::ModuleCode const> code) {
                return Module { Module::Key {},
                                std::move(*module),
                                _identity,
                                std::move(code),
                                { contextSlots.begin(), contextSlots.end() } };
            });
    });
}

std::expected<ThreadPreparation, PrepareError> Engine::prepareThread() const noexcept
{
    if (!_config.guardPages)
        return ThreadPreparation {};
    try
    {
        auto stack = execution::AlternateSignalStacks::process().prepare(
            _alternateStack, _virtualMemory, _config.alternateSignalStackBytes);
        if (!stack)
            return std::unexpected { PrepareErrorTable[std::to_underlying(stack.error())] };
        if (*stack == nullptr)
            return ThreadPreparation {};
        return ThreadPreparation { std::make_unique<SignalStackResource>(std::move(*stack)) };
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { PrepareError::Unavailable }; // uncovered(prepare-out-of-memory)
    } // uncovered(prepare-out-of-memory)
}

uint64_t Engine::requiredGuardBytes() const noexcept
{
    return _config.guardPages ? _config.guardPages->layout.guardBytes : 0;
}

runtime::MemoryRequirements Engine::memoryRequirements(binary::MemoryType const& type) const noexcept
{
    return runtime::memoryRequirementsFor(engines::guardPageLayoutOf(_config), type);
}

std::unique_ptr<IMemoryAllocator> Engine::defaultMemoryAllocator() const
{
    if (!_config.guardPages)
        return std::make_unique<HeapMemoryAllocator>();
    return std::make_unique<ReservedMemories>(_virtualMemory, _config.guardPages->layout);
}

} // namespace isoline::api
