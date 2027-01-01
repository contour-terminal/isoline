// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <cstdint>
#include <format>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/binary/Component.hpp>
#include <isoline/component/runtime/ComponentPlan.hpp>
#include <isoline/component/runtime/ContextSlotImports.hpp>
#include <isoline/component/text/ComponentReader.hpp>
#include <isoline/component/validate/ValidatedComponent.hpp>
#include <isoline/component/validate/Validator.hpp>
#include <isoline/component/validate/testing/CoreModuleValidator.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/text/SExpression.hpp>
#include <isoline/text/TextError.hpp>

using isoline::component::ComponentFeature;
using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentLimits;
using isoline::component::runtime::buildPlans;
using isoline::component::runtime::contextSlotImportsOf;
using isoline::component::runtime::DefineBuiltin;
using isoline::component::validate::validateComponent;
using isoline::component::validate::ValidatedComponent;
using isoline::component::validate::testing::CoreModuleValidator;
using isoline::runtime::ContextSlotDirection;
using isoline::runtime::ContextSlotImport;
using isoline::runtime::ContextSlotWidth;

namespace
{

using Lists = std::vector<std::vector<ContextSlotImport>>;

/// The component @p text under @p limits, validated with the gated context forms admitted (REQUIREd).
[[nodiscard]] std::shared_ptr<ValidatedComponent const> validatedText(std::string_view text,
                                                                      ComponentLimits const& limits = {})
{
    auto const features =
        ComponentFeatureSet::wasi03().with(ComponentFeature::Threading).with(ComponentFeature::Memory64);
    auto const tree = isoline::text::parseSExpressions(text, {});
    if (!tree)
        FAIL("unreadable at " << tree.error().position.line << ":" << tree.error().position.column << ": "
                              << isoline::text::specMessage(tree.error()));
    auto const reader = isoline::component::text::ComponentReader { {}, limits, features };
    auto const pool = reader.read(*tree, tree->firstTopLevel());
    if (!pool)
        FAIL("unreadable at " << pool.error().position.line << ":" << pool.error().position.column << ": "
                              << isoline::text::specMessage(pool.error()));
    auto coreModules = CoreModuleValidator {};
    auto validated = validateComponent(*pool, features, limits, coreModules);
    if (!validated)
        FAIL("invalid: " << isoline::component::validate::specMessage(validated.error()));
    return *validated;
}

[[nodiscard]] Lists listsOf(std::string_view text, ComponentLimits const& limits = {})
{
    auto const validated = validatedText(text, limits);
    return contextSlotImportsOf(*validated, buildPlans(*validated));
}

[[nodiscard]] constexpr ContextSlotImport get(uint32_t function,
                                              uint8_t slot = 0,
                                              ContextSlotWidth width = ContextSlotWidth::Bits32)
{
    return { .function = function,
             .access = { .direction = ContextSlotDirection::Get, .width = width, .slot = slot } };
}

[[nodiscard]] constexpr ContextSlotImport set(uint32_t function,
                                              uint8_t slot = 0,
                                              ContextSlotWidth width = ContextSlotWidth::Bits32)
{
    return { .function = function,
             .access = { .direction = ContextSlotDirection::Set, .width = width, .slot = slot } };
}

/// `$get` and `$set` of slot 0, a module `$m` importing them from "env", and `$env` supplying them: what a
/// case adds its instantiations and uses of `$m` to.
constexpr auto Wiring = std::string_view { R"(
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core module $m
    (import "env" "get" (func (result i32)))
    (import "env" "set" (func (param i32))))
  (core instance $env (export "get" (func $get)) (export "set" (func $set)))
)" };

/// A component of Wiring, followed by @p rest.
[[nodiscard]] std::string wired(std::string_view rest)
{
    return "(component $C" + std::string { Wiring } + std::string { rest } + ")";
}

constexpr auto Instantiate = std::string_view { R"(
  (core instance (instantiate $m (with "env" (instance $env))))
)" };

/// A second module, ordinal 1, which a case hands to somewhere else: `$m`, ordinal 0, stays listed, so a
/// step that took the handed module for another would show in its list.
constexpr auto Handed = std::string_view { R"(
  (core module $h
    (import "env" "get" (func (result i32)))
    (import "env" "set" (func (param i32))))
)" };

/// Binds a module `$r` of the component it is in to slot 1, through a core instance numbered apart from
/// `$env`.
constexpr auto Rebound = std::string_view { R"(
  (core func $get1 (canon context.get i32 1))
  (core func $set1 (canon context.set i32 1))
  (core instance $pad (export "get" (func $get1)))
  (core instance $env1 (export "get" (func $get1)) (export "set" (func $set1)))
  (core instance (instantiate $r (with "env" (instance $env1))))
)" };

struct Case
{
    std::string_view name;
    std::string text;
    Lists expected;
};

[[nodiscard]] std::vector<Case> cases()
{
    auto const both = std::vector { get(0), set(1) };
    auto const instantiated = std::string { Instantiate };
    return {
        { .name = "wit-component's wiring",
          .text = R"((component
  (core func $get (canon context.get i32 0))
  (core func $set (canon context.set i32 0))
  (core module $m
    (import "env" "__wasm_get_stack_pointer" (func (result i32)))
    (import "env" "__wasm_set_stack_pointer" (func (param i32))))
  (core instance $env
    (export "__wasm_get_stack_pointer" (func $get))
    (export "__wasm_set_stack_pointer" (func $set)))
  (core instance (instantiate $m (with "env" (instance $env))))))",
          .expected = { both } },
        { .name = "function indices count function imports only",
          .text = R"((component
  (core func $get (canon context.get i32 0))
  (core module $lib (memory (export "memory") 1) (func (export "plain")))
  (core instance $lib (instantiate $lib))
  (alias core export $lib "memory" (core memory $memory))
  (alias core export $lib "plain" (core func $plain))
  (core module $m
    (import "env" "memory" (memory 1))
    (import "env" "plain" (func))
    (import "env" "get" (func (result i32))))
  (core instance $env
    (export "memory" (memory $memory))
    (export "plain" (func $plain))
    (export "get" (func $get)))
  (core instance (instantiate $m (with "env" (instance $env))))))",
          .expected = { {}, { get(1) } } },
        // A component's context accesses are all of one type, so each width has a component of its own.
        // The import module names interleave, and the list is ascending all the same.
        { .name = "all eight accesses",
          .text = R"((component
  (component $narrow
    (core func $g0 (canon context.get i32 0))
    (core func $s0 (canon context.set i32 0))
    (core func $g1 (canon context.get i32 1))
    (core func $s1 (canon context.set i32 1))
    (core module $m
      (import "b" "g0" (func (result i32)))
      (import "a" "s0" (func (param i32)))
      (import "b" "g1" (func (result i32)))
      (import "a" "s1" (func (param i32))))
    (core instance $a (export "s0" (func $s0)) (export "s1" (func $s1)))
    (core instance $b (export "g0" (func $g0)) (export "g1" (func $g1)))
    (core instance (instantiate $m (with "a" (instance $a)) (with "b" (instance $b)))))
  (component $wide
    (core func $g0 (canon context.get i64 0))
    (core func $s0 (canon context.set i64 0))
    (core func $g1 (canon context.get i64 1))
    (core func $s1 (canon context.set i64 1))
    (core module $m
      (import "b" "g0" (func (result i64)))
      (import "a" "s0" (func (param i64)))
      (import "b" "g1" (func (result i64)))
      (import "a" "s1" (func (param i64))))
    (core instance $a (export "s0" (func $s0)) (export "s1" (func $s1)))
    (core instance $b (export "g0" (func $g0)) (export "g1" (func $g1)))
    (core instance (instantiate $m (with "a" (instance $a)) (with "b" (instance $b)))))
  (instance (instantiate $narrow))
  (instance (instantiate $wide))))",
          .expected = { { get(0), set(1), get(2, 1), set(3, 1) },
                        { get(0, 0, ContextSlotWidth::Bits64),
                          set(1, 0, ContextSlotWidth::Bits64),
                          get(2, 1, ContextSlotWidth::Bits64),
                          set(3, 1, ContextSlotWidth::Bits64) } } },
        { .name = "two instantiations that bind alike",
          .text = wired(instantiated + R"(
  (core func $get2 (canon context.get i32 0))
  (core func $set2 (canon context.set i32 0))
  (core instance $env2 (export "set" (func $set2)) (export "get" (func $get2)))
  (core instance (instantiate $m (with "env" (instance $env2))))
)" + instantiated),
          .expected = { both } },
        { .name = "two that differ in the slot, one that binds an ordinary function",
          .text = R"((component
  (core func $get (canon context.get i32 0))
  (core func $other (canon context.get i32 1))
  (core module $lib (func (export "get") (result i32) (i32.const 0)))
  (core instance $lib (instantiate $lib))
  (alias core export $lib "get" (core func $plain))
  (core module $m
    (import "a" "slot" (func (result i32)))
    (import "a" "same" (func (result i32)))
    (import "b" "plain" (func (result i32)))
    (import "b" "same" (func (result i32))))
  (core instance $a (export "slot" (func $get)) (export "same" (func $get)))
  (core instance $b (export "plain" (func $get)) (export "same" (func $get)))
  (core instance $a2 (export "slot" (func $other)) (export "same" (func $get)))
  (core instance $b2 (export "plain" (func $plain)) (export "same" (func $get)))
  (core instance (instantiate $m (with "a" (instance $a)) (with "b" (instance $b))))
  (core instance (instantiate $m (with "a" (instance $a2)) (with "b" (instance $b2))))))",
          .expected = { {}, { get(1), get(3) } } },
        { .name = "an ordinary function first",
          .text = R"((component
  (core func $get (canon context.get i32 0))
  (core module $lib (func (export "get") (result i32) (i32.const 0)))
  (core instance $lib (instantiate $lib))
  (core module $m (import "env" "get" (func (result i32))))
  (core instance (instantiate $m (with "env" (instance $lib))))
  (core instance $env (export "get" (func $get)))
  (core instance (instantiate $m (with "env" (instance $env))))))",
          .expected = { {}, {} } },
        { .name = "exported from its component",
          .text = wired(instantiated + R"((export "m" (core module $m)))"),
          .expected = { {} } },
        { .name = "passed to a nested component's instantiation",
          .text = wired(instantiated + R"(
  (component $inner
    (import "m" (core module
      (import "env" "get" (func (result i32)))
      (import "env" "set" (func (param i32))))))
  (instance (instantiate $inner (with "m" (core module $m))))
)"),
          .expected = { {} } },
        { .name = "exported by an instance of inline exports",
          .text = wired(instantiated + R"((instance (export "m" (core module $m))))"),
          .expected = { {} } },
        { .name = "reached by alias outer",
          .text = wired(instantiated + R"((component (alias outer $C $m (core module $outer))))"),
          .expected = { {} } },
        { .name = "reached by alias outer 0",
          .text = wired(instantiated + R"((alias outer $C $m (core module $again)))"),
          .expected = { {} } },
        { .name = "reached by alias outer from two levels in",
          .text = wired(instantiated + R"((component (component (alias outer $C $m (core module $outer)))))"),
          .expected = { {} } },
        { .name = "received by an import and instantiated",
          .text = wired(instantiated + std::string { Handed } + R"(
  (component $inner
    (import "m" (core module $r
      (import "env" "get" (func (result i32)))
      (import "env" "set" (func (param i32))))))"
                        + std::string { Rebound } + R"()
  (instance (instantiate $inner (with "m" (core module $h))))
)"),
          .expected = { both, {} } },
        { .name = "received by alias outer and instantiated",
          .text = wired(instantiated + std::string { Handed } + R"(
  (component (alias outer $C $h (core module $r)))"
                        + std::string { Rebound } + ")"),
          .expected = { both, {} } },
        { .name = "exported by a nested instance, aliased and instantiated",
          .text = wired(instantiated + R"(
  (component $inner)" + std::string { Handed }
                        + R"((export "m" (core module $h)))
  (instance $i (instantiate $inner))
  (alias export $i "m" (core module $r))
)" + std::string { Rebound }),
          .expected = { both, {} } },
        { .name = "reached through an inline instance's export again",
          .text = wired(R"(
  (alias core export $env "get" (core func $get2))
  (alias core export $env "set" (core func $set2))
  (core instance $again (export "get" (func $get2)) (export "set" (func $set2)))
  (core instance (instantiate $m (with "env" (instance $again))))
)"),
          .expected = { both } },
        { .name = "reached through another core module's re-export",
          .text = R"((component
  (core func $get (canon context.get i32 0))
  (core module $o (import "env" "get" (func $get (result i32))) (export "get" (func $get)))
  (core module $m (import "env" "get" (func (result i32))))
  (core instance $env (export "get" (func $get)))
  (core instance $o (instantiate $o (with "env" (instance $env))))
  (core instance (instantiate $m (with "env" (instance $o))))))",
          .expected = { { get(0) }, {} } },
        { .name = "never instantiated", .text = wired(""), .expected = { {} } },
    };
}

} // namespace

TEST_CASE("ContextSlotImports.table")
{
    auto const all = cases();
    auto const row = GENERATE_REF(from_range(all));
    CAPTURE(row.name);
    CHECK(listsOf(row.text) == row.expected);
}

TEST_CASE("ContextSlotImports.typeDiffers")
{
    // Validation admits one context type per component and one core type per import, so only a plan made
    // by hand binds an import to two widths: the second built-in is rewritten to i64.
    auto const validated = validatedText(wired(std::string { Instantiate } + R"(
  (core func $get2 (canon context.get i32 0))
  (core instance $env2 (export "get" (func $get2)) (export "set" (func $set)))
  (core instance (instantiate $m (with "env" (instance $env2))))
)"));
    auto plans = buildPlans(*validated);
    CHECK(contextSlotImportsOf(*validated, plans) == Lists { { get(0), set(1) } });
    auto* last = static_cast<DefineBuiltin*>(nullptr);
    for (auto& step: plans.plans[0].steps)
        if (auto* builtin = std::get_if<DefineBuiltin>(&step))
            last = builtin;
    REQUIRE(last != nullptr);
    last->immediates[0] = static_cast<uint32_t>(isoline::component::binary::CoreValueKind::I64);
    CHECK(contextSlotImportsOf(*validated, plans) == Lists { { set(1) } });
}

TEST_CASE("ContextSlotImports.manyInstantiations")
{
    constexpr auto Count = 10'000;
    auto text = std::string {};
    for ([[maybe_unused]] auto const i: std::views::iota(0, Count))
        text += Instantiate;
    // The last one binds `set` to slot 1.
    text += R"(
  (core func $set1 (canon context.set i32 1))
  (core instance $env1 (export "get" (func $get)) (export "set" (func $set1)))
  (core instance (instantiate $m (with "env" (instance $env1))))
)";
    auto limits = ComponentLimits {};
    limits.maxInstances = 2 * Count;
    CHECK(listsOf(wired(text), limits) == Lists { { get(0) } });
}

TEST_CASE("ContextSlotImports.manyDistinctInstances")
{
    // Each instantiation has a core instance of its own, supplying every import module name.
    constexpr auto Groups = 8U;
    constexpr auto Names = 8U;
    constexpr auto Instances = 1'000U;
    auto text = std::string { "(component (core func $get (canon context.get i32 0))"
                              " (core func $other (canon context.get i32 1)) (core module $m" };
    for (auto const group: std::views::iota(0U, Groups))
        for (auto const name: std::views::iota(0U, Names))
            text += std::format(R"( (import "g{}" "n{}" (func (result i32))))", group, name);
    text += ")";
    for (auto const instance: std::views::iota(0U, Instances))
    {
        text += std::format(" (core instance $e{}", instance);
        // The last one binds the first name to slot 1.
        for (auto const name: std::views::iota(0U, Names))
            text += std::format(R"( (export "n{}" (func {})))",
                                name,
                                instance == Instances - 1 && name == 0 ? "$other" : "$get");
        text += ") (core instance (instantiate $m";
        for (auto const group: std::views::iota(0U, Groups))
            text += std::format(R"( (with "g{}" (instance $e{})))", group, instance);
        text += "))";
    }
    text += ")";
    auto expected = std::vector<ContextSlotImport> {};
    for (auto const function: std::views::iota(0U, Groups * Names))
        if (function % Names != 0)
            expected.push_back(get(function));
    CHECK(listsOf(text) == Lists { expected });
}
