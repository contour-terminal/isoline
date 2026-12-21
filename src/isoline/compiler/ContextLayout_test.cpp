// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>

#include <isoline/binary/Types.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/ReservedSharedMemoryAllocator.hpp>
#include <isoline/runtime/SharedLinearMemory.hpp>
#include <isoline/runtime/Store.hpp>

using isoline::compiler::ContextLayoutRow;
using isoline::compiler::ExecutionState;
using isoline::compiler::ExecutionStateLayout;
using isoline::compiler::FunctionDispatchLayout;
using isoline::compiler::InstanceContext;
using isoline::compiler::InstanceContextLayout;
using isoline::compiler::layoutOf;
using isoline::compiler::memberCount;
using isoline::compiler::MemoryViewField;
using isoline::compiler::MemoryViewLayout;
using isoline::compiler::PendingAbrupt;
using isoline::compiler::PendingAbruptLayout;
using isoline::compiler::RefSlotFieldLayout;
using isoline::compiler::ResumeTarget;
using isoline::compiler::ResumeTargetLayout;
using isoline::compiler::rowsCoverEveryMember;
using isoline::compiler::TableViewLayout;

namespace
{

/// The checked-in layout every CI host must reproduce.
constexpr auto Golden = std::string_view { ISOLINE_SOURCE_DIR "/tests/determinism/context-layout.golden" };

/// A record for the predicate's own test: three members, one gap.
struct Probe
{
    uint32_t first = 0;
    uint64_t second = 0;
    uint32_t third = 0;
};

/// Probe's fields.
enum class ProbeField : uint8_t
{
    First,
    Second,
    Third,
};

using ProbeRow = ContextLayoutRow<ProbeField>;

/// A record whose last member lies where padding would: only the member count tells it apart.
struct TailProbe
{
    uint64_t wide = 0;
    uint32_t narrow = 0;
    uint32_t hidden = 0;
};

constexpr auto FirstRow = ProbeRow {
    .field = ProbeField::First, .name = "first", .offset = offsetof(Probe, first), .size = 4, .alignment = 4
};
constexpr auto SecondRow = ProbeRow { .field = ProbeField::Second,
                                      .name = "second",
                                      .offset = offsetof(Probe, second),
                                      .size = 8,
                                      .alignment = 8 };
constexpr auto ThirdRow = ProbeRow {
    .field = ProbeField::Third, .name = "third", .offset = offsetof(Probe, third), .size = 4, .alignment = 4
};

/// Appends @p rows of @p record to @p text, one line per row: record, field, offset, size.
template <typename Field, std::size_t Count>
void render(std::string& text,
            std::string_view record,
            std::array<ContextLayoutRow<Field>, Count> const& rows)
{
    for (auto const& row: rows)
        std::format_to(std::back_inserter(text), "{} {} {} {}\n", record, row.name, row.offset, row.size);
}

} // namespace

TEST_CASE("ContextLayout.rowsCoverEveryMember")
{
    // The real tables (also static_asserted).
    CHECK(rowsCoverEveryMember<PendingAbrupt>(PendingAbruptLayout));
    CHECK(rowsCoverEveryMember<ResumeTarget>(ResumeTargetLayout));
    CHECK(rowsCoverEveryMember<ExecutionState>(ExecutionStateLayout));
    CHECK(rowsCoverEveryMember<InstanceContext>(InstanceContextLayout));
    CHECK(memberCount<ExecutionState>() == ExecutionStateLayout.size());
    CHECK(memberCount<InstanceContext>() == InstanceContextLayout.size());
    CHECK(memberCount<PendingAbrupt>() == PendingAbruptLayout.size());
    CHECK(memberCount<ResumeTarget>() == ResumeTargetLayout.size());
    // Each field's row is found by its enumerator.
    for (auto const& row: PendingAbruptLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: ResumeTargetLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: ExecutionStateLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: InstanceContextLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: MemoryViewLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: TableViewLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: FunctionDispatchLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: RefSlotFieldLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: isoline::compiler::GcHeapViewLayout)
        CHECK(&layoutOf(row.field) == &row);
    for (auto const& row: isoline::compiler::DisplayEntryLayout)
        CHECK(&layoutOf(row.field) == &row);
    // The store's views and rows generated code reads by offset (ledger carry to T13).
    CHECK(rowsCoverEveryMember<isoline::runtime::MemoryView>(MemoryViewLayout));
    CHECK(rowsCoverEveryMember<isoline::runtime::TableView>(TableViewLayout));
    CHECK(rowsCoverEveryMember<isoline::runtime::FunctionDispatch>(FunctionDispatchLayout));
    CHECK(rowsCoverEveryMember<isoline::runtime::GcHeapView>(isoline::compiler::GcHeapViewLayout));
    CHECK(rowsCoverEveryMember<isoline::runtime::DisplayEntry>(isoline::compiler::DisplayEntryLayout));

    // The predicate fails each way a table can be wrong.
    STATIC_CHECK(memberCount<Probe>() == 3);
    CHECK(rowsCoverEveryMember<Probe>(std::array { FirstRow, SecondRow, ThirdRow }));
    // A member without a row, even one in the record's trailing padding.
    CHECK_FALSE(rowsCoverEveryMember<Probe>(std::array { FirstRow, SecondRow }));
    // A member where the record would otherwise have trailing padding.
    CHECK_FALSE(rowsCoverEveryMember<TailProbe>(std::array {
        ProbeRow { .field = ProbeField::First, .name = "wide", .offset = 0, .size = 8, .alignment = 8 },
        ProbeRow {
            .field = ProbeField::Second, .name = "narrow", .offset = 8, .size = 4, .alignment = 4 } }));
    // Rows out of order.
    CHECK_FALSE(rowsCoverEveryMember<Probe>(std::array { SecondRow, FirstRow, ThirdRow }));
    // A row too small, leaving a gap a member could hide in.
    constexpr auto ShortSecond = ProbeRow { .field = ProbeField::Second,
                                            .name = "second",
                                            .offset = SecondRow.offset + 4,
                                            .size = 4,
                                            .alignment = 8 };
    CHECK_FALSE(rowsCoverEveryMember<Probe>(std::array { FirstRow, ShortSecond, ThirdRow }));
    // A row too large, overlapping the next.
    constexpr auto WideFirst =
        ProbeRow { .field = ProbeField::First, .name = "first", .offset = 0, .size = 12, .alignment = 4 };
    CHECK_FALSE(rowsCoverEveryMember<Probe>(std::array { WideFirst, SecondRow, ThirdRow }));
    // A last row that ends short of the record.
    constexpr auto ShortThird = ProbeRow {
        .field = ProbeField::Third, .name = "third", .offset = ThirdRow.offset, .size = 0, .alignment = 1
    };
    CHECK_FALSE(rowsCoverEveryMember<Probe>(std::array { FirstRow, SecondRow, ShortThird }));
}

TEST_CASE("ContextLayout.matchesTheGolden")
{
    // Every host and standard library lays the records out alike, or generated code would differ (I9).
    auto rendered = std::string {};
    render(rendered, "PendingAbrupt", PendingAbruptLayout);
    render(rendered, "ResumeTarget", ResumeTargetLayout);
    render(rendered, "ExecutionState", ExecutionStateLayout);
    render(rendered, "InstanceContext", InstanceContextLayout);
    render(rendered, "MemoryView", MemoryViewLayout);
    render(rendered, "TableView", TableViewLayout);
    render(rendered, "FunctionDispatch", FunctionDispatchLayout);
    render(rendered, "RefSlot", RefSlotFieldLayout);
    render(rendered, "GcHeapView", isoline::compiler::GcHeapViewLayout);
    render(rendered, "DisplayEntry", isoline::compiler::DisplayEntryLayout);
    for (auto const& row: isoline::compiler::ContextSlotTable)
    {
        auto const& slot = isoline::compiler::contextSlot(row.architecture);
        CHECK(&slot == &row);
        std::format_to(
            std::back_inserter(rendered), "ContextSlot {} {} {}\n", slot.name, slot.frameOffset, slot.size);
    }
    auto file = std::ifstream { std::string { Golden } };
    REQUIRE(file.is_open());
    auto golden = std::string {};
    auto line = std::string {};
    while (std::getline(file, line))
        if (!line.empty() && !line.starts_with('#'))
            golden += line + '\n';
    INFO("rendered:\n" << rendered);
    CHECK(rendered == golden);
}

TEST_CASE("ContextLayout.sharedSlotPointsAtTheMemorysView")
{
    // A shared memory's instance hands out the view its SharedLinearMemory embeds (D4): the one view every
    // store sharing it points its instance context's memory slot at (CompiledExecutor::prepareInstance()),
    // whose base is the memory's and whose bytes, at MemoryViewLayout's offset, are the memory's own length,
    // a grow by any agent included.
    auto const type = isoline::binary::MemoryType {
        .limits = { .min = 1, .max = 4, .addressType = isoline::binary::AddressType::I32 },
        .sharing = isoline::binary::Sharing::Shared
    };
    auto created =
        isoline::runtime::SharedLinearMemory::create(type,
                                                     std::numeric_limits<uint64_t>::max(),
                                                     isoline::runtime::SharedBoundsStrategy {},
                                                     isoline::runtime::SharedMemoryOptions {},
                                                     isoline::runtime::reservedSharedMemoryAllocator());
    REQUIRE(created.has_value());
    auto const& shared = *created;
    auto const first = isoline::runtime::MemoryInstance { shared, 0 };
    auto const second = isoline::runtime::MemoryInstance { shared, 0 };
    CHECK(&first.view() == &shared->view());
    CHECK(&second.view() == &first.view());
    auto const bytesAt = [&] {
        // At MemoryViewLayout's offset, as compiled code reads it, and atomically, as every reader must.
        auto const* view = reinterpret_cast<std::byte const*>(&first.view());
        return isoline::runtime::AtomicCell::load<std::memory_order_relaxed, uint64_t>(
            view + layoutOf(MemoryViewField::Bytes).offset);
    };
    CHECK(first.view().base == shared->base());
    CHECK(bytesAt() == shared->sizeBytes());
    REQUIRE(shared->grow(2).has_value());
    CHECK(bytesAt() == 3 * isoline::binary::pageSize(type));
    CHECK(first.view().base == shared->base());
}
