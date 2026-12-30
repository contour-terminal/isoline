// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/HostCall.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/ModuleCode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueWords.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/runtime/testing/ProvidedMemory.hpp>
#include <isoline/runtime/testing/TableElements.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/Validator.hpp>

using isoline::FeatureSet;
using isoline::binary::AddressType;
using isoline::binary::ExternKind;
using isoline::binary::FuncRef;
using isoline::binary::FuncType;
using isoline::binary::GlobalType;
using isoline::binary::Limits;
using isoline::binary::MemoryType;
using isoline::binary::Mutability;
using isoline::binary::TableType;
using isoline::binary::ValueType;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::ModuleBuilder;
using isoline::runtime::Abrupt;
using isoline::runtime::AllocationFailure;
using isoline::runtime::ContextSlotAccess;
using isoline::runtime::ContextSlotDirection;
using isoline::runtime::ContextSlotImport;
using isoline::runtime::ContextSlotWidth;
using isoline::runtime::ExecutionEngine;
using isoline::runtime::ExternValue;
using isoline::runtime::FuncAddr;
using isoline::runtime::GrowthRecord;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::I32;
using isoline::runtime::InstantiationError;
using isoline::runtime::Limit;
using isoline::runtime::LimitExceeded;
using isoline::runtime::LinkError;
using isoline::runtime::LinkErrorCode;
using isoline::runtime::nullReference;
using isoline::runtime::PollSite;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Refusal;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::Thrown;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::TypeId;
using isoline::runtime::Value;
using isoline::runtime::testing::GrowDecision;
using isoline::runtime::testing::InterruptWatchdog;
using isoline::runtime::testing::PollCounter;
using isoline::runtime::testing::PollTrigger;
using isoline::runtime::testing::ProvidedMemoryAllocator;
using isoline::runtime::testing::TriggerWait;
using isoline::validate::ValidatedModule;

namespace
{

/// A host function that does nothing.
constexpr auto NoHost =
    [](isoline::runtime::HostContext&,
       std::span<isoline::runtime::Value const>,
       std::span<isoline::runtime::Value>) noexcept -> std::expected<void, isoline::runtime::Abrupt> {
    return {};
};

/// The default page size, 64 KiB.
constexpr auto PageSize = isoline::binary::pageSize(MemoryType {});

/// Limits of at least @p min, unbounded.
Limits atLeast(uint64_t min)
{
    return Limits { .min = min, .max = std::nullopt, .addressType = AddressType::I32 };
}

/// Limits from @p min to @p max.
Limits between(uint64_t min, uint64_t max)
{
    return Limits { .min = min, .max = max, .addressType = AddressType::I32 };
}

/// The embedder's decision that grants every grow.
GrowDecision grantAll(uint64_t /*newBytes*/)
{
    return GrowDecision::Grant;
}

/// Records which functions it is asked to invoke, and claims to be the engine it was made for.
class StubExecutor final: public isoline::runtime::ICodeExecutor
{
  public:
    /// @param engine The engine it claims to be.
    explicit StubExecutor(ExecutionEngine engine = ExecutionEngine::Reference): _engine { engine } {}

    std::vector<FuncAddr> invoked; ///< Every function invoked, in order.

    [[nodiscard]] ExecutionEngine engine() const noexcept override { return _engine; }

    [[nodiscard]] std::expected<void, Abrupt> invoke(Store& /*store*/,
                                                     FuncAddr function,
                                                     std::span<Value const> const& /*args*/,
                                                     std::span<Value> const& /*results*/) override
    {
        invoked.push_back(function);
        return {};
    }

  private:
    ExecutionEngine _engine;
};

/// Records when the instantiation prepares an instance (ICodeExecutor::prepareInstance()) and what the
/// store held of it then, and which functions it is asked to invoke, in one order.
class PreparingExecutor final: public isoline::runtime::ICodeExecutor
{
  public:
    /// What the executor was asked to do.
    enum class Event : uint8_t
    {
        Prepared, ///< prepareInstance() ran.
        Invoked,  ///< invoke() ran.
    };

    /// The store's state of the instance when prepareInstance() ran.
    struct Preparation
    {
        uint32_t moduleInstance;              ///< The instance prepared.
        std::size_t instances;                ///< How many instances the store held.
        std::vector<FuncAddr> functions;      ///< Its functions.
        std::size_t globals;                  ///< How many globals it had.
        std::vector<std::vector<Ref>> tables; ///< Its tables' elements.
    };

    std::vector<Event> events;             ///< Every event, in order.
    std::vector<Preparation> preparations; ///< Every preparation, in order.

    [[nodiscard]] ExecutionEngine engine() const noexcept override { return ExecutionEngine::Reference; }

    void prepareInstance(Store& store, uint32_t moduleInstance) noexcept override
    {
        events.push_back(Event::Prepared);
        // An executor asked to prepare an instance the store does not hold records just that.
        if (moduleInstance >= store.moduleInstanceCount())
        {
            preparations.push_back(Preparation { .moduleInstance = moduleInstance,
                                                 .instances = store.moduleInstanceCount(),
                                                 .functions = {},
                                                 .globals = 0,
                                                 .tables = {} });
            return;
        }
        auto const& instance = store.moduleInstance(moduleInstance);
        auto tables = std::vector<std::vector<Ref>> {};
        for (auto const table: instance.tables)
        {
            auto const elements = isoline::runtime::testing::elementsOf(store.table(table));
            tables.emplace_back(elements.begin(), elements.end());
        }
        preparations.push_back(Preparation { .moduleInstance = moduleInstance,
                                             .instances = store.moduleInstanceCount(),
                                             .functions = instance.functions,
                                             .globals = instance.globals.size(),
                                             .tables = std::move(tables) });
    }

    [[nodiscard]] std::expected<void, Abrupt> invoke(Store& /*store*/,
                                                     FuncAddr /*function*/,
                                                     std::span<Value const> const& /*args*/,
                                                     std::span<Value> const& /*results*/) override
    {
        events.push_back(Event::Invoked);
        return {};
    }
};

/// Code of the engine it was made for, holding nothing.
class StubCode final: public isoline::runtime::ModuleCode
{
  public:
    /// @param engine The engine it is code of.
    /// @param contextSlots The imports it takes for context slot accesses.
    explicit StubCode(ExecutionEngine engine, std::vector<ContextSlotImport> contextSlots = {}):
        isoline::runtime::ModuleCode { engine }, _contextSlots { std::move(contextSlots) }
    {
    }

    [[nodiscard]] std::span<ContextSlotImport const> contextSlots() const noexcept override
    {
        return _contextSlots;
    }

  private:
    std::vector<ContextSlotImport> _contextSlots;
};

/// Decodes and validates @p builder's module; fails the test unless it is valid.
std::shared_ptr<ValidatedModule const> moduleOf(ModuleBuilder const& builder,
                                                FeatureSet const& features = FeatureSet::wasm2())
{
    auto validated = ValidatedModule::load(builder.build(), features, isoline::binary::DecodeLimits {});
    REQUIRE(validated.has_value());
    return std::move(*validated);
}

/// The bytes of an active data segment for memory 0 at @p offset.
std::vector<uint8_t> activeData(uint8_t offset, std::vector<uint8_t> const& contents)
{
    auto entry = std::vector<uint8_t> { 0x00, 0x41 };
    auto const offsetBytes = isoline::binary::testing::encodeU32(offset);
    entry.insert(entry.end(), offsetBytes.begin(), offsetBytes.end());
    entry.push_back(0x0B);
    entry.push_back(static_cast<uint8_t>(contents.size()));
    entry.insert(entry.end(), contents.begin(), contents.end());
    return entry;
}

/// The error of @p result, which must have failed.
template <typename T>
InstantiationError errorOf(std::expected<T, InstantiationError> const& result)
{
    REQUIRE_FALSE(result.has_value());
    return result.error();
}

} // namespace

TEST_CASE("Instantiate.keepsTheValidatedModule")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, {});
    auto const validated = moduleOf(builder);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const address = instantiate(store, executor, validated, {});
    REQUIRE(address.has_value());
    auto const& instance = store.moduleInstance(*address);
    CHECK(instance.validated == validated);
    CHECK(instance.module.get() == &validated->module());
}

TEST_CASE("Instantiate.keepsTheCode")
{
    // The instance holds the code it was given, sharing its ownership; without code, it holds none.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, {});
    auto const validated = moduleOf(builder);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = StubExecutor { ExecutionEngine::Interpreter };
    auto const code = std::make_shared<StubCode const>(ExecutionEngine::Interpreter);
    auto const address = instantiate(store, interpreter, validated, code, {});
    REQUIRE(address.has_value());
    CHECK(store.moduleInstance(*address).code.get() == code.get());

    auto reference = StubExecutor {};
    auto const withoutCode = instantiate(store, reference, validated, {});
    REQUIRE(withoutCode.has_value());
    CHECK(store.moduleInstance(*withoutCode).code == nullptr);
}

// The contract tests below end the process at a failed Require, so they are hidden from the
// unit run: tests/CMakeLists.txt runs each in a process of its own and expects the Require's text
// (isoline::runtime::testing::endAtContractViolation()).

TEST_CASE("Contract.Instantiate.codeMustMatchTheExecutor", "[.contract]")
{
    // Code of the interpreter, run by the reference interpreter: a contract violation.
    isoline::runtime::testing::endAtContractViolation();
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, {});
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    std::ignore = instantiate(store,
                              interpreter,
                              moduleOf(builder),
                              std::make_shared<StubCode const>(ExecutionEngine::Interpreter),
                              {});
    FAIL("SURVIVED: instantiate accepted code of another engine");
}

TEST_CASE("Contract.Instantiate.nullCodeNeedsTheReference", "[.contract]")
{
    // No code, for an executor that needs some: a contract violation.
    isoline::runtime::testing::endAtContractViolation();
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, {});
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor { ExecutionEngine::Interpreter };
    std::ignore = instantiate(store, executor, moduleOf(builder), {});
    FAIL("SURVIVED: instantiate ran an engine that needs code without any");
}

TEST_CASE("Contract.Instantiate.referenceCodeIsNull", "[.contract]")
{
    // Code that claims the reference engine, which runs the validated module itself: a contract violation.
    isoline::runtime::testing::endAtContractViolation();
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, {});
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    std::ignore = instantiate(store,
                              interpreter,
                              moduleOf(builder),
                              std::make_shared<StubCode const>(ExecutionEngine::Reference),
                              {});
    FAIL("SURVIVED: instantiate accepted code that claims the reference engine");
}

TEST_CASE("Instantiate.preparesBeforeAnyElementIsWritten")
{
    // The executor prepares the instance once its functions and globals exist and before any table is
    // written: an initialized table's fill, the active segments, the start function. A segment that
    // traps midway leaves the instance in the store, and its function in an imported table, so the
    // instance must already be prepared when any other instance can reach that function.
    auto const nullFunc = nullReference(FuncRef.heap);
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .importTable("m", "t", TableType { .element = FuncRef, .limits = atLeast(2) })
        .function(0, {}, {})
        .function(0, {}, {})
        .table(TableType { .element = FuncRef, .limits = atLeast(1) }, { 0xD2, 0x00 }) // ref.func 0
        .global(GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Var }, i32Const(42));
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const imported = store.addTable(TableType { .element = FuncRef, .limits = atLeast(2) }, nullFunc);
    REQUIRE(imported.has_value());
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Table, .address = *imported } };

    SECTION("a segment that traps midway")
    {
        builder
            .element({ 0x00, 0x41, 0x01, 0x0B, 0x01, 0x01 })        // t[1] = f1
            .element({ 0x00, 0x41, 0x01, 0x0B, 0x02, 0x00, 0x00 }); // t[1..3): one slot too far
        auto executor = PreparingExecutor {};
        auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), imports);
        CHECK(errorOf(result) == InstantiationError { Trap { TrapCode::OutOfBoundsTableAccess } });
        REQUIRE(store.moduleInstanceCount() == 1);
        auto const& instance = store.moduleInstance(0);
        REQUIRE(executor.preparations.size() == 1);
        auto const& prepared = executor.preparations.front();
        CHECK(executor.events == std::vector { PreparingExecutor::Event::Prepared });
        CHECK(prepared.moduleInstance == 0);
        CHECK(prepared.instances == 1);
        CHECK(prepared.functions == instance.functions);
        CHECK(prepared.functions.size() == 2);
        CHECK(prepared.globals == 1);
        // Nothing was written when it prepared; the first segment was written after.
        CHECK(prepared.tables
              == std::vector { std::vector { nullFunc, nullFunc }, std::vector { nullFunc } });
        auto const elements = isoline::runtime::testing::elementsOf(store.table(*imported));
        CHECK(elements[1]
              == Ref { .kind = RefKind::Func, .heap = FuncRef.heap, .address = instance.functions[1] });
        CHECK(isoline::runtime::testing::elementsOf(store.table(instance.tables[1]))[0].kind
              == RefKind::Func);
    }

    SECTION("before the start function")
    {
        builder.start(1);
        auto executor = PreparingExecutor {};
        auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), imports);
        REQUIRE(result.has_value());
        CHECK(executor.events
              == std::vector { PreparingExecutor::Event::Prepared, PreparingExecutor::Event::Invoked });
        REQUIRE(executor.preparations.size() == 1);
        CHECK(executor.preparations.front().moduleInstance == *result);
    }

    SECTION("not when allocation is refused before the instance exists")
    {
        // The embedder refuses the module's memory, which is allocated before the instance is added: no
        // instance is added, and none is prepared.
        builder.memory(atLeast(3));
        auto refusing = ProvidedMemoryAllocator { 2 * PageSize, 0, grantAll };
        auto refused = Store { StoreLimits {}, StoreServices { .allocator = refusing } };
        auto const table = refused.addTable(TableType { .element = FuncRef, .limits = atLeast(2) }, nullFunc);
        REQUIRE(table.has_value());
        auto executor = PreparingExecutor {};
        auto const result =
            instantiate(refused,
                        executor,
                        moduleOf(builder, FeatureSet::wasm3()),
                        std::vector { ExternValue { .kind = ExternKind::Table, .address = *table } });
        CHECK(errorOf(result)
              == InstantiationError {
                  AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Embedder } });
        CHECK(refused.moduleInstanceCount() == 0);
        CHECK(executor.preparations.empty());
        CHECK(executor.events.empty());
    }
}

TEST_CASE("Instantiate.unknownImport")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("m", "f", 0);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const result = instantiate(store, executor, moduleOf(builder), {});
    CHECK(errorOf(result) == InstantiationError { LinkError { LinkErrorCode::UnknownImport, 0 } });
}

TEST_CASE("Instantiate.incompatibleImportType")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("m", "f", 0);
    auto const module = moduleOf(builder);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const incompatible = InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } };

    SECTION("another kind")
    {
        auto const memory = store.addMemory(MemoryType { .limits = atLeast(1) });
        REQUIRE(memory.has_value());
        auto const imports = std::vector { ExternValue { .kind = ExternKind::Memory, .address = *memory } };
        CHECK(errorOf(instantiate(store, executor, module, imports)) == incompatible);
    }
    SECTION("another function type")
    {
        auto const host = store
                              .addHostFunction(FuncType { .params = { isoline::binary::I32 }, .results = {} },
                                               isoline::runtime::makeHostFunction(NoHost))
                              .value();
        auto const imports = std::vector { ExternValue { .kind = ExternKind::Func, .address = host } };
        CHECK(errorOf(instantiate(store, executor, module, imports)) == incompatible);
    }
    SECTION("a tag")
    {
        auto const tag = store.addTag(store.internType(FuncType {})).value();
        auto const imports = std::vector { ExternValue { .kind = ExternKind::Tag, .address = tag } };
        CHECK(errorOf(instantiate(store, executor, module, imports)) == incompatible);
    }
    SECTION("the right function type")
    {
        auto const host =
            store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost)).value();
        auto const imports = std::vector { ExternValue { .kind = ExternKind::Func, .address = host } };
        auto const instance = instantiate(store, executor, module, imports);
        REQUIRE(instance.has_value());
        CHECK(store.moduleInstance(*instance).functions == std::vector<FuncAddr> { host });
    }
}

TEST_CASE("Instantiate.memoryLimitsSubtyping")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const incompatible = InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } };
    auto const importing = [](Limits const& limits) {
        auto builder = ModuleBuilder {};
        builder.importMemory("m", "mem", limits);
        return moduleOf(builder);
    };
    auto const provided = [&](Limits const& limits) {
        auto const memory = store.addMemory(MemoryType { .limits = limits });
        REQUIRE(memory.has_value());
        return std::vector { ExternValue { .kind = ExternKind::Memory, .address = *memory } };
    };

    CHECK(errorOf(instantiate(store, executor, importing(atLeast(2)), provided(atLeast(1)))) == incompatible);
    CHECK(instantiate(store, executor, importing(atLeast(2)), provided(atLeast(3))).has_value());
    // A required maximum needs a maximum no larger.
    CHECK(errorOf(instantiate(store, executor, importing(between(1, 3)), provided(atLeast(1))))
          == incompatible);
    CHECK(errorOf(instantiate(store, executor, importing(between(1, 3)), provided(between(1, 4))))
          == incompatible);
    CHECK(instantiate(store, executor, importing(between(1, 3)), provided(between(2, 3))).has_value());

    SECTION("the current size counts, not the allocated minimum")
    {
        auto const imports = provided(atLeast(1));
        REQUIRE(store.growMemory(imports.front().address, 1) == 1U);
        CHECK(instantiate(store, executor, importing(atLeast(2)), imports).has_value());
    }
}

TEST_CASE("Instantiate.unsharedImportRefusesASharedMemory")
{
    // A module importing an unshared memory, given a shared one of the same store: refused by the link, which
    // reads the shared memory's size without its bytes (a shared memory has no span; bytes() would end the
    // process).
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto builder = ModuleBuilder {};
    builder.importMemory("m", "mem", atLeast(1));
    auto const module = moduleOf(builder);
    auto const shared =
        store.addMemory(MemoryType { .limits = between(1, 2), .sharing = isoline::binary::Sharing::Shared });
    REQUIRE(shared.has_value());
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Memory, .address = *shared } };
    CHECK(errorOf(instantiate(store, executor, module, imports))
          == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } });
}

TEST_CASE("Instantiate.tableAndGlobalImports")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto builder = ModuleBuilder {};
    builder.importTable("m", "t", TableType { .element = FuncRef, .limits = atLeast(2) })
        .importGlobal("m", "g", GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Var });
    auto const module = moduleOf(builder);

    auto const table = store.addTable(TableType { .element = FuncRef, .limits = atLeast(2) }, Ref {});
    REQUIRE(table.has_value());
    auto const tableValue = ExternValue { .kind = ExternKind::Table, .address = *table };
    auto const constGlobal = store.addGlobal(GlobalType { .type = isoline::binary::I32 }, I32 {});
    auto const varGlobal =
        store.addGlobal(GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Var }, I32 {});

    auto const withGlobal = [&](uint32_t global) {
        return std::vector { tableValue, ExternValue { .kind = ExternKind::Global, .address = global } };
    };
    CHECK(errorOf(instantiate(store, executor, module, withGlobal(constGlobal)))
          == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 1 } });
    auto const instance = instantiate(store, executor, module, withGlobal(varGlobal));
    REQUIRE(instance.has_value());
    CHECK(store.moduleInstance(*instance).tables == std::vector { *table });
    CHECK(store.moduleInstance(*instance).globals == std::vector { varGlobal });
}

TEST_CASE("Instantiate.grownTableMatchesBySize")
{
    // A table matches an import by its current size, as a memory does, not by its allocated minimum.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto builder = ModuleBuilder {};
    builder.importTable("m", "t", TableType { .element = FuncRef, .limits = atLeast(2) });
    auto const module = moduleOf(builder);
    auto const table = store.addTable(TableType { .element = FuncRef, .limits = atLeast(1) }, Ref {});
    REQUIRE(table.has_value());
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Table, .address = *table } };
    CHECK(errorOf(instantiate(store, executor, module, imports))
          == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } });
    REQUIRE(store.growTable(*table, 1, Ref {}) == 1U);
    CHECK(instantiate(store, executor, module, imports).has_value());
}

TEST_CASE("Instantiate.importSubtyping")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const incompatible = InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } };
    auto const importingTable = [](Limits const& limits) {
        auto builder = ModuleBuilder {};
        builder.importTable("m", "t", TableType { .element = FuncRef, .limits = limits });
        return moduleOf(builder);
    };
    auto const providedTable = [&](TableType const& type) {
        auto const table =
            store.addTable(type, Ref { .kind = RefKind::Null, .heap = type.element.heap, .address = 0 });
        REQUIRE(table.has_value());
        return std::vector { ExternValue { .kind = ExternKind::Table, .address = *table } };
    };

    SECTION("a table's element type")
    {
        auto const imports =
            providedTable(TableType { .element = isoline::binary::ExternRef, .limits = atLeast(1) });
        CHECK(errorOf(instantiate(store, executor, importingTable(atLeast(1)), imports)) == incompatible);
    }
    SECTION("a table's current size below the required minimum")
    {
        auto const imports = providedTable(TableType { .element = FuncRef, .limits = atLeast(1) });
        CHECK(errorOf(instantiate(store, executor, importingTable(atLeast(2)), imports)) == incompatible);
    }
    SECTION("a table without the required maximum")
    {
        auto const imports = providedTable(TableType { .element = FuncRef, .limits = atLeast(1) });
        CHECK(errorOf(instantiate(store, executor, importingTable(between(1, 3)), imports)) == incompatible);
    }
    SECTION("a table whose maximum exceeds the required one")
    {
        auto const imports = providedTable(TableType { .element = FuncRef, .limits = between(1, 4) });
        CHECK(errorOf(instantiate(store, executor, importingTable(between(1, 3)), imports)) == incompatible);
    }
    SECTION("a matching table")
    {
        auto const imports = providedTable(TableType { .element = FuncRef, .limits = between(2, 3) });
        CHECK(instantiate(store, executor, importingTable(between(1, 3)), imports).has_value());
    }
    SECTION("a global's value type")
    {
        auto builder = ModuleBuilder {};
        builder.importGlobal("m", "g", GlobalType { .type = isoline::binary::I32 });
        auto const global =
            store.addGlobal(GlobalType { .type = isoline::binary::I64 }, isoline::runtime::I64 {});
        auto const imports = std::vector { ExternValue { .kind = ExternKind::Global, .address = global } };
        CHECK(errorOf(instantiate(store, executor, moduleOf(builder), imports)) == incompatible);
    }
    SECTION("a memory's address type")
    {
        // P1 decodes no memory64 import, but a host can hand in a 64-bit memory.
        auto builder = ModuleBuilder {};
        builder.importMemory("m", "mem", atLeast(1));
        auto const memory = store.addMemory(MemoryType {
            .limits = Limits { .min = 1, .max = std::nullopt, .addressType = AddressType::I64 } });
        REQUIRE(memory.has_value());
        auto const imports = std::vector { ExternValue { .kind = ExternKind::Memory, .address = *memory } };
        CHECK(errorOf(instantiate(store, executor, moduleOf(builder), imports)) == incompatible);
    }
}

TEST_CASE("Instantiate.dataSegmentOutOfBounds")
{
    // The second segment writes two bytes at 65535 of a one-page memory; its offset is encoded by
    // hand, as the signed LEB128 0xFF 0xFF 0x03.
    auto builder = ModuleBuilder {};
    builder.memory(atLeast(1))
        .data(activeData(0, { 0xAA, 0xBB }))
        .data({ 0x00, 0x41, 0xFF, 0xFF, 0x03, 0x0B, 0x02, 0x01, 0x02 });
    auto const module = moduleOf(builder);
    REQUIRE(module->module().data[1].offset.front().c == 65'535);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const result = instantiate(store, executor, module, {});
    CHECK(errorOf(result) == InstantiationError { Trap { TrapCode::OutOfBoundsMemoryAccess } });
    // The instance stays in the store, and the segment before the faulty one is written.
    auto const& memory = store.memory(0);
    REQUIRE(memory.bytes().size() == PageSize);
    CHECK(memory.bytes()[0] == std::byte { 0xAA });
    CHECK(memory.bytes()[1] == std::byte { 0xBB });
    CHECK(memory.bytes()[65'535] == std::byte { 0x00 });
    CHECK(store.moduleInstance(0).data[0] == std::nullopt);
}

TEST_CASE("Instantiate.tableSegmentOutOfBounds")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .function(0, {}, {})
        .table(TableType { .element = FuncRef, .limits = atLeast(2) })
        .element({ 0x00, 0x41, 0x01, 0x0B, 0x01, 0x00 })        // table[1] = f0
        .element({ 0x00, 0x41, 0x01, 0x0B, 0x02, 0x00, 0x00 }); // table[1..3): one slot too far
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const result = instantiate(store, executor, moduleOf(builder), {});
    CHECK(errorOf(result) == InstantiationError { Trap { TrapCode::OutOfBoundsTableAccess } });
    auto const elements = isoline::runtime::testing::elementsOf(store.table(0));
    REQUIRE(elements.size() == 2);
    CHECK(elements[0].kind == RefKind::Null);
    CHECK(elements[1] == Ref { .kind = RefKind::Func, .heap = FuncRef.heap, .address = 0 });
}

TEST_CASE("Instantiate.segmentsDropped")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .function(0, {}, {})
        .table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .memory(atLeast(1))
        .element({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0x00 }) // active
        .element({ 0x01, 0x00, 0x01, 0x00 })             // passive
        .element({ 0x03, 0x00, 0x01, 0x00 })             // declarative
        .data(activeData(3, { 0x11 }))
        .data({ 0x01, 0x02, 0x22, 0x33 }); // passive
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const result = instantiate(store, executor, moduleOf(builder), {});
    REQUIRE(result.has_value());
    auto const& instance = store.moduleInstance(*result);
    REQUIRE(instance.elements.size() == 3);
    CHECK(instance.elements[0] == std::nullopt);
    REQUIRE(instance.elements[1].has_value());
    CHECK(*instance.elements[1]
          == std::vector { Ref { .kind = RefKind::Func, .heap = FuncRef.heap, .address = 0 } });
    CHECK(instance.elements[2] == std::nullopt);
    REQUIRE(instance.data.size() == 2);
    CHECK(instance.data[0] == std::nullopt);
    REQUIRE(instance.data[1].has_value());
    CHECK(instance.data[1]->size() == 2);
    CHECK(store.memory(instance.memories[0]).bytes()[3] == std::byte { 0x11 });
    CHECK(isoline::runtime::testing::elementsOf(store.table(instance.tables[0]))[0].kind == RefKind::Func);
}

TEST_CASE("Instantiate.constantExpressionsReadEarlierGlobals")
{
    // With GC a global's initializer reads the globals defined before it, and a segment's offset any of
    // them: instantiation evaluates the globals in order, then the segments.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .function(0, {}, {})
        .table(TableType { .element = FuncRef, .limits = atLeast(4) })
        .memory(atLeast(1))
        .global(GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Const }, i32Const(2))
        // global.get 0, i32.const 1, i32.add: 3.
        .global(GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Const },
                { 0x23, 0x00, 0x41, 0x01, 0x6A })
        .element({ 0x00, 0x23, 0x01, 0x0B, 0x01, 0x00 }) // function 0 at global 1
        .data({ 0x00, 0x23, 0x00, 0x0B, 0x01, 0x5A });   // 0x5A at global 0
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
    REQUIRE(result.has_value());
    auto const& instance = store.moduleInstance(*result);
    CHECK(store.global(instance.globals[1]).value() == Value { I32 { .bits = 3 } });
    auto const elements = isoline::runtime::testing::elementsOf(store.table(instance.tables[0]));
    CHECK(elements[2].kind == RefKind::Null);
    CHECK(elements[3]
          == Ref { .kind = RefKind::Func, .heap = FuncRef.heap, .address = instance.functions[0] });
    auto const bytes = store.memory(instance.memories[0]).bytes();
    CHECK(bytes[1] == std::byte { 0x00 });
    CHECK(bytes[2] == std::byte { 0x5A });
    CHECK(bytes[3] == std::byte { 0x00 });
}

TEST_CASE("Instantiate.globalsAndStart")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .function(0, {}, {})
        .function(0, {}, {})
        .global(GlobalType { .type = isoline::binary::I32, .mutability = Mutability::Var }, i32Const(42))
        .start(1);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const result = instantiate(store, executor, moduleOf(builder), {});
    REQUIRE(result.has_value());
    auto const& instance = store.moduleInstance(*result);
    REQUIRE(instance.globals.size() == 1);
    CHECK(store.global(instance.globals[0]).value() == Value { I32 { .bits = 42 } });
    CHECK(executor.invoked == std::vector { instance.functions[1] });
    auto const& started = store.function(instance.functions[1]);
    CHECK_FALSE(started.isHost());
    CHECK(started.moduleInstance == *result);
    CHECK(started.codeIndex == 1);
}

TEST_CASE("Instantiate.memoryAllocationRefused")
{
    auto builder = ModuleBuilder {};
    builder.memory(atLeast(3));
    auto allocator = ProvidedMemoryAllocator { 2 * PageSize, 0, grantAll };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    CHECK(errorOf(instantiate(store, executor, moduleOf(builder), {}))
          == InstantiationError {
              AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Embedder } });
    CHECK(store.memoryCount() == 0);
}

TEST_CASE("Instantiate.sharedMaximumLeavesTheLaterMemories")
{
    // A shared memory's maximum is clamped to the budget the instance's later memories leave it (D4), so an
    // instance whose demand fits is not refused at a later memory, whatever the order of its memories.
    auto const shared =
        MemoryType { .limits = between(1, 65'536), .sharing = isoline::binary::Sharing::Shared };
    auto const unshared = MemoryType { .limits = atLeast(2) };
    auto limits = StoreLimits {};
    limits.maxMemoryBytes = 16 * PageSize;
    auto executor = StubExecutor {};
    for (auto const sharedFirst: { true, false })
    {
        auto allocator = HeapMemoryAllocator {};
        auto store = Store { limits, StoreServices { .allocator = allocator } };
        auto builder = ModuleBuilder {};
        builder.memory(sharedFirst ? shared : unshared).memory(sharedFirst ? unshared : shared);
        // Loaded as an engine that runs threads loads it: UnrunnableProposals would refuse its shared memory.
        auto const module = ValidatedModule::load(builder.build(),
                                                  FeatureSet::all(),
                                                  isoline::binary::DecodeLimits {},
                                                  isoline::validate::BodyOrder::InSectionOrder,
                                                  FeatureSet::none());
        REQUIRE(module.has_value());
        auto const instance = instantiate(store, executor, *module, {});
        REQUIRE(instance.has_value());
        CHECK(store.used(Limit::MemoryBytes) == 16 * PageSize);
        auto const sharedAddress = store.moduleInstance(*instance).memories[sharedFirst ? 0 : 1];
        CHECK(store.memory(sharedAddress).shared()->effectiveMaximumPages() == 14);
    }
}

TEST_CASE("Instantiate.tableAllocationRefused", "[memory]")
{
    // A table of 64-bit addresses at the most slots a byte count can express, more than a vector can
    // hold (at most 2^63 bytes), in a store whose budget does not stop it first: the host has no
    // memory for it.
    auto builder = ModuleBuilder {};
    builder.table(TableType { .element = FuncRef,
                              .limits = Limits { .min = std::numeric_limits<uint64_t>::max() / sizeof(Ref),
                                                 .max = std::nullopt,
                                                 .addressType = AddressType::I64 } });
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxTableElements = std::numeric_limits<uint64_t>::max() },
                         StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    CHECK(errorOf(instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {}))
          == InstantiationError {
              AllocationFailure { .kind = ExternKind::Table, .reason = Refusal::HostMemory } });

    // The failed instantiation registered no instance: the next one takes the first address.
    auto const next = instantiate(store, executor, moduleOf(ModuleBuilder {}), {});
    REQUIRE(next.has_value());
    CHECK(*next == 0);
}

TEST_CASE("Instantiate.memoryGrowToFourGiB", "[memory]")
{
    // The embedder holds a single page, and records each size it is asked about.
    auto asked = std::vector<uint64_t> {};
    auto allocator = ProvidedMemoryAllocator { PageSize, 0, [&](uint64_t bytes) {
                                                  asked.push_back(bytes);
                                                  return GrowDecision::Grant;
                                              } };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const memory = store.addMemory(MemoryType { .limits = atLeast(1) });
    REQUIRE(memory.has_value());

    // Growing to exactly 65536 pages, the reach of a 32-bit address and the store's default limit, asks
    // the embedder for 4 GiB.
    CHECK(store.growMemory(*memory, 65'535) == std::unexpected { Refusal::Embedder });
    CHECK(asked == std::vector { 65'536 * PageSize });

    // One page further is beyond the reach, and refused without asking.
    CHECK(store.growMemory(*memory, 65'536) == std::unexpected { Refusal::TypeMaximum });
    CHECK(asked.size() == 1);
}

TEST_CASE("Instantiate.memoryGrowFailureReturnsMinusOne", "[memory]")
{
    auto allocator = ProvidedMemoryAllocator { 2 * PageSize, 0, grantAll };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const memory = store.addMemory(MemoryType { .limits = atLeast(1) });
    REQUIRE(memory.has_value());

    CHECK(store.growMemory(*memory, 5) == std::unexpected { Refusal::Embedder });
    CHECK(store.memory(*memory).bytes().size() == PageSize);
    CHECK(store.growMemory(*memory, 0) == 1U);
    CHECK(store.growMemory(*memory, 1) == 1U);
    CHECK(store.memory(*memory).bytes().size() == 2 * PageSize);
    CHECK(store.growMemory(*memory, 1) == std::unexpected { Refusal::Embedder });

    SECTION("above the maximum")
    {
        auto heap = HeapMemoryAllocator {};
        auto bounded = Store { StoreLimits {}, StoreServices { .allocator = heap } };
        auto const address = bounded.addMemory(MemoryType { .limits = between(1, 2) });
        REQUIRE(address.has_value());
        CHECK(bounded.growMemory(*address, 2) == std::unexpected { Refusal::TypeMaximum });
        CHECK(bounded.growMemory(*address, 1) == 1U);
        CHECK(bounded.growMemory(*address, std::numeric_limits<uint64_t>::max())
              == std::unexpected { Refusal::TypeMaximum });
    }
    SECTION("beyond what a vector can hold")
    {
        auto heap = HeapMemoryAllocator {};
        auto huge = Store { StoreLimits { .maxMemoryBytes = std::numeric_limits<uint64_t>::max() },
                            StoreServices { .allocator = heap } };
        auto const address = huge.addMemory(MemoryType {
            .limits = Limits { .min = 0, .max = std::nullopt, .addressType = AddressType::I64 } });
        REQUIRE(address.has_value());
        CHECK(huge.growMemory(*address, (uint64_t { 1 } << 47) + 1)
              == std::unexpected { Refusal::HostMemory });
        CHECK(huge.memory(*address).bytes().empty());
    }
}

TEST_CASE("Instantiate.tableGrow")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto const table = store.addTable(TableType { .element = FuncRef, .limits = between(1, 3) }, Ref {});
    REQUIRE(table.has_value());
    auto const init = Ref { .kind = RefKind::Func, .heap = FuncRef.heap, .address = 7 };
    CHECK(store.growTable(*table, 3, init) == std::unexpected { Refusal::TypeMaximum });
    CHECK(store.growTable(*table, 2, init) == 1U);
    auto const elements = isoline::runtime::testing::elementsOf(store.table(*table));
    REQUIRE(elements.size() == 3);
    CHECK(elements[0].kind == RefKind::Null);
    CHECK(elements[2] == init);
}

TEST_CASE("Instantiate.exportsResolve")
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .importFunction("m", "f", 0)
        .function(0, {}, {})
        .memory(atLeast(1))
        .exportFunction("imported", 0)
        .exportFunction("defined", 1)
        .exportEntity("mem", ExternKind::Memory, 0);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const host = store.addHostFunction(FuncType {}, isoline::runtime::makeHostFunction(NoHost)).value();
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Func, .address = host } };
    auto const result = instantiate(store, executor, moduleOf(builder), imports);
    REQUIRE(result.has_value());
    auto const& instance = store.moduleInstance(*result);
    REQUIRE(instance.exports.size() == 3);
    CHECK(instance.exports[0].first == "imported");
    CHECK(instance.exports[0].second == ExternValue { .kind = ExternKind::Func, .address = host });
    CHECK(instance.exports[1].first == "defined");
    CHECK(instance.exports[1].second
          == ExternValue { .kind = ExternKind::Func, .address = instance.functions[1] });
    CHECK(instance.exports[2].second
          == ExternValue { .kind = ExternKind::Memory, .address = instance.memories[0] });
}

TEST_CASE("Instantiate.tagImports")
{
    // A tag import matches a tag of its type exactly, and binds to that very tag.
    auto const features = FeatureSet::wasm3();
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { isoline::binary::I32 }, .results = {} })
        .importTag("m", "t", 0)
        .tag(0)
        .exportEntity("imported", ExternKind::Tag, 0)
        .exportEntity("defined", ExternKind::Tag, 1);
    auto const module = moduleOf(builder, features);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};

    auto const other =
        store.addTag(store.internType(FuncType { .params = { isoline::binary::F32 }, .results = {} }))
            .value();
    auto const otherImports = std::vector { ExternValue { .kind = ExternKind::Tag, .address = other } };
    CHECK(errorOf(instantiate(store, executor, module, otherImports))
          == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } });
    auto const function = store
                              .addHostFunction(FuncType { .params = { isoline::binary::I32 }, .results = {} },
                                               isoline::runtime::makeHostFunction(NoHost))
                              .value();
    auto const functionImports =
        std::vector { ExternValue { .kind = ExternKind::Func, .address = function } };
    CHECK(errorOf(instantiate(store, executor, module, functionImports))
          == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } });

    auto const tag =
        store.addTag(store.internType(FuncType { .params = { isoline::binary::I32 }, .results = {} }))
            .value();
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Tag, .address = tag } };
    auto const first = instantiate(store, executor, module, imports);
    REQUIRE(first.has_value());
    auto const& instance = store.moduleInstance(*first);
    REQUIRE(instance.tags.size() == 2);
    CHECK(instance.tags[0] == tag);
    CHECK(instance.tags[1] != tag);
    CHECK(store.tag(instance.tags[1]).typeId == store.tag(tag).typeId);
    CHECK(instance.exports.at(0).second == ExternValue { .kind = ExternKind::Tag, .address = tag });
    CHECK(instance.exports.at(1).second
          == ExternValue { .kind = ExternKind::Tag, .address = instance.tags[1] });
    // A second instance defines a tag of its own: tags are not shared by type.
    auto const second = instantiate(store, executor, module, imports);
    REQUIRE(second.has_value());
    CHECK(store.moduleInstance(*second).tags[0] == tag);
    CHECK(store.moduleInstance(*second).tags[1] != store.moduleInstance(*first).tags[1]);
}

namespace
{

/// Ends every invocation with an uncaught exception.
class ThrowingExecutor final: public isoline::runtime::ICodeExecutor
{
  public:
    [[nodiscard]] ExecutionEngine engine() const noexcept override { return ExecutionEngine::Reference; }

    [[nodiscard]] std::expected<void, Abrupt> invoke(Store& /*store*/,
                                                     FuncAddr /*function*/,
                                                     std::span<Value const> const& /*args*/,
                                                     std::span<Value> const& /*results*/) override
    {
        return std::unexpected { Abrupt { Thrown { .exception = 3 } } };
    }
};

} // namespace

TEST_CASE("Instantiate.startThrows")
{
    // A start function's uncaught exception fails instantiation; the instance stays, as after a trap.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).function(0, {}, {}).start(0);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = ThrowingExecutor {};
    CHECK(errorOf(instantiate(store, executor, moduleOf(builder), {}))
          == InstantiationError { Thrown { .exception = 3 } });
}

TEST_CASE("Instantiate.i64DataOffset")
{
    // A memory of i64 addresses (memory64): its data segment's offset is an i64.
    auto builder = ModuleBuilder {};
    builder.memory(Limits { .min = 1, .max = std::nullopt, .addressType = AddressType::I64 })
        .data({ 0x00, 0x42, 0x05, 0x0B, 0x01, 0x2A }); // (data (i64.const 5) "\2A")
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
    REQUIRE(result.has_value());
    auto const& memory = store.memory(store.moduleInstance(*result).memories[0]);
    CHECK(memory.bytes()[5] == std::byte { 0x2A });
    CHECK(memory.bytes()[3] == std::byte { 0 });
}

TEST_CASE("Value.defaults")
{
    auto const defaultValue = [](isoline::binary::ValueType const& type) {
        return isoline::runtime::defaultValue(
            type, [](uint32_t) noexcept { return isoline::binary::CompositeKind::Func; });
    };
    CHECK(defaultValue(isoline::binary::I32) == Value { I32 {} });
    CHECK(defaultValue(isoline::binary::F64) == Value { isoline::runtime::F64 {} });
    CHECK(defaultValue(isoline::binary::V128) == Value { isoline::runtime::V128 {} });
    CHECK(isoline::runtime::V128 { .lanes = { 1, 2 } } != isoline::runtime::V128 { .lanes = { 1, 3 } });
    // A reference's default is the null of its hierarchy, stored as the bottom.
    CHECK(defaultValue(isoline::binary::ExternRef)
          == Value { Ref { .kind = RefKind::Null,
                           .heap = { .kind = isoline::binary::AbstractHeapType::NoExtern },
                           .address = 0 } });
}

TEST_CASE("Trap.specMessages")
{
    using isoline::runtime::specMessage;
    CHECK(specMessage(TrapCode::Unreachable) == std::string_view { "unreachable" });
    CHECK(specMessage(TrapCode::OutOfBoundsMemoryAccess)
          == std::string_view { "out of bounds memory access" });
    CHECK(specMessage(TrapCode::HostTrap) == std::string_view { "host trap" });
    CHECK(specMessage(TrapCode::NullFunctionReference) == std::string_view { "null function reference" });
    CHECK(specMessage(TrapCode::NullReference) == std::string_view { "null reference" });
    CHECK(specMessage(TrapCode::Interrupted) == std::string_view { "interrupted" });
    CHECK(specMessage(TrapCode::StepLimitExceeded) == std::string_view { "step limit exceeded" });
}

TEST_CASE("Instantiate.specMessages")
{
    using isoline::runtime::LinkErrorCode;
    using isoline::runtime::specMessage;
    CHECK(specMessage(LinkErrorCode::UnknownImport) == "unknown import");
    CHECK(specMessage(LinkErrorCode::IncompatibleImportType) == "incompatible import type");
    CHECK(specMessage(LinkErrorCode::ContextSlotMismatch) == "context slot import bound to another function");
    CHECK(specMessage(AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::HostMemory })
          == "out of memory");
}

TEST_CASE("Instantiate.pageSizeMustMatch")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const bytePages = MemoryType { .limits = atLeast(0), .pageSizeLog2 = 0 };
    auto const importing = [](MemoryType const& type) {
        auto builder = ModuleBuilder {};
        builder.importMemory("m", "mem", type);
        return moduleOf(builder, FeatureSet::all());
    };
    auto const provided = [&](MemoryType const& type) {
        auto const memory = store.addMemory(type);
        REQUIRE(memory.has_value());
        return std::vector { ExternValue { .kind = ExternKind::Memory, .address = *memory } };
    };
    auto const incompatible = InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } };
    // A 64 KiB-page memory where 1-byte pages are declared, and the other way round.
    CHECK(errorOf(instantiate(
              store, executor, importing(bytePages), provided(MemoryType { .limits = atLeast(0) })))
          == incompatible);
    CHECK(errorOf(instantiate(
              store, executor, importing(MemoryType { .limits = atLeast(0) }), provided(bytePages)))
          == incompatible);
    CHECK(instantiate(store, executor, importing(bytePages), provided(bytePages)).has_value());
    // Sizes compare in the memory's own pages: 70000 bytes are 70000 pages, more than 2^16.
    auto const large = MemoryType { .limits = atLeast(70'000), .pageSizeLog2 = 0 };
    CHECK(instantiate(store, executor, importing(large), provided(large)).has_value());
}

TEST_CASE("Instantiate.memory64", "[memory]")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const at64 = [](uint64_t min) {
        return Limits { .min = min, .max = std::nullopt, .addressType = AddressType::I64 };
    };
    SECTION("an import matches by address type")
    {
        auto builder = ModuleBuilder {};
        builder.importMemory("m", "mem", at64(1));
        auto const module = moduleOf(builder, FeatureSet::wasm3());
        auto const memory64 = store.addMemory(MemoryType { .limits = at64(1) });
        auto const memory32 = store.addMemory(MemoryType { .limits = atLeast(1) });
        REQUIRE(memory64.has_value());
        REQUIRE(memory32.has_value());
        auto const of = [](auto address) {
            return std::vector { ExternValue { .kind = ExternKind::Memory, .address = address } };
        };
        CHECK(instantiate(store, executor, module, of(*memory64)).has_value());
        CHECK(errorOf(instantiate(store, executor, module, of(*memory32)))
              == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } });
    }
    SECTION("an i64 data offset")
    {
        auto builder = ModuleBuilder {};
        builder.memory(at64(1)).data({ 0x00, 0x42, 0x05, 0x0B, 0x01, 0x2A });
        auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
        REQUIRE(result.has_value());
        CHECK(store.memory(store.moduleInstance(*result).memories[0]).bytes()[5] == std::byte { 0x2A });
    }
    SECTION("an i64 data offset past 2^32")
    {
        auto builder = ModuleBuilder {};
        builder.memory(at64(1)).data({ 0x00, 0x42, 0x80, 0x80, 0x80, 0x80, 0x10, 0x0B, 0x01, 0x2A });
        CHECK(errorOf(instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {}))
              == InstantiationError { Trap { TrapCode::OutOfBoundsMemoryAccess } });
    }
    SECTION("a guest asks for more than the store holds")
    {
        // 2^40 pages is a valid memory64 minimum, and 64 PiB; the store refuses before allocating.
        auto builder = ModuleBuilder {};
        builder.memory(at64(uint64_t { 1 } << 40));
        CHECK(errorOf(instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {}))
              == InstantiationError { LimitExceeded { Limit::MemoryBytes } });
        auto table = ModuleBuilder {};
        table.table(TableType { .element = FuncRef, .limits = at64(uint64_t { 1 } << 62) });
        CHECK(errorOf(instantiate(store, executor, moduleOf(table, FeatureSet::wasm3()), {}))
              == InstantiationError { LimitExceeded { Limit::TableElements } });
    }
    SECTION("a demand past 2^64 saturates")
    {
        // Two memories of 2^48 pages, 2^64 bytes each, and two tables of 2^63 elements: each sum
        // overflows a u64, and is refused rather than wrapped below the budget.
        auto memories = ModuleBuilder {};
        memories.memory(at64(uint64_t { 1 } << 48)).memory(at64(uint64_t { 1 } << 48));
        CHECK(errorOf(instantiate(store, executor, moduleOf(memories, FeatureSet::wasm3()), {}))
              == InstantiationError { LimitExceeded { Limit::MemoryBytes } });
        auto tables = ModuleBuilder {};
        tables.table(TableType { .element = FuncRef, .limits = at64(uint64_t { 1 } << 63) })
            .table(TableType { .element = FuncRef, .limits = at64(uint64_t { 1 } << 63) });
        CHECK(errorOf(instantiate(store, executor, moduleOf(tables, FeatureSet::wasm3()), {}))
              == InstantiationError { LimitExceeded { Limit::TableElements } });
        CHECK(store.memoryCount() == 0);
        CHECK(store.tableCount() == 0);
    }
}

namespace
{

/// The export named @p name of the instance at @p address.
ExternValue exportOf(Store const& store, uint32_t address, std::string_view name)
{
    for (auto const& [exported, value]: store.moduleInstance(address).exports)
        if (exported == name)
            return value;
    FAIL("no export " << name);
    return {};
}

/// (ref null $index) of the module's type @p index.
isoline::binary::ValueType refNullTo(uint32_t index)
{
    return isoline::binary::concreteRef(index, isoline::binary::Nullable::Yes);
}

} // namespace

TEST_CASE("Store.memory64NeedsNoGuardUnderGuardMode", "[memory]")
{
    /// Allocates on the heap, declares a guard behind every memory of i32 addresses and none behind
    /// the others, and records every request.
    class GuardedMemory32Allocator final: public isoline::runtime::IMemoryAllocator
    {
      public:
        explicit GuardedMemory32Allocator(uint64_t guardBytes): _guardBytes { guardBytes } {}

        [[nodiscard]] std::expected<std::unique_ptr<isoline::runtime::ILinearMemory>, Refusal> allocate(
            isoline::runtime::MemoryRequest const& request) noexcept override
        {
            requests.push_back(request);
            auto const guard = request.type.limits.addressType == AddressType::I32 ? _guardBytes : 0;
            return _heap.allocate(request).transform(
                [&](std::unique_ptr<isoline::runtime::ILinearMemory> memory)
                    -> std::unique_ptr<isoline::runtime::ILinearMemory> {
                    return std::make_unique<Guarded>(std::move(memory), guard);
                });
        }

        std::vector<isoline::runtime::MemoryRequest> requests {}; ///< Every request, in order.

      private:
        /// A heap memory that declares @p guard.
        class Guarded final: public isoline::runtime::ILinearMemory
        {
          public:
            Guarded(std::unique_ptr<isoline::runtime::ILinearMemory> memory, uint64_t guard):
                _memory { std::move(memory) }, _guard { guard }
            {
            }

            [[nodiscard]] std::span<std::byte> bytes() noexcept override { return _memory->bytes(); }

            [[nodiscard]] std::span<std::byte const> bytes() const noexcept override
            {
                return std::as_const(*_memory).bytes();
            }

            [[nodiscard]] uint64_t guardBytes() const noexcept override { return _guard; }

            [[nodiscard]] uint64_t tailBytes() const noexcept override { return _memory->tailBytes(); }

            [[nodiscard]] std::expected<void, Refusal> grow(
                isoline::runtime::GrowRequest const& request) noexcept override
            {
                return _memory->grow(request);
            }

          private:
            std::unique_ptr<isoline::runtime::ILinearMemory> _memory;
            uint64_t _guard;
        };

        HeapMemoryAllocator _heap;
        uint64_t _guardBytes;
    };

    // Contour's layout: the memory32 needs its guard; the memory64 is checked explicitly, so it needs
    // none, and its memory has none.
    auto const capped = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 32 } << 20,
                                                         .guardBytes = uint64_t { 32 } << 20 };
    auto allocator = GuardedMemory32Allocator { capped.guardBytes };
    auto store =
        Store { StoreLimits {}, StoreServices { .allocator = allocator, .guardPageLayout = capped } };
    auto executor = StubExecutor {};
    auto builder = ModuleBuilder {};
    builder.memory(between(1, 2)).memory(Limits { .min = 1, .max = 2, .addressType = AddressType::I64 });
    auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
    REQUIRE(result.has_value());
    CHECK(store.moduleInstance(*result).memories.size() == 2);
    REQUIRE(allocator.requests.size() == 2);
    CHECK(allocator.requests[0].requiredGuardBytes == capped.guardBytes);
    CHECK(allocator.requests[0].requiredReachBytes == 0);
    CHECK(allocator.requests[1].requiredGuardBytes == 0);
    CHECK(allocator.requests[1].requiredReachBytes == 0);

    // A memory32 without its guard is still refused in the same module.
    auto unguarded = GuardedMemory32Allocator { capped.guardBytes - 1 };
    auto strict =
        Store { StoreLimits {}, StoreServices { .allocator = unguarded, .guardPageLayout = capped } };
    CHECK(
        errorOf(instantiate(strict, executor, moduleOf(builder, FeatureSet::wasm3()), {}))
        == InstantiationError { AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Guard } });
}

TEST_CASE("Instantiate.importedMemoryMeetsTheGuardLayout")
{
    // A memory handed in to guard-page code must provide the guard its importer's code relies on, as one the
    // instance allocates must: a memory that declared the layout's guard when the store allocated it and one
    // page less since is refused at the import (IncompatibleImportType), and the full guard links.
    class DeclaredGuardAllocator final: public isoline::runtime::IMemoryAllocator
    {
      public:
        explicit DeclaredGuardAllocator(std::shared_ptr<uint64_t const> guard): _guard { std::move(guard) } {}

        [[nodiscard]] std::expected<std::unique_ptr<isoline::runtime::ILinearMemory>, Refusal> allocate(
            isoline::runtime::MemoryRequest const& request) noexcept override
        {
            return _heap.allocate(request).transform(
                [&](std::unique_ptr<isoline::runtime::ILinearMemory> memory)
                    -> std::unique_ptr<isoline::runtime::ILinearMemory> {
                    return std::make_unique<Declared>(std::move(memory), _guard);
                });
        }

      private:
        /// A heap memory declaring whatever guard the test holds now.
        class Declared final: public isoline::runtime::ILinearMemory
        {
          public:
            Declared(std::unique_ptr<isoline::runtime::ILinearMemory> memory,
                     std::shared_ptr<uint64_t const> guard):
                _memory { std::move(memory) }, _guard { std::move(guard) }
            {
            }

            [[nodiscard]] std::span<std::byte> bytes() noexcept override { return _memory->bytes(); }

            [[nodiscard]] std::span<std::byte const> bytes() const noexcept override
            {
                return std::as_const(*_memory).bytes();
            }

            [[nodiscard]] uint64_t guardBytes() const noexcept override { return *_guard; }

            [[nodiscard]] uint64_t tailBytes() const noexcept override { return _memory->tailBytes(); }

            [[nodiscard]] std::expected<void, Refusal> grow(
                isoline::runtime::GrowRequest const& request) noexcept override
            {
                return _memory->grow(request);
            }

          private:
            std::unique_ptr<isoline::runtime::ILinearMemory> _memory;
            std::shared_ptr<uint64_t const> _guard;
        };

        HeapMemoryAllocator _heap;
        std::shared_ptr<uint64_t const> _guard;
    };

    auto const layout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 1 } << 20,
                                                         .guardBytes = uint64_t { 1 } << 16 };
    auto const guard = std::make_shared<uint64_t>(layout.guardBytes);
    auto allocator = DeclaredGuardAllocator { guard };
    auto store =
        Store { StoreLimits {}, StoreServices { .allocator = allocator, .guardPageLayout = layout } };
    auto executor = StubExecutor {};
    auto builder = ModuleBuilder {};
    builder.importMemory("m", "mem", atLeast(1));
    auto const module = moduleOf(builder);
    auto const memory = store.addMemory(MemoryType { .limits = atLeast(1) });
    REQUIRE(memory.has_value());
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Memory, .address = *memory } };
    CHECK(store.providesGuardPageLayout(*memory, MemoryType { .limits = atLeast(1) }));
    CHECK(instantiate(store, executor, module, imports).has_value());
    *guard = layout.guardBytes - 4'096;
    CHECK_FALSE(store.providesGuardPageLayout(*memory, MemoryType { .limits = atLeast(1) }));
    CHECK(errorOf(instantiate(store, executor, module, imports))
          == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } });
    // A memory64 import relies on nothing: any guard links.
    CHECK(store.providesGuardPageLayout(
        *memory,
        MemoryType { .limits = Limits { .min = 1, .max = std::nullopt, .addressType = AddressType::I64 } }));
}

TEST_CASE("Instantiate.typeIdentityAcrossModules")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const identity =
        FuncType { .params = { isoline::binary::I32 }, .results = { isoline::binary::I32 } };

    // A: (func (param i32) (result i32)) at type index 0, exported.
    auto a = ModuleBuilder {};
    a.type(identity).function(0, {}, { 0x20, 0x00 }).exportFunction("f", 0);
    auto const aAddress = instantiate(store, interpreter, moduleOf(a), {});
    REQUIRE(aAddress.has_value());
    auto const f = exportOf(store, *aAddress, "f");

    // B: the same type at index 1, imported, put in a table and called through it.
    auto b = ModuleBuilder {};
    b.type(FuncType {})
        .type(identity)
        .type(FuncType { .params = {}, .results = { isoline::binary::I32 } })
        .importFunction("a", "f", 1)
        .table(TableType { .element = FuncRef, .limits = atLeast(1) })
        .element({ 0x00, 0x41, 0x00, 0x0B, 0x01, 0x00 })
        .function(2, {}, { 0x41, 0x07, 0x41, 0x00, 0x11, 0x01, 0x00 }) // call_indirect (type 1) 7 [0]
        .exportFunction("call", 1);
    auto const bAddress = instantiate(store, interpreter, moduleOf(b), std::vector { f });
    REQUIRE(bAddress.has_value());
    auto const& bInstance = store.moduleInstance(*bAddress);
    // Equal types are one TypeId, whatever their index in each module.
    REQUIRE(bInstance.types.size() == 3);
    CHECK(bInstance.types[1] == store.function(f.address).typeId);
    CHECK(bInstance.types[0] != bInstance.types[1]);
    CHECK(store.type(bInstance.types[1]) == identity);

    auto results = std::vector<Value>(1);
    REQUIRE(isoline::runtime::invokeChecked(
                store, interpreter, exportOf(store, *bAddress, "call").address, {}, results)
                .outcome.has_value());
    CHECK(results[0] == Value { I32 { .bits = 7 } });

    // A type that differs is incompatible, at import as at call_indirect.
    auto c = ModuleBuilder {};
    c.type(FuncType { .params = { isoline::binary::I64 }, .results = { isoline::binary::I32 } })
        .importFunction("a", "f", 0);
    CHECK(errorOf(instantiate(store, interpreter, moduleOf(c), std::vector { f }))
          == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } });
}

TEST_CASE("Instantiate.typesInStoreForm")
{
    // A type naming another names it by its TypeId once interned, so the type (func (param (ref
    // null $t))) of two modules is one, though $t has another index in each.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const wasm3 = FeatureSet::wasm3();
    auto a = ModuleBuilder {};
    a.type(FuncType { .params = { isoline::binary::I32 }, .results = {} })
        .type(FuncType { .params = { refNullTo(0) }, .results = {} });
    auto b = ModuleBuilder {};
    b.type(FuncType {})
        .type(FuncType { .params = { isoline::binary::I32 }, .results = {} })
        .type(FuncType { .params = { refNullTo(1) }, .results = {} });
    auto const aAddress = instantiate(store, executor, moduleOf(a, wasm3), {});
    auto const bAddress = instantiate(store, executor, moduleOf(b, wasm3), {});
    REQUIRE(aAddress.has_value());
    REQUIRE(bAddress.has_value());
    auto const& aTypes = store.moduleInstance(*aAddress).types;
    auto const& bTypes = store.moduleInstance(*bAddress).types;
    CHECK(aTypes[1] == bTypes[2]);
    CHECK(store.type(aTypes[1]).params.at(0) == refNullTo(aTypes[0]));
}

TEST_CASE("Instantiate.tableInitializer")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const nonNullFunc =
        isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                     .nullable = isoline::binary::Nullable::No,
                                     .heap = { .kind = isoline::binary::AbstractHeapType::Func } };
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .function(0, {}, {})
        .function(0, {}, {})
        .table(TableType { .element = nonNullFunc, .limits = atLeast(3) }, { 0xD2, 0x01 })
        .exportFunction("g", 1);
    auto const address = instantiate(store, interpreter, moduleOf(builder, FeatureSet::wasm3()), {});
    REQUIRE(address.has_value());
    auto const& instance = store.moduleInstance(*address);
    auto const elements = isoline::runtime::testing::elementsOf(store.table(instance.tables.at(0)));
    REQUIRE(elements.size() == 3);
    for (auto const& element: elements)
    {
        CHECK(element.kind == RefKind::Func);
        CHECK(element.address == instance.functions[1]);
    }
}

TEST_CASE("Instantiate.importsMatchByStoreTypes")
{
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const wasm3 = FeatureSet::wasm3();
    // The exporter's type 1 is (func); the importers declare it at index 0.
    auto exporter = ModuleBuilder {};
    exporter.type(FuncType { .params = { isoline::binary::I32 }, .results = {} })
        .type(FuncType {})
        .global(GlobalType { .type = refNullTo(1), .mutability = Mutability::Const }, { 0xD0, 0x01 })
        .global(GlobalType { .type = refNullTo(1), .mutability = Mutability::Var }, { 0xD0, 0x01 })
        .table(TableType { .element = refNullTo(1), .limits = atLeast(1) })
        .exportEntity("const", ExternKind::Global, 0)
        .exportEntity("var", ExternKind::Global, 1)
        .exportEntity("table", ExternKind::Table, 0);
    auto const exporterAddress = instantiate(store, interpreter, moduleOf(exporter, wasm3), {});
    REQUIRE(exporterAddress.has_value());

    auto const importing = [&](std::string_view name, auto declare) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        declare(builder);
        auto const result = instantiate(store,
                                        interpreter,
                                        moduleOf(builder, wasm3),
                                        std::vector { exportOf(store, *exporterAddress, name) });
        return result.has_value();
    };
    auto const global = [](isoline::binary::ValueType type, Mutability mutability) {
        return [=](ModuleBuilder& builder) {
            builder.importGlobal("m", "g", GlobalType { .type = type, .mutability = mutability });
        };
    };
    auto const table = [](isoline::binary::ValueType element) {
        return [=](ModuleBuilder& builder) {
            builder.importTable("m", "t", TableType { .element = element, .limits = atLeast(1) });
        };
    };
    // An immutable global by subtyping; a mutable one and a table's elements by equality.
    CHECK(importing("const", global(refNullTo(0), Mutability::Const)));
    CHECK(importing("const", global(FuncRef, Mutability::Const)));
    CHECK_FALSE(importing("const", global(isoline::binary::ExternRef, Mutability::Const)));
    CHECK(importing("var", global(refNullTo(0), Mutability::Var)));
    CHECK_FALSE(importing("var", global(FuncRef, Mutability::Var)));
    CHECK(importing("table", table(refNullTo(0))));
    CHECK_FALSE(importing("table", table(FuncRef)));
}

TEST_CASE("Instantiate.refusesAContextSlotImportBoundOtherwise")
{
    // Code that makes an import's access itself never calls what the import is bound to: any other function
    // would silently not run (#576).
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor { ExecutionEngine::Compiled };
    auto const access = [](ContextSlotDirection direction, ContextSlotWidth width, uint8_t slot) {
        return ContextSlotAccess { .direction = direction, .width = width, .slot = slot };
    };
    auto const builtin = [&](ContextSlotAccess what) {
        auto const address = store.addHostFunction(isoline::runtime::contextSlotType(what),
                                                   isoline::runtime::makeContextSlotFunction(what));
        REQUIRE(address.has_value());
        return ExternValue { .kind = ExternKind::Func, .address = *address };
    };
    using enum ContextSlotDirection;
    using enum ContextSlotWidth;
    auto const getI32 = access(Get, Bits32, 0);
    auto const returnsI32 = isoline::runtime::contextSlotType(getI32);
    auto const ordinary = store.addHostFunction(returnsI32, isoline::runtime::makeHostFunction(NoHost));
    REQUIRE(ordinary.has_value());
    auto exporter = ModuleBuilder {};
    exporter.type(returnsI32).function(0, {}, i32Const(7)).exportEntity("f", ExternKind::Func, 0);
    auto const exporterAddress = instantiate(
        store, executor, moduleOf(exporter), std::make_shared<StubCode>(ExecutionEngine::Compiled), {});
    REQUIRE(exporterAddress.has_value());
    auto const memory = store.addMemory(MemoryType { .limits = atLeast(1) });
    REQUIRE(memory.has_value());
    auto const memoryImport = ExternValue { .kind = ExternKind::Memory, .address = *memory };

    // A memory and an ordinary import come first: the index reported is the import's, not the function's.
    auto importer = ModuleBuilder {};
    importer.type(returnsI32)
        .importMemory("m", "memory", MemoryType { .limits = atLeast(1) })
        .importFunction("m", "ordinary", 0)
        .importFunction("m", "get", 0)
        .memory(MemoryType { .limits = atLeast(1) });
    auto const module = moduleOf(importer, FeatureSet::wasm3());
    auto const code = std::make_shared<StubCode>(
        ExecutionEngine::Compiled, std::vector { ContextSlotImport { .function = 1, .access = getI32 } });
    auto const ordinaryImport = ExternValue { .kind = ExternKind::Func, .address = *ordinary };
    auto const instantiateWith = [&](ExternValue get) {
        return instantiate(store, executor, module, code, std::array { memoryImport, ordinaryImport, get });
    };

    struct Row
    {
        std::string_view name;
        ExternValue bound;
        LinkErrorCode code;
    };
    auto const rows = std::to_array<Row>({
        { "an ordinary host function", ordinaryImport, LinkErrorCode::ContextSlotMismatch },
        { "a module function", exportOf(store, *exporterAddress, "f"), LinkErrorCode::ContextSlotMismatch },
        { "another slot", builtin(access(Get, Bits32, 1)), LinkErrorCode::ContextSlotMismatch },
        { "another width", builtin(access(Get, Bits64, 0)), LinkErrorCode::ContextSlotMismatch },
        { "another direction", builtin(access(Set, Bits32, 0)), LinkErrorCode::ContextSlotMismatch },
        { "no function", memoryImport, LinkErrorCode::IncompatibleImportType },
    });
    auto const right = builtin(getI32);
    auto const instances = store.moduleInstanceCount();
    auto const memories = store.memoryCount();
    auto const functions = store.functionCount();
    auto const types = store.typeCount();
    for (auto const& row: rows)
    {
        CAPTURE(row.name);
        CHECK(instantiateWith(row.bound)
              == std::unexpected { InstantiationError { LinkError { row.code, 2 } } });
        CHECK(store.moduleInstanceCount() == instances);
        CHECK(store.memoryCount() == memories);
        CHECK(store.functionCount() == functions);
        CHECK(store.typeCount() == types);
    }
    CHECK(instantiateWith(right).has_value());
}

TEST_CASE("Instantiate.failedInstantiationInternsNoType")
{
    // A module of many distinct types that cannot link, or cannot allocate: each failed attempt
    // leaves the store's types as they were, so retrying it grows nothing.
    auto const distinctTypes = [](ModuleBuilder& builder) {
        for (auto const count: std::views::iota(std::size_t { 0 }, std::size_t { 50 }))
            builder.type(FuncType { .params = std::vector(count, isoline::binary::I32), .results = {} });
    };
    auto unlinkable = ModuleBuilder {};
    distinctTypes(unlinkable);
    unlinkable.importFunction("m", "f", 3);
    auto unallocatable = ModuleBuilder {};
    distinctTypes(unallocatable);
    unallocatable.memory(atLeast(1));

    // The embedder has no room for a page.
    auto allocator = ProvidedMemoryAllocator { 0, 0, grantAll };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const host = store
                          .addHostFunction(FuncType { .params = { isoline::binary::I64 }, .results = {} },
                                           isoline::runtime::makeHostFunction(NoHost))
                          .value();
    auto const before = store.typeCount();
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Func, .address = host } };
    auto const unlinkableModule = moduleOf(unlinkable, FeatureSet::wasm3());
    auto const unallocatableModule = moduleOf(unallocatable, FeatureSet::wasm3());
    for ([[maybe_unused]] auto const attempt: std::views::iota(0, 3))
    {
        CHECK(errorOf(instantiate(store, executor, unlinkableModule, imports))
              == InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } });
        CHECK(errorOf(instantiate(store, executor, unallocatableModule, {}))
              == InstantiationError {
                  AllocationFailure { .kind = ExternKind::Memory, .reason = Refusal::Embedder } });
        CHECK(store.typeCount() == before);
    }

    // One that succeeds interns its types, each at the TypeId it was resolved to; a type the store
    // had already, (func (param i64)), keeps its id.
    auto linkable = ModuleBuilder {};
    distinctTypes(linkable);
    linkable.type(FuncType { .params = { isoline::binary::I64 }, .results = {} })
        .type(FuncType { .params = { refNullTo(2) }, .results = {} })
        .type(FuncType { .params = { isoline::binary::I32 }, .results = {} })
        .importFunction("m", "f", 50);
    auto const address = instantiate(store, executor, moduleOf(linkable, FeatureSet::wasm3()), imports);
    REQUIRE(address.has_value());
    auto const& types = store.moduleInstance(*address).types;
    CHECK(store.typeCount() == before + 51);
    CHECK(types[50] == store.function(host).typeId);
    for (auto const index: std::views::iota(std::size_t { 0 }, std::size_t { 50 }))
        CHECK(store.type(types[index]).params.size() == index);
    CHECK(types[52] == types[1]); // equal types of one module share their TypeId
    CHECK(store.type(types[51]).params.at(0) == refNullTo(types[2]));
}

TEST_CASE("Instantiate.importOfAnUnheldTypeMatchesNothing")
{
    // An importer's type the store does not hold yet resolves to a TypeId no table or global in the
    // store carries, so a table, a mutable global, or an immutable one of a non-bottom type, whose
    // element or value type names it, matches nothing — and interns nothing.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const wasm3 = FeatureSet::wasm3();
    auto exporter = ModuleBuilder {};
    exporter.type(FuncType {})
        .global(GlobalType { .type = refNullTo(0), .mutability = Mutability::Const }, { 0xD0, 0x00 })
        .global(GlobalType { .type = refNullTo(0), .mutability = Mutability::Var }, { 0xD0, 0x00 })
        .table(TableType { .element = refNullTo(0), .limits = atLeast(1) })
        .exportEntity("const", ExternKind::Global, 0)
        .exportEntity("var", ExternKind::Global, 1)
        .exportEntity("table", ExternKind::Table, 0);
    auto const exporterAddress = instantiate(store, interpreter, moduleOf(exporter, wasm3), {});
    REQUIRE(exporterAddress.has_value());
    auto const before = store.typeCount();

    // The importer's type 0 is one the store has never seen.
    auto const importing = [&](std::string_view name, auto declare) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { isoline::binary::F64, isoline::binary::F32 }, .results = {} });
        declare(builder);
        return errorOf(instantiate(store,
                                   interpreter,
                                   moduleOf(builder, wasm3),
                                   std::vector { exportOf(store, *exporterAddress, name) }));
    };
    auto const incompatible = InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } };
    CHECK(importing("table",
                    [](ModuleBuilder& builder) {
                        builder.importTable(
                            "m", "t", TableType { .element = refNullTo(0), .limits = atLeast(1) });
                    })
          == incompatible);
    CHECK(importing("var",
                    [](ModuleBuilder& builder) {
                        builder.importGlobal(
                            "m", "g", GlobalType { .type = refNullTo(0), .mutability = Mutability::Var });
                    })
          == incompatible);
    CHECK(importing("const",
                    [](ModuleBuilder& builder) {
                        builder.importGlobal(
                            "m", "g", GlobalType { .type = refNullTo(0), .mutability = Mutability::Const });
                    })
          == incompatible);
    CHECK(store.typeCount() == before);
}

TEST_CASE("Instantiate.startHostFailureFailsInstantiation")
{
    // A module whose start function is a host import that fails: instantiation fails with that very
    // failure, and the host sees no caller instance, since no Wasm code called it.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("env", "start", 0).start(0);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const failure = isoline::runtime::HostFailure { .kind = isoline::runtime::HostFailureKind::Embedder,
                                                         .code = 3,
                                                         .mismatch = std::nullopt };
    auto caller = std::optional<uint32_t> { 0 };
    auto const host = store
                          .addHostFunction(FuncType {},
                                           isoline::runtime::makeHostFunction(
                                               [&](isoline::runtime::HostContext& context,
                                                   std::span<Value const>,
                                                   std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                                                   caller = context.callerInstance();
                                                   return std::unexpected { Abrupt { failure } };
                                               }))
                          .value();
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Func, .address = host } };
    CHECK(errorOf(instantiate(store, interpreter, moduleOf(builder), imports))
          == InstantiationError { failure });
    CHECK(caller == std::nullopt);
}

TEST_CASE("Instantiate.isInterruptible", "[threading]")
{
    auto allocator = HeapMemoryAllocator {};
    auto interpreter = isoline::reference::ReferenceInterpreter {};

    SECTION("an interrupt before instantiation instantiates nothing, and the start never runs")
    {
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).importFunction("env", "start", 0).memory(atLeast(1)).start(0);
        auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
        auto started = 0;
        auto const host =
            store
                .addHostFunction(FuncType {},
                                 isoline::runtime::makeHostFunction(
                                     [&](isoline::runtime::HostContext&,
                                         std::span<Value const>,
                                         std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                                         ++started;
                                         return {};
                                     }))
                .value();
        auto const imports = std::vector { ExternValue { .kind = ExternKind::Func, .address = host } };
        store.interrupter()->interrupt();
        CHECK(errorOf(instantiate(store, interpreter, moduleOf(builder), imports))
              == InstantiationError { Trap { TrapCode::Interrupted } });
        CHECK(started == 0);
        CHECK(store.moduleInstanceCount() == 0);
        CHECK(store.memoryCount() == 0);
    }

    SECTION("a start function that spins is stopped from another thread")
    {
        auto builder = ModuleBuilder {};
        // A start that counts 2^24 rounds down: interrupted long before they run out.
        builder.type(FuncType {})
            .function(0,
                      { isoline::binary::I32 },
                      isoline::binary::testing::code(
                          { i32Const(int32_t { 1 } << 24),
                            { 0x21, 0x00 }, // local.set 0
                            isoline::binary::testing::loop(
                                isoline::binary::testing::code({ isoline::binary::testing::localGet(0),
                                                                 i32Const(1),
                                                                 { 0x6B, 0x22, 0x00 }, // i32.sub; local.tee 0
                                                                 isoline::binary::testing::brIf(0) })) }))
            .start(0);
        auto counter = PollCounter { PollTrigger { .site = PollSite::LoopBackEdge, .ordinal = 1 } };
        auto store =
            Store { StoreLimits {}, StoreServices { .allocator = allocator, .pollObserver = &counter } };
        auto watchdog = InterruptWatchdog { counter, store.interrupter() };
        CHECK(errorOf(instantiate(store, interpreter, moduleOf(builder), {}))
              == InstantiationError { Trap { TrapCode::Interrupted } });
        CHECK(watchdog.finish() == TriggerWait::Triggered);
    }
}

TEST_CASE("Instantiate.pollsElementEvaluation")
{
    // A passive segment of 3 x BulkPollElements items polls before each BulkPollElements of them, in
    // either encoding.
    constexpr auto Items = static_cast<uint32_t>(3 * isoline::runtime::BulkPollElements);
    auto const count = isoline::binary::testing::encodeU32(Items);
    auto indices = std::vector<uint8_t> { 0x01, 0x00 };     // passive, funcref, by function index
    auto expressions = std::vector<uint8_t> { 0x05, 0x70 }; // passive, funcref, by expression
    indices.insert(indices.end(), count.begin(), count.end());
    expressions.insert(expressions.end(), count.begin(), count.end());
    for ([[maybe_unused]] auto const item: std::views::iota(uint32_t { 0 }, Items))
    {
        indices.push_back(0x00);                                     // function 0
        expressions.insert(expressions.end(), { 0xD0, 0x70, 0x0B }); // ref.null func; end
    }
    for (auto const& segment: { indices, expressions })
    {
        INFO((segment[0] == 0x01 ? "function indices" : "expressions"));
        auto builder = ModuleBuilder {};
        builder.type(FuncType {}).function(0, {}, {}).element(segment);
        auto allocator = HeapMemoryAllocator {};
        auto counter = PollCounter {};
        auto store =
            Store { StoreLimits {}, StoreServices { .allocator = allocator, .pollObserver = &counter } };
        auto interpreter = isoline::reference::ReferenceInterpreter {};
        REQUIRE(instantiate(store, interpreter, moduleOf(builder), {}).has_value());
        CHECK(counter.count(PollSite::BulkGranule) == 3);
        CHECK(counter.count(PollSite::Instantiation) == 1);

        // Interrupted at the second granule, the evaluation stops there.
        auto interrupting = PollCounter { PollTrigger { .site = PollSite::BulkGranule, .ordinal = 2 } };
        auto interrupted =
            Store { StoreLimits {}, StoreServices { .allocator = allocator, .pollObserver = &interrupting } };
        interrupting.interruptAtTrigger(interrupted.interrupter());
        CHECK(errorOf(instantiate(interrupted, interpreter, moduleOf(builder), {}))
              == InstantiationError { Trap { TrapCode::Interrupted } });
        CHECK(interrupting.pollsAfterTrigger() == 0);
    }
}

TEST_CASE("Instantiate.interruptBeforeStartRunsNoStart")
{
    // Interrupted at the poll before the start function, instantiation ends there: the start, a host
    // import, never runs.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("env", "start", 0).start(0);
    auto allocator = HeapMemoryAllocator {};
    auto counter = PollCounter { PollTrigger { .site = PollSite::Instantiation, .ordinal = 2 } };
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator, .pollObserver = &counter } };
    counter.interruptAtTrigger(store.interrupter());
    auto started = 0;
    auto const host = store
                          .addHostFunction(FuncType {},
                                           isoline::runtime::makeHostFunction(
                                               [&](isoline::runtime::HostContext&,
                                                   std::span<Value const>,
                                                   std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                                                   ++started;
                                                   return {};
                                               }))
                          .value();
    auto const imports = std::vector { ExternValue { .kind = ExternKind::Func, .address = host } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    CHECK(errorOf(instantiate(store, interpreter, moduleOf(builder), imports))
          == InstantiationError { Trap { TrapCode::Interrupted } });
    CHECK(started == 0);
    CHECK(counter.pollsAfterTrigger() == 0);
}

namespace
{

/// The bytes of an active data segment for memory 0 at offset 0, of @p size bytes 0xAB.
std::vector<uint8_t> activeDataOfSize(uint32_t size)
{
    auto data = std::vector<uint8_t> { 0x00 }; // active, memory 0
    auto const offset = i32Const(0);
    data.insert(data.end(), offset.begin(), offset.end());
    data.push_back(0x0B);
    auto const encodedSize = isoline::binary::testing::encodeU32(size);
    data.insert(data.end(), encodedSize.begin(), encodedSize.end());
    data.resize(data.size() + size, 0xAB);
    return data;
}

} // namespace

TEST_CASE("Instantiate.pollsAtEntryBeforeStartAndPerDataGranule")
{
    // A 200'000-byte active data segment is copied in four granules; the start function adds a poll
    // at Instantiation and one at its entry.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).memory(atLeast(4)).function(0, {}, {}).start(0).data(activeDataOfSize(200'000));
    auto allocator = HeapMemoryAllocator {};
    auto counter = PollCounter {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator, .pollObserver = &counter } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    REQUIRE(instantiate(store, interpreter, moduleOf(builder), {}).has_value());
    CHECK(counter.count(PollSite::Instantiation) == 2);
    CHECK(counter.count(PollSite::BulkGranule) == 4);
    CHECK(counter.count(PollSite::FunctionEntry) == 1);
}

TEST_CASE("Instantiate.chargesAFreshStepBudget")
{
    // In a store of 6 steps, a call spends 5 (its entry and 4 back-edges). Instantiation then starts a
    // fresh budget: its entry and 5 data granules take 6 steps and fit; 6 granules take 7 and do not.
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits { .maxSteps = 6 }, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto spender = ModuleBuilder {};
    spender.type(FuncType {})
        .function(
            0,
            { isoline::binary::I32 },
            isoline::binary::testing::code({ i32Const(5),
                                             { 0x21, 0x00 }, // local.set 0
                                             isoline::binary::testing::loop(isoline::binary::testing::code(
                                                 { isoline::binary::testing::localGet(0),
                                                   i32Const(1),
                                                   { 0x6B, 0x22, 0x00 }, // i32.sub; local.tee 0
                                                   isoline::binary::testing::brIf(0) })) }));
    auto const spending = instantiate(store, interpreter, moduleOf(spender), {});
    REQUIRE(spending.has_value());
    auto const function = store.moduleInstance(*spending).functions.at(0);
    REQUIRE(isoline::runtime::invokeChecked(store, interpreter, function, {}, {}).outcome.has_value());
    CHECK(store.used(Limit::Steps) == 5);

    auto const granules = [](uint32_t count) {
        auto builder = ModuleBuilder {};
        builder.memory(atLeast(count))
            .data(activeDataOfSize(static_cast<uint32_t>(count * isoline::runtime::BulkPollBytes)));
        return moduleOf(builder);
    };
    CHECK(instantiate(store, interpreter, granules(5), {}).has_value());
    CHECK(store.used(Limit::Steps) == 6);
    CHECK(errorOf(instantiate(store, interpreter, granules(6), {}))
          == InstantiationError { Trap { TrapCode::StepLimitExceeded } });
}

TEST_CASE("Instantiate.fromAHostFunctionSharesTheCallersBudget")
{
    // Only an outermost instantiation starts a fresh step budget: one a host function makes is nested
    // in the call that reached the host, and charges that call's budget. The call costs its entry and
    // h's entry (2), the nested instantiation its entry and 5 data granules (6), and h's return 1: 9.
    auto builder = ModuleBuilder {};
    builder.memory(atLeast(5))
        .data(activeDataOfSize(static_cast<uint32_t>(5 * isoline::runtime::BulkPollBytes)));
    auto const granules = moduleOf(builder);
    /// What one run saw.
    struct Run
    {
        std::optional<std::expected<uint32_t, InstantiationError>> nested; ///< The host's instantiation.
        std::expected<void, Abrupt> called;                                ///< The call that reached it.
        uint64_t steps = 0;                                                ///< The steps the call took.
    };
    auto const run = [&](uint64_t maxSteps) {
        auto allocator = HeapMemoryAllocator {};
        auto store = Store { StoreLimits { .maxSteps = maxSteps }, StoreServices { .allocator = allocator } };
        auto interpreter = isoline::reference::ReferenceInterpreter {};
        auto result = Run {};
        auto const host =
            store
                .addHostFunction(FuncType {},
                                 isoline::runtime::makeHostFunction(
                                     [&](isoline::runtime::HostContext&,
                                         std::span<Value const>,
                                         std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                                         result.nested = instantiate(store, interpreter, granules, {});
                                         return {};
                                     }))
                .value();
        auto caller = ModuleBuilder {};
        caller.type(FuncType {})
            .importFunction("env", "h", 0)
            .function(0, {}, isoline::binary::testing::call(0));
        auto const imports = std::vector { ExternValue { .kind = ExternKind::Func, .address = host } };
        auto const calling = instantiate(store, interpreter, moduleOf(caller), imports);
        REQUIRE(calling.has_value());
        auto const function = store.moduleInstance(*calling).functions.at(1);
        result.called = isoline::runtime::invokeChecked(store, interpreter, function, {}, {}).outcome;
        result.steps = store.used(Limit::Steps);
        return result;
    };
    // Within 9 steps the nested instantiation fits, and the call took them all.
    auto const fits = run(9);
    REQUIRE(fits.nested.has_value());
    CHECK(fits.nested->has_value());
    CHECK(fits.called.has_value());
    CHECK(fits.steps == 9);
    // 6 steps would fit a fresh budget; the 2 the caller spent leave too few.
    auto const refused = run(6);
    REQUIRE(refused.nested.has_value());
    CHECK(errorOf(*refused.nested) == InstantiationError { Trap { TrapCode::StepLimitExceeded } });
}

TEST_CASE("Instantiate.startRefusalStaysInItsScope")
{
    // The start function's memory.grow past the memory's maximum is refused within instantiation's
    // refusal scope: neither the store's record nor that of the next call, which grows nothing, sees it.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {})
        .memory(between(1, 1))
        .function(
            0,
            {},
            isoline::binary::testing::code(
                { i32Const(1), isoline::binary::testing::memoryGrow(), isoline::binary::testing::drop() }))
        .function(0, {}, {})
        .start(0);
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const address = instantiate(store, interpreter, moduleOf(builder), {});
    REQUIRE(address.has_value());
    CHECK(store.growthRecord() == GrowthRecord {});
    auto const function = store.moduleInstance(*address).functions.at(1);
    auto const call = isoline::runtime::invokeChecked(store, interpreter, function, {}, {});
    CHECK(call.outcome.has_value());
    CHECK(call.refusedGrowth == GrowthRecord {});
    CHECK(store.growthRecord() == GrowthRecord {});
}

TEST_CASE("Instantiate.isOneInvocation")
{
    // Instantiation counts as an invocation: a store that allows none refuses it, and its start
    // function is nested in it.
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("env", "start", 0).start(0);
    auto allocator = HeapMemoryAllocator {};
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto none = Store { StoreLimits { .maxNestedInvocations = 0 }, StoreServices { .allocator = allocator } };
    CHECK(errorOf(instantiate(none, interpreter, moduleOf(builder), {}))
          == InstantiationError { Trap { TrapCode::CallStackExhausted } });

    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto depth = uint64_t { 0 };
    auto const host = store
                          .addHostFunction(FuncType {},
                                           isoline::runtime::makeHostFunction(
                                               [&](isoline::runtime::HostContext& context,
                                                   std::span<Value const>,
                                                   std::span<Value>) noexcept -> std::expected<void, Abrupt> {
                                                   depth = context.store().used(Limit::NestedInvocations);
                                                   return {};
                                               }))
                          .value();
    auto const imports = std::array { ExternValue { .kind = ExternKind::Func, .address = host } };
    REQUIRE(instantiate(store, interpreter, moduleOf(builder), imports).has_value());
    CHECK(depth == 1);
    CHECK(store.used(Limit::NestedInvocations) == 0);
}

TEST_CASE("Instantiate.importsMatchDeclaredSubtypes")
{
    // A function import matches a function whose type is the required one or declared below it, never one
    // above it; an immutable global import matches by subtyping, with a struct type the module adds to the
    // store being in any's hierarchy, before it is interned.
    auto const features = FeatureSet::all();
    auto allocator = HeapMemoryAllocator {};
    auto store = Store { StoreLimits {}, StoreServices { .allocator = allocator } };
    auto executor = StubExecutor {};
    auto const incompatible = InstantiationError { LinkError { LinkErrorCode::IncompatibleImportType, 0 } };
    // Types 0 (sub (func)) and 1 (sub 0 (func)), in every module below.
    auto const withTypes = [] {
        auto builder = ModuleBuilder {};
        builder.typeEntry({ 0x50, 0x00, 0x60, 0x00, 0x00 }).typeEntry({ 0x50, 0x01, 0x00, 0x60, 0x00, 0x00 });
        return builder;
    };
    auto definer = withTypes();
    definer.function(1, {}, {}).function(0, {}, {});
    auto const defined = instantiate(store, executor, moduleOf(definer, features), {});
    REQUIRE(defined.has_value());
    auto const& functions = store.moduleInstance(*defined).functions;
    auto const below = ExternValue { .kind = ExternKind::Func, .address = functions.at(0) };
    auto const above = ExternValue { .kind = ExternKind::Func, .address = functions.at(1) };
    auto importing = [&](uint32_t typeIndex) {
        auto builder = withTypes();
        builder.importFunction("m", "f", typeIndex);
        return moduleOf(builder, features);
    };
    CHECK(instantiate(store, executor, importing(0), std::vector { below }).has_value());
    CHECK(instantiate(store, executor, importing(0), std::vector { above }).has_value());
    CHECK(instantiate(store, executor, importing(1), std::vector { below }).has_value());
    CHECK(errorOf(instantiate(store, executor, importing(1), std::vector { above })) == incompatible);

    // (global (ref null none) (ref.null none)) and (global (ref null nofunc) (ref.null nofunc)).
    auto const nullOf = [](isoline::binary::AbstractHeapType heap) {
        return isoline::binary::ValueType { .kind = isoline::binary::ValueKind::Ref,
                                            .nullable = isoline::binary::Nullable::Yes,
                                            .heap = { .kind = heap } };
    };
    auto globals = ModuleBuilder {};
    globals
        .global(GlobalType { .type = nullOf(isoline::binary::AbstractHeapType::None),
                             .mutability = Mutability::Const },
                { 0xD0, 0x71 })
        .global(GlobalType { .type = nullOf(isoline::binary::AbstractHeapType::NoFunc),
                             .mutability = Mutability::Const },
                { 0xD0, 0x73 });
    auto const globalsInstance = instantiate(store, executor, moduleOf(globals, features), {});
    REQUIRE(globalsInstance.has_value());
    auto const none = ExternValue { .kind = ExternKind::Global,
                                    .address = store.moduleInstance(*globalsInstance).globals.at(0) };
    auto const noFunc = ExternValue { .kind = ExternKind::Global,
                                      .address = store.moduleInstance(*globalsInstance).globals.at(1) };
    // A module whose own new type 0 is (struct (field i64)), importing (global (ref null 0)).
    auto structImporter = ModuleBuilder {};
    structImporter.typeEntry({ 0x5F, 0x01, 0x7E, 0x00 })
        .importGlobal("m",
                      "g",
                      GlobalType { .type = isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes),
                                   .mutability = Mutability::Const });
    auto const types = store.typeCount();
    CHECK(errorOf(instantiate(store, executor, moduleOf(structImporter, features), std::vector { noFunc }))
          == incompatible);
    CHECK(store.typeCount() == types);
    CHECK(instantiate(store, executor, moduleOf(structImporter, features), std::vector { none }).has_value());
    CHECK(store.typeCount() == types + 1);
}

namespace
{

/// What builds a store's collector (StoreServices::collector).
using CollectorFactory = std::unique_ptr<isoline::garbagecollection::ICollector> (*)();

/// Each collector the GC instantiation tests run under: the default copying one, and the stress collector,
/// which collects at every allocation and poisons from-space, so that an unrooted operand reads poison.
struct CollectorCase
{
    std::string_view name;    ///< The section's name.
    CollectorFactory factory; ///< Builds it.
};

/// The default collector and the stress collector (Instantiate.stress.*).
constexpr auto CollectorCases = std::to_array<CollectorCase>({
    { .name = "copying",
      .factory =
          isoline::garbagecollection::CollectorTable[std::to_underlying(
                                                         isoline::garbagecollection::CollectorKind::Copying)]
              .factory },
    { .name = "stress", .factory = isoline::garbagecollection::testing::makeStressCollector },
});

/// Type 0 $i (struct (field i32)); type 1 $o (struct (field (ref null $i)) (field (ref null $i))); type 2 $a
/// (array i32).
ModuleBuilder& withGcTypes(ModuleBuilder& builder)
{
    return builder.typeEntry({ 0x5F, 0x01, 0x7F, 0x00 })
        .typeEntry({ 0x5F, 0x02, 0x63, 0x00, 0x00, 0x63, 0x00, 0x00 })
        .typeEntry({ 0x5E, 0x7F, 0x00 });
}

/// (ref null $t).
ValueType nullableRefTo(uint32_t typeIndex)
{
    return isoline::binary::concreteRef(typeIndex, isoline::binary::Nullable::Yes);
}

/// struct.new $i (i32.const @p value), as constant expression bytes without end.
std::vector<uint8_t> newInner(uint8_t value)
{
    return { 0x41, value, 0xFB, 0x00, 0x00 };
}

/// The i32 field of the $i object @p reference refers to.
uint32_t innerValue(Store const& store, TypeId inner, Ref const& reference)
{
    REQUIRE(reference.kind == RefKind::Struct);
    auto bits = uint32_t {};
    std::memcpy(&bits,
                store.heap().at(reference.address) + store.objectLayouts().layoutOf(inner).fieldOffsets[0],
                sizeof(bits));
    return bits;
}

/// The reference in field @p field of the $o object @p reference refers to.
Ref outerField(Store const& store, TypeId outer, Ref const& reference, std::size_t field)
{
    REQUIRE(reference.kind == RefKind::Struct);
    auto word = uint64_t {};
    std::memcpy(&word,
                store.heap().at(reference.address)
                    + store.objectLayouts().layoutOf(outer).fieldOffsets[field],
                sizeof(word));
    return isoline::runtime::referenceOfWord(word);
}

/// A store whose collector @p factory builds, its GC heap at most @p maxGcHeapBytes.
Store gcStore(HeapMemoryAllocator& allocator,
              CollectorFactory factory,
              uint64_t maxGcHeapBytes = uint64_t { 1 } << 30)
{
    return Store { StoreLimits { .maxGcHeapBytes = maxGcHeapBytes },
                   StoreServices { .allocator = allocator, .collector = factory } };
}

} // namespace

TEST_CASE("Instantiate.globalInitializerAllocates")
{
    // A global's initializer allocates a struct, viewed by any, its field as the initializer wrote it.
    for (auto const& collector: CollectorCases)
    {
        INFO(collector.name);
        auto builder = ModuleBuilder {};
        withGcTypes(builder).global(GlobalType { .type = nullableRefTo(0), .mutability = Mutability::Const },
                                    newInner(7));
        auto allocator = HeapMemoryAllocator {};
        auto store = gcStore(allocator, collector.factory);
        auto executor = StubExecutor {};
        auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
        REQUIRE(result.has_value());
        auto const& instance = store.moduleInstance(*result);
        auto const value = std::get<Ref>(store.global(instance.globals[0]).value());
        CHECK(value.heap.kind == isoline::binary::AbstractHeapType::Any);
        CHECK(innerValue(store, instance.types[0], value) == 7);
    }
}

TEST_CASE("Instantiate.nestedStructNewSurvivesCollection")
{
    // (struct.new $o (struct.new $i 1) (struct.new $i 2)): the second inner allocation collects while the
    // first inner object waits on the operand stack, and so does the outer one while both do. Under the
    // stress collector each moves, and only a rooted stack finds them again.
    for (auto const& collector: CollectorCases)
    {
        INFO(collector.name);
        auto init = newInner(1);
        std::ranges::copy(newInner(2), std::back_inserter(init));
        init.insert(init.end(), { 0xFB, 0x00, 0x01 });
        auto builder = ModuleBuilder {};
        withGcTypes(builder).global(GlobalType { .type = nullableRefTo(1), .mutability = Mutability::Const },
                                    init);
        auto allocator = HeapMemoryAllocator {};
        auto store = gcStore(allocator, collector.factory);
        auto executor = StubExecutor {};
        auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
        REQUIRE(result.has_value());
        auto const& instance = store.moduleInstance(*result);
        auto const outer = std::get<Ref>(store.global(instance.globals[0]).value());
        CHECK(innerValue(store, instance.types[0], outerField(store, instance.types[1], outer, 0)) == 1);
        CHECK(innerValue(store, instance.types[0], outerField(store, instance.types[1], outer, 1)) == 2);
        if (collector.name == "stress")
            CHECK(store.completedCollections() >= 3);
    }
}

TEST_CASE("Instantiate.partialSegmentIsRooted")
{
    // A passive segment of struct.new items: each item's allocation collects while the items before it wait
    // in the partly built segment, which must be a root then.
    constexpr auto Items = uint8_t { 40 };
    for (auto const& collector: CollectorCases)
    {
        INFO(collector.name);
        auto segment = std::vector<uint8_t> { 0x05, 0x63, 0x00, Items };
        for (auto const item: std::views::iota(uint8_t { 0 }, Items))
        {
            std::ranges::copy(newInner(item), std::back_inserter(segment));
            segment.push_back(0x0B);
        }
        auto builder = ModuleBuilder {};
        withGcTypes(builder).element(segment);
        auto allocator = HeapMemoryAllocator {};
        auto store = gcStore(allocator, collector.factory);
        auto executor = StubExecutor {};
        auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
        REQUIRE(result.has_value());
        auto const& instance = store.moduleInstance(*result);
        REQUIRE(instance.elements[0].has_value());
        auto const& refs = *instance.elements[0];
        REQUIRE(refs.size() == Items);
        for (auto const item: std::views::iota(uint8_t { 0 }, Items))
            CHECK(innerValue(store, instance.types[0], refs[item]) == item);
    }
}

TEST_CASE("Instantiate.allocationRefusalIsLimitRefusal")
{
    // An array past what the GC heap may hold is refused as maxGcHeapBytes, at instantiation, not trapped:
    // no guest code ran. So it is wherever a constant expression allocates: a global's initializer, a
    // table's, and an element segment's item.
    // array.new_default $a (i32.const 0x10000): 256 KiB of elements, in a heap of 256 KiB.
    auto const tooLarge = std::vector<uint8_t> { 0x41, 0x80, 0x80, 0x04, 0xFB, 0x07, 0x02 };
    auto segment = std::vector<uint8_t> { 0x05, 0x63, 0x02, 0x01 };
    std::ranges::copy(tooLarge, std::back_inserter(segment));
    segment.push_back(0x0B);
    auto const placements = std::to_array<std::pair<std::string_view, std::function<void(ModuleBuilder&)>>>({
        { "global",
          [&](ModuleBuilder& builder) {
              builder.global(GlobalType { .type = nullableRefTo(2), .mutability = Mutability::Const },
                             tooLarge);
          } },
        { "table",
          [&](ModuleBuilder& builder) {
              builder.table(TableType { .element = nullableRefTo(2), .limits = atLeast(1) }, tooLarge);
          } },
        { "element segment", [&](ModuleBuilder& builder) { builder.element(segment); } },
    });
    for (auto const& [placement, place]: placements)
    {
        for (auto const& collector: CollectorCases)
        {
            INFO(placement << ", " << collector.name);
            auto builder = ModuleBuilder {};
            place(withGcTypes(builder));
            auto allocator = HeapMemoryAllocator {};
            auto store = gcStore(allocator, collector.factory, uint64_t { 256 } << 10);
            auto executor = StubExecutor {};
            auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
            REQUIRE_FALSE(result.has_value());
            CHECK(result.error() == InstantiationError { LimitExceeded { .limit = Limit::GcHeapBytes } });
        }
    }
}

TEST_CASE("Instantiate.interruptedAllocationIsATrap")
{
    // An interrupt at a constant expression's allocation poll stops the instantiation with the poll's trap:
    // it is no limit refusal, though no guest code ran either.
    for (auto const& collector: CollectorCases)
    {
        INFO(collector.name);
        auto builder = ModuleBuilder {};
        withGcTypes(builder).global(GlobalType { .type = nullableRefTo(0), .mutability = Mutability::Const },
                                    newInner(7));
        auto allocator = HeapMemoryAllocator {};
        auto counter = PollCounter { PollTrigger { .site = PollSite::Allocation, .ordinal = 1 } };
        auto store = Store {
            StoreLimits {},
            StoreServices { .allocator = allocator, .pollObserver = &counter, .collector = collector.factory }
        };
        counter.interruptAtTrigger(store.interrupter());
        auto executor = StubExecutor {};
        CHECK(errorOf(instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {}))
              == InstantiationError { Trap { TrapCode::Interrupted } });
        CHECK(counter.pollsAfterTrigger() == 0);
    }
}

namespace
{

/// (ref null @p heap), an abstract heap type's nullable reference.
ValueType nullableRefTo(isoline::binary::AbstractHeapType heap)
{
    return ValueType { .kind = isoline::binary::ValueKind::Ref,
                       .nullable = isoline::binary::Nullable::Yes,
                       .heap = { .kind = heap } };
}

/// The u32 at @p offset of the object @p reference refers to.
uint32_t objectWord(Store const& store, Ref const& reference, uint32_t offset)
{
    auto bits = uint32_t {};
    std::memcpy(&bits, store.heap().at(reference.address) + offset, sizeof(bits));
    return bits;
}

/// The elements of the $a (array i32) object @p reference refers to.
std::vector<uint32_t> arrayElements(Store const& store, Ref const& reference)
{
    REQUIRE(reference.kind == RefKind::Array);
    auto const length = objectWord(store, reference, isoline::garbagecollection::ArrayLengthOffset);
    auto elements = std::vector<uint32_t> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, length))
        elements.push_back(
            objectWord(store, reference, isoline::garbagecollection::ArrayHeaderBytes + (index * 4)));
    return elements;
}

/// One GC constant expression a global initializes from, and what the global then holds.
struct GcConstantCase
{
    std::string_view name;                  ///< The section's name.
    ValueType type;                         ///< The global's type.
    std::vector<uint8_t> init;              ///< The initializer's bytes, without end.
    RefKind kind;                           ///< The kind of the reference it holds.
    isoline::binary::AbstractHeapType heap; ///< The hierarchy it is viewed by.
    std::vector<uint32_t> payload;          ///< A struct's field, an array's elements, or an i31's value.
};

/// Each GC instruction a constant expression may use beside struct.new, with a module of withGcTypes.
std::vector<GcConstantCase> gcConstantCases()
{
    using isoline::binary::AbstractHeapType;
    return {
        { .name = "struct.new_default",
          .type = nullableRefTo(0),
          .init = { 0xFB, 0x01, 0x00 },
          .kind = RefKind::Struct,
          .heap = AbstractHeapType::Any,
          .payload = { 0 } },
        { .name = "array.new",
          .type = nullableRefTo(2),
          .init = { 0x41, 0x05, 0x41, 0x03, 0xFB, 0x06, 0x02 },
          .kind = RefKind::Array,
          .heap = AbstractHeapType::Any,
          .payload = { 5, 5, 5 } },
        { .name = "array.new_fixed",
          .type = nullableRefTo(2),
          .init = { 0x41, 0x07, 0x41, 0x09, 0xFB, 0x08, 0x02, 0x02 },
          .kind = RefKind::Array,
          .heap = AbstractHeapType::Any,
          .payload = { 7, 9 } },
        { .name = "ref.i31 drops the sign bit",
          .type = nullableRefTo(AbstractHeapType::I31),
          .init = { 0x41, 0x7F, 0xFB, 0x1C },
          .kind = RefKind::I31,
          .heap = AbstractHeapType::Any,
          .payload = { 0x7FFF'FFFF } },
        { .name = "extern.convert_any",
          .type = nullableRefTo(AbstractHeapType::Extern),
          .init = { 0xFB, 0x01, 0x00, 0xFB, 0x1B },
          .kind = RefKind::Struct,
          .heap = AbstractHeapType::Extern,
          .payload = { 0 } },
        { .name = "any.convert_extern",
          .type = nullableRefTo(AbstractHeapType::Any),
          .init = { 0xFB, 0x01, 0x00, 0xFB, 0x1B, 0xFB, 0x1A },
          .kind = RefKind::Struct,
          .heap = AbstractHeapType::Any,
          .payload = { 0 } },
        { .name = "any.convert_extern of a null",
          .type = nullableRefTo(AbstractHeapType::Any),
          .init = { 0xD0, 0x6F, 0xFB, 0x1A },
          .kind = RefKind::Null,
          .heap = AbstractHeapType::None,
          .payload = {} },
        { .name = "extern.convert_any of a null",
          .type = nullableRefTo(AbstractHeapType::Extern),
          .init = { 0xD0, 0x6E, 0xFB, 0x1B },
          .kind = RefKind::Null,
          .heap = AbstractHeapType::NoExtern,
          .payload = {} },
    };
}

} // namespace

TEST_CASE("Instantiate.gcConstantExpressions")
{
    // Each GC instruction of a constant expression, under each collector, holds what the instruction made.
    for (auto const& collector: CollectorCases)
    {
        for (auto const& row: gcConstantCases())
        {
            INFO(collector.name << ": " << row.name);
            auto builder = ModuleBuilder {};
            withGcTypes(builder).global(GlobalType { .type = row.type, .mutability = Mutability::Const },
                                        row.init);
            auto allocator = HeapMemoryAllocator {};
            auto store = gcStore(allocator, collector.factory);
            auto executor = StubExecutor {};
            auto const result = instantiate(store, executor, moduleOf(builder, FeatureSet::wasm3()), {});
            REQUIRE(result.has_value());
            auto const& instance = store.moduleInstance(*result);
            auto const value = std::get<Ref>(store.global(instance.globals[0]).value());
            CHECK(value.kind == row.kind);
            CHECK(value.heap.kind == row.heap);
            switch (row.kind)
            {
                case RefKind::Struct:
                    CHECK(std::vector { innerValue(store, instance.types[0], value) } == row.payload);
                    break;
                case RefKind::Array: CHECK(arrayElements(store, value) == row.payload); break;
                case RefKind::I31:
                    CHECK(std::vector { static_cast<uint32_t>(value.address) } == row.payload);
                    break;
                default: CHECK(row.payload.empty()); break;
            }
        }
    }
}
