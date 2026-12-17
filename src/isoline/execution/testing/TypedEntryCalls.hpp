// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <format>
#include <ranges>
#include <span>
#include <string>
#include <string_view>

#include <isoline/compiler/CompiledCode.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Value.hpp>

/// How the suites call a typed entry (compiler::TypedEntryRecord) without the API's handle around it.
namespace isoline::execution::testing
{

using compiler::TypedEntryRecord;
using runtime::RawValue;

/// The compile configuration the cases run under, with every CPU feature of the host.
[[nodiscard]] inline isoline::compiler::CompileConfig typedEntryConfig()
{
    return hostConfig(isoline::runtime::ExecutionMode::Production, {});
}

/// The address of the typed entry of the function of code index @p codeIndex; none where it has none.
[[nodiscard]] inline void const* typedEntryOf(CompiledInstance const& instance, uint32_t codeIndex)
{
    auto const offset = instance.code().compiled().typedEntryOffsets.at(codeIndex);
    return offset == 0 ? nullptr : instance.code().at(offset);
}

/// Runs @p work with a record for the function of code index @p codeIndex, in an outermost invocation whose
/// budget is lent, the native floor set as an entry sets it.
template <typename Work>
void withTypedEntryRecord(CompiledInstance& instance,
                          uint32_t codeIndex,
                          std::span<RawValue> results,
                          Work const& work)
{
    instance.lent(
        [&](isoline::compiler::ExecutionState& state, isoline::compiler::InstanceContext const& context) {
            auto const lowest = isoline::execution::ThreadStackBounds {}.lowestUsableAddress();
            REQUIRE(lowest.has_value());
            state.nativeStackFloor = isoline::execution::nativeStackFloorOf(
                isoline::execution::currentStackAddress(), uint64_t { 1 } << 18U, *lowest);
            auto const record = TypedEntryRecord { .state = &state,
                                                   .context = &context,
                                                   .function = instance.code().function(codeIndex),
                                                   .results = results.data() };
            work(record, state);
            state.pending = {};
        });
}

/// Checks that a typed entry gives every register the host's convention preserves back: after a function that
/// returned, one that trapped in its callee, and one whose stub left a trap pending. @p Thunk takes a
/// trampoline's five pointer arguments, which are a typed entry's record and four i64.
template <typename Thunk>
void checkTypedEntryKeepsRegisters()
{
    using compiler::PendingKind;
    auto text = std::string { "(module (memory 1) (type $t (func (param i64 i64 i64 i64) (result i64)))\n"
                              " (func $g (type $t) unreachable) (func $id (type $t) local.get 3)\n" };
    auto const exits = std::to_array<std::string_view>({
        "(call $id (local.get 0) (local.get 1) (local.get 2) (local.get 3))",
        "(call $g (local.get 0) (local.get 1) (local.get 2) (local.get 3))",
        "(memory.fill (i32.const 65000) (i32.const 0) (i32.const 1000)) (local.get 3)",
    });
    for (auto const exit: exits)
    {
        text += " (func (type $t)";
        for (auto const index: std::views::iota(0, 16))
            text += std::format(" (local $i{0} i64) (local $x{0} f64)", index);
        for (auto const index: std::views::iota(0, 16))
            text += std::format("\n  (local.set $i{0} (i64.mul (local.get 0) (i64.const {1})))"
                                " (local.set $x{0} (f64.convert_i64_s (local.get $i{0})))",
                                index,
                                index + 3);
        text += std::format("\n  {}", exit);
        for (auto const index: std::views::iota(0, 16))
            text +=
                std::format(" local.get $i{0} i64.add local.get $x{0} i64.trunc_sat_f64_s i64.sub", index);
        text += ")\n";
    }
    text += ")";
    auto const instance = CompiledInstance::create(moduleOf(text), typedEntryConfig());
    REQUIRE(instance.has_value());
    for (auto const [index, exit]: core::views::enumerate(exits))
    {
        CAPTURE(exit);
        auto const codeIndex = static_cast<uint32_t>(index) + 2;
        auto thunk = Thunk { reinterpret_cast<isoline::compiler::EntryTrampoline>(
            reinterpret_cast<std::uintptr_t>(typedEntryOf(**instance, codeIndex))) };
        withTypedEntryRecord(
            **instance, codeIndex, {}, [&](TypedEntryRecord const& record, auto const& state) {
                auto const word = [](uint64_t value) {
                    return std::bit_cast<void const*>(value);
                };
                auto const call = reinterpret_cast<uint32_t (*)(
                    TypedEntryRecord const*, void const*, void const*, void const*, void const*)>(
                    thunk.entry());
                auto const result = call(&record, word(5), word(6), word(7), word(42));
                CHECK(state.pending.kind
                      == (index == 0   ? PendingKind::None
                          : index == 1 ? PendingKind::Trap
                                       : PendingKind::StubAbrupt));
                if (index == 0)
                    CHECK(result == 42);
            });
        thunk.checkRestored();
    }
}

} // namespace isoline::execution::testing
