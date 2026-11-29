// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <set>
#include <string_view>

#include <isoline/component/Features.hpp>

using isoline::component::ComponentFeature;
using isoline::component::ComponentFeatureCount;
using isoline::component::componentFeatureRow;
using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentFeatureTable;
using isoline::component::decodeAdmits;
using isoline::component::Implementation;
using isoline::component::validationAdmits;

TEST_CASE("Features.tableCoversEveryEnumerator")
{
    CHECK(ComponentFeatureTable.size() == ComponentFeatureCount);
    CHECK(ComponentFeatureCount == 15);
    auto index = std::size_t { 0 };
    auto names = std::set<std::string_view> {};
    for (auto const& row: ComponentFeatureTable)
    {
        CHECK(static_cast<std::size_t>(row.feature) == index);
        CHECK_FALSE(row.gate.empty());
        CHECK_FALSE(row.refusal.empty());
        names.insert(row.name);
        ++index;
    }
    CHECK(names.size() == ComponentFeatureCount);

    CHECK(ComponentFeatureSet::wasi03()
          == ComponentFeatureSet::defaults()
                 .with(ComponentFeature::Map)
                 .with(ComponentFeature::Implements)
                 .with(ComponentFeature::Async));
    for (auto const& row: ComponentFeatureTable)
        CHECK_FALSE(ComponentFeatureSet::defaults().contains(row.feature));
}

TEST_CASE("Features.namesAreWasmToolsFlags")
{
    // Every feature is one of wasm-tools 1.263.0's `--features` flags (wasmparser 0.263.0
    // src/features.rs, component model rows, kebab-cased), so a suite's features map one to one.
    auto const flags = std::set<std::string_view> {
        "cm-async",
        "cm-async-stackful",
        "cm-more-async-builtins",
        "cm-threading",
        "cm-error-context",
        "cm-fixed-length-lists",
        "cm-gc",
        "cm-map",
        "cm-implements",
        "cm-canon-names",
        "cm-nested-names",
        "cm-values",
        "cm64",
        "cm-accessors",
        "cm-forward",
        "shared-everything-threads",
    };
    for (auto const& row: ComponentFeatureTable)
    {
        INFO(row.name);
        CHECK(flags.contains(row.name));
    }
}

TEST_CASE("Features.p12Rows")
{
    // P12 implements concurrency (🔀 🚝 🚟) and error-context (📝) on top of P11's map and implements;
    // forward and both threading gates stay refused (D12), and the rest with them.
    for (auto const& row: ComponentFeatureTable)
    {
        INFO(row.name);
        auto const expected = [&] {
            switch (row.feature)
            {
                case ComponentFeature::Map:
                case ComponentFeature::Implements:
                case ComponentFeature::Async:
                case ComponentFeature::MoreAsyncBuiltins:
                case ComponentFeature::StackfulAsync:
                case ComponentFeature::ErrorContext: return Implementation::Implemented;
                default: return Implementation::Refused;
            }
        }();
        CHECK(row.implementation == expected);
    }
    for (auto const feature:
         { ComponentFeature::Forward, ComponentFeature::Threading, ComponentFeature::SharedThreading })
        CHECK(componentFeatureRow(feature).implementation == Implementation::Refused);
    // WASI 0.3 is the same set as in P11: error-context stays off in it (D9), and neither 🚝 nor 🚟 is on.
    CHECK(ComponentFeatureSet::wasi03()
          == ComponentFeatureSet::defaults()
                 .with(ComponentFeature::Map)
                 .with(ComponentFeature::Implements)
                 .with(ComponentFeature::Async));
    CHECK(ComponentFeatureTable[static_cast<std::size_t>(ComponentFeature::Values)].gate == "🪙");
    CHECK(ComponentFeatureTable[static_cast<std::size_t>(ComponentFeature::Implements)].refusal
          == "the `cm-implements` feature is not active");
}

TEST_CASE("Features.admission")
{
    auto const wasi = ComponentFeatureSet::wasi03();
    // Implemented and enabled: both admit async; implemented but not enabled, neither admits 📝.
    CHECK(decodeAdmits(wasi, ComponentFeature::Async));
    CHECK(validationAdmits(wasi, ComponentFeature::Async));
    CHECK_FALSE(validationAdmits(wasi, ComponentFeature::ErrorContext));
    // Implemented: both admit it, when the set enables it.
    CHECK(decodeAdmits(wasi, ComponentFeature::Map));
    CHECK(validationAdmits(wasi, ComponentFeature::Map));
    CHECK_FALSE(decodeAdmits(ComponentFeatureSet::defaults(), ComponentFeature::Map));
    CHECK_FALSE(validationAdmits(ComponentFeatureSet::defaults(), ComponentFeature::Map));
    // Refused: neither admits it, even when the set enables it.
    auto const values = ComponentFeatureSet::defaults().with(ComponentFeature::Values);
    CHECK(values.contains(ComponentFeature::Values));
    CHECK_FALSE(decodeAdmits(values, ComponentFeature::Values));
    CHECK_FALSE(validationAdmits(values, ComponentFeature::Values));
}
