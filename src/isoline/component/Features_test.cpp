// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <set>
#include <string_view>
#include <type_traits>

#include <isoline/component/Features.hpp>
#include <isoline/component/testing/StagedFeatures.hpp>

using isoline::component::ComponentFeature;
using isoline::component::ComponentFeatureCount;
using isoline::component::componentFeatureRow;
using isoline::component::ComponentFeatureSet;
using isoline::component::ComponentFeatureTable;
using isoline::component::decodeAdmits;
using isoline::component::Implementation;
using isoline::component::StagedFeaturesKey;
using isoline::component::validationAdmits;
using isoline::component::testing::admittingStaged;
using isoline::component::testing::StagedFeaturesAccess;

namespace
{
/// Whether a set admits staged features through a call that names no testing key: an embedder's call,
/// which the public header must not offer.
template <typename Set>
concept AdmitsStagedWithoutKey = requires(Set const set) { set.admittingStaged(); }
                                 || requires(Set const set) { set.admittingStaged({}); };
} // namespace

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

TEST_CASE("Features.p11Support")
{
    // P11 implements what WASI 0.3.2 adopted bar concurrency and refuses the rest; P12 implements
    // fixed-length lists and 64-bit memories and stages async, its stackful form, threading and the more
    // async built-ins (D16).
    for (auto const& row: ComponentFeatureTable)
    {
        auto const expected = [&] {
            switch (row.feature)
            {
                case ComponentFeature::Map:
                case ComponentFeature::Implements:
                case ComponentFeature::FixedLengthLists:
                case ComponentFeature::Memory64: return Implementation::Implemented;
                case ComponentFeature::Async:
                case ComponentFeature::StackfulAsync:
                case ComponentFeature::Threading:
                case ComponentFeature::MoreAsyncBuiltins:
                case ComponentFeature::Forward: return Implementation::Staged;
                default: return Implementation::Refused;
            }
        }();
        CHECK(row.p11 == expected);
    }
    CHECK(ComponentFeatureTable[static_cast<std::size_t>(ComponentFeature::Values)].gate == "🪙");
    CHECK(ComponentFeatureTable[static_cast<std::size_t>(ComponentFeature::Implements)].refusal
          == "the `cm-implements` feature is not active");
}

TEST_CASE("Features.admission")
{
    auto const wasi = ComponentFeatureSet::wasi03();
    // Staged: the decoder admits async, the validator does not unless the set admits staged features.
    CHECK(decodeAdmits(wasi, ComponentFeature::Async));
    CHECK_FALSE(validationAdmits(wasi, ComponentFeature::Async));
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

TEST_CASE("Features.stagedAdmissionNeedsTheTestingKey")
{
    // Only the non-installed testing header (component/testing/StagedFeatures.hpp) makes the key that
    // admits staged features: the installed header alone offers no call that admits them.
    CHECK_FALSE(AdmitsStagedWithoutKey<ComponentFeatureSet>);
    CHECK_FALSE(std::is_default_constructible_v<StagedFeaturesKey>);
    CHECK(ComponentFeatureSet::wasi03().admittingStaged(StagedFeaturesAccess::key())
          == admittingStaged(ComponentFeatureSet::wasi03()));
}

TEST_CASE("Features.stagedAdmittedOnlyWhenAsked")
{
    // A staged feature is validated only by a set that admits staged features: the tests and the spec
    // runner ask for it, an embedder's set does not.
    CHECK_FALSE(validationAdmits(ComponentFeatureSet::wasi03(), ComponentFeature::Async));
    CHECK(validationAdmits(admittingStaged(ComponentFeatureSet::wasi03()), ComponentFeature::Async));
    CHECK_FALSE(validationAdmits(admittingStaged(ComponentFeatureSet::defaults()), ComponentFeature::Async));
    CHECK(componentFeatureRow(ComponentFeature::Async).p11 == Implementation::Staged);
    CHECK(componentFeatureRow(ComponentFeature::StackfulAsync).p11 == Implementation::Staged);
    // Staged admission is a property of the set, not a feature: it changes no feature's membership.
    CHECK_FALSE(ComponentFeatureSet::wasi03().admitsStaged());
    CHECK(admittingStaged(ComponentFeatureSet::wasi03()).admitsStaged());
    CHECK(admittingStaged(ComponentFeatureSet::wasi03()).contains(ComponentFeature::Async));
    CHECK_FALSE(admittingStaged(ComponentFeatureSet::wasi03()).contains(ComponentFeature::StackfulAsync));
    CHECK(admittingStaged(ComponentFeatureSet::wasi03()) != ComponentFeatureSet::wasi03());
    // An implemented feature needs no staging; a refused one is not admitted by it.
    CHECK(validationAdmits(ComponentFeatureSet::wasi03(), ComponentFeature::Map));
    auto const values = admittingStaged(ComponentFeatureSet::defaults().with(ComponentFeature::Values));
    CHECK_FALSE(validationAdmits(values, ComponentFeature::Values));
    // Staged features are decoded, as Decoded ones are.
    CHECK(decodeAdmits(ComponentFeatureSet::wasi03(), ComponentFeature::Async));
}
