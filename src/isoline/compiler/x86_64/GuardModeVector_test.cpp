// SPDX-License-Identifier: Apache-2.0
// x86-64's vector accesses under guard pages (P5b Task 23, P7's fault-site rows): every vector load, lane
// load, lane store and v128.store is one instruction of the access's memory operand, which may fault, so the
// encoder records its fault site there, at every SimdTierTable row; and an access straddling the end of a
// memory, run where the host runs guard-page code, faults into the reference's trap.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/x86_64/Encoder.hpp>
#include <isoline/compiler/x86_64/SimdTierTable.hpp>
#include <isoline/compiler/x86_64/testing/Selection.hpp>
#include <isoline/compiler/x86_64/testing/SimdLowering.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/FaultHandler.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/platform/FaultInterception.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using isoline::compiler::x86_64::SimdTierTable;
using isoline::compiler::x86_64::testing::encodingOf;
using isoline::compiler::x86_64::testing::selectOf;
using isoline::compiler::x86_64::testing::simdSelection;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// Wasmtime's layout: every access of a 32-bit memory relies on the guard (Elided).
constexpr auto ParityLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30U,
                                                               .guardBytes = uint64_t { 32 } << 20U };

/// Every shape of vector access, of local 0's address: the loads of every VectorLoad, a lane's load and store
/// of every width, and v128.store.
constexpr auto VectorAccesses = std::to_array<std::string_view>({
    "(drop (v128.load offset=16 (local.get 0)))",
    "(drop (v128.load8_splat (local.get 0)))",
    "(drop (v128.load16_splat (local.get 0)))",
    "(drop (v128.load32_splat (local.get 0)))",
    "(drop (v128.load64_splat (local.get 0)))",
    "(drop (v128.load32_zero (local.get 0)))",
    "(drop (v128.load64_zero (local.get 0)))",
    "(drop (v128.load8x8_s (local.get 0)))",
    "(drop (v128.load8x8_u (local.get 0)))",
    "(drop (v128.load16x4_s (local.get 0)))",
    "(drop (v128.load16x4_u (local.get 0)))",
    "(drop (v128.load32x2_s (local.get 0)))",
    "(drop (v128.load32x2_u (local.get 0)))",
    "(drop (v128.load8_lane 3 (local.get 0) (local.get 1)))",
    "(drop (v128.load16_lane 5 (local.get 0) (local.get 1)))",
    "(drop (v128.load32_lane 2 (local.get 0) (local.get 1)))",
    "(drop (v128.load64_lane 1 (local.get 0) (local.get 1)))",
    "(v128.store8_lane 15 (local.get 0) (local.get 1))",
    "(v128.store16_lane 7 (local.get 0) (local.get 1))",
    "(v128.store32_lane 3 (local.get 0) (local.get 1))",
    "(v128.store64_lane 1 (local.get 0) (local.get 1))",
    "(v128.store offset=48 (local.get 0) (local.get 1))",
});

/// Whether @p mnemonic reaches memory: a memory operand that is no address alone.
[[nodiscard]] bool accessesMemory(isoline::compiler::x86_64::Mnemonic mnemonic)
{
    using isoline::compiler::x86_64::OperandKind;
    return std::ranges::any_of(isoline::compiler::x86_64::encodingRow(mnemonic).slots, [](auto const& slot) {
        return slot.kind == OperandKind::Memory8 || slot.kind == OperandKind::Memory16
               || slot.kind == OperandKind::Memory32 || slot.kind == OperandKind::Memory64
               || slot.kind == OperandKind::Memory128 || slot.kind == OperandKind::Memory128Aligned;
    });
}

} // namespace

TEST_CASE("GuardMode.vectorAccessesRecordFaultSites")
{
    // Under Wasmtime's layout no 32-bit access is compared: each vector access's one instruction of guest
    // memory is its fault site, of memory 0 and OutOfBoundsMemoryAccess, at every tier and in both modes.
    for (auto const body: VectorAccesses)
        for (auto const& tier: SimdTierTable)
            for (auto const mode: { isoline::runtime::ExecutionMode::Deterministic,
                                    isoline::runtime::ExecutionMode::Production })
            {
                INFO(body << " at " << tier.name);
                auto const text = std::format("(module (memory 1) (func (param i32 v128) {}))", body);
                auto const module = isoline::text::compileText(text, isoline::text::TextLimits {});
                REQUIRE(module.has_value());
                auto options = simdSelection(tier.features);
                options.translation.mode = mode;
                options.translation.guardLayout = ParityLayout;
                auto selected = selectOf(*module, options);
                auto const encoding = encodingOf(*selected);
                REQUIRE(encoding.faultSites.size() == 1);
                auto const& site = encoding.faultSites.front();
                CHECK(site.memory == 0);
                CHECK(site.trap == TrapCode::OutOfBoundsMemoryAccess);
                auto const entry = std::ranges::find(encoding.trace,
                                                     uint64_t { site.codeOffset },
                                                     &isoline::compiler::x86_64::TraceEntry::offset);
                REQUIRE(entry != encoding.trace.end());
                INFO(isoline::compiler::x86_64::encodingRow(entry->mnemonic).name);
                CHECK(accessesMemory(entry->mnemonic));
            }
}

TEST_CASE("GuardMode.vectorAccessStraddlingTheEndFaultsToItsTrap", "[guardpages]")
{
    // Run where the host runs x86-64 guard-page code, at its own features: a v128.load and a v128.store at
    // bytes − 8 straddle the end and fault into OutOfBoundsMemoryAccess, the store writing nothing; at
    // bytes − 16 both run.
    if (!isoline::execution::testing::hostRuns(isoline::compiler::machine::Architecture::X64)
        || !isoline::execution::hostRunsGuardPageCode())
        SKIP("this host runs no x86-64 guard-page code");
    auto handler = isoline::execution::FaultHandler::install(isoline::execution::FaultHandlerConfig {},
                                                             isoline::platform::systemFaultInterception());
    REQUIRE(handler.has_value());
    auto const module = isoline::execution::testing::moduleOf(R"((module
  (memory 1)
  (func (param i32) (result v128) (v128.load (local.get 0)))
  (func (param i32) (v128.store (local.get 0) (v128.const i64x2 -1 -1)))
  (func (param i32) (result v128) (v128.load64_splat (local.get 0)))
  (func (param i32) (v128.store32_lane 3 (local.get 0) (v128.const i64x2 -1 -1))))
)");
    auto options = isoline::execution::testing::InstanceOptions {};
    options.faultHandler = std::move(*handler);
    auto instance = isoline::compiler::x86_64::testing::instantiateSimd(
        module,
        isoline::execution::testing::guardConfig(isoline::runtime::ExecutionMode::Deterministic,
                                                 ParityLayout),
        std::move(options));
    if (!instance)
        FAIL(isoline::compiler::describe(instance.error()));
    constexpr auto Bytes = uint32_t { 65'536 };
    auto const trapOf = [](auto const& called) -> std::optional<TrapCode> {
        if (called)
            return std::nullopt;
        auto const* trap = std::get_if<isoline::runtime::Trap>(&called.error());
        return trap != nullptr ? std::optional { trap->code } : std::nullopt;
    };
    for (auto const& [codeIndex, width]:
         std::to_array<std::pair<uint32_t, uint32_t>>({ { 0, 16 }, { 1, 16 }, { 2, 8 }, { 3, 4 } }))
    {
        INFO("function " << codeIndex);
        CHECK(trapOf((*instance)->call(codeIndex,
                                       std::vector<Value> { isoline::runtime::I32 { Bytes - width + 1 } }))
              == TrapCode::OutOfBoundsMemoryAccess);
        CHECK((*instance)
                  ->call(codeIndex, std::vector<Value> { isoline::runtime::I32 { Bytes - width } })
                  .has_value());
    }
    auto const loaded = (*instance)->call(0, std::vector<Value> { isoline::runtime::I32 { Bytes - 32 } });
    REQUIRE(loaded.has_value());
    CHECK(std::get<isoline::runtime::V128>(loaded->front()) == isoline::runtime::V128 {});
}
