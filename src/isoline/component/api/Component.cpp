// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/api/Component.hpp>

#include <core/Assert.hpp>
#include <core/Sha256.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <new>
#include <span>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ContextSlotImports.hpp>
#include <isoline/component/runtime/Forwarding.hpp>
#include <isoline/meta/Check.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/validate/ValidatedModule.hpp>

isoline::binary::Module const& isoline::api::ComponentRuntimeAccess::binaryOf(Module const& module) noexcept
{
    return module.validated()->module();
}

namespace isoline::component::api
{

/// What every copy of a Component shares.
struct Component::State
{
    std::shared_ptr<validate::ValidatedComponent const> validated; ///< The component, validated.
    std::vector<isoline::api::Module> coreModules;                 ///< Its core modules, by ordinal.
    runtime::ComponentPlans plans;                                 ///< One plan per pool entry.
    std::vector<std::vector<runtime::ForwardedImport>> forwarding; ///< Per plan, its forwarded imports.
    std::array<std::byte, 32> hash {};                             ///< SHA-256 of its bytes.
    isoline::api::EngineIdentity engine;                           ///< The engine it was loaded for.
};

std::expected<isoline::api::Module, isoline::api::LoadError> EngineCoreModuleLoader::load(
    CoreModuleKey,
    std::span<std::byte const> bytes,
    std::span<isoline::runtime::ContextSlotImport const> contextSlots) noexcept
{
    auto const cancellation = isoline::api::LoadCancellation {};
    return _engine->load(bytes, contextSlots, cancellation);
}

std::expected<validate::CoreModuleShape, isoline::api::LoadError> EngineCoreModuleValidator::validate(
    std::span<std::byte const> bytes)
{
    // What isoline::api::Engine::load() checks, short of making a Module: the size first, then decoding
    // and validation under the engine's features and decode limits.
    auto const& config = _engine->config();
    if (bytes.size() > config.load.maxModuleBytes)
        return std::unexpected { isoline::api::LoadError {
            isoline::api::ModuleTooLarge { .bytes = bytes.size(), .limit = config.load.maxModuleBytes } } };
    // The proposals the engine's row runs, threads among them: a shared memory inside a core module is the
    // module's own, which the component model and wasm-tools admit; one a canonical option names is refused
    // by the component's validation (CanonicalMemoryShared).
    return validate::loadCoreModule(
        bytes, config.features, config.load.decode, isoline::api::engines::rowOf(config.engine)->unrunnable);
}

FeatureSet EngineCoreModuleValidator::coreFeatures() const noexcept
{
    return _engine->config().features;
}

namespace
{

    /// @p type with its concrete type index, if any, masked: a loaded module names its own type indices and
    /// the arena its canonical ids, so the two compare by everything else.
    [[nodiscard]] isoline::binary::ValueType shapeOf(isoline::binary::ValueType type) noexcept
    {
        return isoline::binary::mapTypeIndex(type, [](uint32_t) { return uint32_t { 0 }; });
    }

    /// Whether two function types agree but for their concrete type indices.
    [[nodiscard]] bool sameShape(isoline::binary::FuncType const& expected,
                                 isoline::binary::FuncType const& loaded)
    {
        auto const masked = [](uint32_t) {
            return uint32_t { 0 };
        };
        return isoline::binary::mapTypeIndices(expected, masked)
               == isoline::binary::mapTypeIndices(loaded, masked);
    }

    /// Whether the entity a loaded module imports or exports, @p loaded, is of the shape validation found,
    /// @p expected: of its kind, and of its type but for concrete type indices.
    [[nodiscard]] bool sameShape(types::TypeArena const& arena,
                                 types::CoreEntityType const& expected,
                                 isoline::api::ExternType const& loaded)
    {
        using isoline::binary::ExternKind;
        auto const function = [&] {
            return arena[types::CoreFunctionTypeId { .value = expected.typeIndex }];
        };
        return std::visit(core::Overloaded {
                              [&](isoline::api::FuncType const* type) {
                                  return expected.kind == ExternKind::Func && sameShape(function(), *type);
                              },
                              [&](isoline::api::TableType const* type) {
                                  return expected.kind == ExternKind::Table
                                         && shapeOf(expected.table.element) == shapeOf(type->element)
                                         && expected.table.limits == type->limits;
                              },
                              [&](isoline::api::MemoryType const* type) {
                                  return expected.kind == ExternKind::Memory && expected.memory == *type;
                              },
                              [&](isoline::api::GlobalType const* type) {
                                  return expected.kind == ExternKind::Global
                                         && shapeOf(expected.global.type) == shapeOf(type->type)
                                         && expected.global.mutability == type->mutability;
                              },
                              [&](isoline::api::TagType const& type) {
                                  return expected.kind == ExternKind::Tag
                                         && sameShape(function(), *type.type);
                              },
                          },
                          loaded);
    }

    /// Whether @p module, as a loader handed it back, has the imports and exports validation found for its
    /// ordinal, @p expected, in order: a loader that keyed its cache wrongly hands back another module.
    [[nodiscard]] bool hasShapeOf(types::TypeArena const& arena,
                                  types::CoreModuleTypeInfo const& expected,
                                  isoline::api::Module const& module)
    {
        auto const imports = module.imports();
        auto const exports = module.exports();
        if (imports.size() != expected.imports.size() || exports.size() != expected.exports.size())
            return false;
        for (auto const [index, import]: core::views::enumerate(imports))
        {
            auto const& wanted = expected.imports[index];
            if (import.module != wanted.module.str() || import.name != wanted.name.str()
                || !sameShape(arena, wanted.type, import.type))
                return false;
        }
        for (auto const [index, exported]: core::views::enumerate(exports))
        {
            auto const& wanted = expected.exports[index];
            if (exported.name != wanted.name.str() || !sameShape(arena, wanted.type, exported.type))
                return false;
        }
        return true;
    }

    /// Loads every embedded core module of @p validated through @p loader, by ordinal, each with its list of
    /// @p contextSlots, stopping at the first refusal.
    [[nodiscard]] std::expected<std::vector<isoline::api::Module>, ComponentLoadError> loadCoreModules(
        validate::ValidatedComponent const& validated,
        std::array<std::byte, 32> const& hash,
        isoline::api::EngineIdentity const& engine,
        std::span<std::vector<isoline::runtime::ContextSlotImport> const> contextSlots,
        ICoreModuleLoader& loader)
    {
        auto const& pool = validated.pool;
        auto const positions = binary::coreModulePositions(pool);
        Require(positions.size() == validated.coreModules.size());
        Require(contextSlots.size() == positions.size());
        auto const bytes = std::span<std::byte const> { *pool.bytes };
        auto modules = std::vector<isoline::api::Module> {};
        modules.reserve(positions.size());
        for (auto const [ordinal, position]: core::views::enumerate(positions))
        {
            auto const& definition = std::get<binary::CoreModuleDefinition>(
                pool.components[position.scope].definitions[position.definition]);
            auto const key =
                CoreModuleKey { .componentHash = hash, .ordinal = static_cast<uint32_t>(ordinal) };
            auto loaded =
                loader.load(key, bytes.subspan(definition.offset, definition.size), contextSlots[ordinal]);
            if (!loaded)
                return std::unexpected { ComponentLoadError {
                    CoreModuleLoadError { .ordinal = key.ordinal, .error = std::move(loaded.error()) } } };
            // A cache may hand back a module of another engine, which no store of this one instantiates.
            if (loaded->engine() != engine)
                return std::unexpected { ComponentLoadError {
                    CoreModuleEngineMismatch { .ordinal = key.ordinal } } };
            // A cache keyed wrongly may hand back another module, whose imports and exports the component's
            // plans would wire as this one's.
            if (!hasShapeOf(validated.types, validated.types[validated.coreModules[ordinal].type], *loaded))
                return std::unexpected { ComponentLoadError {
                    CoreModuleShapeMismatch { .ordinal = key.ordinal } } };
            // Code for other wiring than the component's, or for none, by a cache keyed by the bytes alone or
            // a loader that drops the list.
            if (!std::ranges::equal(loaded->contextSlots(), contextSlots[ordinal]))
                return std::unexpected { ComponentLoadError {
                    CoreModuleContextSlotsMismatch { .ordinal = key.ordinal } } };
            modules.push_back(*loaded);
        }
        return modules;
    }

} // namespace

std::expected<Component, ComponentLoadError> Component::load(
    isoline::api::Engine const& engine,
    std::span<std::byte const> bytes,
    ComponentConfig const& config,
    ICoreModuleLoader& loader,
    validate::ICoreModuleValidator& validator) noexcept
{
    // The API boundary: decoding, validating, loading and planning allocate, and the host running out
    // of memory is a refusal, never an exception in the embedder's lap.
    try
    {
        // Declared core types are validated under the validator's features, embedded modules run under the
        // engine's: the two must agree, or validation would admit what the engine refuses.
        if (auto const features = engine.config().features; validator.coreFeatures() != features)
            return std::unexpected { ComponentLoadError {
                CoreFeaturesMismatch { .validator = validator.coreFeatures(), .engine = features } } };
        auto pool = binary::decodeComponent(bytes, config.features, config.limits);
        if (!pool)
            return std::unexpected { ComponentLoadError { pool.error() } };
        // Validation first, whole: no core module is loaded (compiled) for a component that is invalid
        // anywhere (D10).
        auto validated =
            validate::validateComponent(std::move(*pool), config.features, config.limits, validator);
        if (!validated)
            return std::unexpected { ComponentLoadError { std::move(validated.error()) } };
        auto state = State { .validated = std::move(*validated),
                             .coreModules = {},
                             .plans = {},
                             .forwarding = {},
                             .hash = core::Sha256::hash(bytes),
                             .engine = engine.identity() };
        // Planned before anything is loaded: how the plans wire a module decides what it is compiled for.
        state.plans = runtime::buildPlans(*state.validated);
        auto const contextSlots = runtime::contextSlotImportsOf(*state.validated, state.plans);
        auto modules = loadCoreModules(*state.validated, state.hash, state.engine, contextSlots, loader);
        if (!modules)
            return std::unexpected { std::move(modules.error()) };
        state.coreModules = std::move(*modules);
        auto decoded = std::vector<isoline::binary::Module const*> {};
        decoded.reserve(state.coreModules.size());
        for (auto const& module: state.coreModules)
            decoded.push_back(&isoline::api::ComponentRuntimeAccess::binaryOf(module));
        // The forwarding proof is charged to what validation left of maxCoreMatchingSteps.
        auto const matched = state.validated->work.coreMatchingSteps;
        auto const limit = uint64_t { config.limits.maxCoreMatchingSteps };
        state.forwarding =
            runtime::planForwarding(state.plans, decoded, limit > matched ? limit - matched : 0).imports;
        return Component { std::make_shared<State const>(std::move(state)) };
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { ComponentLoadError { isoline::api::HostMemoryExhausted {} } };
    }
    catch (std::length_error const&)
    {
        // A container asked for more than its max_size(): a memory refusal, as std::bad_alloc is.
        return std::unexpected { ComponentLoadError { isoline::api::HostMemoryExhausted {} } };
    }
}

std::span<ExternDescription const> Component::imports() const& noexcept
{
    return _state->validated->type.imports;
}

std::span<ExternDescription const> Component::exports() const& noexcept
{
    return _state->validated->type.exports;
}

std::array<std::byte, 32> const& Component::hash() const& noexcept
{
    return _state->hash;
}

isoline::api::EngineIdentity const& Component::engine() const& noexcept
{
    return _state->engine;
}

types::TypeArena const& Component::types() const& noexcept
{
    return _state->validated->types;
}

validate::ValidatedComponent const& Component::validated() const& noexcept
{
    return *_state->validated;
}

std::span<isoline::api::Module const> Component::coreModules() const& noexcept
{
    return _state->coreModules;
}

runtime::ComponentPlans const& Component::plans() const& noexcept
{
    return _state->plans;
}

runtime::ComponentCode Component::code() const
{
    return runtime::ComponentCode { .owner = _state,
                                    .validated = _state->validated.get(),
                                    .plans = &_state->plans,
                                    .modules = _state->coreModules,
                                    .forwarding = _state->forwarding,
                                    .engine = _state->engine };
}

} // namespace isoline::component::api
