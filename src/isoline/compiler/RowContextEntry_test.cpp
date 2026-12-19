// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>

TEST_CASE("RowContextEntry.strictPolicyForcesTheRowContextLoad")
{
    // RowContextEntryTable's one rule (ruling
    // docs/design/rulings/p5b/2026-12-17-same-instance-context-kept-by-default.md): the default policy takes
    // the compile's choice, either one; the strict policy (AfterClamp) forces AlwaysLoaded whatever the
    // compile asks.
    using isoline::compiler::RowContextEntry;
    using isoline::compiler::rowContextEntryOf;
    using isoline::compiler::SpeculationBarrier;
    STATIC_CHECK(rowContextEntryOf(SpeculationBarrier::None, RowContextEntry::AlwaysLoaded)
                 == RowContextEntry::AlwaysLoaded);
    STATIC_CHECK(rowContextEntryOf(SpeculationBarrier::None, RowContextEntry::SameInstanceKept)
                 == RowContextEntry::SameInstanceKept);
    STATIC_CHECK(rowContextEntryOf(SpeculationBarrier::AfterClamp, RowContextEntry::AlwaysLoaded)
                 == RowContextEntry::AlwaysLoaded);
    STATIC_CHECK(rowContextEntryOf(SpeculationBarrier::AfterClamp, RowContextEntry::SameInstanceKept)
                 == RowContextEntry::AlwaysLoaded);
}
