// SPDX-License-Identifier: Apache-2.0

// A guest must never make the host run out of memory (spec §7). What a module costs before it runs is
// bounded by its size: loading it (decoding and validating) holds at most BytesPerModuleByte bytes per byte
// of the module, and so does each instantiation of it in the store, besides the memories and tables the
// allocator approves. Each test below is a module shaped to amplify one entity the decoder or the store
// copies, at a size where a cost per item that grows with another item's size (a name, a type) is orders of
// magnitude over the bound, and a constant cost per item is well under it.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "AllocationCounter.hpp"
#include "AmplifyingModules.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/Engine.hpp>
#include <isoline/api/Extern.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/SharedMemory.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/Decoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/NameSection.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/TypeCanon.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/binary/testing/TypeSections.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/debug/testing/DebuggedGuest.hpp>
#include <isoline/execution/CodeMemory.hpp>
#include <isoline/execution/PlatformCodeMemory.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Dispatch.hpp>
#include <isoline/interpreter/Interpreter.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/interpreter/testing/HostileModules.hpp>
#include <isoline/platform/ControlFlowGuard.hpp>
#include <isoline/platform/HardwareCapabilities.hpp>
#include <isoline/platform/InstructionCache.hpp>
#include <isoline/platform/JitMemory.hpp>
#include <isoline/platform/Platform.hpp>
#include <isoline/platform/ThisPlatform.hpp>
#include <isoline/platform/UnwindRegistration.hpp>
#include <isoline/platform/VirtualMemory.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/ListBlocks.hpp>
#include <isoline/runtime/StableVector.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/validate/TypeMatching.hpp>
#include <isoline/validate/ValidatedModule.hpp>
#include <isoline/validate/ValidationError.hpp>
#include <isoline/validate/testing/BranchBodies.hpp>

using isoline::Feature;
using isoline::FeatureSet;
using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::Nullable;
using isoline::binary::ValueType;
using isoline::binary::testing::ModuleBuilder;
using isoline::testing::AllocationLimit;
using isoline::testing::AllocationScope;
using isoline::testing::compactImportGroup;
using isoline::testing::declaredLocalRuns;
using isoline::testing::deepTypeChain;
using isoline::testing::lyingNameCount;
using isoline::testing::manyCatchClauses;
using isoline::testing::manyFunctionImports;
using isoline::testing::manyFunctions;
using isoline::testing::manyNames;
using isoline::testing::manyV128Literals;
using isoline::testing::multiValueCalls;
using isoline::testing::RefusalException;
using isoline::testing::sparseLongNames;
using isoline::testing::wideTags;
using isoline::validate::testing::brIfsToWideLabel;
using isoline::validate::testing::wideBrTables;

namespace
{

/// The bytes loading, or one instantiation, may hold per byte of the module.
///
/// Decoding turns each entity into fixed-size structs, and a vector holds up to twice what it uses,
/// three times while it grows. Measured under Clang/libstdc++ with ASan, the densest module below is
/// manyFunctions: about 113 bytes decoded per module byte (a function of four input bytes becomes a
/// Function and its code, about 450 bytes). Then a compact import group (77: one byte per Import),
/// deep type chains (21), catch clauses (10), v128 literals (7) and wide tags in the store (5). The
/// bound leaves room above them for standard libraries whose containers are larger (MSVC's debug
/// proxies), and stays far below a per-item copy of another item's bytes: a 16 KiB module name per
/// compact import item costs 5500 bytes per module byte, a 1000-param type per tag 5300.
constexpr auto BytesPerModuleByte = std::size_t { 512 };

/// What loading, or instantiating, may hold whatever the module: the empty module's cost.
constexpr auto FixedBytes = std::size_t { 64 } * 1024;

/// Whether a measured module is instantiated too, or only decoded and validated.
enum class Instantiation : uint8_t
{
    Skip, ///< Decode and validate only: the module imports what the test does not supply.
    Run,  ///< Instantiate it in a fresh store as well, and bound what the store gained.
};

/// What loading or instantiating @p bytes may hold.
std::size_t budgetOf(std::vector<std::byte> const& bytes)
{
    return (BytesPerModuleByte * bytes.size()) + FixedBytes;
}

/// Decodes and validates @p bytes, and checks that loading held no more than the bound for a module of
/// their size, whether it succeeded or not.
/// @return What loading returned.
auto loadWithinBound(std::vector<std::byte> const& bytes, FeatureSet features)
{
    auto const budget = budgetOf(bytes);
    auto const loadScope = AllocationScope {};
    auto loaded = isoline::validate::ValidatedModule::load(bytes, features, isoline::binary::DecodeLimits {});
    auto const loadBytes = loadScope.peakBytes();
    CAPTURE(bytes.size(), budget, loadBytes);
    CHECK(loadBytes <= budget);
    return loaded;
}

/// Decodes, validates and (when asked) instantiates @p bytes, and checks that neither loading nor
/// instantiating held more than the bound for a module of their size.
void checkLinear(std::vector<std::byte> const& bytes, FeatureSet features, Instantiation instantiation)
{
    auto const budget = budgetOf(bytes);
    auto loaded = loadWithinBound(bytes, features);
    REQUIRE(loaded.has_value());
    if (instantiation == Instantiation::Skip)
        return;

    auto const module = std::move(*loaded);
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store = isoline::runtime::Store { isoline::runtime::StoreLimits {},
                                           isoline::runtime::StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const storeScope = AllocationScope {};
    auto const instance = isoline::runtime::instantiate(store, interpreter, module, {});
    auto const storeBytes = storeScope.peakBytes();
    REQUIRE(instance.has_value());
    CAPTURE(budget, storeBytes);
    CHECK(storeBytes <= budget);
}

/// Loads @p bytes through an api::Engine of @p features, which describes the module's imports and
/// exports as well, and checks that loading and describing held no more than the bound for a module of
/// their size.
void checkEngineLoadLinear(std::vector<std::byte> const& bytes, FeatureSet features)
{
    auto const budget = budgetOf(bytes);
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig { .features = features } };
    auto const scope = AllocationScope {};
    auto const module = engine.load(bytes);
    auto const loadBytes = scope.peakBytes();
    REQUIRE(module.has_value());
    CAPTURE(bytes.size(), budget, loadBytes);
    CHECK(loadBytes <= budget);
}

/// Appends @p bytes to @p out.
void append(std::vector<uint8_t>& out, std::vector<uint8_t> const& bytes)
{
    out.insert(out.end(), bytes.begin(), bytes.end());
}

} // namespace

TEST_CASE("MemoryBounds.compactImportGroupSharesItsModuleName")
{
    // A 16 KiB module name for 8192 one-byte items: copied per item, it would be 128 MiB.
    checkLinear(compactImportGroup(std::size_t { 16 } * 1024, 8192),
                FeatureSet::wasm3().with(Feature::CompactImports),
                Instantiation::Skip);
}

TEST_CASE("MemoryBounds.tagsShareTheirType")
{
    // 4000 two-byte tags of one 1000-param type: copied per tag, the type would be about 48 MB.
    checkLinear(wideTags(1000, 4000), FeatureSet::wasm3(), Instantiation::Run);
}

TEST_CASE("MemoryBounds.manyFunctions")
{
    checkLinear(manyFunctions(20'000), FeatureSet::wasm3(), Instantiation::Run);
}

TEST_CASE("MemoryBounds.manyV128Literals")
{
    checkLinear(manyV128Literals(4000), FeatureSet::wasm3(), Instantiation::Run);
}

TEST_CASE("MemoryBounds.manyCatchClauses")
{
    checkLinear(manyCatchClauses(10'000), FeatureSet::wasm3(), Instantiation::Run);
}

TEST_CASE("MemoryBounds.deepTypeChain")
{
    checkLinear(deepTypeChain(5000), FeatureSet::wasm3(), Instantiation::Run);
}

TEST_CASE("MemoryBounds.multiValueCallsAreRefusedEarly")
{
    // 4000 calls of a function of a thousand results: validated to the end, the operand stack would
    // hold four million operands, about 64 MB. The validator refuses the body as soon as its stack
    // outgrows maxOperandsPerInstruction per instruction.
    auto const loaded = loadWithinBound(multiValueCalls(4000), FeatureSet::wasm3());
    REQUIRE_FALSE(loaded.has_value());
    auto const* const error = std::get_if<isoline::validate::ValidationError>(&loaded.error());
    REQUIRE(error != nullptr);
    CHECK(error->code == isoline::validate::ValidationErrorCode::OperandStackLimitExceeded);
}

// The [branch-cost] cases bound validation time, not memory: each is a body of branches whose labels carry
// many operands, which a validator that pops and pushes a label's operands per branch, or checks each
// br_table label on its own, types in some 10^9 type checks (about 18 s on clang-release, far longer under
// a sanitizer or an emulator). Checked in place they take a fraction of a second. CMake runs them as a
// test of their own, under a timeout; Validator_test's branchCostIsLinear counts the type checks of the
// same shapes, the deterministic guard.

TEST_CASE("MemoryBounds.brIfsToALabelOfOneOperand", "[branch-cost]")
{
    checkLinear(brIfsToWideLabel(1, 1'000'000), FeatureSet::wasm3(), Instantiation::Skip);
}

TEST_CASE("MemoryBounds.brIfsToAWideLabel", "[branch-cost]")
{
    // A million br_ifs to a label of a thousand operands: 10^9 type checks, popped and pushed per branch.
    checkLinear(brIfsToWideLabel(1000, 1'000'000), FeatureSet::wasm3(), Instantiation::Skip);
}

TEST_CASE("MemoryBounds.wideBrTables", "[branch-cost]")
{
    // 50 br_tables of 65'520 labels, cycling through a thousand blocks of a thousand operands each: 3.3 *
    // 10^9 type checks, label by label.
    checkLinear(wideBrTables(1000, 1000, 65'520, 50), FeatureSet::wasm3(), Instantiation::Skip);
}

TEST_CASE("MemoryBounds.loadDescribesWithoutCopying")
{
    // An engine's module describes every import and export by pointing into the decoded module. A 64 KiB
    // module name for 8192 one-byte items, copied per description, would be 512 MiB.
    checkEngineLoadLinear(compactImportGroup(std::size_t { 64 } * 1024, 8192),
                          FeatureSet::wasm3().with(Feature::CompactImports));
    // 100'000 imports of one 1000-param type: a copy of the type per description would be about 1.6 GB.
    checkEngineLoadLinear(manyFunctionImports(1000, 100'000), FeatureSet::wasm3());
}

TEST_CASE("MemoryBounds.loadReportsHostMemoryExhaustion", "[host-memory]")
{
    // Every budget from nothing up to what loading needs: each load either succeeds or reports the host
    // out of memory, and none throws through Engine::load or ends the process in a noexcept frame.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} });
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 200 }))
        builder.importFunction("host", "f", 0);
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, uint32_t { 200 }))
        builder.function(0, {}, { 0x20, 0x00, 0x1A }); // local.get 0; drop
    builder.exportFunction("first", 200);
    auto const bytes = builder.build();
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };

    auto refusals = 0;
    auto loadedWithin = std::optional<std::size_t> {};
    // Budgets 1/64 apart (32 bytes at least), so every allocation of the load is refused at some step.
    for (auto budget = std::size_t { 0 }; budget <= std::size_t { 64 } << 20;
         budget += std::max(std::size_t { 32 }, budget / 64))
    {
        auto const result = [&] {
            auto const limit = AllocationLimit { budget };
            return engine.load(bytes);
        }();
        if (result.has_value())
        {
            loadedWithin = budget;
            break;
        }
        CAPTURE(budget);
        CHECK(std::holds_alternative<isoline::api::HostMemoryExhausted>(result.error()));
        ++refusals;
    }
    CAPTURE(refusals);
    CHECK(refusals > 0);
    CHECK(loadedWithin.has_value());
}

TEST_CASE("MemoryBounds.loadReportsAContainerPastItsSizeAsHostMemoryExhaustion", "[host-memory]")
{
    // A container asked for more than its max_size() throws std::length_error, not std::bad_alloc: it
    // is a memory refusal all the same, reported as one, never a throw out of a noexcept Engine::load.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} }).function(0, {}, { 0x20, 0x00, 0x1A });
    auto const bytes = builder.build();
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto const result = [&] {
        auto const limit = AllocationLimit { 0, RefusalException::LengthError };
        return engine.load(bytes);
    }();
    REQUIRE_FALSE(result.has_value());
    CHECK(std::holds_alternative<isoline::api::HostMemoryExhausted>(result.error()));
}

namespace
{

/// A record of @p Size bytes.
template <std::size_t Size>
struct Record
{
    std::array<std::byte, Size> bytes {}; ///< It.
};

/// Checks that a list of Record<Size>, appended to and then truncated, never holds more than the most records
/// it had and isoline::runtime::listSlackBytes().
template <std::size_t Size>
void checkListSlack()
{
    // What a list takes for a record beside it, where each has a block of its own (MSVC's library): its
    // address in the deque's map, old and new while it grows, its address in the list's own vector, likewise,
    // and, of a record smaller than MSVC's block of 16 bytes, no more than that block.
    constexpr auto PerRecord = std::max(Size, std::size_t { 16 }) + (8 * sizeof(void*));
    constexpr auto Most = std::size_t { 300 };
    CAPTURE(Size);
    auto const scope = AllocationScope {};
    auto list = isoline::runtime::StableVector<Record<Size>> {};
    auto excess = std::size_t { 0 };
    for (auto const count: std::views::iota(std::size_t { 1 }, Most + 1))
    {
        list.append(Record<Size> {});
        auto const records = count * PerRecord;
        excess = std::max(excess, scope.retainedBytes() - std::min(records, scope.retainedBytes()));
    }
    list.truncate(1);
    auto const records = Most * PerRecord;
    excess = std::max(excess, scope.retainedBytes() - std::min(records, scope.retainedBytes()));
    CHECK(excess <= isoline::runtime::listSlackBytes<Record<Size>>());
}

} // namespace

// The rule a store's count takes for its lists (runtime/ListBlocks.hpp), against the deque of the standard
// library this test is built with, on both sides of the sizes at which one of them changes its blocks.
TEST_CASE("MemoryBounds.listSlackCoversTheLibrarysBlocks")
{
    checkListSlack<1>();
    checkListSlack<16>();
    checkListSlack<24>();
    checkListSlack<255>();
    checkListSlack<256>();
    checkListSlack<272>();
    checkListSlack<511>();
    checkListSlack<512>();
    checkListSlack<1000>();
}

TEST_CASE("MemoryBounds.instanceBytesCoverWhatIsHeld")
{
    // What Limit::InstanceBytes counts for an instance is no less than what instantiating it allocates, for a
    // module of many of each entity, on an engine that keeps no records of its own and on one that does; and
    // little enough more that the limit means something.
    constexpr auto Count = uint32_t { 5'000 };
    constexpr auto Instances = 6;
    struct Shape
    {
        std::string_view name;                 ///< What it has many of.
        void (*add)(ModuleBuilder&, uint32_t); ///< Adds one, by its index.
        uint64_t slack;                        ///< The most times over it is counted.
    };
    static constexpr auto Shapes = std::to_array<Shape>({
        { .name = "nothing", .add = [](ModuleBuilder&, uint32_t) {}, .slack = 4 },
        // One segment of 100 items each.
        { .name = "element items",
          .add =
              [](ModuleBuilder& module, uint32_t) {
                  auto entry = std::vector<uint8_t> { 0x01, 0x00, 100 };
                  entry.insert(entry.end(), 100, 0);
                  module.element(std::move(entry));
              },
          .slack = 2 },
        { .name = "empty element segments",
          .add = [](ModuleBuilder& module, uint32_t) { module.element({ 0x01, 0x00, 0x00 }); },
          .slack = 4 },
        { .name = "data segments",
          .add = [](ModuleBuilder& module, uint32_t) { module.data({ 0x01, 0x00 }); },
          .slack = 3 },
        { .name = "functions",
          .add = [](ModuleBuilder& module, uint32_t) { module.function(0, {}, {}); },
          .slack = 4 },
        { .name = "globals",
          .add = [](ModuleBuilder& module, uint32_t) { module.global({ .type = I32 }, { 0x41, 0x00 }); },
          .slack = 4 },
        { .name = "tags", .add = [](ModuleBuilder& module, uint32_t) { module.tag(0); }, .slack = 8 },
        { .name = "tables",
          .add =
              [](ModuleBuilder& module, uint32_t) {
                  module.table(
                      { .element = isoline::binary::FuncRef, .limits = { .min = 0, .max = std::nullopt } });
              },
          .slack = 4 },
        { .name = "exports of short names",
          .add = [](ModuleBuilder& module,
                    uint32_t index) { module.exportFunction(std::to_string(index), 0); },
          .slack = 4 },
        { .name = "exports of long names",
          .add =
              [](ModuleBuilder& module, uint32_t index) {
                  module.exportFunction(std::string(200, 'n') + std::to_string(index), 0);
              },
          .slack = 2 },
    });
    // An instance of a module with one function and nothing else counts for the same on every platform: what
    // its records take with the largest standard library. It is held to a figure of its own, as what it
    // allocates says nothing: with libc++ its record, of 272 bytes, finds its place in a block of 16 that the
    // first instance made. So maxInstanceBytes of serve, 64 MiB, still allows 32,000 of them.
    constexpr auto MostOfNothing = uint64_t { 2048 };
    auto const ofNothing = [] {
        auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
        auto const module = engine.load(ModuleBuilder {}.type(FuncType {}).function(0, {}, {}).build());
        REQUIRE(module.has_value());
        auto allocator = isoline::runtime::HeapMemoryAllocator {};
        auto store = isoline::api::Store { engine, allocator };
        REQUIRE(store.instantiate(*module, isoline::api::Imports {}).has_value());
        auto const first = store.used(isoline::api::Limit::InstanceBytes);
        REQUIRE(store.instantiate(*module, isoline::api::Imports {}).has_value());
        return store.used(isoline::api::Limit::InstanceBytes) - first;
    }();
    CHECK(ofNothing > 0);
    CHECK(ofNothing <= MostOfNothing);
    for (auto const& shape: Shapes)
    {
        for (auto const& row: isoline::api::testing::engineRows())
        {
            CAPTURE(shape.name, row.name);
            auto builder = ModuleBuilder {};
            builder.type(FuncType {}).function(0, {}, {});
            for (auto const index: std::views::iota(uint32_t { 0 }, Count))
                shape.add(builder, index);
            auto const engine = isoline::api::Engine { isoline::api::testing::contract::configOf(
                isoline::api::StoreLimits {}, row) };
            auto const module = engine.load(builder.build());
            REQUIRE(module.has_value());
            auto allocator = isoline::runtime::HeapMemoryAllocator {};
            auto store = isoline::api::Store { engine, allocator };
            auto const instantiate = [&] {
                return store.instantiate(*module, isoline::api::Imports {}).has_value();
            };
            // The first makes what the store and its executor hold once.
            REQUIRE(instantiate());
            auto const before = store.used(isoline::api::Limit::InstanceBytes);
            auto const scope = AllocationScope {};
            for ([[maybe_unused]] auto const round: std::views::iota(0, Instances))
                REQUIRE(instantiate());
            auto const counted = store.used(isoline::api::Limit::InstanceBytes) - before;
            auto const held = scope.retainedBytes();
            CAPTURE(counted, held, scope.peakBytes());
            CHECK(counted >= held);
            // What an instance of nothing counts for is held to its own figure above. And a name counts for
            // its bytes wherever they are: in the record itself, where the library's std::string has room for
            // it.
            auto ofShortNames = uint64_t { 0 };
            for (auto const& entry: module->exports())
                if (entry.name.size() <= std::string {}.capacity())
                    ofShortNames += entry.name.size();
            auto const apart = Instances * (ofNothing + ofShortNames);
            REQUIRE(counted >= apart);
            CHECK(counted - apart <= held * shape.slack);
            // Nothing beyond the count is held on the way either.
            CHECK(counted + FixedBytes >= scope.peakBytes());
        }
    }
}

TEST_CASE("MemoryBounds.typeBytesCoverWhatIsHeld")
{
    // Interned types: one instance's, each a group of its own.
    constexpr auto Count = uint32_t { 5'000 };
    auto builder = ModuleBuilder {};
    for (auto const index: std::views::iota(uint32_t { 0 }, Count))
        builder.type(FuncType { .params = std::vector<ValueType>(index % 40, I32),
                                .results = std::vector<ValueType>(index / 40, I32) });
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto const module = engine.load(builder.build());
    REQUIRE(module.has_value());
    auto store = isoline::api::Store { engine, allocator };
    auto const scope = AllocationScope {};
    REQUIRE(store.instantiate(*module, isoline::api::Imports {}).has_value());
    CAPTURE(store.used(isoline::api::Limit::InstanceBytes), scope.retainedBytes());
    CHECK(store.used(isoline::api::Limit::InstanceBytes) >= scope.retainedBytes());
    CHECK(store.used(isoline::api::Limit::InstanceBytes) <= 8 * scope.retainedBytes());
}

TEST_CASE("MemoryBounds.instantiateRefusesHostMemoryBeforeTheStoreChanges", "[host-memory]")
{
    // Two host imports, the second of 1'000 params. Every budget below that type's size runs out while
    // the externs, the definitions' lookup and the host functions' entries (which copy their types) are
    // made: before the store changes. Each is refused as HostMemoryExhausted, leaving the store as it was.
    using isoline::api::HostMemoryExhausted;
    using isoline::api::InstantiateError;
    constexpr auto WideParams = std::size_t { 1'000 };
    auto const type = FuncType { .params = { I32 }, .results = {} };
    auto const wide = FuncType { .params = std::vector<ValueType>(WideParams, I32), .results = {} };
    auto builder = ModuleBuilder {};
    builder.type(type).type(wide).importFunction("env", "f", 0).importFunction("env", "g", 1);
    auto const host = isoline::runtime::makeHostFunction([](isoline::runtime::HostContext&,
                                                            std::span<isoline::runtime::Value const>,
                                                            std::span<isoline::runtime::Value>) noexcept {
        return std::expected<void, isoline::runtime::Abrupt> {};
    });
    auto imports = isoline::api::Imports {};
    imports.define("env", "f", type, host).define("env", "g", wide, host);
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto const module = engine.load(builder.build());
    REQUIRE(module.has_value());
    auto& runtime = isoline::api::testing::runtimeOf(store);

    for (auto budget = std::size_t { 0 }; budget < WideParams * sizeof(ValueType); budget += 16)
    {
        auto const result = [&] {
            auto const limit = AllocationLimit { budget };
            return store.instantiate(*module, imports);
        }();
        CAPTURE(budget);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == InstantiateError { HostMemoryExhausted {} });
        CHECK(runtime.functionCount() == 0);
        CHECK(runtime.moduleInstanceCount() == 0);
    }
    // A container asked past its max_size() is refused alike.
    auto const pastMaxSize = [&] {
        auto const limit = AllocationLimit { 0, RefusalException::LengthError };
        return store.instantiate(*module, imports);
    }();
    REQUIRE_FALSE(pastMaxSize.has_value());
    CHECK(pastMaxSize.error() == InstantiateError { HostMemoryExhausted {} });
    CHECK(runtime.functionCount() == 0);
    for (auto const refusal: { RefusalException::BadAlloc, RefusalException::LengthError })
    {
        auto const defined = [&] {
            auto const limit = AllocationLimit { 0, refusal };
            return store.define(type, host);
        }();
        REQUIRE_FALSE(defined.has_value());
        CHECK(std::holds_alternative<HostMemoryExhausted>(defined.error()));
        CHECK(runtime.functionCount() == 0);
    }
    // With memory, the same store instantiates it: nothing refused earlier is in its way.
    CHECK(store.instantiate(*module, imports).has_value());
    CHECK(runtime.functionCount() == 2);
}

TEST_CASE("MemoryBounds.sharedImportRefusesHostMemoryLeavingTheStoreUnchanged", "[host-memory]")
{
    // A module that imports a shared memory and has 1'000 distinct types: importing the memory into the
    // store comes first, and runtime::instantiate()'s preparation after it needs the TypeIds alone (4'000
    // bytes). Every budget below that runs out before the instance is committed, in the import or after
    // it: each is refused as HostMemoryExhausted, and leaves the store without the memory, so the next
    // attempt imports it again.
    using isoline::api::HostMemoryExhausted;
    using isoline::api::InstantiateError;
    using isoline::binary::MemoryType;
    using isoline::binary::Sharing;
    constexpr auto TypeCount = uint32_t { 1'000 };
    auto const type = MemoryType { .limits = { .min = 1, .max = 1 }, .sharing = Sharing::Shared };
    auto builder = ModuleBuilder {};
    for (auto const arity: std::views::iota(uint32_t { 0 }, TypeCount))
        builder.type(FuncType { .params = std::vector<ValueType>(arity, I32), .results = {} });
    builder.importMemory("env", "mem", type);
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {
        .features = FeatureSet::wasm3().with(Feature::Threads),
        .engine = isoline::api::ExecutionEngine::Reference } };
    auto const memory = isoline::api::SharedMemory::create(engine, type);
    REQUIRE(memory.has_value());
    auto imports = isoline::api::Imports {};
    imports.define("env", "mem", *memory);
    auto const module = engine.load(builder.build());
    REQUIRE(module.has_value());
    auto allocator = isoline::runtime::HeapMemoryAllocator {};

    // A store of its own per refusal: the first pass leaves its store's memory list grown, where the
    // import would no longer allocate, so the second's refusals would never reach the import.
    for (auto const refusal: { RefusalException::BadAlloc, RefusalException::LengthError })
    {
        auto store = isoline::api::Store { engine, allocator };
        auto& runtime = isoline::api::testing::runtimeOf(store);
        auto const typesBefore = runtime.typeCount();
        for (auto budget = std::size_t { 0 }; budget < TypeCount * sizeof(uint32_t); budget += 8)
        {
            auto const result = [&] {
                auto const limit = AllocationLimit { budget, refusal };
                return store.instantiate(*module, imports);
            }();
            CAPTURE(budget);
            REQUIRE_FALSE(result.has_value());
            CHECK(result.error() == InstantiateError { HostMemoryExhausted {} });
            CHECK(runtime.moduleInstanceCount() == 0);
            CHECK(runtime.typeCount() == typesBefore);
            CHECK(store.used(isoline::api::Limit::Memories) == 0);
        }
        // With memory, the same store imports it and links: nothing refused earlier is in its way.
        CHECK(store.instantiate(*module, imports).has_value());
        CHECK(store.used(isoline::api::Limit::Memories) == 1);
        CHECK(runtime.typeCount() == typesBefore + TypeCount);
    }
}

TEST_CASE("MemoryBounds.positionalInstantiateRefusesHostMemoryBeforeTheStoreChanges", "[host-memory]")
{
    // Positional externs name entities of the store already: their copy is the one allocation before the
    // store changes. Refused, the instantiation is HostMemoryExhausted, and the store is as it was.
    using isoline::api::HostMemoryExhausted;
    using isoline::api::InstantiateError;
    auto const constI32 =
        isoline::binary::GlobalType { .type = I32, .mutability = isoline::binary::Mutability::Const };
    auto builder = ModuleBuilder {};
    builder.importGlobal("env", "g", constI32);
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    auto const engine =
        isoline::api::Engine { isoline::api::testing::contract::configOf(isoline::api::StoreLimits {}, row) };
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto const module = engine.load(builder.build());
    REQUIRE(module.has_value());
    auto const global = store.defineGlobal(constI32, isoline::runtime::I32 { 1 });
    REQUIRE(global.has_value());
    auto const externs = std::array<isoline::api::Extern, 1> { *global };
    auto& runtime = isoline::api::testing::runtimeOf(store);
    for (auto const refusal: { RefusalException::BadAlloc, RefusalException::LengthError })
    {
        auto const result = [&] {
            auto const limit = AllocationLimit { 0, refusal };
            return store.instantiateByPosition(*module, externs);
        }();
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == InstantiateError { HostMemoryExhausted {} });
        CHECK(runtime.moduleInstanceCount() == 0);
    }
    CHECK(store.instantiateByPosition(*module, externs).has_value());
    CHECK(runtime.moduleInstanceCount() == 1);
}

TEST_CASE("MemoryBounds.hostToGuestCallsReuseTheFrameRecords")
{
    // An invocation keeps its first block of frame records (128 records, 8 KiB) for the next, so a
    // host-to-guest call that calls on into Wasm allocates no such block once one call has run: only its slot
    // chunk (2 KiB) and what the call's API takes. The reference engine has no such records.
    auto interpreterRows = std::vector<isoline::api::testing::EngineRow> {};
    std::ranges::copy_if(
        isoline::api::testing::engineRows(), std::back_inserter(interpreterRows), [](auto const& candidate) {
            return candidate.engine == isoline::runtime::ExecutionEngine::Interpreter;
        });
    auto const row = GENERATE_COPY(from_range(interpreterRows));
    INFO(row.name);
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = {}, .results = { I32 } });
    builder.function(0, {}, { 0x10, 0x01 });
    builder.function(0, {}, { 0x41, 0x2A });
    builder.exportFunction("f", 0);
    auto const engine =
        isoline::api::Engine { isoline::api::testing::contract::configOf(isoline::api::StoreLimits {}, row) };
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto const module = engine.load(builder.build());
    REQUIRE(module.has_value());
    auto const instance = store.instantiateByPosition(*module, {});
    REQUIRE(instance.has_value());
    auto const function = instance->function("f");
    REQUIRE(function.has_value());
    auto results = std::array<isoline::runtime::Value, 1> {};
    REQUIRE(store.call(*function, {}, results).has_value());
    constexpr auto Calls = std::size_t { 16 };
    auto const scope = AllocationScope {};
    for ([[maybe_unused]] auto const call: std::views::iota(std::size_t { 0 }, Calls))
        REQUIRE(store.call(*function, {}, results).has_value());
    CHECK(results[0] == isoline::runtime::Value { isoline::runtime::I32 { 42 } });
    auto const perCall = scope.allocatedBytes() / Calls;
    CAPTURE(perCall);
    CHECK(perCall < isoline::interpreter::FrameBlockRecords * isoline::interpreter::FrameRecordBytes);
}

TEST_CASE("MemoryBounds.instantiateRefusesHostMemoryWhilePreparing", "[host-memory]")
{
    // A module of no imports and 300 distinct types: its first allocations are runtime::instantiate()'s
    // preparation (the TypeIds alone take 1'200 bytes). Every budget below that runs out there, before
    // the store changes: each is refused as HostMemoryExhausted, leaving the store as it was.
    using isoline::api::HostMemoryExhausted;
    using isoline::api::InstantiateError;
    constexpr auto TypeCount = uint32_t { 300 };
    auto builder = ModuleBuilder {};
    for (auto const arity: std::views::iota(uint32_t { 0 }, TypeCount))
        builder.type(FuncType { .params = std::vector<ValueType>(arity, I32), .results = {} });
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store = isoline::api::Store { engine, allocator };
    auto const module = engine.load(builder.build());
    REQUIRE(module.has_value());
    auto& runtime = isoline::api::testing::runtimeOf(store);
    auto const typesBefore = runtime.typeCount();
    // Made before any budget: an empty std::map allocates its head node in some standard libraries
    // (MSVC's), which is no part of what instantiation holds.
    auto const imports = isoline::api::Imports {};

    for (auto budget = std::size_t { 0 }; budget < TypeCount * sizeof(uint32_t); budget += 8)
    {
        auto const result = [&] {
            auto const limit = AllocationLimit { budget };
            return store.instantiate(*module, imports);
        }();
        CAPTURE(budget);
        REQUIRE_FALSE(result.has_value());
        CHECK(result.error() == InstantiateError { HostMemoryExhausted {} });
        CHECK(runtime.moduleInstanceCount() == 0);
        CHECK(runtime.typeCount() == typesBefore);
    }
    // A container asked past its max_size() there is refused alike.
    auto const pastMaxSize = [&] {
        auto const limit = AllocationLimit { 0, RefusalException::LengthError };
        return store.instantiate(*module, imports);
    }();
    REQUIRE_FALSE(pastMaxSize.has_value());
    CHECK(pastMaxSize.error() == InstantiateError { HostMemoryExhausted {} });
    CHECK(runtime.typeCount() == typesBefore);
    CHECK(store.instantiate(*module, imports).has_value());
    CHECK(runtime.typeCount() == typesBefore + TypeCount);
}

namespace
{

/// The bytes of one page of the default page size.
constexpr auto PageBytes = uint64_t { 65'536 };

/// An allocator that hands out memories of one page made beforehand, so that handing one out allocates
/// nothing: what a store does after it is the only allocation a define is left to refuse.
class PremadeMemoryAllocator final: public isoline::runtime::IMemoryAllocator
{
  public:
    /// Makes @p count memories of one page.
    explicit PremadeMemoryAllocator(std::size_t count)
    {
        auto heap = isoline::runtime::HeapMemoryAllocator {};
        auto const request = isoline::runtime::MemoryRequest { .type = {},
                                                               .initialBytes = PageBytes,
                                                               .maximumBytes = PageBytes,
                                                               .requiredGuardBytes = 0,
                                                               .requiredTailBytes = 0 };
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, count))
        {
            auto memory = heap.allocate(request);
            REQUIRE(memory.has_value());
            _memories.push_back(std::move(*memory));
        }
    }

    /// The next memory made beforehand; Embedder once none is left, or for a size other than one page.
    [[nodiscard]] std::expected<std::unique_ptr<isoline::runtime::ILinearMemory>, isoline::runtime::Refusal>
    allocate(isoline::runtime::MemoryRequest const& request) noexcept override
    {
        if (_memories.empty() || request.initialBytes != PageBytes)
            return std::unexpected { isoline::runtime::Refusal::Embedder };
        auto memory = std::move(_memories.back());
        _memories.pop_back();
        return memory;
    }

  private:
    std::vector<std::unique_ptr<isoline::runtime::ILinearMemory>> _memories; ///< What is left to hand out.
};

/// The most defines a host-memory case tries: more than a store's container records per allocation, on
/// every standard library, so that one of them must allocate.
constexpr auto DefineAttempts = std::size_t { 256 };

/// Defines entities with @p define under an allocation budget of @p budget bytes each, until one is
/// refused, which must be as HostMemoryExhausted.
/// @return How many were defined before the refusal.
template <typename Define>
std::size_t defineUntilRefused(Define const& define, std::size_t budget, RefusalException refusal)
{
    for (auto const attempt: std::views::iota(std::size_t { 0 }, DefineAttempts))
    {
        auto const defined = [&] {
            auto const limit = AllocationLimit { budget, refusal };
            return define();
        }();
        if (!defined)
        {
            CHECK(defined.error() == isoline::api::DefineError { isoline::api::HostMemoryExhausted {} });
            return attempt;
        }
    }
    FAIL("no define was refused");
    return DefineAttempts;
}

} // namespace

TEST_CASE("MemoryBounds.defineRefusesHostMemoryLeavingTheStoreUnchanged", "[host-memory]")
{
    // The host runs out of memory where a define records its entity in the store, after the entity's own
    // storage is made: each define is refused as HostMemoryExhausted, and the store is as it was, nothing
    // recorded and nothing charged, so the next define takes the address the refused one would have.
    using isoline::api::MemoryType;
    auto const row = GENERATE(from_range(isoline::api::testing::engineRows()));
    for (auto const refusal: { RefusalException::BadAlloc, RefusalException::LengthError })
    {
        CAPTURE(refusal);
        auto const engine = isoline::api::Engine { isoline::api::testing::contract::configOf(
            isoline::api::StoreLimits {}, row) };
        auto allocator = PremadeMemoryAllocator { DefineAttempts + 1 };
        auto store = isoline::api::Store { engine, allocator };
        auto& runtime = isoline::api::testing::runtimeOf(store);
        auto const onePage = isoline::binary::Limits { .min = 1, .max = std::nullopt, .addressType = {} };

        auto const defineMemory = [&] {
            return store.defineMemory(MemoryType { .limits = onePage });
        };
        auto const memories = defineUntilRefused(defineMemory, 0, refusal);
        CHECK(runtime.memoryCount() == memories);
        CHECK(store.used(isoline::api::Limit::MemoryBytes) == memories * PageBytes);
        auto const memory = defineMemory();
        REQUIRE(memory.has_value());
        CHECK(memory->address() == memories);

        // A table of one element: its elements are allocated within the budget, its record past it.
        auto const funcRef = isoline::binary::FuncRef;
        auto const null =
            isoline::runtime::Ref { .kind = isoline::runtime::RefKind::Null, .heap = {}, .address = 0 };
        auto const defineTable = [&] {
            return store.defineTable(isoline::binary::TableType { .element = funcRef, .limits = onePage },
                                     null);
        };
        auto const tables = defineUntilRefused(defineTable, sizeof(isoline::runtime::Ref), refusal);
        CHECK(runtime.tableCount() == tables);
        CHECK(store.used(isoline::api::Limit::TableElements) == tables);
        auto const table = defineTable();
        REQUIRE(table.has_value());
        CHECK(table->address() == tables);

        auto const defineGlobal = [&] {
            return store.defineGlobal(
                isoline::binary::GlobalType { .type = I32, .mutability = isoline::binary::Mutability::Const },
                isoline::runtime::I32 { 1 });
        };
        auto const globals = defineUntilRefused(defineGlobal, 0, refusal);
        auto const global = defineGlobal();
        REQUIRE(global.has_value());
        CHECK(global->address() == globals);
    }
}

TEST_CASE("MemoryBounds.throwLoopReclaimsItsPayloads")
{
    // 10'000 rounds of throwing a payload of 1000 i32s, caught as an exnref and dropped, in a store of
    // 16 exceptions: the sweeps free the dropped payloads, so the loop holds about 16 of them at once,
    // where keeping every one would be some 300 MB.
    constexpr auto Params = std::size_t { 1000 };
    constexpr auto Rounds = uint32_t { 10'000 };
    constexpr auto MaxExceptions = uint32_t { 16 };
    auto body = std::vector<uint8_t> { 0x03, 0x40, 0x02, 0x69, 0x1F, 0x40, 0x01, 0x03, 0x00 };
    for ([[maybe_unused]] auto const param: std::views::iota(std::size_t { 0 }, Params))
        append(body, { 0x41, 0x00 }); // i32.const 0
    append(body,
           { 0x08,
             0x00,
             0x0B,
             0x00,
             0x0B,
             0x1A, // throw 0; end; unreachable; end; drop
             0x20,
             0x00,
             0x41,
             0x01,
             0x6B,
             0x22,
             0x00, // local 0 -= 1
             0x0D,
             0x00,
             0x0B }); // br_if 0; end
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = std::vector<ValueType>(Params, I32), .results = {} })
        .type(FuncType { .params = { I32 }, .results = {} })
        .tag(0)
        .function(1, {}, std::move(body));
    auto validated = isoline::validate::ValidatedModule::load(
        builder.build(), FeatureSet::wasm3(), isoline::binary::DecodeLimits {});
    REQUIRE(validated.has_value());
    auto allocator = isoline::runtime::HeapMemoryAllocator {};
    auto store = isoline::runtime::Store { isoline::runtime::StoreLimits { .maxExceptions = MaxExceptions },
                                           isoline::runtime::StoreServices { .allocator = allocator } };
    auto interpreter = isoline::reference::ReferenceInterpreter {};
    auto const instance = isoline::runtime::instantiate(store, interpreter, std::move(*validated), {});
    REQUIRE(instance.has_value());
    auto const function = store.moduleInstance(*instance).functions.at(0);
    auto const args = std::array<isoline::runtime::Value, 1> { isoline::runtime::I32 { .bits = Rounds } };

    auto const scope = AllocationScope {};
    auto const result = isoline::runtime::invokeChecked(store, interpreter, function, args, {});
    auto const peak = scope.peakBytes();
    REQUIRE(result.outcome.has_value());
    // The arena's payloads, each a vector of Params values that may hold twice what it uses, and the
    // stacks, which hold one payload at a time.
    auto const budget =
        (std::size_t { MaxExceptions + 2 } * 2 * Params * sizeof(isoline::runtime::Value)) + FixedBytes;
    CAPTURE(peak, budget);
    CHECK(peak <= budget);
    CHECK(store.liveExceptions() <= MaxExceptions);
}

namespace
{

/// The bytes decoding a name section, and writing it again, may hold per byte of its payload.
///
/// Measured under Clang/libstdc++ with ASan, the densest payload is manyNames: about 23 bytes per byte (a
/// two-byte entry becomes a 40-byte NameAssoc or a 32-byte IndirectNameMap, and a vector holds up to
/// twice what it uses). Long names cost about one byte per byte. The bound leaves room for larger
/// standard library types, and stays below what reserving a claimed count would hold (40 bytes per
/// byte of lyingNameCount) and far below storage addressed by index (gigabytes for sparseLongNames).
constexpr auto BytesPerNameSectionByte = std::size_t { 64 };

/// Decodes the name section of @p bytes, and writes it again, and checks that neither held more than
/// BytesPerNameSectionByte per byte of its payload.
/// @return The names.
isoline::binary::NameSection checkNameCodecLinear(std::vector<std::byte> const& bytes)
{
    auto const module = isoline::binary::decodeModule(bytes, FeatureSet::wasm3());
    REQUIRE(module.has_value());
    REQUIRE(module->customs.size() == 1);
    auto const& payload = module->customs[0].bytes;
    auto const budget = (BytesPerNameSectionByte * payload.size()) + FixedBytes;

    // The budget is enforced, not only measured: a codec that would hold more is refused the
    // allocation that crosses it (bad_alloc, which fails the test) before the host commits it.
    auto names = std::expected<isoline::binary::NameSection, isoline::binary::DecodeError> {};
    auto reencoded = std::vector<std::byte> {};
    auto codecBytes = std::size_t { 0 };
    {
        auto const scope = AllocationScope { budget };
        names = isoline::binary::decodeNameSection(payload);
        if (names)
            reencoded = isoline::binary::encodeNameSection(*names);
        codecBytes = scope.peakBytes();
    }
    CAPTURE(payload.size(), budget, codecBytes);
    REQUIRE(names.has_value());
    CHECK(codecBytes <= budget);
    CHECK(reencoded == payload);
    return std::move(*names);
}

} // namespace

TEST_CASE("MemoryBounds.nameSectionIsLinear")
{
    // 20 000 empty function names and as many empty local maps, two to four bytes each.
    auto const names = checkNameCodecLinear(manyNames(20'000));
    CHECK(names.direct[static_cast<std::size_t>(isoline::binary::NameKind::Function)].size() == 20'000);
    CHECK(names.indirect[static_cast<std::size_t>(isoline::binary::NameKind::Local)].size() == 20'000);
}

TEST_CASE("MemoryBounds.sparseNamesAreNotAddressedByIndex")
{
    // 2000 functions and locals named by 256-byte names at indices up to 2^32 - 1: storage addressed
    // by index would ask for about 160 GiB at once, and a copy per name of what came before for
    // megabytes per name; the budgeted scope refuses either at the first allocation past 64 MiB.
    auto const names = checkNameCodecLinear(sparseLongNames(2000, 256));
    auto const& functions = names.direct[static_cast<std::size_t>(isoline::binary::NameKind::Function)];
    REQUIRE(functions.size() == 2000);
    CHECK(functions.back().index > 4'290'000'000U);
}

TEST_CASE("MemoryBounds.nameCountsAreNotTrusted")
{
    // A count of 1 MiB entries in 1 MiB of bytes that fail at the first index: nothing is reserved for
    // the entries the count claims.
    auto const bytes = lyingNameCount(1024 * 1024);
    auto const module = isoline::binary::decodeModule(bytes, FeatureSet::wasm3());
    REQUIRE(module.has_value());
    auto const& payload = module->customs[0].bytes;
    auto names = std::expected<isoline::binary::NameSection, isoline::binary::DecodeError> {};
    auto codecBytes = std::size_t { 0 };
    {
        auto const scope = AllocationScope { FixedBytes };
        names = isoline::binary::decodeNameSection(payload);
        codecBytes = scope.peakBytes();
    }
    REQUIRE(!names.has_value());
    CHECK(names.error().code == isoline::binary::DecodeErrorCode::IntegerTooLarge);
    CAPTURE(codecBytes);
    CHECK(codecBytes <= FixedBytes);

    // A count above the bytes the subsection has left is refused before anything is read.
    // Function names: two bytes, a count of three, and one byte.
    auto const overclaimed = std::vector<std::byte> {
        std::byte { 0x01 }, std::byte { 0x02 }, std::byte { 0x03 }, std::byte { 0x00 }
    };
    auto const refused = isoline::binary::decodeNameSection(overclaimed);
    REQUIRE(!refused.has_value());
    CHECK(refused.error().code == isoline::binary::DecodeErrorCode::LengthOutOfBounds);
}

// The interpreter's bounds (docs/interpreter.md, "The published bounds"). Lowering a module holds at most
// interpreter::loweringPeakBound() of it at once, which is linear in the module, and never more than
// LoadLimits::maxCompileBytes: each module below is loaded with exactly its bound as the compile budget, so a
// lowering that held a byte more is refused, and the lowering memory, counted, peaks within it. The shapes
// are the hostile ones of Tasks 6, 7 and 13 (interpreter/testing/HostileModules.hpp) and the validator's
// branch-cost bodies.

namespace
{

/// The most bytes lowering's peak bound may name per byte of the module: the bound is linear, with the
/// constants of the published bounds and of lowering's records. The largest of the shapes below, the
/// exnref locals around three million calls, names 88 per byte; the measured peaks are about two thirds of
/// their bounds, the copies that fit a function's code and records to their size being the slack.
constexpr auto LoweringBoundBytesPerModuleByte = uint64_t { 128 };

/// Loads @p bytes on an interpreter engine of every feature whose compile budget is the module's
/// loweringPeakBound(), and checks that it loads, the lowering memory peaking within the bound, and that the
/// bound is linear in the module. A module whose peak passes the default budget, LoadLimits {}, is refused
/// with it (CompileLimitExceeded), at the budget, not past it.
void checkLoweringWithinItsBound(std::vector<std::byte> const& bytes)
{
    auto const validated =
        isoline::validate::ValidatedModule::load(bytes, FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(validated.has_value());
    auto const bound = isoline::interpreter::loweringPeakBound(**validated);
    CAPTURE(bytes.size(), bound);
    CHECK(bound <= (LoweringBoundBytesPerModuleByte * bytes.size()) + FixedBytes);
    auto const memory = std::make_shared<isoline::interpreter::testing::CountingResource>();
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {
        .features = FeatureSet::all(),
        .load = isoline::api::LoadLimits { .maxCompileBytes = bound },
        .loweringMemory = memory } };
    auto const module = engine.load(bytes);
    auto const peak = memory->peak();
    CAPTURE(peak);
    REQUIRE(module.has_value());
    CHECK(peak <= bound);
    auto const defaultBudget = isoline::api::LoadLimits {}.maxCompileBytes;
    if (bound <= defaultBudget)
        return;
    // Past the default budget the bound says nothing; the peak decides.
    auto const defaultMemory = std::make_shared<isoline::interpreter::testing::CountingResource>();
    auto const defaultEngine = isoline::api::Engine { isoline::api::EngineConfig {
        .features = FeatureSet::all(), .loweringMemory = defaultMemory } };
    auto const atDefault = defaultEngine.load(bytes);
    CHECK(atDefault.has_value() == (peak <= defaultBudget));
    CHECK(defaultMemory->peak() <= defaultBudget);
    if (!atDefault.has_value())
        CHECK(std::holds_alternative<isoline::api::CompileLimitExceeded>(atDefault.error()));
}

/// checkLoweringWithinItsBound() of @p builder's module.
void checkLoweringWithinItsBound(ModuleBuilder const& builder)
{
    checkLoweringWithinItsBound(builder.build());
}

/// How long an interpreter engine of every feature takes to load @p bytes.
std::chrono::steady_clock::duration loadTime(std::vector<std::byte> const& bytes)
{
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig { .features = FeatureSet::all() } };
    auto const start = std::chrono::steady_clock::now();
    auto const module = engine.load(bytes);
    auto const elapsed = std::chrono::steady_clock::now() - start;
    REQUIRE(module.has_value());
    return elapsed;
}

} // namespace

TEST_CASE("MemoryBounds.fastLoweringIsLinear", "[lowering-bounds]")
{
    namespace hostile = isoline::interpreter::testing;
    SECTION("forwarded locals")
    {
        checkLoweringWithinItsBound(hostile::forwardedStack(50'000, 50'000, 1'000'000));
    }
    SECTION("a 7 MB body of constants and drops")
    {
        checkLoweringWithinItsBound(hostile::constantsAndDrops(7'000'000));
    }
    SECTION("100'000 nested blocks, loops and ifs")
    {
        for (auto const opcode: { uint8_t { 0x02 }, uint8_t { 0x03 }, uint8_t { 0x04 } })
            checkLoweringWithinItsBound(hostile::nestedBlocks(100'000, opcode));
    }
    SECTION("branches and br_tables aimed at labels of 1'000 values")
    {
        checkLoweringWithinItsBound(hostile::branchesWithValues(1'000, 100'000));
        checkLoweringWithinItsBound(hostile::branchTableWithValues(1'000, 65'520));
        checkLoweringWithinItsBound(hostile::reenteredBlocks(1'000, 20'000, 0x02));
        checkLoweringWithinItsBound(hostile::reenteredBlocks(1'000, 20'000, 0x04));
    }
    SECTION("exception records")
    {
        checkLoweringWithinItsBound(hostile::exnrefLocalsAroundCalls(50'000, 3'000'000));
        checkLoweringWithinItsBound(hostile::nestedTryTablesAroundCalls(50'000, 1'000'000));
    }
    SECTION("a million br_ifs")
    {
        // The validator's branch-cost shapes: a million br_ifs to a label of one value, and of a thousand.
        checkLoweringWithinItsBound(brIfsToWideLabel(1, 1'000'000));
        checkLoweringWithinItsBound(brIfsToWideLabel(1000, 1'000'000));
    }
    SECTION("functions of 50'000 declared locals")
    {
        checkLoweringWithinItsBound(declaredLocalRuns(20'000, 50'000));
    }
}

TEST_CASE("MemoryBounds.brOnNullStartsNoChainPastItsReservation")
{
    // A br_on_null pops a forwarded local and pushes it again, which starts its chain anew: lowering reserves
    // the chains a function starts for those too (and loweringPeakBound() counts them), so a body of one
    // local.get and 64 br_on_nulls allocates exactly as often as one of a single br_on_null. Reserved for the
    // local.get alone, the chains grew past it, one reallocation at each doubling.
    namespace code = isoline::binary::testing;
    auto const allocationsOf = [](std::size_t branches) {
        auto body = code::localGet(0);
        for ([[maybe_unused]] auto const branch: std::views::iota(std::size_t { 0 }, branches))
            body.insert(body.end(), { 0xD5, 0x00 });
        auto module = ModuleBuilder {};
        module.type(FuncType { .params = { isoline::binary::FuncRef }, .results = {} });
        module.function(0, {}, code::code({ body, code::drop() }));
        auto const memory = std::make_shared<isoline::interpreter::testing::CountingResource>();
        auto const engine = isoline::api::Engine { isoline::api::EngineConfig { .features = FeatureSet::all(),
                                                                                .loweringMemory = memory } };
        REQUIRE(engine.load(module.build()).has_value());
        return memory->allocations();
    };
    CHECK(allocationsOf(64) == allocationsOf(1));
}

TEST_CASE("MemoryBounds.declaredLocalsCostNoLoweringTime")
{
    // 20'000 functions of 50'000 declared locals each, six bytes a function: lowering costs each the chains
    // it starts, none here, not its locals. With a chain table per function, assigned for every local, it
    // wrote 10^9 heads for a module of 120 KB. Measured against the same functions of one local each, on the
    // same machine: both load in about the same time. The two are loaded in turn, and each takes its best of
    // Runs loads, so that a change of the machine's load falls on both alike and a single slow load decides
    // nothing.
    constexpr auto Functions = uint32_t { 20'000 };
    constexpr auto Runs = 5;
    auto const hostileBytes = declaredLocalRuns(Functions, 50'000);
    auto const controlBytes = declaredLocalRuns(Functions, 1);
    auto hostile = std::chrono::steady_clock::duration::max();
    auto control = std::chrono::steady_clock::duration::max();
    for ([[maybe_unused]] auto const run: std::views::iota(0, Runs))
    {
        hostile = std::min(hostile, loadTime(hostileBytes));
        control = std::min(control, loadTime(controlBytes));
    }
    INFO("hostile " << std::chrono::duration<double>(hostile).count() << " s, control "
                    << std::chrono::duration<double>(control).count() << " s");
    CHECK(hostile < 3 * control);
}

TEST_CASE("MemoryBounds.fastSlotStackIsBounded")
{
    // f(n) = f(n) + 1, recursing until the stack budget of 100'000 values runs out: every value is a number,
    // one slot, so the slot chunks hold at most twice the budget and one grown chunk (docs/interpreter.md,
    // "The slot stack is per invocation and chunked"), on every dispatch.
    constexpr auto MaxStackValues = uint64_t { 100'000 };
    auto module = ModuleBuilder {};
    module.type(FuncType { .params = { I32 }, .results = { I32 } });
    module.function(0,
                    {},
                    isoline::binary::testing::code({ isoline::binary::testing::localGet(0),
                                                     isoline::binary::testing::call(0),
                                                     isoline::binary::testing::i32Const(1),
                                                     { 0x6A } }));
    auto const dispatch = GENERATE(from_range(isoline::interpreter::availableDispatches()));
    auto memory = isoline::interpreter::testing::CountingResource {};
    auto harness = isoline::interpreter::testing::Harness {
        module,
        isoline::interpreter::testing::EngineUnderTest { .dispatch = dispatch, .slotMemory = &memory },
        isoline::runtime::StoreLimits { .maxCallDepth = 1'000'000, .maxStackValues = MaxStackValues }
    };
    CHECK(harness.trap(0, { isoline::runtime::I32 { 1 } }) == isoline::runtime::TrapCode::CallStackExhausted);
    CAPTURE(memory.peak());
    CHECK(memory.peak() <= ((2 * MaxStackValues) + isoline::interpreter::MaximumGrownChunkSlots
                            + isoline::interpreter::FirstChunkSlots)
                               * sizeof(isoline::interpreter::Slot));
    CHECK(harness.store().chargedStackValues() == 0);
}

namespace
{

/// A guest that takes stack memory until its budget runs out, for
/// MemoryBounds.invocationsHoldNoMoreThanPublished.
struct StackShape
{
    std::string name;
    std::array<FuncType, 2> types;                         ///< Functions 1 and 2's; 1 is invoked.
    std::array<std::vector<ValueType>, 2> locals;          ///< Their declared locals.
    std::array<isoline::binary::testing::Bytes, 2> bodies; ///< Their bodies.
    uint64_t steps = 200'000;                              ///< What ends it where its stack does not.
    uint32_t invocations = 1;                              ///< How many may be in progress at once.
};

/// Allocates through this binary's operator new, which AllocationCounter counts: on Windows
/// std::pmr::new_delete_resource() calls the C++ runtime library's own, which it does not.
class CountedHeap final: public std::pmr::memory_resource
{
  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        REQUIRE(alignment <= __STDCPP_DEFAULT_NEW_ALIGNMENT__);
        return ::operator new(bytes);
    }

    void do_deallocate(void* pointer, std::size_t /*bytes*/, std::size_t /*alignment*/) override
    {
        ::operator delete(pointer);
    }

    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }
};

/// The shapes whose frames take the most memory for what they are charged. Function 0 is the host's, of no
/// parameters and results, which invokes function 1 again.
std::vector<StackShape> stackShapes()
{
    using isoline::binary::V128;
    using isoline::binary::testing::Bytes;
    using isoline::binary::testing::call;
    using isoline::binary::testing::code;
    using isoline::binary::testing::i32Const;
    using isoline::binary::testing::localGet;
    constexpr auto Wide = std::size_t { 1'000 };
    auto const none = FuncType { .params = {}, .results = {} };
    auto const wide = FuncType { .params = {}, .results = std::vector<ValueType>(Wide, V128) };
    auto const vectors = [](std::size_t count) {
        return std::vector<ValueType>(count, V128);
    };
    auto const tailCall = [](uint8_t function) {
        return Bytes { 0x12, function };
    };
    auto const drops = Bytes(Wide, uint8_t { 0x1A });
    constexpr auto NestedBlocks = std::size_t { 34'000 };
    auto nestedBlocks = Bytes {};
    for ([[maybe_unused]] auto const block: std::views::iota(std::size_t { 0 }, NestedBlocks))
        append(nestedBlocks, { 0x02, 0x40 });
    auto const unreachable = Bytes { 0x00 };
    return {
        { .name = "many small frames",
          .types = { none, none },
          .locals = {},
          .bodies = { call(1), Bytes {} } },
        { .name = "few big frames",
          .types = { none, none },
          .locals = { vectors(20'000), {} },
          .bodies = { call(1), Bytes {} } },
        { .name = "frames a little larger than a chunk's room",
          .types = { none, none },
          .locals = { vectors(140), {} },
          .bodies = { call(1), Bytes {} } },
        { .name = "a small tail callee of a big function at every level",
          .types = { none, none },
          .locals = { vectors(1), vectors(34'000) },
          .bodies = { call(2), tailCall(1) },
          .steps = 400 },
        { .name = "results no frame pushes at every other level",
          .types = { none, wide },
          .locals = {},
          .bodies = { code({ call(2), drops }), code({ call(1), unreachable }) } },
        { .name = "a big tail callee beside the big frame it replaces",
          .types = { none, none },
          .locals = { vectors(34'000), vectors(38'000) },
          .bodies = { tailCall(2), tailCall(1) },
          .steps = 50 },
        { .name = "an invocation of the host's at every level, after a big frame that returned",
          .types = { none, none },
          .locals = { std::vector<ValueType> {}, vectors(34'000) },
          .bodies = { code({ call(2), call(0) }), Bytes {} },
          .invocations = 40 },
        // Function 2 calls itself as often as global 0 says, 3 values a frame: as deep as the budget lets it
        // be, beside the frames that stay.
        { .name = "an invocation of the host's at every level, after a deep recursion that returned",
          .types = { none, none },
          .locals = {},
          .bodies = { code({ i32Const(13'000), { 0x24, 0x00 }, call(2), call(0) }),
                      code({ { 0x23, 0x00, 0x45, 0x0D, 0x00 }, // global.get 0; i32.eqz; br_if 0
                             { 0x23, 0x00 },
                             i32Const(1),
                             { 0x6B, 0x24, 0x00 }, // i32.sub; global.set 0
                             call(2) }) },
          .steps = 1'000'000,
          .invocations = 20 },
        { .name = "an invocation of the host's at every level, after nested blocks that ended",
          .types = { none, none },
          .locals = {},
          .bodies = { code({ call(2), call(0) }),
                      code({ nestedBlocks, Bytes(NestedBlocks, uint8_t { 0x0B }) }) },
          .invocations = 40 },
    };
}

} // namespace

TEST_CASE("MemoryBounds.invocationsHoldNoMoreThanPublished")
{
    using isoline::binary::testing::i32Const;
    // Every allocation of an invocation, whatever makes it, stays within the engine's heapBytesBound(): the
    // peak of the whole heap, the host's own few allocations included. The budget holds one of the big frames
    // and little beside, so that memory held for a frame that gave its charge back is past the bound.
    constexpr auto MaxStackValues = uint64_t { 40'000 };
    constexpr auto MaxCallDepth = uint32_t { 50'000 };
    auto engines = isoline::interpreter::testing::interpretersOfEachDispatch();
    engines.push_back(isoline::interpreter::testing::Reference);
    auto heap = CountedHeap {};
    auto engine = GENERATE_COPY(from_range(engines));
    engine.slotMemory = &heap;
    auto nearest = 0.0;
    for (auto const& shape: stackShapes())
    {
        CAPTURE(engine.dispatch.has_value(), shape.name);
        auto const limits = isoline::runtime::StoreLimits { .maxCallDepth = MaxCallDepth,
                                                            .maxStackValues = MaxStackValues,
                                                            .maxNestedInvocations = shape.invocations,
                                                            .maxSteps = shape.steps };
        auto const bound = engine.dispatch
                               ? isoline::interpreter::heapBytesBound({ .maxStackValues = MaxStackValues,
                                                                        .maxCallDepth = MaxCallDepth,
                                                                        .invocations = shape.invocations })
                               : isoline::reference::heapBytesBound({ .maxStackValues = MaxStackValues,
                                                                      .maxCallDepth = MaxCallDepth,
                                                                      .invocations = shape.invocations });
        auto module = ModuleBuilder {};
        module.type(FuncType { .params = {}, .results = {} });
        module.importFunction("env", "again", 0);
        module.global(
            isoline::binary::GlobalType { .type = I32, .mutability = isoline::binary::Mutability::Var },
            i32Const(0));
        for (auto const index: std::views::iota(std::size_t { 0 }, shape.bodies.size()))
            module.type(shape.types[index]);
        for (auto const index: std::views::iota(std::size_t { 0 }, shape.bodies.size()))
            module.function(static_cast<uint32_t>(index + 1), shape.locals[index], shape.bodies[index]);
        auto reentries = uint32_t { 0 };
        auto harness = isoline::interpreter::testing::Harness {
            module,
            engine,
            [&reentries](isoline::runtime::Store& store) {
                auto const again = store.addHostFunction(
                    FuncType { .params = {}, .results = {} },
                    isoline::runtime::makeHostFunction([&reentries](
                                                           isoline::runtime::HostContext& context,
                                                           std::span<isoline::runtime::Value const>,
                                                           std::span<isoline::runtime::Value>) noexcept {
                        ++reentries;
                        auto const& caller = context.store().moduleInstance(context.callerInstance().value());
                        return context.invoke(caller.functions.at(1), {}, {});
                    }));
                return std::vector { isoline::runtime::ExternValue {
                    .kind = isoline::binary::ExternKind::Func, .address = again.value() } };
            },
            limits
        };
        auto const scope = AllocationScope {};
        auto const outcome = harness.outcome(1);
        auto const peak = scope.peakBytes();
        REQUIRE_FALSE(outcome.has_value());
        REQUIRE(std::holds_alternative<isoline::runtime::Trap>(outcome.error()));
        auto const code = std::get<isoline::runtime::Trap>(outcome.error()).code;
        auto const steps = harness.store().used(isoline::runtime::Limit::Steps);
        CAPTURE(static_cast<int>(code), steps);
        CAPTURE(peak, bound, 100 * peak / bound);
        CHECK(peak <= bound);
        // It nested as deep as it may: nothing else ended it before.
        if (shape.invocations > 1)
            CHECK(reentries >= shape.invocations);
        nearest = std::max(nearest, static_cast<double>(peak) / static_cast<double>(bound));
    }
    // It is no wild overestimate either: a shape comes near enough to tell a factor lost.
    CAPTURE(nearest);
    CHECK(nearest > 0.2);
}

namespace
{

/// The parameters, and the results, of a wide host function.
constexpr auto WideArity = std::size_t { 1'000 };

/// (i64 × WideArity) -> (i64 × WideArity).
FuncType wideType()
{
    auto const values = std::vector<ValueType>(WideArity, isoline::binary::I64);
    return FuncType { .params = values, .results = values };
}

/// What an invocation away from its code may hold more than one that never made a wide host call or a deep
/// recursion: its spare slot chunk, and little room in each list. It is far less than the wide call's
/// arguments and results take, or the recursion's frame records.
constexpr auto SpareBytes = std::size_t { 16 } * 1024;
static_assert(2 * WideArity * sizeof(isoline::runtime::Value) > 2 * SpareBytes);

/// Notes the bytes live at the newest FunctionEntry poll.
class LiveAtEntry final: public isoline::runtime::IPollObserver
{
  public:
    void onPoll(isoline::runtime::PollSite site) noexcept override
    {
        if (site == isoline::runtime::PollSite::FunctionEntry)
            _live = isoline::testing::allocationCounts().liveBytes;
    }

    /// @return The bytes; 0 before the first poll.
    [[nodiscard]] std::size_t live() const noexcept { return _live; }

  private:
    std::size_t _live = 0;
};

} // namespace

TEST_CASE("MemoryBounds.aWideHostCallsValuesAreGivenBack")
{
    // Function 2 calls the wide host function where its argument is not 0, then waits (for a value that is
    // not there, so not at all), then calls the narrow one. Once the wide call returned, its charge was given
    // back: what its arguments and results took is not held during the wait, seen at the poll after it, nor
    // during the narrow call. Nor is it between invocations, where the wide call is the last (function 3).
    using isoline::binary::testing::Bytes;
    using isoline::binary::testing::call;
    using isoline::binary::testing::code;
    using isoline::binary::testing::i32Const;
    using isoline::binary::testing::localGet;
    auto engines = isoline::interpreter::testing::interpretersOfEachDispatch();
    engines.push_back(isoline::interpreter::testing::Reference);
    auto const engine = GENERATE_COPY(from_range(engines));
    auto const waits = GENERATE(false, true);
    CAPTURE(engine.dispatch.has_value(), waits);

    auto wideCall = Bytes {};
    for ([[maybe_unused]] auto const parameter: std::views::iota(std::size_t { 0 }, WideArity))
        append(wideCall, isoline::binary::testing::i64Const(0));
    append(wideCall, call(0));
    append(wideCall, Bytes(WideArity, uint8_t { 0x1A }));
    // memory.atomic.wait32 of address 0 for the value 1, its result dropped.
    auto const wait = code({ i32Const(0), i32Const(1), { 0x42, 0x00, 0xFE, 0x01, 0x02, 0x00, 0x1A } });
    auto module = ModuleBuilder {};
    module.type(wideType());
    module.type(FuncType { .params = {}, .results = {} });
    module.type(FuncType { .params = { I32 }, .results = {} });
    module.importFunction("env", "wide", 0);
    module.importFunction("env", "narrow", 1);
    module.memory(isoline::binary::MemoryType {
        .limits = { .min = 1, .max = 1, .addressType = isoline::binary::AddressType::I32 },
        .sharing = isoline::binary::Sharing::Shared });
    module.function(
        2, {}, code({ localGet(0), { 0x04, 0x40 }, wideCall, { 0x0B }, waits ? wait : Bytes {}, call(1) }));
    module.function(2, {}, code({ localGet(0), { 0x04, 0x40 }, wideCall, { 0x0B } }));

    auto atEntry = LiveAtEntry {};
    auto atNarrow = std::size_t { 0 };
    auto harness = isoline::interpreter::testing::Harness {
        module,
        engine,
        [&atNarrow](isoline::runtime::Store& store) {
            auto const add = [&store](FuncType type, auto function) {
                auto const address =
                    store.addHostFunction(std::move(type), isoline::runtime::makeHostFunction(function));
                return isoline::runtime::ExternValue { .kind = isoline::binary::ExternKind::Func,
                                                       .address = address.value() };
            };
            using Outcome = std::expected<void, isoline::runtime::Abrupt>;
            return std::vector {
                add(wideType(),
                    [](isoline::runtime::HostContext&,
                       std::span<isoline::runtime::Value const>,
                       std::span<isoline::runtime::Value> results) noexcept -> Outcome {
                        std::ranges::fill(results, isoline::runtime::Value { isoline::runtime::I64 { 0 } });
                        return {};
                    }),
                add(FuncType { .params = {}, .results = {} },
                    [&atNarrow](isoline::runtime::HostContext&,
                                std::span<isoline::runtime::Value const>,
                                std::span<isoline::runtime::Value>) noexcept -> Outcome {
                        atNarrow = isoline::testing::allocationCounts().liveBytes;
                        return {};
                    }),
            };
        },
        isoline::runtime::StoreLimits {},
        &atEntry
    };
    struct Live
    {
        std::size_t afterWait = 0; ///< At the narrow call's poll, before the call sizes its buffers.
        std::size_t inHost = 0;    ///< In the narrow host function.
        std::size_t after = 0;     ///< After an invocation whose last host call is the wide one.
    };
    auto const liveOf = [&](uint32_t wide) {
        auto live = Live {};
        REQUIRE(harness.outcome(2, { isoline::runtime::I32 { wide } }).has_value());
        live.afterWait = atEntry.live();
        live.inHost = atNarrow;
        REQUIRE(harness.outcome(3, { isoline::runtime::I32 { wide } }).has_value());
        live.after = isoline::testing::allocationCounts().liveBytes;
        return live;
    };
    std::ignore = liveOf(0);
    auto const narrow = liveOf(0);
    auto const wide = liveOf(1);
    if (waits)
        CHECK(wide.afterWait <= narrow.afterWait + SpareBytes);
    CHECK(wide.inHost <= narrow.inHost + SpareBytes);
    CHECK(wide.after <= narrow.after + SpareBytes);
}

TEST_CASE("MemoryBounds.aPausedGuestHoldsNothingOfWhatReturned")
{
    // Main recurses deep and calls the wide host function where its argument is not 0, then stops at a nop or
    // traps. A debugger's client may call the guest there: neither the recursion's frame records nor the
    // host call's values are held.
    using isoline::debug::PausedGuest;
    using isoline::debug::Resume;
    using isoline::debug::testing::DebuggedGuest;
    auto const traps = GENERATE(false, true);
    auto const dispatch = GENERATE(from_range(isoline::interpreter::availableDispatches()));
    CAPTURE(traps);
    auto const repeated = [](std::string_view text) {
        auto all = std::string {};
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, WideArity))
            all += text;
        return all;
    };
    auto const wat = std::format(R"((module
        (type $wide (func (param{0}) (result{0})))
        (import "host" "wide" (func $wide (type $wide)))
        (func $deep (param i32)
            (if (local.get 0) (then (call $deep (i32.sub (local.get 0) (i32.const 1))))))
        (func (export "main") (param i32) (result i32)
            (if (local.get 0) (then (call $deep (i32.const 5000)) {1} (call $wide) {2}))
            {3} (local.get 0))))",
                                 repeated(" i64"),
                                 repeated("(i64.const 0) "),
                                 repeated("drop "),
                                 traps ? "unreachable" : "nop");
    auto debugged = DebuggedGuest { dispatch,
                                    { .traps = isoline::debug::StopOnTrap::Yes },
                                    isoline::api::StoreLimits { .maxCallDepth = 10'000 } };
    debugged.imports.define(
        "host",
        "wide",
        wideType(),
        isoline::runtime::makeHostFunction([](isoline::runtime::HostContext&,
                                              std::span<isoline::runtime::Value const> args,
                                              std::span<isoline::runtime::Value> results) noexcept
                                               -> std::expected<void, isoline::runtime::Abrupt> {
            std::ranges::copy(args, results.begin());
            return {};
        }));
    auto const module = debugged.load("a", wat);
    auto const instance = debugged.instantiate(module);
    if (!traps)
    {
        auto const& body = module.decoded.code[1].body;
        auto const nop =
            std::ranges::find(body, isoline::binary::Opcode::Nop, &isoline::binary::Instruction::opcode);
        REQUIRE(nop != body.end());
        std::ignore = debugged.breakAt(module, 1, static_cast<uint32_t>(nop - body.begin()));
    }
    auto live = std::size_t { 0 };
    auto pauses = 0;
    debugged.intercept = [&](PausedGuest&) -> std::optional<Resume> {
        live = isoline::testing::allocationCounts().liveBytes;
        ++pauses;
        return Resume {};
    };
    auto const liveOf = [&](uint32_t argument) {
        auto const outcome = debugged.call(instance, "main", argument);
        CHECK(outcome.has_value() != traps);
        return live;
    };
    std::ignore = liveOf(0);
    auto const little = liveOf(0);
    auto const much = liveOf(1);
    CHECK(pauses == 3);
    CHECK(much <= little + SpareBytes);
}

namespace
{

/// A chain of @p length types: @p bottom, then each (func (param (ref null $previous))).
std::vector<FuncType> typeChain(std::size_t length, FuncType bottom)
{
    auto types = std::vector<FuncType> {};
    types.reserve(length);
    types.push_back(std::move(bottom));
    for ([[maybe_unused]] auto const level: std::views::iota(std::size_t { 1 }, length))
        types.push_back(FuncType { .params = { isoline::binary::concreteRef(
                                       static_cast<uint32_t>(types.size() - 1), Nullable::Yes) },
                                   .results = {} });
    return types;
}

/// The bytes of a module whose type section is @p types.
std::size_t moduleBytesOf(std::vector<FuncType> const& types)
{
    auto builder = ModuleBuilder {};
    for (auto const& type: types)
        builder.type(type);
    return builder.build().size();
}

} // namespace

TEST_CASE("TypeMatching.diagonalChainsLinearMemory")
{
    // The top of one chain queried against every level of another, which differs at its bottom: each
    // query a new pair, the shape that drove a per-pair memo to n^2 / 2 pairs. Building the two
    // sections' joint space and answering every query holds what loading the two modules may
    // (BytesPerModuleByte), and grows with n alone: the peak at 2n within 2.2 x the peak at n.
    auto const peakOf = [](std::size_t length) {
        auto const sub = typeChain(length, FuncType {});
        auto const super = typeChain(length, FuncType { .params = { I32 }, .results = {} });
        auto const budget = FixedBytes + (BytesPerModuleByte * (moduleBytesOf(sub) + moduleBytesOf(super)));
        auto const subSection = isoline::binary::testing::functionSectionOf(sub);
        auto const superSection = isoline::binary::testing::functionSectionOf(super);
        auto const scope = AllocationScope {};
        {
            auto const limit = AllocationLimit { budget };
            auto const matcher = isoline::validate::TypeMatcher { subSection, superSection };
            for (auto const level: std::views::iota(std::size_t { 0 }, length))
                REQUIRE_FALSE(
                    matcher.matches(static_cast<uint32_t>(length - 1), static_cast<uint32_t>(level)));
        }
        return scope.peakBytes();
    };
    auto const single = peakOf(10'000);
    auto const twice = peakOf(20'000);
    CHECK(twice * 10 <= single * 22);
}

TEST_CASE("MemoryBounds.internRefusedMidwayLeavesTheTypesWhole", "[host-memory]")
{
    // Interning a group allocates: its depths, its resolved types, their displays, the group's map node,
    // the types' room, and the displays' own storage, which grows by blocks and by doubling, so the store
    // starts at every size up to past those boundaries. A refusal at any of them leaves the store's types,
    // displays and groups as they were, so another group interned next gets the same TypeId and its own
    // display there, not one the refused group left behind.
    using isoline::binary::FieldType;
    using isoline::binary::Finality;
    using isoline::binary::StructType;
    using isoline::binary::SubType;
    // The root's group is built once: GCC 14 at -O3 misreads a copy of a SubType made in the loop below as a
    // null dereference (-Wnull-dereference).
    auto const rootGroup = std::array { SubType { .finality = Finality::Open, .composite = StructType {} } };
    auto const& root = rootGroup.front();
    // (struct (field i32) × count): one distinct final type per count.
    auto const filler = [](std::size_t count) {
        return SubType { .composite = StructType {
                             .fields = std::vector(count, FieldType { .storage = { .value = I32 } }) } };
    };
    auto belowRoot = root;
    belowRoot.supertype = 0;
    auto belowThat = root;
    belowThat.supertype = isoline::binary::intraGroupReference(0);
    // (rec (sub 0 (struct)) (sub <its first> (struct))): depths 1 and 2.
    auto const refused = std::vector { belowRoot, belowThat };
    // (struct (field i64)): depth 0, unlike every filler.
    auto const other = std::vector { SubType {
        .composite =
            StructType { .fields = { FieldType { .storage = { .value = isoline::binary::I64 } } } } } };

    auto refusals = 0;
    for (auto const held: std::views::iota(uint32_t { 1 }, uint32_t { 40 }))
    {
        auto internedWithin = std::optional<std::size_t> {};
        for (auto budget = std::size_t { 0 }; budget <= std::size_t { 64 } << 10; budget += 8)
        {
            auto allocator = isoline::runtime::HeapMemoryAllocator {};
            auto store =
                isoline::runtime::Store { isoline::runtime::StoreLimits {},
                                          isoline::runtime::StoreServices { .allocator = allocator } };
            REQUIRE(store.internRecursionGroup(rootGroup) == 0U);
            for (auto const count: std::views::iota(uint32_t { 1 }, held))
                REQUIRE(store.internRecursionGroup(std::array { filler(count) }) == count);
            auto const isInterned = [&] {
                try
                {
                    auto const limit = AllocationLimit { budget };
                    return store.internRecursionGroup(refused).has_value();
                }
                catch (std::bad_alloc const&)
                {
                    return false;
                }
            }();
            if (isInterned)
            {
                internedWithin = budget;
                break;
            }
            CAPTURE(held, budget);
            ++refusals;
            CHECK(store.typeCount() == held);
            CHECK(store.findRecursionGroup(refused) == std::nullopt);
            REQUIRE(store.internRecursionGroup(other) == held);
            CHECK(store.typeCount() == held + 1);
            CHECK(store.display(held).depth == 0);
            CHECK(store.display(held).ancestors == std::vector<isoline::runtime::TypeId> { held });
            CHECK_FALSE(store.isTypeSubtype(held, 0));
        }
        CAPTURE(held);
        CHECK(internedWithin.has_value());
    }
    CAPTURE(refusals);
    CHECK(refusals > 0);
}

namespace
{

/// Address space that maps nothing and never allocates: one granule of the process's, handed out by
/// reserve(), with a count of the reservations not released yet.
class CountingVirtualMemory final: public isoline::platform::IVirtualMemory
{
  public:
    static constexpr auto Granule = uint64_t { 4096 };

    [[nodiscard]] uint64_t pageSize() const noexcept override { return Granule; }
    [[nodiscard]] uint64_t allocationGranularity() const noexcept override { return Granule; }
    [[nodiscard]] uint64_t reservableBytes() const noexcept override
    {
        return isoline::platform::reservableBytesUnder(std::nullopt);
    }
    [[nodiscard]] isoline::platform::DecommitKind decommitKind() const noexcept override
    {
        return isoline::platform::ThisPlatform.decommit;
    }

    [[nodiscard]] std::expected<isoline::platform::Region, isoline::platform::VirtualMemoryFailure> reserve(
        uint64_t bytes) noexcept override
    {
        ++outstanding;
        return isoline::platform::Region { .base = _pages->bytes.data(), .bytes = bytes };
    }

    [[nodiscard]] std::expected<void, isoline::platform::VirtualMemoryFailure> protect(
        isoline::platform::Region /*region*/, isoline::platform::Protection /*protection*/) noexcept override
    {
        return {};
    }

    [[nodiscard]] std::expected<void, isoline::platform::VirtualMemoryFailure> release(
        isoline::platform::Region /*region*/) noexcept override
    {
        --outstanding;
        return {};
    }

    int outstanding = 0; ///< Reservations not released yet.

  private:
    /// One granule, aligned to it: on the heap, so that its alignment pads no object (MSVC's C4324).
    struct Pages
    {
        alignas(Granule) std::array<std::byte, Granule> bytes {}; ///< The granule.
    };

    std::unique_ptr<Pages> _pages = std::make_unique<Pages>();
};

/// An instruction cache with nothing to synchronize.
class CoherentInstructionCache final: public isoline::platform::IInstructionCache
{
  public:
    [[nodiscard]] std::expected<void, isoline::platform::InstructionCacheFailure> synchronize(
        std::span<std::byte const> /*code*/) noexcept override
    {
        return {};
    }

    void synchronizeThisThread() noexcept override {}
};

} // namespace

TEST_CASE("MemoryBounds.sealLeavesNothingMappedWhenTheHostRefusesMemory", "[host-memory]")
{
    // Every budget from nothing up to what one seal needs: a seal either succeeds, or throws the host's
    // refusal with nothing left mapped, since the pages' owner exists before the pages do.
    auto virtualMemory = CountingVirtualMemory {};
    auto jitMemory = isoline::platform::SystemJitMemory {};
    auto instructionCache = CoherentInstructionCache {};
    auto const hardware = isoline::platform::NoHardwareCapabilities {};
    auto controlFlowGuard = isoline::platform::NoControlFlowGuard {};
    auto unwindRegistration = isoline::platform::NoUnwindRegistration {};
    auto memory = isoline::execution::PlatformCodeMemory::create(
        isoline::platform::PlatformRow { .codeMemory =
                                             isoline::platform::CodeMemoryKind::ReserveWriteThenExecute },
        isoline::execution::CodeMemoryServices { .virtualMemory = virtualMemory,
                                                 .jitMemory = jitMemory,
                                                 .instructionCache = instructionCache,
                                                 .hardware = hardware,
                                                 .controlFlowGuard = controlFlowGuard,
                                                 .unwindRegistration = unwindRegistration });
    REQUIRE(memory.has_value());
    constexpr auto Code = std::array<std::byte, 32> {};
    auto refusals = 0;
    auto sealedWithin = std::optional<std::size_t> {};
    for (auto const budget: std::views::iota(std::size_t { 0 }, std::size_t { 512 }))
    {
        auto refused = false;
        {
            auto const limit = AllocationLimit { budget };
            try
            {
                auto const sealed = (*memory)->seal(isoline::execution::SealRequest { .code = Code });
                REQUIRE(sealed.has_value());
            }
            catch (std::bad_alloc const&)
            {
                refused = true;
            }
        }
        CAPTURE(budget);
        CHECK(virtualMemory.outstanding == 0);
        if (!refused)
        {
            sealedWithin = budget;
            break;
        }
        ++refusals;
    }
    CHECK(refusals > 0);
    CHECK(sealedWithin.has_value());
}
