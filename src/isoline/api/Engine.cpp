// SPDX-License-Identifier: Apache-2.0
#include <isoline/api/Engine.hpp>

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
#include <utility>
#include <variant>

#include <isoline/HostTarget.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/execution/CpuFeatureProbe.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/validate/ValidatedModule.hpp>

namespace isoline::api
{

EngineIdentity EngineConfig::identity() const noexcept
{
    auto const* const row = engines::rowOf(engine);
    auto const lowered = row != nullptr && row->dispatch == engines::DispatchUse::Lowered;
    auto const compiled = row != nullptr && row->compile == engines::CompileUse::Compiled;
    return EngineIdentity { .engine = engine,
                            .mode = mode,
                            .features = features,
                            .dispatch = lowered ? std::optional { dispatch } : std::nullopt,
                            .cpuFeatures = compiled ? cpuFeatures : std::nullopt,
                            .spectre = compiled ? std::optional { spectre } : std::nullopt,
                            .compileLimits = compiled ? std::optional { compile } : std::nullopt };
}

ExecutionEngineChoice bestExecutionEngine() noexcept
{
    return engines::bestExecutionEngineFor(HostArchitecture, execution::HostCpuFeatureProbe {}.features());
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

Engine::Engine(EngineConfig config) noexcept: _config { std::move(config) }
{
    ISOLINE_PRECONDITION(_config.features.checkPrerequisites().has_value());
    ISOLINE_PRECONDITION(engines::rowOf(_config.engine) != nullptr);
    ISOLINE_PRECONDITION(engines::rowOf(_config.engine)->admits(_config));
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
    if (bytes.size() > _config.load.maxModuleBytes)
        return std::unexpected { LoadError {
            ModuleTooLarge { .bytes = bytes.size(), .limit = _config.load.maxModuleBytes } } };

    // The API boundary: decoding, validating, lowering and describing allocate, and the host running out
    // of memory is a refusal, never an exception in the embedder's lap.
    try
    {
        auto const& engine = *engines::rowOf(_config.engine);
        return validate::ValidatedModule::load(bytes,
                                               _config.features,
                                               _config.load.decode,
                                               validate::BodyOrder::InSectionOrder,
                                               engine.unrunnable)
            .transform_error([](validate::ModuleError error) {
                return std::visit([](auto alternative) { return LoadError { std::move(alternative) }; },
                                  std::move(error));
            })
            .and_then([&](std::shared_ptr<validate::ValidatedModule const> validated) {
                return engine.code(*validated, _config, cancellation)
                    .transform([&](std::shared_ptr<runtime::ModuleCode const> code) {
                        return Module {
                            Module::Key {}, std::move(validated), _config.identity(), std::move(code)
                        };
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
    return ThreadPreparation {};
}

uint64_t Engine::requiredGuardBytes() const noexcept
{
    return 0;
}

} // namespace isoline::api
