// SPDX-License-Identifier: Apache-2.0
#include <core/Sha256.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <future>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/binary/testing/ComponentFixtures.hpp>
#include <isoline/component/binary/testing/DecoderFixtures.hpp>
#include <isoline/component/runtime/ComponentPlan.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/types/TypeArena.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/component/validate/testing/CoreModuleValidator.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/testing/ContextSlotSample.hpp>

using isoline::component::ComponentLimit;
using isoline::component::api::Component;
using isoline::component::api::ComponentConfig;
using isoline::component::api::ComponentLoadError;
using isoline::component::api::CoreFeaturesMismatch;
using isoline::component::api::CoreModuleContextSlotsMismatch;
using isoline::component::api::CoreModuleEngineMismatch;
using isoline::component::api::CoreModuleKey;
using isoline::component::api::CoreModuleLoadError;
using isoline::component::api::CoreModuleShapeMismatch;
using isoline::component::api::EngineCoreModuleLoader;
using isoline::component::api::EngineCoreModuleValidator;
using isoline::component::api::ICoreModuleLoader;
using isoline::component::binary::DecodeError;
using isoline::component::binary::testing::Bytes;
using isoline::component::binary::testing::ComponentBuilder;
using isoline::component::binary::testing::doublingComponent;
using isoline::component::binary::testing::identityModule;
using isoline::component::binary::testing::liftedIdentity;
using isoline::component::binary::testing::modulePreamble;
using isoline::component::binary::testing::taggedModule;
using isoline::component::validate::ValidationError;
using isoline::component::validate::ValidationErrorCode;
using isoline::component::validate::testing::CoreModuleValidator;
using isoline::runtime::ContextSlotImport;

namespace
{

/// How long a thread of a test may take before it is called stuck.
constexpr auto ThreadDeadline = std::chrono::seconds { 60 };

/// A loader that records every call, loads through an engine, and refuses (or throws) where told.
class RecordingLoader final: public ICoreModuleLoader
{
  public:
    explicit RecordingLoader(isoline::api::Engine const& engine) noexcept: _engine { &engine } {}

    [[nodiscard]] std::expected<isoline::api::Module, isoline::api::LoadError> load(
        CoreModuleKey key,
        std::span<std::byte const> bytes,
        std::span<ContextSlotImport const> contextSlots) noexcept override
    {
        try
        {
            keys.push_back(key);
            modules.emplace_back(bytes.begin(), bytes.end());
            lists.emplace_back(contextSlots.begin(), contextSlots.end());
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { isoline::api::LoadError { isoline::api::HostMemoryExhausted {} } };
        }
        if (key.ordinal == refuseAt)
            return std::unexpected { isoline::api::LoadError { isoline::api::HostMemoryExhausted {} } };
        return (from != nullptr ? from : _engine)
            ->load(substitute ? std::span<std::byte const> { *substitute } : bytes,
                   substituteSlots ? std::span<ContextSlotImport const> { *substituteSlots } : contextSlots,
                   isoline::api::LoadCancellation {});
    }

    std::vector<CoreModuleKey> keys {};                   ///< Each call's key, in order.
    std::vector<Bytes> modules {};                        ///< Each call's module bytes, in order.
    std::vector<std::vector<ContextSlotImport>> lists {}; ///< Each call's context slot imports, in order.
    std::optional<uint32_t> refuseAt {};                  ///< The ordinal refused, if any.
    isoline::api::Engine const* from = nullptr; ///< Another engine to load with (a stale cache), if set.
    std::optional<Bytes> substitute {}; ///< A module loaded for every ordinal (a mis-keyed cache), if set.
    /// The context slot imports every module is loaded with instead of its own, if set.
    std::optional<std::vector<ContextSlotImport>> substituteSlots {};

  private:
    isoline::api::Engine const* _engine;
};

/// What a ThrowingValidator throws.
enum class Thrown : uint8_t
{
    BadAlloc,    ///< std::bad_alloc, the host out of memory.
    LengthError, ///< std::length_error, a container asked for more than its max_size().
};

/// A validator that throws at its @ref throwAt th call, as the host running out of memory.
class ThrowingValidator final: public isoline::component::validate::ICoreModuleValidator
{
  public:
    [[nodiscard]] std::expected<isoline::component::validate::CoreModuleShape, isoline::api::LoadError>
    validate(std::span<std::byte const> bytes) override
    {
        if (_inner.calls() == throwAt)
        {
            if (thrown == Thrown::LengthError)
                throw std::length_error { "too long" };
            throw std::bad_alloc {};
        }
        return _inner.validate(bytes);
    }

    [[nodiscard]] isoline::FeatureSet coreFeatures() const noexcept override { return _inner.coreFeatures(); }

    std::size_t throwAt = 0;          ///< The call (counted from 0) that throws.
    Thrown thrown = Thrown::BadAlloc; ///< What it throws.

  private:
    CoreModuleValidator _inner { isoline::api::EngineConfig {}.features };
};

/// What a load needs: an engine, a recording loader and a counting validator.
struct Loading
{
    explicit Loading(isoline::api::EngineConfig config = {}): engine { std::move(config) } {}

    isoline::api::Engine engine;
    RecordingLoader loader { engine };
    CoreModuleValidator validator { engine.config().features };

    /// Loads @p bytes under @p config.
    [[nodiscard]] std::expected<Component, ComponentLoadError> load(std::span<std::byte const> bytes,
                                                                    ComponentConfig const& config = {})
    {
        return Component::load(engine, bytes, config, loader, validator);
    }
};

/// The error @p loaded failed with, as @p Error (REQUIREd).
template <typename Error>
[[nodiscard]] Error errorOf(std::expected<Component, ComponentLoadError> const& loaded)
{
    REQUIRE_FALSE(loaded.has_value());
    auto const* error = std::get_if<Error>(&loaded.error());
    REQUIRE(error != nullptr);
    return *error;
}

/// @p count distinct core modules (taggedModule()), each embedded in the root component.
[[nodiscard]] ComponentBuilder modulesComponent(uint32_t count)
{
    auto builder = ComponentBuilder {};
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
        std::ignore = builder.coreModule(taggedModule(std::format("m{}", index)));
    return builder;
}

} // namespace

TEST_CASE("Component.loadsBuilderComponent")
{
    auto loading = Loading {};
    auto const bytes = liftedIdentity().build();
    auto const component = loading.load(bytes);
    REQUIRE(component.has_value());
    CHECK(component->imports().empty());
    REQUIRE(component->exports().size() == 1);
    auto const& exported = component->exports()[0];
    CHECK(exported.name.str() == "id");
    auto const* function = std::get_if<isoline::component::types::FunctionTypeId>(&exported.type);
    REQUIRE(function != nullptr);
    auto const& type = component->types()[*function];
    REQUIRE(type.params.size() == 1);
    CHECK(component->types()[type.params[0].second].kind == isoline::component::types::ValueKind::U32);
    REQUIRE(type.result.has_value());
    CHECK(component->types()[*type.result].kind == isoline::component::types::ValueKind::U32);
    CHECK(component->engine() == loading.engine.config().identity());
    CHECK(component->hash() == core::Sha256::hash(bytes));
    REQUIRE(component->coreModules().size() == 1);
    CHECK(component->plans().plans.size() == 1);
}

TEST_CASE("Component.loaderSeesEveryCoreModuleOnce")
{
    // Two modules, the first instantiated three times: two loads, by ordinal, keyed by the hash.
    auto builder = ComponentBuilder {};
    auto const first = builder.coreModule(identityModule());
    std::ignore = builder.coreModule(taggedModule("second"));
    for ([[maybe_unused]] auto const time: std::views::iota(0, 3))
        std::ignore = builder.coreInstantiate(first, {});
    auto const bytes = builder.build();
    auto loading = Loading {};
    auto const component = loading.load(bytes);
    REQUIRE(component.has_value());
    auto const hash = core::Sha256::hash(bytes);
    CHECK(loading.loader.keys
          == std::vector { CoreModuleKey { .componentHash = hash, .ordinal = 0 },
                           CoreModuleKey { .componentHash = hash, .ordinal = 1 } });
    CHECK(loading.loader.modules == std::vector { identityModule(), taggedModule("second") });
    CHECK(loading.validator.calls() == 2);
    CHECK(component->coreModules().size() == 2);
}

TEST_CASE("Component.ordinalsArePreOrder")
{
    // A, a nested component holding B, then C: the loader sees A, B, C as ordinals 0, 1, 2.
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(taggedModule("A"));
    auto child = ComponentBuilder {};
    std::ignore = child.coreModule(taggedModule("B"));
    std::ignore = builder.nested(std::move(child));
    std::ignore = builder.coreModule(taggedModule("C"));
    auto loading = Loading {};
    REQUIRE(loading.load(builder.build()).has_value());
    CHECK(loading.loader.modules == std::vector { taggedModule("A"), taggedModule("B"), taggedModule("C") });
}

TEST_CASE("Component.noCompileBeforeValidation")
{
    // Valid modules, then a last definition that instantiates a module that does not exist: the
    // component is refused by validation, and no module was loaded.
    auto builder = modulesComponent(2);
    std::ignore = builder.coreInstantiate(7, {});
    auto loading = Loading {};
    auto const error = errorOf<ValidationError>(loading.load(builder.build()));
    CHECK(error.code == ValidationErrorCode::ModuleIndexOutOfBounds);
    CHECK(loading.validator.calls() == 2);
    CHECK(loading.loader.keys.empty());
}

TEST_CASE("Component.coreModuleErrorIndexed")
{
    auto loading = Loading {};
    loading.loader.refuseAt = 1;
    auto const error = errorOf<CoreModuleLoadError>(loading.load(modulesComponent(3).build()));
    CHECK(error.ordinal == 1);
    CHECK(std::holds_alternative<isoline::api::HostMemoryExhausted>(error.error));
    // The load stops at the refusal.
    CHECK(loading.loader.keys.size() == 2);
}

TEST_CASE("Component.loaderRefusalStopsALargeLoadPartway")
{
    // 200 modules, the loader (a cache giving up, or an embedder cancelling) refusing the 50th: the
    // modules loaded so far are released, and no later one is asked for.
    auto loading = Loading {};
    loading.loader.refuseAt = 49;
    auto const error = errorOf<CoreModuleLoadError>(loading.load(modulesComponent(200).build()));
    CHECK(error.ordinal == 49);
    CHECK(loading.loader.keys.size() == 50);
    CHECK(loading.validator.calls() == 200);
}

TEST_CASE("Component.hostMemoryExhaustedIsARefusal")
{
    // The boundary catches std::bad_alloc wherever it is thrown, an injected validator included.
    auto loading = Loading {};
    auto validator = ThrowingValidator {};
    validator.throwAt = 1;
    auto const loaded =
        Component::load(loading.engine, modulesComponent(3).build(), {}, loading.loader, validator);
    std::ignore = errorOf<isoline::api::HostMemoryExhausted>(loaded);
    CHECK(loading.loader.keys.empty());
    // And std::length_error, which a container past its max_size() throws.
    auto lengthError = ThrowingValidator {};
    lengthError.thrown = Thrown::LengthError;
    std::ignore = errorOf<isoline::api::HostMemoryExhausted>(
        Component::load(loading.engine, modulesComponent(3).build(), {}, loading.loader, lengthError));
}

TEST_CASE("Component.moduleOfAnotherEngineRefused")
{
    // A loader backed by another engine (a cache keyed without the engine identity): the first module it
    // hands back is refused by ordinal, as no store of the component's engine could instantiate it.
    auto loading = Loading {};
    auto const other = isoline::api::Engine { isoline::api::EngineConfig {
        .mode = isoline::api::ExecutionMode::Deterministic } };
    REQUIRE(other.config().identity() != loading.engine.config().identity());
    loading.loader.from = &other;
    auto const error = errorOf<CoreModuleEngineMismatch>(loading.load(modulesComponent(3).build()));
    CHECK(error.ordinal == 0);
    CHECK(loading.loader.keys.size() == 1);
}

TEST_CASE("Component.moduleOfAnotherShapeRefused")
{
    // A loader that hands back another module than the bytes it was given (a cache keyed too coarsely):
    // its imports and exports are checked against what validation found for the ordinal, names, kinds and
    // types alike, and the first that differs is refused by ordinal.
    struct Row
    {
        std::string_view embedded;   ///< The second module the component embeds.
        std::string_view substitute; ///< What the loader hands back for every ordinal.
        uint32_t ordinal = 0;        ///< The ordinal refused.
    };
    auto const row = GENERATE(values({
        Row { .embedded = R"((module (func (export "f") (param i32))))",
              .substitute = R"((module (func (export "g") (param i32))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (func (export "f") (param i32))))",
              .substitute = R"((module (func (export "f") (param i64))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (func (export "f") (param i32))))",
              .substitute = R"((module (memory (export "f") 1)))",
              .ordinal = 0 },
        Row { .embedded = R"((module (import "m" "f" (func))))",
              .substitute = R"((module (import "m" "g" (func))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (func (export "f") (param i32))))",
              .substitute = R"((module (func (export "f") (param i32))))",
              .ordinal = 1 },
        Row { .embedded = R"((module (import "m" "f" (func))))",
              .substitute = R"((module (import "n" "f" (func))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (import "m" "f" (func))))",
              .substitute = R"((module (import "m" "f" (memory 1))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (import "m" "f" (func))))",
              .substitute = R"((module (import "m" "f" (func))))",
              .ordinal = 1 },
        Row { .embedded = R"((module (func (export "f")) (func (export "g"))))",
              .substitute = R"((module (func (export "f"))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (table (export "t") 1 funcref)))",
              .substitute = R"((module (table (export "t") 2 funcref)))",
              .ordinal = 0 },
        Row { .embedded = R"((module (table (export "t") 1 funcref)))",
              .substitute = R"((module (table (export "t") 1 externref)))",
              .ordinal = 0 },
        Row { .embedded = R"((module (table (export "t") 1 funcref)))",
              .substitute = R"((module (func (export "t"))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (table (export "t") 1 funcref)))",
              .substitute = R"((module (table (export "t") 1 funcref)))",
              .ordinal = 1 },
        Row { .embedded = R"((module (memory (export "m") 1)))",
              .substitute = R"((module (memory (export "m") 2)))",
              .ordinal = 0 },
        Row { .embedded = R"((module (memory (export "m") 1)))",
              .substitute = R"((module (memory (export "m") 1)))",
              .ordinal = 1 },
        Row { .embedded = R"((module (global (export "g") i32 (i32.const 0))))",
              .substitute = R"((module (global (export "g") i64 (i64.const 0))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (global (export "g") i32 (i32.const 0))))",
              .substitute = R"((module (global (export "g") (mut i32) (i32.const 0))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (global (export "g") i32 (i32.const 0))))",
              .substitute = R"((module (memory (export "g") 1)))",
              .ordinal = 0 },
        Row { .embedded = R"((module (global (export "g") i32 (i32.const 0))))",
              .substitute = R"((module (global (export "g") i32 (i32.const 7))))",
              .ordinal = 1 },
        Row { .embedded = R"((module (func (export "t"))))",
              .substitute = R"((module (table (export "t") 1 funcref)))",
              .ordinal = 0 },
        Row { .embedded = R"((module (func (export "g"))))",
              .substitute = R"((module (global (export "g") i32 (i32.const 0))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (tag (export "e") (param i32))))",
              .substitute = R"((module (tag (export "e") (param i64))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (func (export "e") (param i32))))",
              .substitute = R"((module (tag (export "e") (param i32))))",
              .ordinal = 0 },
        Row { .embedded = R"((module (tag (export "e") (param i32))))",
              .substitute = R"((module (tag (export "e") (param i32))))",
              .ordinal = 1 },
        // Concrete type indices aside: the same function type at another index is the same shape.
        Row { .embedded = R"((module (type $t (func)) (func (export "f") (param (ref null $t)))))",
              .substitute = R"((module (type (func (param i32))) (type $t (func))
                                (func (export "f") (param (ref null $t)))))",
              .ordinal = 1 },
    }));
    CAPTURE(row.embedded, row.substitute);
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreModule(isoline::component::runtime::testing::coreModule(row.embedded));
    std::ignore = builder.coreModule(taggedModule("other"));
    auto loading = Loading {};
    loading.loader.substitute = isoline::component::runtime::testing::coreModule(row.substitute);
    auto const error = errorOf<CoreModuleShapeMismatch>(loading.load(builder.build()));
    CHECK(error.ordinal == row.ordinal);
    CHECK(loading.loader.keys.size() == row.ordinal + 1);
}

TEST_CASE("Component.validatorOfOtherFeaturesRefused")
{
    // A validator whose core features are not the engine's would admit declared core types the engine
    // refuses: refused before anything is decoded.
    auto loading = Loading {};
    auto validator = CoreModuleValidator { isoline::FeatureSet::all() };
    REQUIRE(validator.coreFeatures() != loading.engine.config().features);
    auto const loaded =
        Component::load(loading.engine, liftedIdentity().build(), {}, loading.loader, validator);
    auto const error = errorOf<CoreFeaturesMismatch>(loaded);
    CHECK(error.validator == isoline::FeatureSet::all());
    CHECK(error.engine == loading.engine.config().features);
    CHECK(validator.calls() == 0);
    CHECK(loading.loader.keys.empty());
}

TEST_CASE("Component.sameBytesSameIdentity")
{
    auto loading = Loading {};
    auto const bytes = liftedIdentity().build();
    auto const first = loading.load(bytes);
    auto const second = loading.load(bytes);
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    CHECK(first->hash() == second->hash());
    REQUIRE(loading.loader.keys.size() == 2);
    CHECK(loading.loader.keys[0] == loading.loader.keys[1]);
    // One byte more (a custom section) is another component.
    auto other = liftedIdentity();
    other.custom("note", std::span<std::byte const> {});
    auto const third = loading.load(other.build());
    REQUIRE(third.has_value());
    CHECK(third->hash() != first->hash());
}

TEST_CASE("Component.copiesShareOneState")
{
    auto loading = Loading {};
    auto const loaded = loading.load(liftedIdentity().build());
    REQUIRE(loaded.has_value());
    auto const copy = [&] {
        return *loaded;
    }();
    CHECK(&copy.plans() == &loaded->plans());
    CHECK(copy.coreModules().data() == loaded->coreModules().data());
    CHECK(&copy.validated() == &loaded->validated());
    CHECK(loading.loader.keys.size() == 1);

    // Assigned, a component shares the other's state and lets its own go.
    auto other = loading.load(modulesComponent(2).build());
    REQUIRE(other.has_value());
    auto assigned = *other;
    CHECK(&assigned.plans() == &other->plans());
    assigned = *loaded;
    CHECK(&assigned.plans() == &loaded->plans());
    CHECK(&assigned.validated() == &loaded->validated());
}

TEST_CASE("Component.limitsChargedAtLoad")
{
    SECTION("the component's bytes: refused before anything is validated")
    {
        auto loading = Loading {};
        auto const bytes = liftedIdentity().build();
        auto config = ComponentConfig {};
        config.limits.maxComponentBytes = bytes.size() - 1;
        auto const error = errorOf<DecodeError>(loading.load(bytes, config));
        CHECK(error.code == isoline::component::binary::DecodeErrorCode::LimitExceeded);
        CHECK(loading.validator.calls() == 0);
        CHECK(loading.loader.keys.empty());
    }
    SECTION("a nested component's modules: refused at validation, nothing loaded")
    {
        auto child = modulesComponent(3);
        auto builder = modulesComponent(1);
        std::ignore = builder.nested(std::move(child));
        auto loading = Loading {};
        auto config = ComponentConfig {};
        config.limits.maxModules = 2;
        auto const error = errorOf<ValidationError>(loading.load(builder.build(), config));
        CHECK(isoline::component::validate::exceededLimit(error) == ComponentLimit::Modules);
        CHECK(loading.loader.keys.empty());
    }
}

TEST_CASE("Component.malformedNestedModuleIsNamed")
{
    // A nested component's module, its preamble whole but its body cut short: refused by validation
    // with the module's ordinal and the core decoder's error, never an abort, nothing loaded.
    auto truncated = modulePreamble();
    truncated.push_back(std::byte { 0x01 }); // a type section, its size missing
    auto child = ComponentBuilder {};
    std::ignore = child.coreModule(std::move(truncated));
    auto builder = modulesComponent(1);
    std::ignore = builder.nested(std::move(child));
    auto loading = Loading {};
    auto const error = errorOf<ValidationError>(loading.load(builder.build()));
    CHECK(error.code == ValidationErrorCode::CoreModuleRefused);
    REQUIRE(error.coreModule.has_value());
    CHECK(error.coreModule->ordinal == 1);
    CHECK(std::holds_alternative<isoline::api::DecodeError>(error.coreModule->error));
    CHECK(loading.loader.keys.empty());

    // The production validator names the same refusal.
    auto engineValidator = EngineCoreModuleValidator { loading.engine };
    auto const refused =
        Component::load(loading.engine, builder.build(), {}, loading.loader, engineValidator);
    auto const engineError = errorOf<ValidationError>(refused);
    CHECK(engineError.code == ValidationErrorCode::CoreModuleRefused);
    REQUIRE(engineError.coreModule.has_value());
    CHECK(std::holds_alternative<isoline::api::DecodeError>(engineError.coreModule->error));
}

TEST_CASE("Component.engineLoaderAndValidator")
{
    // The production pair: the engine's limits refuse an oversized module at validation, by ordinal;
    // otherwise every module loads through the engine, for the component's engine.
    auto config = isoline::api::EngineConfig {};
    config.load.maxModuleBytes = taggedModule("m0").size();
    auto const engine = isoline::api::Engine { config };
    auto loader = EngineCoreModuleLoader { engine };
    auto validator = EngineCoreModuleValidator { engine };

    auto const loaded = Component::load(engine, modulesComponent(2).build(), {}, loader, validator);
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->coreModules().size() == 2);
    for (auto const& module: loaded->coreModules())
        CHECK(module.engine() == loaded->engine());

    auto builder = modulesComponent(2);
    std::ignore = builder.coreModule(taggedModule("a-longer-tag"));
    auto const refused = Component::load(engine, builder.build(), {}, loader, validator);
    REQUIRE_FALSE(refused.has_value());
    auto const* error = std::get_if<ValidationError>(&refused.error());
    REQUIRE(error != nullptr);
    CHECK(error->code == ValidationErrorCode::CoreModuleRefused);
    REQUIRE(error->coreModule.has_value());
    CHECK(error->coreModule->ordinal == 2);
    CHECK(std::holds_alternative<isoline::api::ModuleTooLarge>(error->coreModule->error));
}

TEST_CASE("ComponentPlan.sharedAcrossThreads", "[threading]")
{
    // One Component, eight threads each copying it and reading its plans (the stores that run them come
    // with Task 15): every thread sees the one state, unchanged.
    auto loading = Loading {};
    auto const loaded = loading.load(doublingComponent(20).build());
    REQUIRE(loaded.has_value());
    auto const& component = *loaded;
    auto const* const shared = &component.plans();
    auto tasks = std::vector<std::future<std::pair<void const*, std::size_t>>> {};
    for ([[maybe_unused]] auto const thread: std::views::iota(0, 8))
        tasks.push_back(std::async(std::launch::async, [component] {
            auto steps = std::size_t { 0 };
            for (auto const& plan: component.plans().plans)
                steps += plan.steps.size();
            return std::pair<void const*, std::size_t> { &component.plans(), steps };
        }));
    for (auto& task: tasks)
    {
        REQUIRE(task.wait_for(ThreadDeadline) == std::future_status::ready);
        auto const [plans, steps] = task.get();
        CHECK(plans == shared);
        CHECK(steps == std::size_t { 3 } * 19);
    }
}

TEST_CASE("Component.declaredCoreTypesKeepToTheEngine")
{
    // A core module type importing a tag, under an engine without exception handling (Wasm 2.0): the
    // engine's validator hands its features to validation, which refuses the declared type.
    using isoline::component::binary::CoreExternType;
    using isoline::component::binary::CoreImportDeclaration;
    using isoline::component::binary::CoreModuleTypeDefinition;
    using isoline::component::binary::CoreTypeDeclaration;
    using isoline::component::binary::CoreTypeDefinition;
    auto builder = ComponentBuilder {};
    std::ignore = builder.coreType(CoreTypeDefinition {
        .type = CoreModuleTypeDefinition {
            .declarations = {
                CoreTypeDeclaration { .type = isoline::binary::FuncType {} },
                CoreImportDeclaration { .module = "",
                                        .name = "t",
                                        .type = CoreExternType { .kind = isoline::binary::ExternKind::Tag,
                                                                 .typeIndex = 0 } } } } });
    std::ignore = builder.import("m",
                                 isoline::component::binary::ExternDesc {
                                     .sort = isoline::component::binary::Sort::CoreModule, .index = 0 });
    auto const bytes = builder.build();
    auto const loadUnder = [&](isoline::FeatureSet features) {
        auto const engine = isoline::api::Engine { isoline::api::EngineConfig { .features = features } };
        auto loader = EngineCoreModuleLoader { engine };
        auto validator = EngineCoreModuleValidator { engine };
        return Component::load(engine, bytes, {}, loader, validator);
    };
    CHECK(loadUnder(isoline::FeatureSet::wasm3()).has_value());
    auto const error = errorOf<ValidationError>(loadUnder(isoline::FeatureSet::wasm2()));
    CHECK(error.code == ValidationErrorCode::CoreFeatureDisabled);
    CHECK(isoline::component::validate::requiredCoreFeature(error) == isoline::Feature::ExceptionHandling);
}

TEST_CASE("Component.loaderGetsTheContextSlotImports")
{
    // By ordinal, each module its own list: the program's of wit-component's wiring, none for one that uses
    // no context built-in. Every engine's module records it, and the compiled one's code is made for it.
    namespace fixtures = isoline::component::runtime::testing;
    auto text = fixtures::stackPointerComponent();
    text.insert(text.rfind(')'),
                R"((core module $other (func (export "f"))) (core instance (instantiate $other)))");
    auto const bytes = fixtures::componentOfText(text);
    auto const engine = GENERATE(Catch::Generators::from_range(fixtures::enginesWithCompiled()));
    CAPTURE(isoline::api::executionEngineName(engine));
    auto loading = Loading { fixtures::engineConfigOf(engine) };
    auto const loaded = loading.load(bytes);
    REQUIRE(loaded.has_value());
    REQUIRE(loading.loader.lists.size() == 2);
    CHECK(std::ranges::equal(loading.loader.lists[0], isoline::runtime::testing::ContextSlotModuleList));
    CHECK(loading.loader.lists[1].empty());
    auto const modules = loaded->coreModules();
    CHECK(std::ranges::equal(modules[0].contextSlots(), isoline::runtime::testing::ContextSlotModuleList));
    CHECK(modules[1].contextSlots().empty());
    if (engine == isoline::api::ExecutionEngine::Compiled)
        CHECK(std::ranges::equal(modules[0].code()->contextSlots(),
                                 isoline::runtime::testing::ContextSlotModuleList));
}

TEST_CASE("Component.contextSlotAccessesLeaveNoCall")
{
    // Wired as wit-component wires a wasm32-wasip3 program, whose stack pointer is context slot 0: the
    // compiled function that gets it, sets it and gets it again calls nothing. Loaded alone, the same module
    // calls its import each time.
    namespace fixtures = isoline::component::runtime::testing;
    if (!isoline::execution::hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    constexpr auto Compiled = isoline::api::ExecutionEngine::Compiled;
    auto loading = Loading { fixtures::engineConfigOf(Compiled) };
    auto const loaded = loading.load(fixtures::componentOfText(fixtures::stackPointerComponent()));
    REQUIRE(loaded.has_value());
    CHECK(fixtures::compiledCallsIn(loaded->coreModules()[0], 0) == 0);

    auto const alone =
        loading.engine.load(fixtures::coreModule(isoline::runtime::testing::ContextSlotModule));
    REQUIRE(alone.has_value());
    CHECK(fixtures::compiledCallsIn(*alone, 0) == 3);
}

TEST_CASE("Component.theEngineLoaderPassesTheContextSlotImportsOn")
{
    // The loader without a cache, which the tool uses too, and the program run with it: 42 on every call, as
    // each call is a thread of its own whose slots begin at zero.
    namespace fixtures = isoline::component::runtime::testing;
    auto const engine = GENERATE(Catch::Generators::from_range(fixtures::enginesWithCompiled()));
    CAPTURE(isoline::api::executionEngineName(engine));
    auto harness = fixtures::Harness { fixtures::componentOfText(fixtures::stackPointerComponent()),
                                       { .engine = engine } };
    CHECK(std::ranges::equal(harness.component->coreModules()[0].contextSlots(),
                             isoline::runtime::testing::ContextSlotModuleList));
    auto const instance = harness.instance();
    for ([[maybe_unused]] auto const round: std::views::iota(0, 2))
        CHECK(fixtures::u32Result(fixtures::call(*harness.store, instance, "run")) == 42);
}

TEST_CASE("Component.refusesAModuleOfAnotherContextSlotList")
{
    // A loader that ignores the list would be correct and slow, one that changes it wrong: both are refused,
    // on every engine alike.
    namespace fixtures = isoline::component::runtime::testing;
    auto const bytes = fixtures::componentOfText(fixtures::stackPointerComponent());
    auto const engine = GENERATE(Catch::Generators::from_range(fixtures::enginesWithCompiled()));
    CAPTURE(isoline::api::executionEngineName(engine));
    auto const slots = std::vector(isoline::runtime::testing::ContextSlotModuleList.begin(),
                                   isoline::runtime::testing::ContextSlotModuleList.end());
    auto otherSlot = slots;
    otherSlot[1].access.slot = 1;
    for (auto const& list: std::vector<std::vector<ContextSlotImport>> { {}, { slots[0] }, otherSlot })
    {
        auto loading = Loading { fixtures::engineConfigOf(engine) };
        loading.loader.substituteSlots = list;
        CHECK(errorOf<CoreModuleContextSlotsMismatch>(loading.load(bytes)).ordinal == 0);
    }
    // And a list where the component gives none, as it never instantiates the module.
    auto plain = ComponentBuilder {};
    std::ignore = plain.coreModule(
        fixtures::coreModule(std::format("(module{})", isoline::runtime::testing::ContextSlotModuleFields)));
    auto loading = Loading { fixtures::engineConfigOf(engine) };
    loading.loader.substituteSlots = slots;
    CHECK(errorOf<CoreModuleContextSlotsMismatch>(loading.load(plain.build())).ordinal == 0);
    // Another module's bytes with the component's list: an error of the load, never the end of the process.
    auto miskeyed = Loading { fixtures::engineConfigOf(engine) };
    miskeyed.loader.substitute = taggedModule("another");
    auto const error = errorOf<CoreModuleLoadError>(miskeyed.load(bytes));
    CHECK(error.ordinal == 0);
    CHECK(std::holds_alternative<isoline::api::ContextSlotImportsRefused>(error.error));
}
