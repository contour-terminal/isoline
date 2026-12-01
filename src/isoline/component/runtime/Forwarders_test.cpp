// SPDX-License-Identifier: Apache-2.0
//
// The core half of forwarded imports (runtime/Forwarders.hpp), tested here, beside the component half that
// alone uses it, as this binary reads modules from text.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Imports.hpp>
#include <isoline/api/Module.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/Types.hpp>
#include <isoline/api/testing/EngineRows.hpp>
#include <isoline/api/testing/RuntimeAccess.hpp>
#include <isoline/binary/Encoder.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/runtime/Forwarders.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/text/testing/ReadModule.hpp>

using isoline::api::CallError;
using isoline::api::Engine;
using isoline::api::HeapMemoryAllocator;
using isoline::api::I32;
using isoline::api::Imports;
using isoline::api::Store;
using isoline::api::Value;
using isoline::api::testing::RuntimeAccess;
using isoline::runtime::Forwarder;
using isoline::runtime::ForwarderBinding;
using isoline::runtime::forwarderOf;
using isoline::runtime::writtenTables;

namespace
{

/// The module of @p text, REQUIREd to read.
[[nodiscard]] isoline::binary::Module moduleOf(std::string_view text)
{
    auto module = isoline::text::testing::readModuleText(text, {});
    REQUIRE(module.has_value());
    return *module;
}

/// One row of ForwarderShapes: a module whose last function is, or is not, a forwarder.
struct ForwarderShape
{
    std::string_view name;
    std::string_view text;
    std::optional<Forwarder> forwarder;
};

constexpr auto ForwarderShapes = std::to_array<ForwarderShape>({
    { .name = "two parameters, passed on in order",
      .text = R"((module (type $t (func (param i32 i64) (result i32))) (table 1 4 funcref) (table 9 funcref)
                  (func (type $t) local.get 0 local.get 1 i32.const 7 call_indirect 1 (type $t))))",
      .forwarder = Forwarder { .table = 1, .element = 7, .typeIndex = 0 } },
    { .name = "no parameter",
      .text =
          R"((module (type $t (func)) (table 1 funcref) (func (type $t) i32.const 0 call_indirect (type $t))))",
      .forwarder = Forwarder { .table = 0, .element = 0, .typeIndex = 0 } },
    { .name = "a table of i64 addresses",
      .text = R"((module (type $t (func (param f32))) (table i64 1 funcref)
                  (func (type $t) local.get 0 i64.const 0x1_0000_0000 call_indirect (type $t))))",
      .forwarder = Forwarder { .table = 0, .element = 0x1'0000'0000, .typeIndex = 0 } },
    { .name = "parameters swapped",
      .text = R"((module (type $t (func (param i32 i32))) (table 1 funcref)
                  (func (type $t) local.get 1 local.get 0 i32.const 0 call_indirect (type $t))))",
      .forwarder = std::nullopt },
    { .name = "a parameter left out",
      .text = R"((module (type $t (func (param i32))) (type $u (func)) (table 1 funcref)
                  (func (type $t) i32.const 0 call_indirect (type $u))))",
      .forwarder = std::nullopt },
    { .name = "a declared local",
      .text = R"((module (type $t (func)) (table 1 funcref)
                  (func (type $t) (local i32) i32.const 0 call_indirect (type $t))))",
      .forwarder = std::nullopt },
    { .name = "the element computed",
      .text = R"((module (type $t (func (param i32))) (type $u (func)) (table 1 funcref)
                  (func (type $t) local.get 0 call_indirect (type $u))))",
      .forwarder = std::nullopt },
    { .name = "one instruction more",
      .text =
          R"((module (type $t (func)) (table 1 funcref) (func (type $t) nop i32.const 0 call_indirect (type $t))))",
      .forwarder = std::nullopt },
    { .name = "a direct call",
      .text = R"((module (type $t (func (param i32))) (func (type $t) local.get 0 call 0)))",
      .forwarder = std::nullopt },
});

/// One row of TableWriteRows: a function body over a module of two tables, and the tables it writes.
struct TableWriteCase
{
    std::string_view body;
    bool writesFirst;
    bool writesSecond;
};

constexpr auto TableWriteRows = std::to_array<TableWriteCase>({
    { .body = "i32.const 0 ref.null func table.set 1", .writesFirst = false, .writesSecond = true },
    { .body = "ref.null func i32.const 1 table.grow 0 drop", .writesFirst = true, .writesSecond = false },
    { .body = "i32.const 0 ref.null func i32.const 1 table.fill 1",
      .writesFirst = false,
      .writesSecond = true },
    { .body = "i32.const 0 i32.const 0 i32.const 1 table.copy 0 1",
      .writesFirst = true,
      .writesSecond = false },
    { .body = "i32.const 0 i32.const 0 i32.const 0 table.init 1 0",
      .writesFirst = false,
      .writesSecond = true },
    { .body = "i32.const 0 ref.null func table.set 1 ref.null func i32.const 1 table.grow 0 drop "
              "i32.const 0 ref.null func table.set 1",
      .writesFirst = true,
      .writesSecond = true },
    { .body = "i32.const 0 table.get 1 drop i32.const 0 call_indirect 0 (type 0)",
      .writesFirst = false,
      .writesSecond = false },
});

/// The import name BindingFixture fills with a host function of the forwarder's type instead of the shim's.
constexpr auto HostImport = std::string_view { "host" };

/// A store of @p engine with an instance of a module whose function "fwd" forwards to element 0 of its table,
/// which @p element fills (or not), and "far" to element 5, past its end, and an instance importing "fwd" (or
/// @p imported, from the same module, or a host function for HostImport) whose "run" calls it.
struct BindingFixture
{
    BindingFixture(isoline::api::testing::EngineRow const& row,
                   std::string_view element,
                   std::string_view imported):
        engine { isoline::api::testing::contract::configOf(isoline::api::StoreLimits {}, row) },
        store { engine, allocator }
    {
        auto const shimText = std::string { R"((module (type $t (func (param i32) (result i32)))
            (table 1 funcref)
            (func (export "fwd") (type $t) local.get 0 i32.const 0 call_indirect (type $t))
            (func (export "far") (type $t) local.get 0 i32.const 5 call_indirect (type $t))
            (func $inc (export "inc") (type $t) local.get 0 i32.const 1 i32.add)
            (func $wide (param i64) (result i64) local.get 0)
            (elem declare func $inc $wide) )" }
                              + std::string { element } + ")";
        auto const shim = engine.load(isoline::binary::encodeModule(moduleOf(shimText)));
        REQUIRE(shim.has_value());
        auto const shimInstance = store.instantiate(*shim, Imports {});
        REQUIRE(shimInstance.has_value());
        auto const importerText = std::string { R"((module (import "shim" ")" } + std::string { imported }
                                  + R"(" (func $f (param i32) (result i32)))
            (func (export "run") (param i32) (result i32) local.get 0 call $f)))";
        auto const importerModule = engine.load(isoline::binary::encodeModule(moduleOf(importerText)));
        REQUIRE(importerModule.has_value());
        auto imports = Imports {};
        if (imported == HostImport)
            imports.define(
                "shim",
                std::string { imported },
                isoline::api::FuncType { .params = { isoline::binary::I32 },
                                         .results = { isoline::binary::I32 } },
                isoline::api::makeHostFunction(
                    [](isoline::api::HostContext&,
                       std::span<Value const> args,
                       std::span<Value> results) noexcept -> std::expected<void, isoline::api::Abrupt> {
                        results[0] = args[0];
                        return {};
                    }));
        else
            imports.define("shim", std::string { imported }, *shimInstance, std::string { imported });
        auto made = store.instantiate(*importerModule, imports);
        REQUIRE(made.has_value());
        importer.emplace(*made);
    }

    /// run(@p argument): its result, or how it ended.
    [[nodiscard]] std::expected<int32_t, CallError> run(int32_t argument) const
    {
        auto const args = std::array<Value, 1> { I32 { static_cast<uint32_t>(argument) } };
        auto results = std::array<Value, 1> {};
        auto const run = importer->function("run");
        REQUIRE(run.has_value());
        if (auto called = importer->call(*run, args, results); !called)
            return std::unexpected { std::move(called.error()) };
        return static_cast<int32_t>(std::get<I32>(results[0]).bits);
    }

    Engine engine;
    HeapMemoryAllocator allocator {};
    Store store;
    std::optional<isoline::api::Instance> importer;
};

/// One row of BindingRows: how the table's element is filled, the import, and what binding does.
struct BindingCase
{
    std::string_view name;
    std::string_view element;
    std::string_view imported;
    ForwarderBinding binding;
};

constexpr auto BindingRows = std::to_array<BindingCase>({
    { .name = "filled",
      .element = "(elem (i32.const 0) func $inc)",
      .imported = "fwd",
      .binding = ForwarderBinding::Bound },
    { .name = "unfilled", .element = "", .imported = "fwd", .binding = ForwarderBinding::Unfilled },
    { .name = "past the table",
      .element = "(elem (i32.const 0) func $inc)",
      .imported = "far",
      .binding = ForwarderBinding::Unfilled },
    { .name = "of another type",
      .element = "(elem (i32.const 0) func $wide)",
      .imported = "fwd",
      .binding = ForwarderBinding::TypeMismatch },
    { .name = "no forwarder",
      .element = "(elem (i32.const 0) func $inc)",
      .imported = "inc",
      .binding = ForwarderBinding::NotForwarder },
    { .name = "a host function",
      .element = "(elem (i32.const 0) func $inc)",
      .imported = HostImport,
      .binding = ForwarderBinding::NotForwarder },
});

} // namespace

TEST_CASE("Forwarders.recognizeTheirShape")
{
    auto const& row = GENERATE(from_range(ForwarderShapes));
    CAPTURE(row.name);
    auto const module = moduleOf(row.text);
    CHECK(forwarderOf(module, 0) == row.forwarder);
}

TEST_CASE("Forwarders.tableWritesAreTheTableInstructionsThatChangeIt")
{
    auto const& row = GENERATE(from_range(TableWriteRows));
    CAPTURE(row.body);
    auto const module = moduleOf(std::string { "(module (type (func)) (table 1 funcref) (table 1 funcref) "
                                               "(elem funcref) (func " }
                                 + std::string { row.body } + "))");
    auto const written = writtenTables(module);
    CHECK(std::ranges::binary_search(written, 0U) == row.writesFirst);
    CHECK(std::ranges::binary_search(written, 1U) == row.writesSecond);
    CHECK(std::ranges::is_sorted(written));
    CHECK(std::ranges::adjacent_find(written) == written.end());
}

TEST_CASE("Forwarders.anActiveSegmentWritesNoTableOnceInstantiated")
{
    auto const module = moduleOf("(module (table 1 funcref) (func $f) (elem (i32.const 0) func $f))");
    CHECK(writtenTables(module).empty());
}

TEST_CASE("Forwarders.bindAnImportToTheElementItsForwarderCalls")
{
    auto const& engineRow = GENERATE(from_range(isoline::api::testing::engineRows()));
    auto const& row = GENERATE(from_range(BindingRows));
    CAPTURE(engineRow.name, row.name);
    auto fixture = BindingFixture { engineRow, row.element, row.imported };
    auto const before = fixture.run(41);
    CHECK(fixture.store.bindForwarder(RuntimeAccess::forwarderKey(), *fixture.importer, 0) == row.binding);
    // The call the import makes is the one it made before, bound or kept.
    auto const after = fixture.run(41);
    REQUIRE(before.has_value() == after.has_value());
    if (before)
        CHECK(*after == *before);
    else
    {
        auto const* const trapBefore = std::get_if<isoline::api::Trap>(&before.error().detail);
        auto const* const trapAfter = std::get_if<isoline::api::Trap>(&after.error().detail);
        REQUIRE(trapBefore != nullptr);
        REQUIRE(trapAfter != nullptr);
        CHECK(trapAfter->code == trapBefore->code);
    }
}
