// SPDX-License-Identifier: Apache-2.0
//
// Isoline through `import isoline;` alone: no Isoline header. Every type a public signature names is
// spelled here by its own name, so a type that is reachable but not nameable through the module fails to
// compile (the plan's Review Focus 3). HeaderSide.cpp, linked into the same test, is the header side of
// includeAndImportShareEntities.

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <variant>

#include "AddModule.hpp"

import isoline;

namespace isoline::modules_test
{

// HeaderSide.hpp's functions, declared again by the names the import provides: HeaderSide.cpp defines them
// in a TU that includes Isoline's headers and imports nothing. That the two link, and agree on every value
// passed between them, is D7's claim: an includer and an importer share Isoline's entities.
//
// These declarations are copied by hand, which is an ODR hazard: should one drift from HeaderSide.hpp's,
// the program holds two declarations of one function that disagree. A parameter type that differs changes
// the mangled name, so the link fails. A return type that differs does not: the Itanium ABI (Clang, GCC)
// does not mangle a non-template function's return type, so the program links and calls through the wrong
// type, undefined behaviour no diagnostic is required for (MSVC mangles it, and fails the link). No
// static_assert can compare the two: this TU must not include an Isoline header (it would be an
// include-then-import TU, MixedInclusion_test.cpp's kind), and HeaderSide.cpp must not import. Change both
// together.

/// Instantiates the add module in a store made by the caller (HeaderSide.hpp).
/// @param store The store to instantiate in.
/// @param module The add module.
/// @return The instance, or the error.
[[nodiscard]] std::expected<isoline::api::Instance, isoline::api::InstantiateError> instantiateAdd(
    isoline::api::Store& store, isoline::api::Module const& module);

/// The address of FeatureTable as the header side sees it (HeaderSide.hpp).
/// @return Its address.
[[nodiscard]] void const* featureTableAddressFromHeaders() noexcept;

} // namespace isoline::modules_test

namespace
{

using namespace isoline::api;

/// The value an alternative of a visited error variant reports: which alternative it was.
enum class Alternative : std::uint8_t
{
    ModuleTooLarge,
    CompileLimitExceeded,
    CompileRefused,
    EngineUnavailable,
    PrecompiledRefused,
    ContextSlotImportsRefused,
    HostMemoryExhausted,
    DecodeError,
    ValidationError,
    EngineMismatch,
    ForeignImport,
    LinkError,
    LimitExceeded,
    AllocationFailure,
    CallError,
    Trap,
    HostFailure,
    UncaughtException,
    ValueMismatch,
    ImportCountMismatch,
    InvalidType,
    ForeignHandle,
    StoreDeleted,
    ObserverPollsMissing,
    NativeGrantBelowRequired,
};

/// A visitor of every alternative of the API's error variants, each spelled by its name.
struct AlternativeOf
{
    Alternative operator()(ModuleTooLarge const&) const noexcept { return Alternative::ModuleTooLarge; }
    Alternative operator()(CompileLimitExceeded const&) const noexcept
    {
        return Alternative::CompileLimitExceeded;
    }
    Alternative operator()(CompileRefused const&) const noexcept { return Alternative::CompileRefused; }
    Alternative operator()(EngineUnavailable const&) const noexcept { return Alternative::EngineUnavailable; }
    Alternative operator()(PrecompiledRefused const&) const noexcept
    {
        return Alternative::PrecompiledRefused;
    }
    Alternative operator()(ContextSlotImportsRefused const&) const noexcept
    {
        return Alternative::ContextSlotImportsRefused;
    }
    Alternative operator()(HostMemoryExhausted const&) const noexcept
    {
        return Alternative::HostMemoryExhausted;
    }
    Alternative operator()(DecodeError const&) const noexcept { return Alternative::DecodeError; }
    Alternative operator()(ValidationError const&) const noexcept { return Alternative::ValidationError; }
    Alternative operator()(EngineMismatch const&) const noexcept { return Alternative::EngineMismatch; }
    Alternative operator()(ForeignImport const&) const noexcept { return Alternative::ForeignImport; }
    Alternative operator()(LinkError const&) const noexcept { return Alternative::LinkError; }
    Alternative operator()(LimitExceeded const&) const noexcept { return Alternative::LimitExceeded; }
    Alternative operator()(AllocationFailure const&) const noexcept { return Alternative::AllocationFailure; }
    Alternative operator()(CallError const&) const noexcept { return Alternative::CallError; }
    Alternative operator()(Trap const&) const noexcept { return Alternative::Trap; }
    Alternative operator()(HostFailure const&) const noexcept { return Alternative::HostFailure; }
    Alternative operator()(UncaughtException const&) const noexcept { return Alternative::UncaughtException; }
    Alternative operator()(ValueMismatch const&) const noexcept { return Alternative::ValueMismatch; }
    Alternative operator()(ImportCountMismatch const&) const noexcept
    {
        return Alternative::ImportCountMismatch;
    }
    Alternative operator()(InvalidType const&) const noexcept { return Alternative::InvalidType; }
    Alternative operator()(ForeignHandle const&) const noexcept { return Alternative::ForeignHandle; }
    Alternative operator()(StoreDeleted const&) const noexcept { return Alternative::StoreDeleted; }
    Alternative operator()(ObserverPollsMissing const&) const noexcept
    {
        return Alternative::ObserverPollsMissing;
    }
    Alternative operator()(NativeGrantBelowRequired const&) const noexcept
    {
        return Alternative::NativeGrantBelowRequired;
    }
};

} // namespace

TEST_CASE("Modules.instantiatesAndCalls")
{
    auto const engine = Engine { EngineConfig {} };
    auto const module = engine.load(isoline::consumer::AddModule);
    REQUIRE(module.has_value());

    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = store.instantiate(*module, Imports {});
    REQUIRE(instance.has_value());
    auto const add = instance->function("add");
    REQUIRE(add.has_value());

    auto const args = std::array<Value, 2> { I32 { 2 }, I32 { 3 } };
    auto results = std::array<Value, 1> {};
    auto const called = instance->call(*add, args, results);
    REQUIRE(called.has_value());
    CHECK(results[0] == Value { I32 { 5 } });
}

TEST_CASE("Modules.includeAndImportShareEntities")
{
    // Engine, Module and Store are made here, through the import; the header side instantiates.
    auto const engine = Engine { EngineConfig {} };
    auto const module = engine.load(isoline::consumer::AddModule);
    REQUIRE(module.has_value());
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = isoline::modules_test::instantiateAdd(store, *module);
    REQUIRE(instance.has_value());
    auto const add = instance->function("add");
    REQUIRE(add.has_value());

    auto const args = std::array<Value, 2> { I32 { 2 }, I32 { 3 } };
    auto results = std::array<Value, 1> {};
    auto const called = instance->call(*add, args, results);
    REQUIRE(called.has_value());
    CHECK(results[0] == Value { I32 { 5 } });

    // An inline variable is one entity in the program: the header side's FeatureTable is the import's.
    CHECK(isoline::modules_test::featureTableAddressFromHeaders() == &isoline::FeatureTable);
}

TEST_CASE("Modules.hostFunctionTemplate")
{
    // makeHostFunction<F> is instantiated here, in the importer, with a lambda of this TU.
    auto const doubling =
        makeHostFunction([](HostContext&,
                            std::span<Value const> args,
                            std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
            results[0] = I32 { std::get<I32>(args[0]).bits * 2 };
            return {};
        });

    auto const engine = Engine { EngineConfig {} };
    auto const module = engine.load(isoline::consumer::DoubleImportModule);
    REQUIRE(module.has_value());
    auto imports = Imports {};
    imports.define("env",
                   "double",
                   FuncType { .params = { ValueType { .kind = ValueKind::I32 } },
                              .results = { ValueType { .kind = ValueKind::I32 } } },
                   doubling);

    auto allocator = HeapMemoryAllocator {};
    auto store = Store { engine, allocator };
    auto const instance = store.instantiate(*module, imports);
    REQUIRE(instance.has_value());
    auto const imported = instance->function("double");
    REQUIRE(imported.has_value());

    auto const args = std::array<Value, 1> { I32 { 21 } };
    auto results = std::array<Value, 1> {};
    auto const called = instance->call(*imported, args, results);
    REQUIRE(called.has_value());
    CHECK(results[0] == Value { I32 { 42 } });
}

TEST_CASE("Modules.constantsEvaluate")
{
    static_assert(isoline::FeatureCount == isoline::FeatureTable.size());
    static_assert(isoline::version().major == isoline::config::versionMajor);
    STATIC_CHECK(isoline::FeatureSet::wasm3().has(isoline::Feature::MultiValue));
}

TEST_CASE("Modules.errorsAreNameable")
{
    auto const engine = Engine { EngineConfig {} };
    auto const truncated = std::span<std::byte const> { isoline::consumer::AddModule }.first(20);
    auto const module = engine.load(truncated);
    REQUIRE_FALSE(module.has_value());
    LoadError const& loadError = module.error();
    CHECK(std::holds_alternative<DecodeError>(loadError));
    CHECK_FALSE(isImplementationLimit(loadError));
    CHECK(std::visit(AlternativeOf {}, loadError) == Alternative::DecodeError);

    auto const instantiateError = InstantiateError { EngineMismatch {} };
    CHECK(std::visit(AlternativeOf {}, instantiateError) == Alternative::EngineMismatch);
    auto const grantError = InstantiateError { NativeGrantBelowRequired { .required = 2, .granted = 1 } };
    CHECK(std::visit(AlternativeOf {}, grantError) == Alternative::NativeGrantBelowRequired);
    auto const defineError = DefineError { HostMemoryExhausted {} };
    CHECK(std::visit(AlternativeOf {}, defineError) == Alternative::HostMemoryExhausted);
    auto const callError =
        CallError { .detail = CallError::Detail { UncaughtException {} }, .refusedGrowth = {} };
    CHECK(std::visit(AlternativeOf {}, callError.detail) == Alternative::UncaughtException);

    // The members of the configuration, each by the type its declaration names.
    auto const config = EngineConfig {};
    FeatureSet const features = config.features;
    ExecutionEngine const executionEngine = config.engine;
    ExecutionMode const mode = config.mode;
    LoadLimits const loadLimits = config.load;
    DecodeLimits const decodeLimits = loadLimits.decode;
    std::uint64_t const maxModuleBytes = loadLimits.maxModuleBytes;
    StoreLimits const storeLimits = config.store;
    std::uint32_t const maxCallDepth = storeLimits.maxCallDepth;
    std::uint64_t const maxMemoryBytes = storeLimits.maxMemoryBytes;
    EngineIdentity const identity = config.identity();
    // The default engine, the interpreter, lowers code for its dispatch, which its identity names.
    CHECK(identity
          == EngineIdentity {
              .engine = executionEngine, .mode = mode, .features = features, .dispatch = config.dispatch });
    CHECK(maxCallDepth > 0);
    CHECK(maxMemoryBytes > 0);
    CHECK(loadLimits == LoadLimits { .maxModuleBytes = maxModuleBytes, .decode = decodeLimits });
}

TEST_CASE("Modules.defaultedEqualityThroughImport")
{
    auto const identity = EngineConfig {}.identity();
    CHECK(identity == EngineIdentity { identity });
    CHECK_FALSE(identity
                == EngineIdentity { .engine = identity.engine,
                                    .mode = identity.mode,
                                    .features = {},
                                    .dispatch = identity.dispatch });

    CHECK(MemorySize { .pages = 1, .bytes = 65'536 } == MemorySize { .pages = 1, .bytes = 65'536 });
    CHECK_FALSE(MemorySize { .pages = 1, .bytes = 65'536 } == MemorySize { .pages = 2, .bytes = 131'072 });
}

TEST_CASE("Modules.guardPagesThroughImport", "[guardpages]")
{
    // Guard mode, spelled only by the names the import provides: the process's handler, a published layout
    // of the system's pages, and a guest's out-of-bounds load that faults in the guard and comes back as the
    // trap an explicit check would raise.
    //
    //     (module
    //       (memory 1)
    //       (func (export "load") (param i32) (result i32)
    //         local.get 0
    //         i32.load))
    static constexpr auto LoadModule = isoline::consumer::detail::bytesOf(std::to_array<unsigned char>({
        0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00,       // the magic number and version 1
        0x01, 0x06, 0x01, 0x60, 0x01, 0x7F, 0x01, 0x7F,       // type: (func (param i32) (result i32))
        0x03, 0x02, 0x01, 0x00,                               // function 0, of type 0
        0x05, 0x03, 0x01, 0x00, 0x01,                         // memory: one, of at least 1 page
        0x07, 0x08, 0x01, 0x04, 0x6C, 0x6F, 0x61, 0x64, 0x00, // export "load"
        0x00,                                                 //   of function 0
        0x0A, 0x09, 0x01, 0x07, 0x00,                         // code: one body of 7 bytes, no locals
        0x20, 0x00, 0x28, 0x02, 0x00, 0x0B,                   // local.get 0; i32.load; end
    }));

    auto handler = FaultHandler::install(FaultHandlerConfig {}, systemFaultInterception());
    if (!handler && handler.error() == FaultHandlerError::NoHostTarget)
        SKIP("no backend generates code for this host");
    REQUIRE(handler.has_value());

    auto config = EngineConfig {};
    config.features = compiledFeatures();
    config.engine = ExecutionEngine::Compiled;
    config.cpuFeatures = HostCpuFeatureProbe {}.features();
    config.guardPages = GuardPageMode { .layout = layoutOf(LayoutRow::WasmtimeParity,
                                                           config.store.maxMemoryBytes,
                                                           SystemVirtualMemory {}.pageSize()),
                                        .faultHandler = *handler };
    auto const engine = Engine { config };
    auto memoryType = MemoryType {};
    memoryType.limits.min = 1;
    MemoryRequirements const requirements = engine.memoryRequirements(memoryType);
    CHECK(requirements.guardBytes == config.guardPages->layout.guardBytes);

    auto const token = engine.prepareThread();
    REQUIRE(token.has_value());
    auto const module = engine.load(LoadModule);
    REQUIRE(module.has_value());
    auto const allocator = engine.defaultMemoryAllocator();
    auto store = Store { engine, *allocator };
    auto const instance = store.instantiate(*module, Imports {});
    REQUIRE(instance.has_value());
    auto const load = instance->function("load");
    REQUIRE(load.has_value());

    auto results = std::array<Value, 1> {};
    auto const inBounds = std::array<Value, 1> { I32 { 0 } };
    REQUIRE(instance->call(*load, inBounds, results).has_value());
    CHECK(results[0] == Value { I32 { 0 } });
    auto const pastTheEnd = std::array<Value, 1> { I32 { 65'536 } };
    auto const trapped = instance->call(*load, pastTheEnd, results);
    REQUIRE_FALSE(trapped.has_value());
    auto const* const trap = std::get_if<Trap>(&trapped.error().detail);
    REQUIRE(trap != nullptr);
    CHECK(trap->code == TrapCode::OutOfBoundsMemoryAccess);
}
