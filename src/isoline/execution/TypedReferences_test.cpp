// SPDX-License-Identifier: Apache-2.0
//
// Typed function references on compiled code (P5b Decision D8), on the host's backend (x86-64 natively,
// arm64 under arm64-cross): call_ref, ref.as_non_null, br_on_null and br_on_non_null against the reference
// interpreter, in both Spectre modes, and each trap with the instance callable after it.
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

using isoline::compiler::CompileConfig;
using isoline::compiler::SpectreGuard;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::moduleOf;
using isoline::execution::testing::runReference;
using isoline::runtime::ExecutionMode;
using isoline::runtime::I32;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;

namespace
{

/// Code indices 0 to 2 are $double, $triple and $pick; the cases follow, from 3.
constexpr auto Wat = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (table $t 2 funcref)
  (elem declare func $double $triple)
  (func $double (type $unary) (i32.mul (local.get 0) (i32.const 2)))
  (func $triple (type $unary) (i32.mul (local.get 0) (i32.const 3)))
  (func $pick (param $which i32) (result (ref null $unary))
    (if (result (ref null $unary)) (i32.eqz (local.get $which))
      (then (ref.null $unary))
      (else (select (result (ref null $unary)) (ref.func $double) (ref.func $triple)
                    (i32.eq (local.get $which) (i32.const 1))))))
  ;; 3: call_ref of $pick's reference.
  (func (param $which i32) (param $x i32) (result i32)
    (call_ref $unary (local.get $x) (call $pick (local.get $which))))
  ;; 4: ref.as_non_null, then call_ref of the non-null reference.
  (func (param $which i32) (param $x i32) (result i32)
    (call_ref $unary (local.get $x) (ref.as_non_null (call $pick (local.get $which)))))
  ;; 5: br_on_null: -1 for a null; else the non-null value it passes on, called.
  (func (param $which i32) (param $x i32) (result i32)
    (block $null
      (return (call_ref $unary (local.get $x) (br_on_null $null (call $pick (local.get $which))))))
    (i32.const -1))
  ;; 6: br_on_non_null: the reference it branches with, called; -2 where it falls through without it.
  (func (param $which i32) (param $x i32) (result i32) (local $f (ref null $unary))
    (local.set $f (block $some (result (ref $unary))
      (br_on_non_null $some (call $pick (local.get $which)))
      (return (i32.const -2))))
    (call_ref $unary (local.get $x) (local.get $f)))
  ;; 7: a non-defaultable local, written before it is read.
  (func (param $x i32) (result i32) (local $f (ref $unary))
    (local.set $f (ref.func $triple))
    (call_ref $unary (local.get $x) (local.get $f)))
))" };

/// The trap @p outcome ended with.
template <typename Outcome>
[[nodiscard]] std::optional<TrapCode> trapOf(Outcome const& outcome)
{
    if (outcome.has_value())
        return std::nullopt;
    auto const* trap = std::get_if<Trap>(&outcome.error());
    return trap != nullptr ? std::optional { trap->code } : std::nullopt;
}

/// The code of @p wat compiled for the host in Deterministic mode under @p spectre (Require: created).
[[nodiscard]] std::unique_ptr<CompiledInstance> compiledOf(std::string_view wat, SpectreGuard spectre)
{
    auto const host = hostConfig(ExecutionMode::Deterministic, {});
    auto created = CompiledInstance::create(moduleOf(wat),
                                            CompileConfig { host.target, host.mode, spectre, host.limits });
    REQUIRE(created.has_value());
    return std::move(*created);
}

/// Each case's call of @p which and @p x on @p instance computes what the reference interpreter does.
void matchesTheReference(CompiledInstance& instance, uint32_t function, int32_t which, int32_t x)
{
    CAPTURE(function, which, x);
    auto const arguments =
        std::vector<Value> { I32 { static_cast<uint32_t>(which) }, I32 { static_cast<uint32_t>(x) } };
    auto const expected = runReference(moduleOf(Wat), function, arguments);
    auto const actual = instance.call(function, arguments);
    REQUIRE(actual.has_value() == expected.outcome.has_value());
    if (actual.has_value())
        CHECK(*actual == *expected.outcome);
    else
        CHECK(trapOf(actual) == trapOf(expected.outcome));
}

constexpr auto SpectreModes = { SpectreGuard::Enabled, SpectreGuard::Disabled };

} // namespace

TEST_CASE("TypedReferences.callRefTrapsOnNull")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    for (auto const spectre: SpectreModes)
    {
        auto instance = compiledOf(Wat, spectre);
        CHECK(trapOf(instance->call(3, std::vector<Value> { I32 { 0 }, I32 { 7 } }))
              == TrapCode::NullFunctionReference);
        // The instance stays callable after the trap, through the same call_ref.
        CHECK(instance->call(3, std::vector<Value> { I32 { 1 }, I32 { 7 } })
              == std::vector<Value> { I32 { 14 } });
        CHECK(instance->call(3, std::vector<Value> { I32 { 2 }, I32 { 7 } })
              == std::vector<Value> { I32 { 21 } });
        for (auto const which: { 0, 1, 2 })
            matchesTheReference(*instance, 3, which, -5);
    }
}

TEST_CASE("TypedReferences.refAsNonNullTraps")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    for (auto const spectre: SpectreModes)
    {
        auto instance = compiledOf(Wat, spectre);
        CHECK(trapOf(instance->call(4, std::vector<Value> { I32 { 0 }, I32 { 7 } }))
              == TrapCode::NullReference);
        CHECK(instance->call(4, std::vector<Value> { I32 { 2 }, I32 { 7 } })
              == std::vector<Value> { I32 { 21 } });
        for (auto const which: { 0, 1, 2 })
            matchesTheReference(*instance, 4, which, 11);
    }
}

TEST_CASE("TypedReferences.brOnNullPassesTheNonNullValue")
{
    if (!hostRunsCompiledCode())
        SKIP("the compiled engine runs no code on this host");
    for (auto const spectre: SpectreModes)
    {
        auto instance = compiledOf(Wat, spectre);
        CHECK(instance->call(5, std::vector<Value> { I32 { 0 }, I32 { 7 } })
              == std::vector<Value> { I32 { static_cast<uint32_t>(-1) } });
        CHECK(instance->call(5, std::vector<Value> { I32 { 1 }, I32 { 7 } })
              == std::vector<Value> { I32 { 14 } });
        CHECK(instance->call(6, std::vector<Value> { I32 { 0 }, I32 { 7 } })
              == std::vector<Value> { I32 { static_cast<uint32_t>(-2) } });
        CHECK(instance->call(6, std::vector<Value> { I32 { 2 }, I32 { 7 } })
              == std::vector<Value> { I32 { 21 } });
        for (auto const function: { 5U, 6U })
            for (auto const which: { 0, 1, 2 })
                matchesTheReference(*instance, function, which, 9);
        CHECK(instance->call(7, std::vector<Value> { I32 { 5 } }) == std::vector<Value> { I32 { 15 } });
    }
}
