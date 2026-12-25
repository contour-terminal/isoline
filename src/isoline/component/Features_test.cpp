// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <set>
#include <string_view>

#include <isoline/component/Features.hpp>

using isoline::component::ComponentFeature;
using isoline::component::ComponentFeatureCount;
using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentFeatureTable;
using isoline::component::decodeAdmits;
using isoline::component::Implementation;
using isoline::component::validationAdmits;

TEST_CASE("Features.tableCoversEveryEnumerator")
{
    CHECK(ComponentFeatureTable.size() == ComponentFeatureCount);
    CHECK(ComponentFeatureCount == 16);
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
    // Every feature is one of wasm-tools 1.264.0's `--features` flags (wasmparser 0.264.0
    // src/features.rs, component model rows, kebab-cased), so a suite's features map one to one; a gate
    // wasm-tools has no flag for yet, 💍, has no name.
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
        INFO(row.gate);
        CHECK((flags.contains(row.name) || (row.name.empty() && row.feature == ComponentFeature::Union)));
    }
}

TEST_CASE("Features.p11Support")
{
    // P11 implements what WASI 0.3.2 adopted bar concurrency and refuses the rest; P12 implements
    // fixed-length lists, 64-bit memories and the asynchronous half: async, its stackful form, threading, the
    // more async built-ins and forward (D16).
    for (auto const& row: ComponentFeatureTable)
    {
        auto const expected = [&] {
            switch (row.feature)
            {
                case ComponentFeature::Map:
                case ComponentFeature::Implements:
                case ComponentFeature::FixedLengthLists:
                case ComponentFeature::Memory64:
                case ComponentFeature::Async:
                case ComponentFeature::StackfulAsync:
                case ComponentFeature::Threading:
                case ComponentFeature::MoreAsyncBuiltins:
                case ComponentFeature::Forward: return Implementation::Implemented;
                default: return Implementation::Refused;
            }
        }();
        CHECK(row.p11 == expected);
    }
    CHECK(ComponentFeatureTable[static_cast<std::size_t>(ComponentFeature::Values)].gate == "🪙");
    CHECK(ComponentFeatureTable[static_cast<std::size_t>(ComponentFeature::Union)].gate == "💍");
    CHECK(ComponentFeatureTable[static_cast<std::size_t>(ComponentFeature::Implements)].refusal
          == "the `cm-implements` feature is not active");
}

TEST_CASE("Features.admission")
{
    auto const wasi = ComponentFeatureSet::wasi03();
    // Implemented: both admit it, when the set enables it; an embedder's set validates async (P12).
    CHECK(decodeAdmits(wasi, ComponentFeature::Async));
    CHECK(validationAdmits(wasi, ComponentFeature::Async));
    CHECK_FALSE(validationAdmits(ComponentFeatureSet::defaults(), ComponentFeature::Async));
    CHECK_FALSE(validationAdmits(wasi, ComponentFeature::StackfulAsync));
    CHECK(validationAdmits(wasi.with(ComponentFeature::StackfulAsync), ComponentFeature::StackfulAsync));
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
