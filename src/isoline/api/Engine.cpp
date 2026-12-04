// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/Engine.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include <isoline/HostTarget.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/IdentityOf.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/execution/AlternateSignalStack.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/platform/AlternateStack.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/ReservedMemoryAllocator.hpp>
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
                                     dispatch] = IdentityInputs {};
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

EngineIdentity EngineConfig::identity() const noexcept
{
    // The engine's own inputs, as an embedder computes them without it: the host's architecture and ABI, the
    // CPU features named (none is the empty set: such an engine loads nothing), and the layout named.
    return identityOf(IdentityInputs {
        .engine = engine,
        .mode = mode,
        .features = features,
        .spectre = spectre,
        .compileLimits = compile,
        .target =
            compiler::machine::TargetDescription {
                .architecture = HostArchitecture.value_or(InterpretedTarget.architecture),
                .abi = HostOperatingSystemAbi,
                .features = cpuFeatures.value_or(compiler::machine::CpuFeatures {}) },
        .guardLayout = engines::guardPageLayoutOf(*this),
        .dispatch = dispatch,
    });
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
    _alternateStack { _config.alternateStack != nullptr ? _config.alternateStack
                                                        : std::shared_ptr<platform::IAlternateStack> {
                                                              platform::makeSystemAlternateStack() } }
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
    if (bytes.size() > _config.load.maxModuleBytes)
        return std::unexpected { LoadError {
            ModuleTooLarge { .bytes = bytes.size(), .limit = _config.load.maxModuleBytes } } };

    // The API boundary: decoding, validating, lowering and describing allocate, and the host running out
    // of memory is a refusal, never an exception in the embedder's lap.
    try
    {
        return validate::ValidatedModule::load(bytes, _config.features, _config.load.decode)
            .transform_error([](validate::ModuleError error) {
                return std::visit([](auto alternative) { return LoadError { std::move(alternative) }; },
                                  std::move(error));
            })
            .and_then([&](std::shared_ptr<validate::ValidatedModule const> validated) {
                return engines::rowOf(_config.engine)
                    ->code(*validated, _config, cancellation)
                    .transform([&](std::shared_ptr<runtime::ModuleCode const> code) {
                        return Module { Module::Key {}, std::move(validated), _identity, std::move(code) };
                    });
            });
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
