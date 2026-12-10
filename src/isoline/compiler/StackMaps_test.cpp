// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <set>
#include <string_view>

#include <isoline/binary/Module.hpp>
#include <isoline/compiler/StackMaps.hpp>

using isoline::compiler::CatchRecord;
using isoline::compiler::ExceptionSite;
using isoline::compiler::HandlerRecord;
using isoline::compiler::NoHandler;
using isoline::compiler::SiteFrame;
using isoline::compiler::SiteKind;
using isoline::compiler::siteKindRow;
using isoline::compiler::SiteKindTable;
using isoline::compiler::StackMapEntry;

TEST_CASE("StackMaps.siteKindsNameTheirFrames")
{
    // A Discarded site is a native frame only (P5b D7, D15): popped, never counted, released or caught in; a
    // call's and a throw's frames are Wasm frames.
    auto names = std::set<std::string_view> {};
    for (auto const& row: SiteKindTable)
    {
        CHECK(&siteKindRow(row.kind) == &row);
        CHECK_FALSE(row.name.empty());
        names.insert(row.name);
    }
    CHECK(names.size() == SiteKindTable.size());
    CHECK(siteKindRow(SiteKind::Call).frame == SiteFrame::Logical);
    CHECK(siteKindRow(SiteKind::Throw).frame == SiteFrame::Logical);
    CHECK(siteKindRow(SiteKind::Discarded).frame == SiteFrame::Physical);
}

TEST_CASE("StackMaps.recordsDefaultToNothing")
{
    // A default site is a call outside every try_table, and a default handler the outermost: what the
    // unwinder reads as "no handler" is one sentinel, NoHandler.
    CHECK(ExceptionSite {}.innermostHandler == NoHandler);
    CHECK(ExceptionSite {}.kind == SiteKind::Call);
    CHECK(HandlerRecord {}.parent == NoHandler);
    CHECK(CatchRecord {}.kind == isoline::binary::CatchKind::Catch);
    CHECK(StackMapEntry {}
          == StackMapEntry { .codeOffset = 0, .firstSlot = 0, .slotCount = 0, .opaqueCount = 0 });
    CHECK_FALSE(ExceptionSite {} == ExceptionSite { .kind = SiteKind::Discarded });
    CHECK_FALSE(HandlerRecord {} == HandlerRecord { .clausesCount = 1 });
    CHECK_FALSE(CatchRecord {} == CatchRecord { .kind = isoline::binary::CatchKind::CatchAll });
}
