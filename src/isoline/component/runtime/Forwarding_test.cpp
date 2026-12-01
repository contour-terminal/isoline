// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/testing/ModuleAccess.hpp>
#include <isoline/component/Features.hpp>
#include <isoline/component/Limits.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/testing/ApiFixtures.hpp>
#include <isoline/component/binary/Encoder.hpp>
#include <isoline/component/runtime/Forwarding.hpp>
#include <isoline/component/runtime/testing/StackThread.hpp>
#include <isoline/component/runtime/testing/StoreFixtures.hpp>
#include <isoline/component/text/ComponentReader.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/text/SExpression.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentLimits;
using isoline::component::api::ComponentConfig;
using isoline::component::api::ComponentStore;
using isoline::component::api::Linker;
using isoline::component::api::testing::ApiHarness;
using isoline::component::api::testing::callWith;
using isoline::component::api::testing::functionSpec;
using isoline::component::api::testing::hostFunction;
using isoline::component::api::testing::instanceOf;
using isoline::component::api::testing::primitive;
using isoline::component::runtime::ForwardedImport;
using isoline::component::runtime::planForwarding;
using isoline::component::runtime::PlannedForwarding;

namespace
{

/// The binary of the component @p text, REQUIREd to read.
[[nodiscard]] std::vector<std::byte> componentBytes(std::string_view text)
{
    auto const tree = isoline::text::parseSExpressions(text, {});
    REQUIRE(tree.has_value());
    auto const reader =
        isoline::component::text::ComponentReader { {}, ComponentLimits {}, ComponentFeatureSet::defaults() };
    auto const pool = reader.read(*tree, tree->firstTopLevel());
    REQUIRE(pool.has_value());
    return isoline::component::binary::encodeComponent(*pool);
}

/// The bytes of the file at @p path.
[[nodiscard]] std::vector<std::byte> bytesOf(std::filesystem::path const& path)
{
    auto const text = core::readFileAsString(path);
    auto bytes = std::vector<std::byte> {};
    bytes.reserve(text.size());
    for (auto const character: text)
        bytes.push_back(static_cast<std::byte>(character));
    return bytes;
}

/// What the parts of ShapedComponent add: the shim's code, the fixup's, and definitions after them.
struct Parts
{
    std::string_view shim {};
    std::string_view host {}; ///< In place of the synthesized instance main imports `f` from, as `$host`.
    std::string_view fixup {};
    std::string_view after {};
};

/// wit-component's shape, by hand: main imports `f`, lowered, through a shim's forwarder whose table the
/// fixup fills; main's `run(n)` calls it n times. @p parts adds to it.
[[nodiscard]] std::string shapedComponent(Parts const& parts)
{
    auto text = std::string { R"wat((component
  (import "f" (func $f (param "p0" u32)))
  (core module $shimModule
    (type $t (func (param i32)))
    (table $imports 1 1 funcref)
    (func (export "0") (type $t) local.get 0 i32.const 0 call_indirect (type $t))
    (export "$imports" (table $imports)) )wat" };
    text += parts.shim;
    text += R"wat()
  (core instance $shim (instantiate $shimModule))
  (alias core export $shim "0" (core func $forwarded))
  )wat";
    text += parts.host.empty() ? R"wat((core instance $host (export "f" (func $forwarded))))wat" : parts.host;
    text += R"wat(
  (core module $mainModule
    (import "host" "f" (func $f (param i32)))
    (func (export "run") (param i32)
      (block $done (loop $again
        (br_if $done (i32.eqz (local.get 0)))
        (call $f (local.get 0))
        (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
        (br $again)))))
  (core instance $main (instantiate $mainModule (with "host" (instance $host))))
  (core func $lowered (canon lower (func $f)))
  (core instance $actual (export "0" (func $lowered)))
  (core module $fixupModule
    (type $t (func (param i32)))
    (import "actual" "0" (func (type $t)))
    (import "shim" "$imports" (table 1 1 funcref))
    (elem (i32.const 0) func 0) )wat";
    text += parts.fixup;
    text += R"wat()
  (core instance (instantiate $fixupModule (with "actual" (instance $actual)) (with "shim" (instance $shim))))
  )wat";
    text += parts.after;
    text += R"wat(
  (func (export "run") (param "n" u32) (canon lift (core func $main "run"))))
)wat";
    return text;
}

/// One row of SealingRows: what is added to the shape, and whether main's import stays forwarded.
struct SealingCase
{
    std::string_view name;
    Parts parts;
    bool forwarded;
    std::size_t others = 0; ///< The forwarded imports of the parts' own instances.
};

constexpr auto SealingRows = std::to_array<SealingCase>({
    { .name = "wit-component's shape", .parts = {}, .forwarded = true },
    { .name = "a shim that writes its table",
      .parts = { .shim = "(func i32.const 0 ref.null func table.set $imports)" },
      .forwarded = false },
    { .name = "a fixup that grows the table",
      .parts = { .fixup = "(func ref.null func i32.const 1 table.grow 0 drop)" },
      .forwarded = false },
    { .name = "a fixup that exports the table",
      .parts = { .fixup = R"wat((export "again" (table 0)))wat" },
      .forwarded = false },
    { .name = "a fixup that copies from the table into its own",
      .parts = { .fixup = "(table 1 funcref) (func i32.const 0 i32.const 0 i32.const 1 table.copy 1 0)" },
      .forwarded = true },
    { .name = "another instance that only reads the table",
      .parts = { .after = R"wat((core module $reader (import "shim" "$imports" (table 1 1 funcref))
                                  (func (result funcref) i32.const 0 table.get 0))
                                (core instance (instantiate $reader (with "shim" (instance $shim)))))wat" },
      .forwarded = true },
    { .name = "a synthesized instance handing the table to a writer",
      .parts = { .after = R"wat((alias core export $shim "$imports" (core table $aliased))
                                (core instance $handed (export "t" (table $aliased)))
                                (core module $writer (import "h" "t" (table 1 1 funcref))
                                  (func i32.const 0 ref.null func table.set 0))
                                (core instance (instantiate $writer (with "h" (instance $handed)))))wat" },
      .forwarded = false },
    { .name = "main's import re-exported by a module of the component",
      .parts = { .host =
                     R"wat((core module $reexport (import "shim" "0" (func (param i32))) (export "f" (func 0)))
                               (core instance $host (instantiate $reexport (with "shim" (instance $shim)))))wat" },
      .forwarded = true,
      .others = 1 },
    { .name = "a module that writes a table of its own it imports",
      .parts = { .after = R"wat((core module $own (table (export "t") 1 funcref))
                                (core instance $ownInstance (instantiate $own))
                                (core module $writer (import "own" "t" (table 1 funcref))
                                  (func i32.const 0 ref.null func table.set 0))
                                (core instance (instantiate $writer (with "own" (instance $ownInstance)))))wat" },
      .forwarded = true },
    { .name = "an imported core module handed the shim",
      .parts = { .after =
                     R"wat((import "m" (core module $imported (import "shim" "$imports" (table 1 1 funcref))))
                                (core instance (instantiate $imported (with "shim" (instance $shim)))))wat" },
      .forwarded = false },
    { .name = "an imported core module handed a synthesized instance with the table",
      .parts = { .after = R"wat((alias core export $shim "$imports" (core table $aliased))
                                (core instance $handed (export "t" (table $aliased)))
                                (import "m" (core module $imported (import "h" "t" (table 1 1 funcref))))
                                (core instance (instantiate $imported (with "h" (instance $handed)))))wat" },
      .forwarded = false },
    { .name = "an imported core module handed an instance of another imported module",
      .parts = { .after = R"wat((import "n" (core module $other (export "t" (table 1 funcref))))
                                (core instance $otherInstance (instantiate $other))
                                (import "m" (core module $imported (import "o" "t" (table 1 funcref))))
                                (core instance (instantiate $imported (with "o" (instance $otherInstance)))))wat" },
      .forwarded = false },
    { .name = "a module that writes a table an imported module's instance exports, which may be the shim's",
      .parts = { .after = R"wat((import "n" (core module $other (export "t" (table 1 funcref))))
                                (core instance $otherInstance (instantiate $other))
                                (core module $writer (import "o" "t" (table 1 funcref))
                                  (func i32.const 0 ref.null func table.set 0))
                                (core instance (instantiate $writer (with "o" (instance $otherInstance)))))wat" },
      .forwarded = false },
    { .name = "two modules that write a table an imported module's instance exports",
      .parts = { .after = R"wat((import "n" (core module $other (export "t" (table 1 funcref))))
                                (core instance $otherInstance (instantiate $other))
                                (core module $writer (import "o" "t" (table 1 funcref))
                                  (func i32.const 0 ref.null func table.set 0))
                                (core instance (instantiate $writer (with "o" (instance $otherInstance))))
                                (core instance (instantiate $writer (with "o" (instance $otherInstance)))))wat" },
      .forwarded = false },
    { .name = "an imported core module handed no table",
      .parts = { .after = R"wat((import "m" (core module $imported (import "actual" "0" (func (param i32)))))
                                (core instance (instantiate $imported (with "actual" (instance $actual)))))wat" },
      .forwarded = true },
});

/// One row of ImportedTableRows: how main defines the table the shim imports, and whether the shim's user's
/// import stays forwarded.
struct ImportedTableCase
{
    std::string_view name;
    std::string_view main; ///< Defines `$mainModule`, which exports `__indirect_function_table`.
    bool forwarded;
};

constexpr auto ImportedTableRows = std::to_array<ImportedTableCase>({
    { .name = "main defines the table and never writes it",
      .main = R"wat((core module $mainModule (table (export "__indirect_function_table") 1 1 funcref)))wat",
      .forwarded = true },
    { .name = "main defines the table and writes it",
      .main = R"wat((core module $mainModule (table (export "__indirect_function_table") 1 1 funcref)
                      (func i32.const 0 ref.null func table.set 0)))wat",
      .forwarded = false },
    { .name = "main is an imported core module, whose table the plan cannot name",
      .main =
          R"wat((import "m" (core module $mainModule (export "__indirect_function_table" (table 1 1 funcref)))))wat",
      .forwarded = false },
});

/// A shim whose forwarder calls through a table it imports, main's `__indirect_function_table` (@p main), and
/// a module whose one import is the forwarder.
[[nodiscard]] std::string importedTableComponent(std::string_view main)
{
    auto text = std::string { "(component\n  " };
    text += main;
    text += R"wat(
  (core instance $main (instantiate $mainModule))
  (core module $shimModule
    (type $t (func (param i32)))
    (import "main" "__indirect_function_table" (table 1 funcref))
    (func (export "0") (type $t) local.get 0 i32.const 0 call_indirect (type $t)))
  (core instance $shim (instantiate $shimModule (with "main" (instance $main))))
  (core module $userModule (import "shim" "0" (func (param i32))))
  (core instance (instantiate $userModule (with "shim" (instance $shim)))))
)wat";
    return text;
}

/// The stack the hostile shapes are proven on: a proof that recursed per instance or import would overrun it.
constexpr auto ProofStack = std::size_t { 128 } << 10;

/// The forwarding of @p component's plans within @p budget, proven on a thread of ProofStack.
[[nodiscard]] PlannedForwarding forwardingOf(isoline::component::api::Component const& component,
                                             uint64_t budget)
{
    auto modules = std::vector<isoline::binary::Module const*> {};
    for (auto const& module: component.coreModules())
        modules.push_back(&isoline::api::testing::ModuleAccess::validatedOf(module)->module());
    auto planned = PlannedForwarding {};
    isoline::component::runtime::testing::runOnStack(
        ProofStack, [&] { planned = planForwarding(component.plans(), modules, budget); });
    return planned;
}

/// What validation of @p component left of the default maxCoreMatchingSteps: the budget loading gives its
/// proof.
[[nodiscard]] uint64_t loadBudget(isoline::component::api::Component const& component)
{
    return uint64_t { ComponentLimits {}.maxCoreMatchingSteps }
           - component.validated().work.coreMatchingSteps;
}

/// The shim and its instance, and its forwarder aliased as `$forwarded`.
constexpr auto ShimText = std::string_view { R"wat(
  (core module $shimModule
    (type $t (func (param i32)))
    (table $imports 1 1 funcref)
    (func (export "0") (type $t) local.get 0 i32.const 0 call_indirect (type $t))
    (export "$imports" (table $imports)))
  (core instance $shim (instantiate $shimModule))
  (alias core export $shim "0" (core func $forwarded)))wat" };

/// The lowered `f` and the fixup that fills the shim's table with it.
constexpr auto FixupText = std::string_view {
    R"wat(
  (core func $lowered (canon lower (func $f)))
  (core instance $actual (export "0" (func $lowered)))
  (core module $fixupModule
    (type $t (func (param i32)))
    (import "actual" "0" (func (type $t)))
    (import "shim" "$imports" (table 1 1 funcref))
    (elem (i32.const 0) func 0))
  (core instance (instantiate $fixupModule (with "actual" (instance $actual)) (with "shim" (instance $shim)))))wat"
};

/// A main module of @p count function imports, each `f<i>` of an instance that exports the shim's forwarder
/// under every one of the names.
[[nodiscard]] std::string manyImports(uint32_t count)
{
    auto text = std::string { R"wat((component (import "f" (func $f (param "p0" u32))))wat" };
    text += ShimText;
    text += "\n  (core instance $host";
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
        text += std::format(R"wat( (export "f{}" (func $forwarded)))wat", index);
    text += ")\n  (core module $mainModule (type $t (func (param i32)))";
    for (auto const index: std::views::iota(uint32_t { 0 }, count))
        text += std::format(R"wat( (import "host" "f{}" (func (type $t))))wat", index);
    text += ")\n  (core instance $main (instantiate $mainModule (with \"host\" (instance $host))))";
    text += FixupText;
    text += ")";
    return text;
}

/// The core instances of a component of reExportChain() besides its links: the shim, `$host`, main,
/// `$actual` and the fixup.
constexpr auto ChainOverhead = uint32_t { 5 };

/// The shim's forwarder handed through @p links instances of a module that imports it from the one before
/// and exports it again, the last of which main imports it from: a chain as deep as the instances allow.
[[nodiscard]] std::string reExportChain(uint32_t links)
{
    auto text = std::string { R"wat((component (import "f" (func $f (param "p0" u32))))wat" };
    text += ShimText;
    text += R"wat(
  (core instance $host (export "f" (func $forwarded)))
  (core module $link (import "p" "f" (func (param i32))) (export "f" (func 0))))wat";
    // The shim is core instance 0, $host 1, each link the one after the one it imports from.
    for (auto const link: std::views::iota(uint32_t { 0 }, links))
        text +=
            std::format(R"wat( (core instance (instantiate $link (with "p" (instance {})))))wat", link + 1);
    text += std::format(R"wat(
  (core module $mainModule (import "host" "f" (func (param i32))))
  (core instance $main (instantiate $mainModule (with "host" (instance {})))))wat",
                        links + 1);
    text += FixupText;
    text += ")";
    return text;
}

/// Counts the polls at function entry.
class EntryPolls final: public isoline::api::IPollObserver
{
  public:
    void onPoll(isoline::runtime::PollSite site) noexcept override
    {
        if (site == isoline::runtime::PollSite::FunctionEntry)
            ++count;
    }

    uint64_t count = 0; ///< The polls at function entry so far.
};

/// The polls at function entry of @p component's `run(calls)`, instantiated with a host `f` that counts its
/// calls, which are REQUIREd to be @p calls.
[[nodiscard]] uint64_t entryPollsOfRun(ApiHarness& harness,
                                       isoline::component::api::Component const& component,
                                       uint32_t calls)
{
    auto linker = Linker { ComponentConfig {} };
    auto const host = hostFunction(
        [](isoline::component::api::HostComponentContext&,
           isoline::component::canonical::Values const&,
           isoline::component::canonical::ValueBuilder&) -> std::expected<void, isoline::api::HostFailure> {
            return {};
        });
    auto const u32 = primitive(linker, isoline::component::types::ValueKind::U32);
    REQUIRE(linker.defineFunction("f", functionSpec({ u32 }, std::nullopt), host).has_value());
    auto observer = EntryPolls {};
    auto store = ComponentStore { harness.engine, harness.allocator, ComponentConfig {}, &observer };
    auto instance = instanceOf(store.instantiate(component, linker));
    auto const before = observer.count;
    REQUIRE(callWith(instance, "run", { calls }).has_value());
    REQUIRE(host->calls == calls);
    return observer.count - before;
}

} // namespace

TEST_CASE("Forwarding.provesATableSealedFromTheCode")
{
    auto const& row = GENERATE(from_range(SealingRows));
    CAPTURE(row.name);
    auto harness = ApiHarness {};
    auto const component = harness.load(componentBytes(shapedComponent(row.parts)));
    auto const forwarding = component.code().forwarding;
    REQUIRE(forwarding.size() == 1);
    // main's only import, `f`, is its function 0.
    auto const forwarded =
        std::ranges::any_of(forwarding[0], [](ForwardedImport const& entry) { return entry.function == 0; });
    CHECK(forwarded == row.forwarded);
    CHECK(forwarding[0].size() == (row.forwarded ? 1U : 0U) + row.others);
}

TEST_CASE("Forwarding.forwardsTheImportsOfWitComponentsShim")
{
    auto harness = ApiHarness {};
    auto const component = harness.load(bytesOf(std::filesystem::path { ISOLINE_SOURCE_DIR } / "tests"
                                                / "component" / "extension" / "guest.wasm"));
    auto const forwarding = component.code().forwarding;
    REQUIRE_FALSE(forwarding.empty());
    // The main module is the first; its imports through the shim are those that take a memory or a realloc.
    auto const& main = component.coreModules()[0];
    auto functionImports = std::vector<std::string_view> {};
    for (auto const& import: main.imports())
        if (std::holds_alternative<isoline::api::FuncType const*>(import.type))
            functionImports.push_back(import.name);
    auto names = std::set<std::string_view> {};
    for (auto const& entry: forwarding[0])
        names.insert(functionImports.at(entry.function));
    CHECK(names
          == std::set<std::string_view> {
              "[method]surface.write", "[method]surface.size", "log", "state", "run-command", "list-panes" });
    CHECK(forwarding[0].size() == names.size());
}

TEST_CASE("Forwarding.aForwardedImportIsCalledAsADirectOne")
{
    // The same calls through the shim and straight to the lowered function: once bound, the forwarder's frame
    // and its poll at entry are gone, so both poll alike.
    auto const engine = GENERATE(from_range(isoline::component::runtime::testing::Engines));
    constexpr auto Calls = uint32_t { 5 };
    auto const direct = std::string { R"wat((component
  (import "f" (func $f (param "p0" u32)))
  (core func $lowered (canon lower (func $f)))
  (core instance $host (export "f" (func $lowered)))
  (core module $mainModule
    (import "host" "f" (func $f (param i32)))
    (func (export "run") (param i32)
      (block $done (loop $again
        (br_if $done (i32.eqz (local.get 0)))
        (call $f (local.get 0))
        (local.set 0 (i32.sub (local.get 0) (i32.const 1)))
        (br $again)))))
  (core instance $main (instantiate $mainModule (with "host" (instance $host))))
  (func (export "run") (param "n" u32) (canon lift (core func $main "run"))))
)wat" };
    auto const pollsOf = [&](std::string const& text) {
        auto harness = ApiHarness { engine };
        return entryPollsOfRun(harness, harness.load(componentBytes(text)), Calls);
    };
    CHECK(pollsOf(shapedComponent({})) == pollsOf(direct));
}

TEST_CASE("Forwarding.provesManyImportsInLinearWork")
{
    // 100'000 function imports each found the old way, by counting the module's imports up to it, took 5 x
    // 10^9 steps; one pass takes a few per import.
    constexpr auto Imports = uint32_t { 100'000 };
    auto harness = ApiHarness {};
    auto const stepsFor = [&](uint32_t count) {
        auto const component = harness.load(componentBytes(manyImports(count)));
        auto const budget = loadBudget(component);
        auto const planned = forwardingOf(component, budget);
        CHECK(planned.steps <= budget);
        REQUIRE(planned.imports.size() == 1);
        CHECK(planned.imports[0].size() == count);
        CHECK(component.code().forwarding[0] == planned.imports[0]);
        return planned.steps;
    };
    auto const half = stepsFor(Imports / 2);
    auto const whole = stepsFor(Imports);
    CAPTURE(half, whole);
    // Linear: twice the imports take twice the steps, and a handful per import.
    CHECK(whole <= (2 * half) + 64);
    CHECK(whole <= uint64_t { 6 } * Imports);
}

TEST_CASE("Forwarding.followsAReExportChainAsDeepAsTheInstancesAllowWithoutRecursion")
{
    // Every link imports the forwarder from the one before: the old proof recursed once per link.
    constexpr auto Links = ComponentLimits {}.maxInstances - ChainOverhead;
    auto harness = ApiHarness {};
    auto const component = harness.load(componentBytes(reExportChain(Links)));
    auto const budget = loadBudget(component);
    auto const planned = forwardingOf(component, budget);
    CAPTURE(planned.steps);
    CHECK(planned.steps <= budget);
    CHECK(planned.steps <= uint64_t { 8 } * Links);
    REQUIRE(planned.imports.size() == 1);
    // Each link's import and main's.
    CHECK(planned.imports[0].size() == Links + 1);
}

TEST_CASE("Forwarding.aProofPastItsBudgetForwardsNothing")
{
    auto harness = ApiHarness {};
    auto const component = harness.load(componentBytes(shapedComponent({})));
    auto const unbounded = forwardingOf(component, std::numeric_limits<uint64_t>::max());
    REQUIRE(unbounded.imports.size() == 1);
    REQUIRE(unbounded.imports[0].size() == 1);
    CHECK(forwardingOf(component, unbounded.steps).imports == unbounded.imports);
    auto const starved = forwardingOf(component, unbounded.steps - 1);
    CHECK(starved.steps > unbounded.steps - 1);
    CHECK(starved.imports == std::vector<std::vector<ForwardedImport>>(1));
    // Running out anywhere, in the plan's steps or in the final proof, forwards nothing.
    for (auto const budget: std::views::iota(uint64_t { 0 }, unbounded.steps))
    {
        CAPTURE(budget);
        CHECK(forwardingOf(component, budget).imports == std::vector<std::vector<ForwardedImport>>(1));
    }
}

TEST_CASE("Forwarding.aLoadWhoseProofRunsOutForwardsNothing")
{
    // Validation passes within maxCoreMatchingSteps, and the proof gets what it left: one step short of the
    // proof, the component still loads and its calls work, through the forwarder, which stays unbound.
    constexpr auto Calls = uint32_t { 5 };
    auto harness = ApiHarness {};
    auto const bytes = componentBytes(shapedComponent({}));
    auto const unlimited = harness.load(bytes);
    auto const matched = uint64_t { unlimited.validated().work.coreMatchingSteps };
    auto const proof = forwardingOf(unlimited, std::numeric_limits<uint64_t>::max()).steps;
    REQUIRE(matched > 0);
    REQUIRE(unlimited.code().forwarding.size() == 1);
    REQUIRE(unlimited.code().forwarding[0].size() == 1);
    auto const loadWithin = [&](uint64_t limit) {
        auto config = ComponentConfig {};
        config.limits.maxCoreMatchingSteps = static_cast<uint32_t>(limit);
        auto loaded = isoline::component::api::Component::load(
            harness.engine, bytes, config, harness.loader, harness.validator);
        REQUIRE(loaded.has_value());
        return *loaded;
    };
    auto const proven = loadWithin(matched + proof);
    CHECK(std::ranges::equal(proven.code().forwarding, unlimited.code().forwarding));
    auto const starved = loadWithin(matched + proof - 1);
    CHECK(std::ranges::equal(starved.code().forwarding, std::vector<std::vector<ForwardedImport>>(1)));
    // The forwarder's frame polls once more per call.
    CHECK(entryPollsOfRun(harness, starved, Calls) == entryPollsOfRun(harness, proven, Calls) + Calls);
}

TEST_CASE("Forwarding.followsAForwarderToATableItsModuleImports")
{
    auto const& row = GENERATE(from_range(ImportedTableRows));
    CAPTURE(row.name);
    auto harness = ApiHarness {};
    auto const component = harness.load(componentBytes(importedTableComponent(row.main)));
    auto const forwarding = component.code().forwarding;
    REQUIRE(forwarding.size() == 1);
    // The user's instance is core instance 2 (main 0, the shim 1), its only import function 0.
    auto const expected = row.forwarded ? std::vector { ForwardedImport { .coreInstance = 2, .function = 0 } }
                                        : std::vector<ForwardedImport> {};
    CHECK(forwarding[0] == expected);
}
