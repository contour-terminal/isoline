// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/ValidatedModule.hpp>

/// What the execution tests share: one module instantiated on a fresh store, run by the reference interpreter
/// or by the interpreter under one dispatch, so that a test runs the same module on every engine and
/// compares what each did.
namespace isoline::interpreter::testing
{

/// The engine a Harness runs its module on: the reference interpreter, or the interpreter under a dispatch.
struct EngineUnderTest
{
    /// The interpreter's dispatch; none for the reference interpreter.
    std::optional<Dispatch> dispatch;
    /// What the interpreter's slot chunks come from; the global heap when null.
    std::pmr::memory_resource* slotMemory = nullptr;
    /// The execution mode the interpreter's code is lowered for.
    runtime::ExecutionMode mode = runtime::ExecutionMode::Production;
    /// Whether the interpreter runs debug code.
    runtime::DebugCode debugCode = runtime::DebugCode::Omitted;
};

/// The reference interpreter.
inline constexpr auto Reference = EngineUnderTest {};

/// The interpreter under @p dispatch.
[[nodiscard]] inline EngineUnderTest interpreterUnder(Dispatch dispatch) noexcept
{
    return EngineUnderTest { .dispatch = dispatch };
}

/// The interpreter of debug code under @p dispatch.
[[nodiscard]] inline EngineUnderTest debugInterpreterUnder(Dispatch dispatch) noexcept
{
    return EngineUnderTest { .dispatch = dispatch, .debugCode = runtime::DebugCode::Emitted };
}

/// The interpreter of production code, then of debug code, under each available dispatch.
[[nodiscard]] inline std::vector<EngineUnderTest> interpretersOfEachDispatch()
{
    auto engines = std::vector<EngineUnderTest> {};
    for (auto const dispatch: availableDispatches())
    {
        engines.push_back(interpreterUnder(dispatch));
        engines.push_back(debugInterpreterUnder(dispatch));
    }
    return engines;
}

/// The interpreter of production code under each available dispatch, one per run of the calling test case (a
/// Catch2 generator: call it once, at the test case's top level): for a test of what production lowering
/// makes, its operations, sites or observed bodies.
[[nodiscard]] inline EngineUnderTest productionInterpreterOfEachDispatch()
{
    return interpreterUnder(GENERATE(from_range(availableDispatches())));
}

/// The interpreter of production and of debug code under each available dispatch, one per run of the calling
/// test case (a Catch2 generator: call it once, at the test case's top level).
[[nodiscard]] inline EngineUnderTest interpreterOfEachDispatch()
{
    return GENERATE(from_range(interpretersOfEachDispatch()));
}

/// The reference interpreter, then the interpreter of production and of debug code under each available
/// dispatch, one per run of the calling test case (a Catch2 generator: call it once, at the test case's top
/// level).
[[nodiscard]] inline EngineUnderTest referenceAndInterpreterOfEachDispatch()
{
    auto engines = std::vector<EngineUnderTest> { Reference };
    std::ranges::copy(interpretersOfEachDispatch(), std::back_inserter(engines));
    return GENERATE_COPY(from_range(engines));
}

/// Counts the allocations it passes on to the global heap, and the bytes they hold, now and at the most.
class CountingResource final: public std::pmr::memory_resource
{
  public:
    /// The allocations so far.
    [[nodiscard]] uint64_t allocations() const noexcept { return _allocations; }

    /// The bytes allocated and not yet given back.
    [[nodiscard]] uint64_t held() const noexcept { return _held; }

    /// The most bytes held at once.
    [[nodiscard]] uint64_t peak() const noexcept { return _peak; }

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        ++_allocations;
        _held += bytes;
        _peak = std::max(_peak, _held);
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }

    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
    {
        _held -= bytes;
        std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    }

    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

    uint64_t _allocations = 0;
    uint64_t _held = 0;
    uint64_t _peak = 0;
};

/// One module instantiated on a fresh store, executed by one engine.
class Harness
{
  public:
    /// What a Harness may make of the interpreter's lowered code before it instantiates: code written by
    /// hand.
    using CodeRewrite = std::function<std::shared_ptr<LoweredModule const>(LoweredModule const&)>;

    /// What a Harness binds its module's imports to: the external values, in import order, which it may add
    /// to the store first (host functions).
    using Imports = std::function<std::vector<runtime::ExternValue>(runtime::Store&)>;

    /// Decodes, validates and instantiates @p builder's module on @p engine, in a store of @p limits.
    /// @param observer Observes the store's polls; none when null.
    Harness(ModuleBuilder const& builder,
            EngineUnderTest engine,
            runtime::StoreLimits limits = {},
            runtime::IPollObserver* observer = nullptr):
        Harness { builder.build(), engine, CodeRewrite {}, Imports {}, limits, observer }
    {
    }

    /// Decodes, validates and instantiates @p builder's module on @p engine, its imports bound to what
    /// @p imports adds, in a store of @p limits.
    /// @param observer Observes the store's polls; none when null.
    Harness(ModuleBuilder const& builder,
            EngineUnderTest engine,
            Imports const& imports,
            runtime::StoreLimits limits = {},
            runtime::IPollObserver* observer = nullptr):
        Harness { builder.build(), engine, CodeRewrite {}, imports, limits, observer }
    {
    }

    /// Decodes, validates and lowers @p builder's module for the interpreter @p engine, then instantiates it
    /// with the code @p rewrite makes of the lowered code, in a store of @p limits.
    /// @param observer Observes the store's polls; none when null.
    Harness(ModuleBuilder const& builder,
            EngineUnderTest engine,
            CodeRewrite const& rewrite,
            runtime::StoreLimits limits = {},
            runtime::IPollObserver* observer = nullptr):
        Harness { builder.build(), engine, rewrite, Imports {}, limits, observer }
    {
    }

    /// Decodes, validates and instantiates @p builder's module on @p engine, its imports bound to what
    /// @p imports adds, in a store of @p limits whose memories come from @p allocator.
    /// @param allocator Allocates the store's memories; must outlive the harness.
    Harness(ModuleBuilder const& builder,
            EngineUnderTest engine,
            Imports const& imports,
            runtime::IMemoryAllocator& allocator,
            runtime::StoreLimits limits = {}):
        Harness { builder.build(), engine, CodeRewrite {}, imports, limits, nullptr, &allocator }
    {
    }

    /// Decodes, validates and instantiates the binary module @p module on @p engine, its imports bound to
    /// what
    /// @p imports adds, in a store of @p limits.
    /// @param observer Observes the store's polls; none when null.
    Harness(std::span<std::byte const> module,
            EngineUnderTest engine,
            Imports const& imports = {},
            runtime::StoreLimits limits = {},
            runtime::IPollObserver* observer = nullptr):
        Harness { module, engine, CodeRewrite {}, imports, limits, observer }
    {
    }

    /// What builds a store's collector: a row's of CollectorTable, or a test collector's (the stress one).
    using CollectorFactory = std::unique_ptr<garbagecollection::ICollector> (*)();

    /// Decodes, validates and instantiates @p builder's module on @p engine, in a store of @p limits whose
    /// collector is @p collector's row of CollectorTable.
    Harness(ModuleBuilder const& builder,
            EngineUnderTest engine,
            garbagecollection::CollectorKind collector,
            runtime::StoreLimits limits = {}):
        Harness {
            builder, engine, garbagecollection::CollectorTable[std::to_underlying(collector)].factory, limits
        }
    {
    }

    /// Decodes, validates and instantiates @p builder's module on @p engine, in a store of @p limits whose
    /// collector @p collector builds.
    Harness(ModuleBuilder const& builder,
            EngineUnderTest engine,
            CollectorFactory collector,
            runtime::StoreLimits limits = {}):
        Harness { builder.build(), engine, CodeRewrite {}, Imports {}, limits, nullptr, nullptr, collector }
    {
    }

    /// Decodes, validates and instantiates @p builder's module on @p engine, in a store of @p limits whose
    /// collector @p collector builds, its GC heap's halves from @p heapMemory and its polls observed by
    /// @p observer.
    /// @param heapMemory Where the store's GC heap reserves its halves; must outlive the harness.
    Harness(ModuleBuilder const& builder,
            EngineUnderTest engine,
            CollectorFactory collector,
            garbagecollection::IHeapMemory& heapMemory,
            runtime::StoreLimits limits = {},
            runtime::IPollObserver* observer = nullptr):
        Harness { builder.build(), engine,  CodeRewrite {}, Imports {}, limits,
                  observer,        nullptr, collector,      &heapMemory }
    {
    }

    /// The executor that runs the module: the reference interpreter, or the interpreter.
    [[nodiscard]] runtime::ICodeExecutor& executor() noexcept { return *_executor; }

    /// The validated module.
    [[nodiscard]] validate::ValidatedModule const& validated() const noexcept { return *_validated; }

  private:
    Harness(
        std::span<std::byte const> module,
        EngineUnderTest engine,
        CodeRewrite const& rewrite,
        Imports const& imports,
        runtime::StoreLimits limits,
        runtime::IPollObserver* observer,
        runtime::IMemoryAllocator* allocator = nullptr,
        CollectorFactory collector =
            garbagecollection::CollectorTable[std::to_underlying(garbagecollection::CollectorKind::Copying)]
                .factory,
        garbagecollection::IHeapMemory* heapMemory = &garbagecollection::hostHeapMemory()):
        _store { limits,
                 runtime::StoreServices { .allocator = allocator != nullptr ? *allocator : _allocator,
                                          .pollObserver = observer,
                                          .heapMemory = heapMemory,
                                          .collector = collector } },
        _executor { executorOf(engine) }
    {
        // Every proposal runnable, threads included: the engine under test is what runs it.
        auto validated = validate::ValidatedModule::load(module,
                                                         FeatureSet::all(),
                                                         binary::DecodeLimits {},
                                                         validate::BodyOrder::InSectionOrder,
                                                         FeatureSet::none());
        REQUIRE(validated.has_value());
        _validated = *validated;
        if (engine.dispatch)
            _code = lowered(_validated,
                            LoweringConfig { .mode = engine.mode,
                                             .dispatch = *engine.dispatch,
                                             .debugCode = engine.debugCode });
        if (rewrite)
        {
            REQUIRE(_code != nullptr);
            _code = rewrite(*_code);
        }
        auto const externs = imports ? imports(_store) : std::vector<runtime::ExternValue> {};
        auto const address = runtime::instantiate(_store, *_executor, _validated, _code, externs);
        REQUIRE(address.has_value());
        _address = *address;
    }

  public:
    /// Invokes the module's function @p index.
    /// @param index The function's index in the module's function index space.
    /// @param args Its arguments.
    /// @return Its results, or how it ended abruptly.
    [[nodiscard]] std::expected<std::vector<runtime::Value>, runtime::Abrupt> outcome(
        uint32_t index, std::vector<runtime::Value> const& args = {})
    {
        auto const address = function(index);
        auto results = std::vector<runtime::Value>(_store.functionType(address).results.size());
        return runtime::invokeChecked(_store, *_executor, address, args, results).outcome.transform([&] {
            return results;
        });
    }

    /// The single result of invoking function @p index, which must return one.
    [[nodiscard]] runtime::Value result(uint32_t index, std::vector<runtime::Value> const& args = {})
    {
        auto const results = outcome(index, args);
        REQUIRE(results.has_value());
        REQUIRE(results->size() == 1);
        return results->front();
    }

    /// The trap invoking function @p index ends with, which it must.
    [[nodiscard]] runtime::TrapCode trap(uint32_t index, std::vector<runtime::Value> const& args = {})
    {
        auto const ended = outcome(index, args);
        REQUIRE_FALSE(ended.has_value());
        REQUIRE(std::holds_alternative<runtime::Trap>(ended.error()));
        return std::get<runtime::Trap>(ended.error()).code;
    }

    /// The address of the module's function @p index.
    [[nodiscard]] runtime::FuncAddr function(uint32_t index)
    {
        return _store.moduleInstance(_address).functions.at(index);
    }

    /// The store.
    [[nodiscard]] runtime::Store& store() noexcept { return _store; }

    /// The module instance.
    [[nodiscard]] runtime::ModuleInstance const& instance() const { return _store.moduleInstance(_address); }

    /// The lowered code of the module; null on the reference engine.
    [[nodiscard]] std::shared_ptr<LoweredModule const> const& code() const noexcept { return _code; }

  private:
    [[nodiscard]] static std::unique_ptr<runtime::ICodeExecutor> executorOf(EngineUnderTest engine)
    {
        if (engine.dispatch)
            return std::make_unique<Interpreter>(
                *engine.dispatch,
                engine.debugCode,
                engine.slotMemory != nullptr ? *engine.slotMemory : *std::pmr::new_delete_resource());
        return std::make_unique<reference::ReferenceInterpreter>();
    }

    runtime::HeapMemoryAllocator _allocator;
    runtime::Store _store;
    std::unique_ptr<runtime::ICodeExecutor> _executor;
    std::shared_ptr<validate::ValidatedModule const> _validated;
    std::shared_ptr<LoweredModule const> _code;
    uint32_t _address = 0;
};

/// The operations of @p function's code, whichever dispatch it was lowered for.
[[nodiscard]] inline std::set<OperationId> operationsOf(LoweredFunction const& function)
{
    auto operations = std::set<OperationId> {};
    auto const code = std::span { function.code };
    auto offset = std::size_t { 0 };
    while (offset < code.size())
    {
        auto const operation = operationOfHeader(code[offset]);
        operations.insert(operation);
        offset += operationExtent(operation, code.subspan(offset));
    }
    return operations;
}

/// The operations of every function of @p module's code.
[[nodiscard]] inline std::set<OperationId> operationsOf(LoweredModule const& module)
{
    auto operations = std::set<OperationId> {};
    for (auto const& function: module.functions())
        operations.merge(operationsOf(function));
    return operations;
}

/// What the interpreter keeps of the slot memory once an invocation ended, for its next one: the invocation's
/// first chunk, where it is of FirstChunkSlots (Interpreter.cpp's InvocationStorage); nothing where a larger
/// chunk replaced it.
inline constexpr auto KeptChunkBytes = FirstChunkSlots * sizeof(Slot);

/// The most bytes one invocation's slot chunks may hold while it is away from its code, its active frames
/// taking @p activeSlots slots: docs/interpreter.md's bound ("What an invocation holds"), and what they hold
/// at the most while no tail callee's chunk is replaced.
[[nodiscard]] inline uint64_t chunkBytesBound(uint64_t activeSlots) noexcept
{
    auto const last = std::max(std::min(4 * activeSlots, 2 * MaximumGrownChunkSlots), 2 * activeSlots);
    return ((2 * activeSlots) + last + (2 * FirstChunkSlots) + SpareChunkSlots) * sizeof(Slot);
}

} // namespace isoline::interpreter::testing
