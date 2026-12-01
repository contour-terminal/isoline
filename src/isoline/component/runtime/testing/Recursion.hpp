// SPDX-License-Identifier: Apache-2.0
#pragma once

// A component that calls itself through its own lowered export, n hops deep, each hop passing a list: what
// the call tests and the component memory suite nest component calls with, and the host stack one hop
// takes, measured, with the stack formula docs/embedding.md gives. Uses Catch2's assertions outside every
// callback, as StoreFixtures.hpp does.

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/binary/testing/Builder.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/testing/StackThread.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>

namespace isoline::component::runtime::testing
{

/// The bytes of one page of a core memory of the default page size.
inline constexpr auto PageBytes = uint32_t { 1 } << isoline::binary::DefaultPageSizeLog2;

/// A component exporting rec(n: u32, data: list<u8>) -> u32: rec calls itself n deep through a lowered
/// import of its own lifted export (a funcref table a second core module fills), each hop passing data,
/// which the overlapping realloc puts where the caller's copy lies; at depth 0 it calls the host's probe
/// and returns data's length.
/// @param memoryPages Its memory's pages: data of up to that less the 1 KiB realloc keeps below it.
/// @return Its bytes.
[[nodiscard]] inline std::vector<std::byte> recursionComponent(uint32_t memoryPages)
{
    using binary::CanonOptionKind;
    using binary::CoreInlineExport;
    using binary::CoreSort;
    using binary::DefinedValueType;
    using binary::ExternDesc;
    using binary::ListType;
    using binary::PrimitiveValueType;
    using binary::Sort;
    using binary::TypeDefinition;
    using binary::TypeIndex;
    auto builder = binary::testing::ComponentBuilder {};
    auto const list = builder.type(
        TypeDefinition { .type = DefinedValueType { ListType { .element = PrimitiveValueType::U8 } } });
    auto const type = functionType(
        builder, { PrimitiveValueType::U32, TypeIndex { .index = list } }, PrimitiveValueType::U32);
    auto const probeType = functionType(builder, {}, std::nullopt);
    auto const probe = builder.import("probe", ExternDesc { .sort = Sort::Func, .index = probeType });
    auto const host = builder.coreInlineExports({ CoreInlineExport {
        .name = "probe", .sort = CoreSort::Func, .index = builder.canonLower(probe, {}) } });
    auto const module = builder.coreModule(coreModule(std::format(R"((module
      (import "host" "probe" (func $probe))
      (type $rec (func (param i32 i32 i32) (result i32)))
      (memory (export "mem") {})
      (table (export "t") 1 funcref)
      (func (export "realloc") (param i32 i32 i32 i32) (result i32) (i32.const 1024))
      (func (export "rec") (param $n i32) (param $p i32) (param $l i32) (result i32)
        (if (result i32) (i32.eqz (local.get $n))
          (then (call $probe) (local.get $l))
          (else (call_indirect (type $rec)
                  (i32.sub (local.get $n) (i32.const 1)) (local.get $p) (local.get $l) (i32.const 0))))))
    )",
                                                                  memoryPages)));
    auto const instance = builder.coreInstantiate(module, { { "host", host } });
    auto const memory = builder.aliasCoreExport(instance, "mem", CoreSort::Memory);
    auto const realloc = builder.aliasCoreExport(instance, "realloc", CoreSort::Func);
    auto const rec = builder.aliasCoreExport(instance, "rec", CoreSort::Func);
    auto const table = builder.aliasCoreExport(instance, "t", CoreSort::Table);
    auto const options =
        std::vector { option(CanonOptionKind::Memory, memory), option(CanonOptionKind::Realloc, realloc) };
    auto const lifted = builder.canonLift(rec, options, type);
    auto const lowered = builder.canonLower(lifted, options);
    auto const functions = builder.coreInlineExports(
        { CoreInlineExport { .name = "rec", .sort = CoreSort::Func, .index = lowered } });
    auto const tables = builder.coreInlineExports(
        { CoreInlineExport { .name = "t", .sort = CoreSort::Table, .index = table } });
    auto const wiring = builder.coreModule(coreModule(R"((module
      (import "m" "t" (table 1 funcref))
      (import "l" "rec" (func $rec (param i32 i32 i32) (result i32)))
      (elem (i32.const 0) func $rec)))"));
    std::ignore = builder.coreInstantiate(wiring, { { "m", tables }, { "l", functions } });
    std::ignore = builder.exportItem("rec", Sort::Func, lifted);
    return builder.build();
}

/// What one component hop costs of the host's stack, measured.
struct HopCost
{
    uint64_t bytesPerHop = 0; ///< Between two depths of rec, per hop.
    uint64_t base = 0;        ///< From the calling thread's frame to rec's probe at depth 0.
};

/// The stack a thread needs to nest @p hops component calls: hops × bytes per hop + reserve, the
/// formula docs/embedding.md gives, with twice the measured cost as the margin and twice the base as the
/// reserve.
[[nodiscard]] inline std::size_t stackFor(uint32_t hops, HopCost const& cost)
{
    return static_cast<std::size_t>((uint64_t { hops } * cost.bytesPerHop * 2) + (cost.base * 2)
                                    + (uint64_t { 64 } << 10));
}

/// What a test configures of a RecursionHarness.
struct RecursionOptions
{
    isoline::api::ExecutionEngine engine = isoline::api::ExecutionEngine::Reference; ///< The engine.
    uint32_t maxNestedCalls = 250;                       ///< The component store's nesting limit.
    uint64_t maxLiveValueBytes = uint64_t { 256 } << 20; ///< The component store's live-bytes budget.
    uint32_t engineNesting = 250;                        ///< The engine's maxNestedInvocations.
    uint32_t memoryPages = 130;                          ///< The guest memory: data of up to 8 MiB.
};

/// A store of recursionComponent(), its probe recording the stack address it ran at.
struct RecursionHarness
{
    explicit RecursionHarness(RecursionOptions const& options):
        harness { recursionComponent(options.memoryPages),
                  HarnessOptions { .engine = options.engine,
                                   .storeLimits = storeLimitsOf(options.engineNesting),
                                   .limits = limitsOf(options.maxNestedCalls, options.maxLiveValueBytes) } },
        root { harness.instance(importsOf({ probe })) },
        rec { &liftedExport(*harness.store, root, "rec") }
    {
    }

    /// rec(hops, a list of @p length bytes), owned; no Catch2 assertion, so any thread may run it.
    [[nodiscard]] CallOutcome call(uint32_t hops, uint32_t length) const
    {
        return callWith(
            *harness.store,
            *rec,
            [&](canonical::ValueBuilder& args) {
                args.scalar(hops).begin(length);
                std::ignore = args.packedElements();
                args.end();
            },
            ArgumentOwnership::Owned,
            [](canonical::Values const&) {});
    }

    [[nodiscard]] static isoline::api::StoreLimits storeLimitsOf(uint32_t engineNesting)
    {
        auto limits = isoline::api::StoreLimits {};
        limits.maxNestedInvocations = engineNesting;
        return limits;
    }

    [[nodiscard]] static ComponentLimits limitsOf(uint32_t maxNestedCalls, uint64_t maxLiveValueBytes)
    {
        auto limits = ComponentLimits {};
        limits.maxNestedCalls = maxNestedCalls;
        limits.maxLiveValueBytes = maxLiveValueBytes;
        return limits;
    }

    std::uintptr_t probed = 0; ///< The stack address the probe last ran at.
    std::shared_ptr<IHostCallee> probe =
        hostFunction([this](ComponentStore&,
                            canonical::Values const&,
                            canonical::ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
            probed = stackAddress();
            return {};
        });
    Harness harness;
    uint32_t root = 0;
    LiftedFunction const* rec = nullptr;
};

/// The stack one component hop takes on @p engine, measured on a thread of ample stack.
[[nodiscard]] inline HopCost measureHop(isoline::api::ExecutionEngine engine)
{
    constexpr auto Shallow = uint32_t { 10 };
    constexpr auto Deep = uint32_t { 40 };
    auto recursion = RecursionHarness { RecursionOptions { .engine = engine } };
    auto shallow = std::uintptr_t { 0 };
    auto deep = std::uintptr_t { 0 };
    auto top = std::uintptr_t { 0 };
    auto atZero = std::uintptr_t { 0 };
    auto succeeded = true;
    runOnStack(std::size_t { 64 } << 20, [&] {
        top = stackAddress();
        succeeded = recursion.call(0, 16).result.has_value();
        atZero = recursion.probed;
        succeeded = succeeded && recursion.call(Shallow, 16).result.has_value();
        shallow = recursion.probed;
        succeeded = succeeded && recursion.call(Deep, 16).result.has_value();
        deep = recursion.probed;
    });
    REQUIRE(succeeded);
    REQUIRE(shallow > deep); // the stack grows down on every platform the build targets
    REQUIRE(top > atZero);
    return HopCost { .bytesPerHop = (shallow - deep) / (Deep - Shallow), .base = top - atZero };
}

} // namespace isoline::component::runtime::testing
