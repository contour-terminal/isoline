// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/StorageTypes.hpp>
#include <isoline/garbagecollection/testing/RecordingBarrier.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/interpreter/AggregateOperations.hpp>
#include <isoline/interpreter/AggregateTable.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/ValueCheckTables.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>

// The interpreter's GC (P20 Task 15): allocation, fields, arrays, i31 and the frame's roots, each checked
// against the reference interpreter, the oracle. Modules are written in bytes: GC instructions are 0xFB and a
// LEB128 index, ref.eq 0xD3.

using isoline::binary::FuncType;
using isoline::binary::ValueType;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::code;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::localSet;
using isoline::binary::testing::ModuleBuilder;
using isoline::garbagecollection::CollectorKind;
using isoline::garbagecollection::CollectorTable;
using isoline::interpreter::OperandNodeKind;
using isoline::interpreter::testing::Harness;
using isoline::interpreter::testing::referenceAndInterpreterOfEachDispatch;
using isoline::runtime::DebugCode;
using isoline::runtime::I32;
using isoline::runtime::PollSite;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::PollCounter;

namespace binary = isoline::binary;

namespace
{

/// A GC instruction: 0xFB, its index, then its immediates, each one byte (every index here is below 128).
Bytes gc(uint8_t index, Bytes const& immediates = {})
{
    auto bytes = Bytes { 0xFB, index };
    bytes.insert(bytes.end(), immediates.begin(), immediates.end());
    return bytes;
}

/// The collector of the copying row, the default.
Harness::CollectorFactory const copying = CollectorTable[std::to_underlying(CollectorKind::Copying)].factory;

/// The stress collector: it collects at every safepoint, moving every object, and poisons from-space.
Harness::CollectorFactory const stress = isoline::garbagecollection::testing::makeStressCollector;

/// The value type (ref null @p heap) of an abstract heap.
ValueType nullableRef(binary::AbstractHeapType heap)
{
    return ValueType { .kind = binary::ValueKind::Ref,
                       .nullable = binary::Nullable::Yes,
                       .heap = { .kind = heap } };
}

/// An i32 value.
Value i32(int32_t value)
{
    return I32 { static_cast<uint32_t>(value) };
}

/// A vector of @p count bytes @p value, its length first: a segment's items.
Bytes vectorOf(uint32_t count, uint8_t value)
{
    auto bytes = isoline::binary::testing::encodeU32(count);
    bytes.insert(bytes.end(), count, value);
    return bytes;
}

/// A loop of @p iterations over i32 local @p counter, from 0: `loop body (counter += 1) br_if (counter < n)`.
Bytes loopOf(uint32_t counter, int32_t iterations, Bytes const& body)
{
    return code({ { 0x03, 0x40 },
                  body,
                  localGet(counter),
                  i32Const(1),
                  { 0x6A, 0x22, static_cast<uint8_t>(counter) },
                  i32Const(iterations),
                  { 0x49, 0x0D, 0x00, 0x0B } });
}

/// The i32 field at @p offset of the object @p reference refers to in @p store's heap.
uint32_t fieldOf(isoline::runtime::Store const& store, Ref const& reference, uint32_t offset)
{
    REQUIRE(store.objectTypeAt(reference.address).has_value());
    auto field = uint32_t { 0 };
    std::memcpy(&field, store.heap().at(reference.address) + offset, sizeof(field));
    return field;
}

/// A heap memory that never gives a region back to the host while it lives: a region released is filled with
/// 0xDE bytes instead, so that an engine reading a moved object through a stale heap base reads the poison,
/// a defined value, and fails a test rather than reading freed memory.
class PoisoningHeapMemory final: public isoline::garbagecollection::IHeapMemory
{
  public:
    [[nodiscard]] std::expected<std::span<std::byte>, isoline::garbagecollection::AllocationFailure> reserve(
        uint64_t bytes) override
    {
        auto& region = _regions.emplace_back(std::make_unique<std::vector<std::byte>>(bytes));
        return std::span { *region };
    }

    void release(std::span<std::byte> region) noexcept override
    {
        std::ranges::fill(region, std::byte { 0xDE });
        ++_released;
    }

    /// The regions released so far.
    [[nodiscard]] uint64_t released() const noexcept { return _released; }

  private:
    std::vector<std::unique_ptr<std::vector<std::byte>>> _regions;
    uint64_t _released = 0;
};

/// (struct (field (mut i32))), as a type entry.
Bytes structOfI32()
{
    return { 0x5F, 0x01, 0x7F, 0x01 };
}

} // namespace

TEST_CASE("InterpreterGc.heapBaseReloadedAfterGrowth")
{
    // Review Focus 2: a struct allocated first, then 12'000 more of 16 bytes each, which move the heap's
    // active half to a larger region twice (64 KiB, 128 KiB, 256 KiB) before the collection trigger's 1 MiB:
    // after each allocation the first struct's field is read through the heap base. A base kept from before a
    // growth reads the old region, which the heap memory poisons when it is given back.
    constexpr auto Iterations = 12'000;
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto module = ModuleBuilder {};
    module.typeEntry(structOfI32());                                    // type 0
    module.type(FuncType { .params = {}, .results = { binary::I32 } }); // type 1
    // A global's struct, so that the heap has its first region before the function runs.
    module.global(binary::GlobalType { .type = binary::concreteRef(0, binary::Nullable::Yes),
                                       .mutability = binary::Mutability::Const },
                  code({ i32Const(1), gc(0x00, { 0x00 }) }));
    module.function(1,
                    { binary::concreteRef(0, binary::Nullable::Yes), binary::I32, binary::I32 },
                    code({ i32Const(42),
                           gc(0x00, { 0x00 }),
                           localSet(0),
                           loopOf(1,
                                  Iterations,
                                  code({ gc(0x01, { 0x00 }),
                                         { 0x1A },
                                         localGet(0),
                                         gc(0x02, { 0x00, 0x00 }),
                                         localGet(2),
                                         { 0x6A },
                                         localSet(2) })),
                           localGet(2) }));
    auto memory = PoisoningHeapMemory {};
    auto harness = Harness { module, engine, copying, memory };
    CHECK(harness.result(0) == i32(42 * Iterations));
    CHECK(memory.released() >= 2);
    CHECK(harness.store().completedCollections() == 0);
}

TEST_CASE("InterpreterGc.rootsWrittenBackAfterMove")
{
    // D18: a struct held in a local while 100 more are allocated under the stress collector, which moves
    // every object at every allocation and poisons from-space: the frame's slots are the roots, rewritten in
    // place, so the local reads the struct where it is now, and the reference the function returns is an
    // object of the active half whose field is 7.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto module = ModuleBuilder {};
    module.typeEntry(structOfI32()); // type 0
    module.type(FuncType { .params = {},
                           .results = { binary::I32, binary::concreteRef(0, binary::Nullable::Yes) } }); // 1
    module.function(1,
                    { binary::concreteRef(0, binary::Nullable::Yes), binary::I32 },
                    code({ i32Const(7),
                           gc(0x00, { 0x00 }),
                           localSet(0),
                           loopOf(1, 100, code({ gc(0x01, { 0x00 }), { 0x1A } })),
                           localGet(0),
                           gc(0x02, { 0x00, 0x00 }),
                           localGet(0) }));
    auto harness = Harness { module, engine, stress };
    auto const results = harness.outcome(0);
    REQUIRE(results.has_value());
    REQUIRE(results->size() == 2);
    CHECK(results->at(0) == i32(7));
    auto const object = std::get<Ref>(results->at(1));
    CHECK(object.kind == RefKind::Struct);
    CHECK(fieldOf(harness.store(), object, isoline::garbagecollection::ObjectHeaderBytes) == 7);
    CHECK(harness.store().completedCollections() >= 101);
}

TEST_CASE("InterpreterGc.localOperandAliasesItsSlot")
{
    // Review Focus 1b: struct.new $pair (local.get $x) (local.get $x) under the stress collector: the box $x
    // holds is reached from the local's slot and from both operands, which lowering homes as copies of it
    // into the site's own slots (no operand node reads a traced reference from a local). A collection at the
    // allocation forwards the box once and rewrites every cell that holds it: the pair's fields are the
    // local's box, ref.eq to it and to each other, and read 5.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x01, 0x7F, 0x00 });                         // type 0: $box
    module.typeEntry({ 0x5F, 0x02, 0x63, 0x00, 0x00, 0x63, 0x00, 0x00 }); // type 1: $pair of (ref null $box)
    module.type(FuncType { .params = {}, .results = { binary::I32 } });   // type 2
    auto const pairField = [](uint8_t field) {
        return code({ localGet(1), gc(0x02, { 0x01, field }) });
    };
    module.function(
        2,
        { binary::concreteRef(0, binary::Nullable::Yes), binary::concreteRef(1, binary::Nullable::Yes) },
        code({ i32Const(5),
               gc(0x00, { 0x00 }),
               localSet(0),
               localGet(0),
               localGet(0),
               gc(0x00, { 0x01 }),
               localSet(1),
               pairField(0),
               pairField(1),
               { 0xD3 },
               pairField(0),
               localGet(0),
               { 0xD3, 0x6A },
               pairField(1),
               gc(0x02, { 0x00, 0x00 }),
               { 0x6A } }));
    auto harness = Harness { module, engine, stress };
    CHECK(harness.result(0) == i32(7));
    if (!engine.dispatch || engine.debugCode == DebugCode::Emitted)
        return;
    // The pair's allocation, the second site: its two operands are Slot nodes, the local's box copied there.
    auto const& function = harness.code()->functions().front();
    REQUIRE(function.sites.size() == 2);
    auto nodes = std::vector<OperandNodeKind> {};
    for (auto node = function.sites[1].operands; node != isoline::interpreter::NoNode;
         node = function.operands[node].parent)
        nodes.push_back(function.operands[node].kind);
    CHECK(nodes == std::vector { OperandNodeKind::Slot, OperandNodeKind::Slot });
}

TEST_CASE("InterpreterGc.noReferenceInScratchAcrossSafepoint")
{
    // Review Focus 1: every allocating row, with a box held as an operand below it and, where the row keeps
    // reference operands across its allocation, the box among them too, under the stress collector. No
    // reference lies in a slot the site does not name: every operand node the site holds is a Slot node (none
    // reads a local), as many reference ones as there are references on the stack, and the boxes the function
    // returns afterwards, the one below and the one taken back out of the new object, are where the
    // collections moved them (their field reads 9).
    struct AllocationCase
    {
        std::string_view name;
        Bytes allocation;    ///< Over the box below, leaving it and one anyref on the stack.
        uint32_t references; ///< The reference operands the site holds: the box below and its own.
    };
    auto const cases = std::to_array<AllocationCase>({
        { .name = "struct.new",
          .allocation = code({ localGet(0), gc(0x00, { 0x00 }), gc(0x02, { 0x00, 0x00 }) }),
          .references = 2 },
        { .name = "struct.new_default",
          .allocation = code({ gc(0x01, { 0x02 }), { 0x1A }, localGet(0) }),
          .references = 1 },
        { .name = "array.new",
          .allocation =
              code({ localGet(0), i32Const(3), gc(0x06, { 0x01 }), i32Const(2), gc(0x0B, { 0x01 }) }),
          .references = 2 },
        { .name = "array.new_default",
          .allocation = code({ i32Const(3), gc(0x07, { 0x01 }), { 0x1A }, localGet(0) }),
          .references = 1 },
        { .name = "array.new_fixed",
          .allocation =
              code({ localGet(0), localGet(0), gc(0x08, { 0x01, 0x02 }), i32Const(1), gc(0x0B, { 0x01 }) }),
          .references = 3 },
        { .name = "array.new_data",
          .allocation = code({ i32Const(0), i32Const(2), gc(0x09, { 0x03, 0x00 }), { 0x1A }, localGet(0) }),
          .references = 1 },
        { .name = "array.new_elem",
          .allocation = code({ i32Const(0), i32Const(1), gc(0x0A, { 0x04, 0x00 }), { 0x1A }, localGet(0) }),
          .references = 1 },
    });
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x01, 0x6E, 0x00 }); // type 0: (struct (field anyref))
    module.typeEntry({ 0x5E, 0x6E, 0x01 });       // type 1: (array (mut anyref))
    module.typeEntry({ 0x5F, 0x01, 0x7F, 0x00 }); // type 2: $box, (struct (field i32))
    module.typeEntry({ 0x5E, 0x78, 0x01 });       // type 3: (array (mut i8))
    module.typeEntry({ 0x5E, 0x70, 0x00 });       // type 4: (array funcref)
    auto const anyRef = nullableRef(binary::AbstractHeapType::Any);
    module.type(FuncType { .params = {}, .results = { anyRef, anyRef } }); // type 5
    module.dataCount(1);
    module.data({ 0x01, 0x02, 0x01, 0x02 });    // passive, two bytes
    module.element({ 0x01, 0x00, 0x01, 0x00 }); // passive funcref: function 0
    // Each function: a box of 9 in local 0, below the allocation.
    for (auto const& row: cases)
        module.function(5,
                        { anyRef },
                        code({ i32Const(9), gc(0x00, { 0x02 }), localSet(0), localGet(0), row.allocation }));
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine, stress };
    for (auto const [index, row]: core::views::enumerate(cases))
    {
        INFO(row.name);
        auto const results = harness.outcome(static_cast<uint32_t>(index));
        REQUIRE(results.has_value());
        for (auto const& result: *results)
            CHECK(
                fieldOf(harness.store(), std::get<Ref>(result), isoline::garbagecollection::ObjectHeaderBytes)
                == 9);
        if (!engine.dispatch || engine.debugCode == DebugCode::Emitted)
            continue;
        auto const& function = harness.code()->functions()[index];
        // The box's allocation, then the row's.
        REQUIRE(function.sites.size() == 2);
        auto references = uint32_t { 0 };
        for (auto node = function.sites[1].operands; node != isoline::interpreter::NoNode;
             node = function.operands[node].parent)
        {
            auto const& operand = function.operands[node];
            CHECK(operand.kind != OperandNodeKind::Local);
            if (operand.kind == OperandNodeKind::Slot
                && static_cast<binary::ValueKind>(operand.typeOrSignature) == binary::ValueKind::Ref)
                ++references;
        }
        CHECK(references == row.references);
    }
}

TEST_CASE("InterpreterGc.arrayCopyPollsPerGranule")
{
    // D5, as ReferenceGc.arrayFillPollsPerGranule: a bulk array operation polls at BulkGranule before every
    // BulkPollBytes bytes of its elements, array.new and array.new_default only when they take more than one
    // granule, array.copy down and up alike; every engine polls as often as the reference.
    constexpr auto Granule = uint32_t { 65'536 };
    constexpr auto Length = (2 * Granule) + 1;    // three granules
    constexpr auto Elements = uint32_t { 8'193 }; // two granules of references
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5E, 0x78, 0x01 });                             // type 0: (array (mut i8))
    module.typeEntry({ 0x5E, 0x70, 0x01 });                             // type 1: (array (mut funcref))
    module.type(FuncType { .params = { binary::I32 }, .results = {} }); // type 2
    module.dataCount(1);
    module.data(code({ { 0x01 }, vectorOf(Length, 0x2A) }));            // passive
    module.element(code({ { 0x01, 0x00 }, vectorOf(Elements, 0x00) })); // passive funcref, function 0 each
    auto const arrayLocal = binary::concreteRef(0, binary::Nullable::Yes);
    module.function(2, {}, code({ localGet(0), gc(0x07, { 0x00 }), { 0x1A } }));
    module.function(2, {}, code({ i32Const(3), localGet(0), gc(0x06, { 0x00 }), { 0x1A } }));
    module.function(2,
                    { arrayLocal },
                    code({ localGet(0),
                           gc(0x07, { 0x00 }),
                           localSet(1),
                           localGet(1),
                           i32Const(0),
                           i32Const(1),
                           localGet(0),
                           gc(0x10, { 0x00 }) }));
    for (auto const& [destination, source]: { std::pair { 2, 0 }, std::pair { 0, 2 } })
        module.function(2,
                        { arrayLocal },
                        code({ localGet(0),
                               i32Const(2),
                               { 0x6A },
                               gc(0x07, { 0x00 }),
                               localSet(1),
                               localGet(1),
                               i32Const(destination),
                               localGet(1),
                               i32Const(source),
                               localGet(0),
                               gc(0x11, { 0x00, 0x00 }) }));
    module.function(
        2,
        {},
        code({ i32Const(0), i32Const(static_cast<int32_t>(Length)), gc(0x09, { 0x00, 0x00 }), { 0x1A } }));
    module.function(2,
                    { binary::concreteRef(1, binary::Nullable::Yes) },
                    code({ i32Const(static_cast<int32_t>(Elements)),
                           gc(0x07, { 0x01 }),
                           localSet(1),
                           localGet(1),
                           i32Const(0),
                           i32Const(0),
                           i32Const(static_cast<int32_t>(Elements)),
                           gc(0x13, { 0x01, 0x00 }) }));
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto counter = PollCounter {};
    auto harness = Harness { module, engine, isoline::runtime::StoreLimits {}, &counter };
    auto const granulePolls = [&](uint32_t function, uint32_t length) {
        auto const before = counter.count(PollSite::BulkGranule);
        REQUIRE(harness.outcome(function, { i32(static_cast<int32_t>(length)) }).has_value());
        return counter.count(PollSite::BulkGranule) - before;
    };
    CHECK(granulePolls(0, Length) == 3);
    CHECK(granulePolls(0, Granule) == 0);
    CHECK(granulePolls(1, Length) == 3);
    CHECK(granulePolls(1, 10) == 0);
    CHECK(granulePolls(2, Length) == 3 + 3);
    CHECK(granulePolls(2, 10) == 0 + 1);
    CHECK(granulePolls(2, 0) == 0);
    CHECK(granulePolls(3, Length) == 3 + 3);
    CHECK(granulePolls(4, Length) == 3 + 3);
    CHECK(granulePolls(5, 0) == 3);
    CHECK(granulePolls(6, 0) == 2 + 2);
}

TEST_CASE("InterpreterGc.bulkElementsOfEveryWidth")
{
    // array.new, array.fill and array.copy, up and down within one array, leave every element of every
    // numeric width as the reference does, element by element: the fills at the element's width and the
    // copies as one memmove a granule (D5).
    struct Width
    {
        uint8_t storage;  ///< The element's storage type.
        ValueType result; ///< What array.get reads it as.
        uint8_t get;      ///< array.get, or array.get_u for a packed one.
        uint64_t mask;    ///< The bits an element keeps.
    };
    auto const width =
        GENERATE(Width { .storage = 0x78, .result = binary::I32, .get = 0x0D, .mask = 0xFF },
                 Width { .storage = 0x77, .result = binary::I32, .get = 0x0D, .mask = 0xFFFF },
                 Width { .storage = 0x7F, .result = binary::I32, .get = 0x0B, .mask = 0xFFFF'FFFF },
                 Width { .storage = 0x7E,
                         .result = ValueType { .kind = binary::ValueKind::I64 },
                         .get = 0x0B,
                         .mask = ~uint64_t { 0 } });
    auto const wide = width.storage == 0x7E;
    auto const constant = [wide](uint64_t value) {
        return wide ? isoline::binary::testing::i64Const(static_cast<int64_t>(value))
                    : i32Const(static_cast<int32_t>(value));
    };
    constexpr auto Values =
        std::array<uint64_t, 3> { 0x1122'3344'5566'7788, 0x99AA'BBCC'DDEE'FF01, 0x0203'0405'0607'0809 };
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5E, width.storage, 0x01 }); // type 0: (array (mut T))
    module.type(FuncType { .params = { binary::I32 }, .results = { width.result } }); // type 1
    module.function(1,
                    { binary::concreteRef(0, binary::Nullable::Yes) },
                    code({ constant(Values[0]),
                           i32Const(8),
                           gc(0x06, { 0x00 }), // array.new: V0 x 8
                           localSet(1),
                           localGet(1),
                           i32Const(2),
                           constant(Values[1]),
                           i32Const(3),
                           gc(0x10, { 0x00 }), // array.fill: elements 2, 3, 4 V1
                           localGet(1),
                           i32Const(0),
                           constant(Values[2]),
                           gc(0x0E, { 0x00 }), // array.set: element 0 V2
                           localGet(1),
                           i32Const(1),
                           localGet(1),
                           i32Const(0),
                           i32Const(5),
                           gc(0x11, { 0x00, 0x00 }), // array.copy up: elements 1..5 from 0..4
                           localGet(1),
                           i32Const(0),
                           localGet(1),
                           i32Const(3),
                           i32Const(4),
                           gc(0x11, { 0x00, 0x00 }), // array.copy down: elements 0..3 from 3..6
                           localGet(1),
                           localGet(0),
                           gc(width.get, { 0x00 }) }));
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine };
    // [V2 V0 V1 V1 V1 V0 V0 V0] after the set, [V2 V2 V0 V1 V1 V1 V0 V0] after the copy up.
    constexpr auto Expected = std::array<std::size_t, 8> { 1, 1, 1, 0, 1, 1, 0, 0 };
    for (auto const [index, value]: core::views::enumerate(Expected))
    {
        INFO("element " << index);
        auto const bits = Values.at(value) & width.mask;
        auto const expected =
            wide ? Value { isoline::runtime::I64 { bits } } : Value { I32 { static_cast<uint32_t>(bits) } };
        CHECK(harness.result(0, { i32(static_cast<int32_t>(index)) }) == expected);
    }
}

TEST_CASE("InterpreterGc.arrayCopyAcrossGranules")
{
    // An overlapping array.copy of more than one granule, up by one element and back down, moves every
    // element across the granules' edges as the reference does element by element: up from the last granule
    // down, down from the first up (D5).
    constexpr auto Granule = int32_t { 65'536 };
    constexpr auto Length = (2 * Granule) + 2;
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5E, 0x78, 0x01 }); // type 0: (array (mut i8))
    module.type(FuncType { .params = { binary::I32 }, .results = { binary::I32 } }); // type 1
    auto const made = code({ i32Const(Length),
                             gc(0x07, { 0x00 }),
                             localSet(1),
                             localGet(1),
                             i32Const(Granule - 1),
                             i32Const(7),
                             gc(0x0E, { 0x00 }), // the last element of the first granule
                             localGet(1),
                             i32Const((2 * Granule) - 1),
                             i32Const(9),
                             gc(0x0E, { 0x00 }) }); // the last element of the second granule
    auto const up = code({ localGet(1),
                           i32Const(1),
                           localGet(1),
                           i32Const(0),
                           i32Const(Length - 1),
                           gc(0x11, { 0x00, 0x00 }) });
    auto const down = code({ localGet(1),
                             i32Const(0),
                             localGet(1),
                             i32Const(1),
                             i32Const(Length - 1),
                             gc(0x11, { 0x00, 0x00 }) });
    auto const read = code({ localGet(1), localGet(0), gc(0x0D, { 0x00 }) });
    auto const arrayLocal = binary::concreteRef(0, binary::Nullable::Yes);
    module.function(1, { arrayLocal }, code({ made, up, read }));
    module.function(1, { arrayLocal }, code({ made, up, down, read }));
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine };
    auto const at = [&](uint32_t function, int32_t index) {
        return harness.result(function, { i32(index) });
    };
    CHECK(at(0, Granule - 1) == i32(0));
    CHECK(at(0, Granule) == i32(7));
    CHECK(at(0, 2 * Granule) == i32(9));
    CHECK(at(0, Length - 1) == i32(0));
    CHECK(at(1, Granule - 1) == i32(7));
    CHECK(at(1, Granule) == i32(0));
    CHECK(at(1, (2 * Granule) - 1) == i32(9));
    CHECK(at(1, 2 * Granule) == i32(0));
}

TEST_CASE("InterpreterGc.packedFields")
{
    // Review Focus 5: an i8 field and an i16 field of a struct, and an i8 element, written 0x8080: the _s
    // reads sign-extend what the field keeps (-128, -32640), the _u reads zero-extend it (128, 32896); and an
    // array of the packed elements copied down and filled reads back alike.
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x02, 0x78, 0x01, 0x77, 0x01 }); // type 0: (struct (mut i8) (mut i16))
    module.typeEntry({ 0x5E, 0x77, 0x01 });                   // type 1: (array (mut i16))
    module.type(
        FuncType { .params = { binary::I32 }, .results = std::vector<ValueType>(8, binary::I32) }); // 2
    module.function(
        2,
        { binary::concreteRef(0, binary::Nullable::Yes), binary::concreteRef(1, binary::Nullable::Yes) },
        code({ localGet(0),
               localGet(0),
               gc(0x00, { 0x00 }),
               localSet(1),
               localGet(1),
               gc(0x03, { 0x00, 0x00 }),
               localGet(1),
               gc(0x04, { 0x00, 0x00 }),
               localGet(1),
               gc(0x03, { 0x00, 0x01 }),
               localGet(1),
               gc(0x04, { 0x00, 0x01 }),
               // An i16 array of 3, element 1 set, copied down to 0, then element 2 filled.
               i32Const(3),
               gc(0x07, { 0x01 }),
               localSet(2),
               localGet(2),
               i32Const(1),
               localGet(0),
               gc(0x0E, { 0x01 }),
               localGet(2),
               i32Const(0),
               localGet(2),
               i32Const(1),
               i32Const(1),
               gc(0x11, { 0x01, 0x01 }),
               localGet(2),
               i32Const(2),
               localGet(0),
               i32Const(1),
               gc(0x10, { 0x01 }),
               localGet(2),
               i32Const(0),
               gc(0x0C, { 0x01 }),
               localGet(2),
               i32Const(0),
               gc(0x0D, { 0x01 }),
               localGet(2),
               i32Const(2),
               gc(0x0C, { 0x01 }),
               localGet(2),
               gc(0x0F) }));
    auto harness = Harness { module, engine };
    auto const results = harness.outcome(0, { i32(0x8080) });
    REQUIRE(results.has_value());
    CHECK(*results
          == std::vector<Value> {
              i32(-128), i32(128), i32(-32640), i32(32896), i32(-32640), i32(32896), i32(-32640), i32(3) });
}

TEST_CASE("InterpreterGc.arrayBoundsTrap")
{
    // Every GC trap of Task 15's operations, on every engine alike: an index or a range past the array, a
    // null array, struct or i31, a data segment's range and an element segment's.
    struct TrapCase
    {
        std::string_view name;
        Bytes body; ///< Of a function of no params and results.
        TrapCode trap;
    };
    auto const newArray = code({ i32Const(2), gc(0x07, { 0x01 }) }); // (array (mut i32)) of 2
    auto const cases = std::to_array<TrapCase>({
        { .name = "array.get past the end",
          .body = code({ newArray, i32Const(2), gc(0x0B, { 0x01 }), { 0x1A } }),
          .trap = TrapCode::ArrayOutOfBounds },
        { .name = "array.set past the end",
          .body = code({ newArray, i32Const(2), i32Const(1), gc(0x0E, { 0x01 }) }),
          .trap = TrapCode::ArrayOutOfBounds },
        { .name = "array.fill past the end",
          .body = code({ newArray, i32Const(1), i32Const(0), i32Const(2), gc(0x10, { 0x01 }) }),
          .trap = TrapCode::ArrayOutOfBounds },
        { .name = "array.copy past the destination",
          .body =
              code({ newArray, i32Const(1), newArray, i32Const(0), i32Const(2), gc(0x11, { 0x01, 0x01 }) }),
          .trap = TrapCode::ArrayOutOfBounds },
        { .name = "array.copy past the source",
          .body =
              code({ newArray, i32Const(0), newArray, i32Const(1), i32Const(2), gc(0x11, { 0x01, 0x01 }) }),
          .trap = TrapCode::ArrayOutOfBounds },
        { .name = "array.init_data past the array",
          .body = code({ newArray, i32Const(1), i32Const(0), i32Const(2), gc(0x12, { 0x01, 0x00 }) }),
          .trap = TrapCode::ArrayOutOfBounds },
        { .name = "array.init_data past the segment",
          .body = code({ newArray, i32Const(0), i32Const(4), i32Const(2), gc(0x12, { 0x01, 0x00 }) }),
          .trap = TrapCode::OutOfBoundsMemoryAccess },
        { .name = "array.len of null",
          .body = code({ { 0xD0, 0x01 }, gc(0x0F), { 0x1A } }),
          .trap = TrapCode::NullArrayReference },
        { .name = "array.copy from null",
          .body = code(
              { newArray, i32Const(0), { 0xD0, 0x01 }, i32Const(0), i32Const(0), gc(0x11, { 0x01, 0x01 }) }),
          .trap = TrapCode::NullArrayReference },
        { .name = "struct.get_s of null",
          .body = code({ { 0xD0, 0x00 }, gc(0x03, { 0x00, 0x00 }), { 0x1A } }),
          .trap = TrapCode::NullStructReference },
        { .name = "struct.set of null",
          .body = code({ { 0xD0, 0x00 }, i32Const(1), gc(0x05, { 0x00, 0x00 }) }),
          .trap = TrapCode::NullStructReference },
        { .name = "i31.get_u of null",
          .body = code({ { 0xD0, 0x6C }, gc(0x1E), { 0x1A } }),
          .trap = TrapCode::NullI31Reference },
        { .name = "array.new_data past the segment",
          .body = code({ i32Const(0), i32Const(3), gc(0x09, { 0x01, 0x00 }), { 0x1A } }),
          .trap = TrapCode::OutOfBoundsMemoryAccess },
        { .name = "array.new_elem past the segment",
          .body = code({ i32Const(1), i32Const(1), gc(0x0A, { 0x02, 0x00 }), { 0x1A } }),
          .trap = TrapCode::OutOfBoundsTableAccess },
        { .name = "array.init_elem past the segment",
          .body = code({ i32Const(1),
                         gc(0x07, { 0x02 }),
                         i32Const(0),
                         i32Const(1),
                         i32Const(1),
                         gc(0x13, { 0x02, 0x00 }) }),
          .trap = TrapCode::OutOfBoundsTableAccess },
    });
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x01, 0x78, 0x01 }); // type 0: (struct (mut i8))
    module.typeEntry({ 0x5E, 0x7F, 0x01 });       // type 1: (array (mut i32))
    module.typeEntry({ 0x5E, 0x70, 0x01 });       // type 2: (array (mut funcref))
    module.type(FuncType {});                     // type 3
    module.dataCount(1);
    module.data({ 0x01, 0x08, 1, 2, 3, 4, 5, 6, 7, 8 }); // passive, 8 bytes: two i32s
    module.element({ 0x01, 0x00, 0x01, 0x00 });          // passive funcref: one item
    for (auto const& row: cases)
        module.function(3, {}, row.body);
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine };
    for (auto const [index, row]: core::views::enumerate(cases))
    {
        INFO(row.name);
        CHECK(harness.trap(static_cast<uint32_t>(index)) == row.trap);
    }
}

// --- Casts, branches on casts, conversions and call_indirect subtyping (P20 Task 16)
// ---------------------------

namespace
{

/// The externref a host passes the cast cases: a host object, which any.convert_extern internalizes.
Ref const hostObject =
    Ref { .kind = RefKind::Extern, .heap = { .kind = binary::AbstractHeapType::Extern }, .address = 7 };

/// The cast cases' types: 0 $s, (sub (struct (mut i32))); 1, (array (mut i8)); 2, the functions' (func (param
/// externref) (result i32)); 3 $t, (sub $s (struct (mut i32) (mut i32))).
ModuleBuilder castTypes()
{
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x50, 0x00, 0x5F, 0x01, 0x7F, 0x01 });
    module.typeEntry({ 0x5E, 0x78, 0x01 });
    module.type(
        FuncType { .params = { nullableRef(binary::AbstractHeapType::Extern) }, .results = { binary::I32 } });
    module.typeEntry({ 0x50, 0x01, 0x00, 0x5F, 0x02, 0x7F, 0x01, 0x7F, 0x01 });
    return module;
}

/// A cast case's function: what it returns, unless it traps.
struct CastCase
{
    std::string name;
    int32_t result = 0;
    std::optional<TrapCode> trap;
};

/// Adds the four cast functions of @p operand to the heap type @p heap, @p nullable, to @p module, and their
/// cases to @p cases: ref.test, ref.cast (then drop, i32.const 1), and br_on_cast and br_on_cast_fail from an
/// anyref block (1 where it branched).
/// @param holds Whether the operand is of the target type.
void addCastCases(ModuleBuilder& module,
                  std::vector<CastCase>& cases,
                  std::string const& name,
                  Bytes const& operand,
                  uint8_t heap,
                  binary::Nullable nullable,
                  bool holds)
{
    auto const nullableBit = static_cast<uint8_t>(nullable == binary::Nullable::Yes ? 1 : 0);
    module.function(2, {}, code({ operand, gc(0x14 + nullableBit, { heap }) }));
    cases.push_back({ .name = "ref.test " + name, .result = holds ? 1 : 0, .trap = std::nullopt });
    module.function(2, {}, code({ operand, gc(0x16 + nullableBit, { heap }), { 0x1A }, i32Const(1) }));
    cases.push_back({ .name = "ref.cast " + name,
                      .result = 1,
                      .trap = holds ? std::nullopt : std::optional { TrapCode::CastFailure } });
    // block (result anyref) operand br_on_cast(_fail) 0 anyref target drop i32.const 0 return end drop
    // i32.const 1: 1 where it branched.
    for (auto const instruction: { uint8_t { 0x18 }, uint8_t { 0x19 } })
    {
        module.function(
            2,
            {},
            code({ { 0x02, 0x6E },
                   operand,
                   gc(instruction, { static_cast<uint8_t>(1U | (nullableBit << 1U)), 0x00, 0x6E, heap }),
                   { 0x1A },
                   i32Const(0),
                   { 0x0F, 0x0B, 0x1A },
                   i32Const(1) }));
        auto const branches = instruction == 0x18 ? holds : !holds;
        cases.push_back({ .name = (instruction == 0x18 ? "br_on_cast " : "br_on_cast_fail ") + name,
                          .result = branches ? 1 : 0,
                          .trap = std::nullopt });
    }
}

} // namespace

TEST_CASE("InterpreterGc.castTableRowsExecuted")
{
    // D11: every reference kind against every heap of the any hierarchy, the abstract heaps between any and
    // none deciding by CastTable's rows, a defined type by the object's type and its display, nullable and
    // not, by ref.test, ref.cast (a mismatch traps CastFailure), br_on_cast and br_on_cast_fail: on every
    // dispatch as on the reference interpreter, the oracle.
    struct Operand
    {
        std::string_view name;
        Bytes code;
        RefKind kind;
        std::optional<uint32_t> type; ///< A GC object's defined type.
    };
    auto const operands = std::to_array<Operand>({
        { .name = "struct $s",
          .code = code({ i32Const(5), gc(0x00, { 0x00 }) }),
          .kind = RefKind::Struct,
          .type = 0 },
        { .name = "struct $t",
          .code = code({ i32Const(5), i32Const(6), gc(0x00, { 0x03 }) }),
          .kind = RefKind::Struct,
          .type = 3 },
        { .name = "array",
          .code = code({ i32Const(2), gc(0x07, { 0x01 }) }),
          .kind = RefKind::Array,
          .type = 1 },
        { .name = "i31",
          .code = code({ i32Const(5), gc(0x1C) }),
          .kind = RefKind::I31,
          .type = std::nullopt },
        { .name = "internalized host object",
          .code = code({ localGet(0), gc(0x1A) }),
          .kind = RefKind::Extern,
          .type = std::nullopt },
        { .name = "null", .code = { 0xD0, 0x71 }, .kind = RefKind::Null, .type = std::nullopt },
    });
    struct Target
    {
        std::string_view name;
        uint8_t heap;                      ///< Its heap type's byte.
        binary::AbstractHeapType abstract; ///< Its heap; Concrete for a defined type.
        uint32_t type = 0;                 ///< A defined type's index.
    };
    using binary::AbstractHeapType;
    auto const targets = std::to_array<Target>({
        { .name = "any", .heap = 0x6E, .abstract = AbstractHeapType::Any },
        { .name = "eq", .heap = 0x6D, .abstract = AbstractHeapType::Eq },
        { .name = "struct", .heap = 0x6B, .abstract = AbstractHeapType::Struct },
        { .name = "array", .heap = 0x6A, .abstract = AbstractHeapType::Array },
        { .name = "i31", .heap = 0x6C, .abstract = AbstractHeapType::I31 },
        { .name = "none", .heap = 0x71, .abstract = AbstractHeapType::None },
        { .name = "$s", .heap = 0x00, .abstract = AbstractHeapType::Concrete, .type = 0 },
        { .name = "$t", .heap = 0x03, .abstract = AbstractHeapType::Concrete, .type = 3 },
    });
    auto const matches = [](Operand const& operand, Target const& target, binary::Nullable nullable) {
        if (operand.kind == RefKind::Null)
            return nullable == binary::Nullable::Yes;
        switch (target.abstract)
        {
            case AbstractHeapType::Any: return true;
            case AbstractHeapType::None: return false;
            case AbstractHeapType::Concrete:
                // $t is declared below $s.
                return operand.type == target.type || (operand.type == 3U && target.type == 0);
            default:
                return std::ranges::any_of(isoline::runtime::CastTable,
                                           [&](isoline::runtime::CastRow const& row) {
                                               return row.heap == target.abstract && row.kind == operand.kind;
                                           });
        }
    };
    auto cases = std::vector<CastCase> {};
    auto module = castTypes();
    for (auto const& operand: operands)
        for (auto const& target: targets)
            for (auto const nullable: { binary::Nullable::No, binary::Nullable::Yes })
                addCastCases(module,
                             cases,
                             std::string { operand.name } + " to "
                                 + (nullable == binary::Nullable::Yes ? "null " : "")
                                 + std::string { target.name },
                             operand.code,
                             target.heap,
                             nullable,
                             matches(operand, target, nullable));
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine, copying };
    for (auto const [index, entry]: core::views::enumerate(cases))
    {
        INFO(entry.name);
        auto const function = static_cast<uint32_t>(index);
        if (entry.trap)
            CHECK(harness.trap(function, { hostObject }) == *entry.trap);
        else
            CHECK(harness.result(function, { hostObject }) == i32(entry.result));
    }
}

TEST_CASE("InterpreterGc.brOnCastFailKeepsOperand")
{
    // br_on_cast_fail, and br_on_cast, keep their operand: to a block label, the branch carries it with the
    // value below it, moved down to the label's slots past a value the block left under them; to a loop
    // label, it polls and carries it into the loop's parameter, moved or in place. Falling through, the
    // operand stays, typed by the cast's other side. On every dispatch as on the reference interpreter.
    auto const anyRef = nullableRef(binary::AbstractHeapType::Any);
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x01, 0x7F, 0x00 });                               // 0: $s (struct i32)
    module.type(FuncType { .params = {}, .results = { binary::I32, anyRef } }); // 1
    module.type(FuncType { .params = {}, .results = { binary::I32 } });         // 2
    module.type(FuncType { .params = { anyRef }, .results = { anyRef } });      // 3
    auto const object = code({ i32Const(7), gc(0x00, { 0x00 }) });
    auto const i31 = code({ i32Const(5), gc(0x1C) });
    // block (type 1) i32.const 99 i32.const 40 operand <cast> 0 ... end: falling through, the struct's field
    // is added to 99 and 40 and returned (146); branching, the label's 40 and the i31's payload (45).
    auto const toBlock = [&](Bytes const& operand, Bytes const& cast, Bytes const& fallthrough) {
        return code({ { 0x02, 0x01 },
                      i32Const(99),
                      i32Const(40),
                      operand,
                      cast,
                      fallthrough,
                      gc(0x02, { 0x00, 0x00 }),
                      { 0x6A, 0x6A, 0x0F, 0x0B },
                      gc(0x16, { 0x6C }),
                      gc(0x1D),
                      { 0x6A } });
    };
    auto const failToStruct = gc(0x19, { 0x01, 0x00, 0x6E, 0x00 }); // br_on_cast_fail 0 anyref (ref $s)
    auto const castToI31 = gc(0x18, { 0x01, 0x00, 0x6E, 0x6C });    // br_on_cast 0 anyref (ref i31)
    auto const asStruct = gc(0x16, { 0x00 });                       // ref.cast (ref $s)
    module.function(2, {}, toBlock(object, failToStruct, {}));      // 0: falls through, 146
    module.function(2, {}, toBlock(i31, failToStruct, {}));         // 1: branches, 45
    module.function(2, {}, toBlock(object, castToI31, asStruct));   // 2: falls through, 146
    module.function(2, {}, toBlock(i31, castToI31, asStruct));      // 3: branches, 45
    // A loop (type 3) over local 0, the iterations, and local 1, an anyref: ref.null none, then in the loop
    // drop, [i32.const 0,] n += 1, if (n < 3) i31 else null (swapped for br_on_cast_fail), <cast> 0, where
    // the branch to the loop carries the reference to its parameter; falling through on the third iteration,
    // local.set 1 [drop] local.get 1; after the loop drop, local.get 0: 3.
    auto const loop = [&](uint8_t instruction, bool below) {
        auto const nullArm = Bytes { 0xD0, 0x71 };
        auto const& first = instruction == 0x18 ? i31 : nullArm;
        auto const& second = instruction == 0x18 ? nullArm : i31;
        return code({ { 0xD0, 0x71, 0x03, 0x03, 0x1A },
                      below ? i32Const(0) : Bytes {},
                      localGet(0),
                      i32Const(1),
                      { 0x6A, 0x22, 0x00 },
                      i32Const(3),
                      { 0x49, 0x04, 0x6E },
                      first,
                      { 0x05 },
                      second,
                      { 0x0B },
                      gc(instruction, { 0x01, 0x00, 0x6E, 0x6C }),
                      localSet(1),
                      below ? Bytes { 0x1A } : Bytes {},
                      localGet(1),
                      { 0x0B, 0x1A },
                      localGet(0) });
    };
    for (auto const instruction: { uint8_t { 0x18 }, uint8_t { 0x19 } })
        for (auto const below: { false, true })
            module.function(2, { binary::I32, anyRef }, loop(instruction, below)); // 4..7: 3
    // 8, 9: block (result anyref) i31 <cast> 0 drop ref.null none end ref.test (ref i31): the values in
    // place, the branch carries the i31 (1), where falling through would leave a null (0).
    for (auto const& cast: { castToI31, failToStruct })
        module.function(
            2, {}, code({ { 0x02, 0x6E }, i31, cast, { 0x1A, 0xD0, 0x71, 0x0B }, gc(0x14, { 0x6C }) }));
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine, copying };
    CHECK(harness.result(8) == i32(1));
    CHECK(harness.result(9) == i32(1));
    CHECK(harness.result(0) == i32(146));
    CHECK(harness.result(1) == i32(45));
    CHECK(harness.result(2) == i32(146));
    CHECK(harness.result(3) == i32(45));
    for (auto const function: { 4U, 5U, 6U, 7U })
    {
        INFO("loop " << function);
        CHECK(harness.result(function) == i32(3));
    }
    if (!engine.dispatch)
        return;
    // Every operation of CastBranchTable ran: to a block and to a loop, moving the values and not.
    auto operations = std::set<isoline::interpreter::OperationId> {};
    for (auto const& function: harness.code()->functions())
        operations.merge(isoline::interpreter::testing::operationsOf(function));
    for (auto const& row: isoline::interpreter::CastBranchTable)
        for (auto const operation: { row.branch, row.branchLoop, row.move, row.moveLoop })
        {
            INFO(isoline::interpreter::operationRow(operation).text);
            CHECK(operations.contains(operation));
        }
}

TEST_CASE("InterpreterGc.conversionsKeepTheReferent")
{
    // any.convert_extern and extern.convert_any rewrite the view only (D2): a host object internalized and
    // externalized again is the host's own reference, and a struct externalized and internalized again is the
    // same struct, castable to its type, its field read through it.
    auto const externRef = nullableRef(binary::AbstractHeapType::Extern);
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x01, 0x7F, 0x00 });                                // 0: $s (struct i32)
    module.type(FuncType { .params = { externRef }, .results = { externRef } }); // 1
    module.type(FuncType { .params = {}, .results = { binary::I32 } });          // 2
    module.function(1, {}, code({ localGet(0), gc(0x1A), gc(0x1B) }));
    module.function(2,
                    {},
                    code({ i32Const(11),
                           gc(0x00, { 0x00 }),
                           gc(0x1B),
                           gc(0x1A),
                           gc(0x16, { 0x00 }),
                           gc(0x02, { 0x00, 0x00 }) }));
    module.function(
        1, {}, code({ localGet(0), gc(0x1A), gc(0x15, { 0x6E }), { 0x1A }, { 0xD0, 0x6E }, gc(0x1B) }));
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine, copying };
    CHECK(harness.result(0, { hostObject }) == Value { hostObject });
    CHECK(harness.result(1) == i32(11));
    CHECK(harness.result(2, { hostObject })
          == Value { Ref { .kind = RefKind::Null, .heap = { .kind = binary::AbstractHeapType::NoExtern } } });
}

TEST_CASE("InterpreterGc.callIndirectSubtypeSlowPath")
{
    // Review Focus 3: call_indirect of a type calls a function of a type declared below it, which the TypeId
    // compare refuses and the display accepts (D11), and traps with IndirectCallTypeMismatch on a function of
    // a supertype; a function of the type itself takes the compare. On every dispatch as on the reference.
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x50, 0x00, 0x60, 0x00, 0x01, 0x7F });       // type 0: (sub (func (result i32)))
    module.typeEntry({ 0x50, 0x01, 0x00, 0x60, 0x00, 0x01, 0x7F }); // type 1: (sub 0 (func (result i32)))
    module.function(1, {}, i32Const(1));                            // 0, of the subtype
    module.function(0, {}, i32Const(2));                            // 1, of the supertype
    module.table(
        binary::TableType { .element = binary::FuncRef, .limits = { .min = 2, .max = std::nullopt } });
    module.element({ 0x00, 0x41, 0x00, 0x0B, 0x02, 0x00, 0x01 });
    module.function(0, {}, code({ i32Const(0), { 0x11, 0x00, 0x00 } })); // 2: the subtype's as type 0
    module.function(0, {}, code({ i32Const(1), { 0x11, 0x01, 0x00 } })); // 3: the supertype's as type 1
    module.function(0, {}, code({ i32Const(1), { 0x11, 0x00, 0x00 } })); // 4: the supertype's as itself
    module.function(1, {}, code({ i32Const(0), { 0x11, 0x01, 0x00 } })); // 5: the subtype's as itself
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine, copying };
    CHECK(harness.result(2) == i32(1));
    CHECK(harness.trap(3) == TrapCode::IndirectCallTypeMismatch);
    CHECK(harness.result(4) == i32(2));
    CHECK(harness.result(5) == i32(1));
}

TEST_CASE("InterpreterGc.finalTypeTakesEqualityPathOnly")
{
    // A final type has no subtype, so call_indirect of one is decided by the TypeId compare alone: a function
    // of an identical final type declared apart (one TypeId, iso-recursive equality) is called, 1000 times in
    // a loop, whose back edges every engine polls alike (a poll observer counts them); one of the same
    // signature but open (sub, not final) is another type and traps with IndirectCallTypeMismatch.
    auto module = ModuleBuilder {};
    module.type(FuncType { .params = {}, .results = { binary::I32 } }); // type 0: final
    module.type(FuncType { .params = {}, .results = { binary::I32 } }); // type 1: final, identical
    module.typeEntry({ 0x50, 0x00, 0x60, 0x00, 0x01, 0x7F });           // type 2: (sub (func (result i32)))
    module.function(1, {}, i32Const(1));                                // 0, of type 1
    module.function(2, {}, i32Const(2));                                // 1, of type 2
    module.table(
        binary::TableType { .element = binary::FuncRef, .limits = { .min = 2, .max = std::nullopt } });
    module.element({ 0x00, 0x41, 0x00, 0x0B, 0x02, 0x00, 0x01 });
    // 2: local 0 counts 1000 calls of element 0 as type 0, their results summed into local 1.
    module.function(
        0,
        { binary::I32, binary::I32 },
        code({ loopOf(
                   0, 1000, code({ i32Const(0), { 0x11, 0x00, 0x00 }, localGet(1), { 0x6A }, localSet(1) })),
               localGet(1) }));
    module.function(0, {}, code({ i32Const(1), { 0x11, 0x00, 0x00 } })); // 3: element 1 as type 0
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto polls = PollCounter {};
    auto harness =
        Harness { module, engine, copying, isoline::garbagecollection::hostHeapMemory(), {}, &polls };
    CHECK(harness.result(2) == i32(1000));
    CHECK(polls.count(PollSite::LoopBackEdge) == 999);
    CHECK(harness.trap(3) == TrapCode::IndirectCallTypeMismatch);
}

// --- What the operations pass on: a refused allocation, an interrupt among granules, v128 storage and the
// write barrier (the P20a gate's coverage)
// -------------------------------------------------------------------------------------------------------------

TEST_CASE("InterpreterGc.refusedAllocationTraps")
{
    // Every allocating operation traps with AllocationLimitExceeded where the GC heap cannot take its object,
    // on every engine alike: a heap of 64 bytes, both halves, holds no object these ask for (each past 32).
    auto const big = i32Const(64);
    auto const cases = std::to_array<std::pair<std::string_view, Bytes>>({
        { "struct.new",
          code({ i32Const(1),
                 i32Const(2),
                 i32Const(3),
                 i32Const(4),
                 i32Const(5),
                 i32Const(6),
                 i32Const(7),
                 i32Const(8),
                 i32Const(9),
                 gc(0x00, { 0x00 }),
                 { 0x1A } }) },
        { "struct.new_default", code({ gc(0x01, { 0x00 }), { 0x1A } }) },
        { "array.new", code({ i32Const(7), big, gc(0x06, { 0x01 }), { 0x1A } }) },
        { "array.new_default", code({ big, gc(0x07, { 0x01 }), { 0x1A } }) },
        { "array.new_fixed",
          code({ i32Const(1),
                 i32Const(2),
                 i32Const(3),
                 i32Const(4),
                 i32Const(5),
                 i32Const(6),
                 i32Const(7),
                 i32Const(8),
                 i32Const(9),
                 gc(0x08, { 0x01, 0x09 }),
                 { 0x1A } }) },
        { "array.new_data", code({ i32Const(0), i32Const(16), gc(0x09, { 0x01, 0x00 }), { 0x1A } }) },
        { "array.new_elem", code({ i32Const(0), i32Const(16), gc(0x0A, { 0x02, 0x00 }), { 0x1A } }) },
    });
    auto module = ModuleBuilder {};
    module.typeEntry(
        { 0x5F, 0x09, 0x7F, 0x01, 0x7F, 0x01, 0x7F, 0x01, 0x7F, 0x01,
          0x7F, 0x01, 0x7F, 0x01, 0x7F, 0x01, 0x7F, 0x01, 0x7F, 0x01 }); // type 0: nine (mut i32)
    module.typeEntry({ 0x5E, 0x7F, 0x01 });                              // type 1: (array (mut i32))
    module.typeEntry({ 0x5E, 0x70, 0x01 });                              // type 2: (array (mut funcref))
    module.type(FuncType {});                                            // type 3
    module.dataCount(1);
    module.data(code({ { 0x01 }, vectorOf(64, 0x2A) }));          // passive, 64 bytes
    module.element(code({ { 0x01, 0x00 }, vectorOf(16, 0x00) })); // passive funcref, function 0 each
    for (auto const& row: cases)
        module.function(3, {}, row.second);
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine, isoline::runtime::StoreLimits { .maxGcHeapBytes = 64 } };
    for (auto const [index, row]: core::views::enumerate(cases))
    {
        INFO(row.first);
        CHECK(harness.trap(static_cast<uint32_t>(index)) == TrapCode::AllocationLimitExceeded);
    }
}

TEST_CASE("InterpreterGc.interruptAmongGranulesTraps")
{
    // D5: an interrupt raised at a bulk operation's first granule poll ends it with Interrupted, before
    // the rest of its elements, on every engine alike (an array allocated for it first polls its own
    // granules): array.new, array.new_default, array.new_data, array.new_elem, array.fill, array.copy,
    // array.init_data and array.init_elem.
    constexpr auto Length = uint32_t { (2 * 65'536) + 1 }; // three granules of i8
    constexpr auto Elements = uint32_t { 8'193 };          // two granules of references
    auto const arrayLocal = binary::concreteRef(0, binary::Nullable::Yes);
    auto const elementsLocal = binary::concreteRef(1, binary::Nullable::Yes);
    auto const length = i32Const(static_cast<int32_t>(Length));
    auto const elements = i32Const(static_cast<int32_t>(Elements));
    auto const newBytes = code({ length, gc(0x07, { 0x00 }) });
    struct GranuleCase
    {
        std::string_view name;
        std::vector<ValueType> locals;
        Bytes body;           ///< Of a function of no params and results.
        uint64_t ordinal = 1; ///< The operation's first granule poll: after its array's allocation's, if any.
    };
    auto const cases = std::to_array<GranuleCase>({
        { .name = "array.new",
          .locals = {},
          .body = code({ i32Const(3), length, gc(0x06, { 0x00 }), { 0x1A } }) },
        { .name = "array.new_default", .locals = {}, .body = code({ newBytes, { 0x1A } }) },
        { .name = "array.new_data",
          .locals = {},
          .body = code({ i32Const(0), length, gc(0x09, { 0x00, 0x00 }), { 0x1A } }) },
        { .name = "array.new_elem",
          .locals = {},
          .body = code({ i32Const(0), elements, gc(0x0A, { 0x01, 0x00 }), { 0x1A } }) },
        { .name = "array.fill",
          .locals = { arrayLocal },
          .body = code(
              { newBytes, localSet(0), localGet(0), i32Const(0), i32Const(1), length, gc(0x10, { 0x00 }) }),
          .ordinal = 4 },
        { .name = "array.copy",
          .locals = { arrayLocal },
          .body = code({ newBytes,
                         localSet(0),
                         localGet(0),
                         i32Const(0),
                         localGet(0),
                         i32Const(0),
                         length,
                         gc(0x11, { 0x00, 0x00 }) }),
          .ordinal = 4 },
        { .name = "array.init_data",
          .locals = { arrayLocal },
          .body = code({ newBytes,
                         localSet(0),
                         localGet(0),
                         i32Const(0),
                         i32Const(0),
                         length,
                         gc(0x12, { 0x00, 0x00 }) }),
          .ordinal = 4 },
        { .name = "array.init_elem",
          .locals = { elementsLocal },
          .body = code({ elements,
                         gc(0x07, { 0x01 }),
                         localSet(0),
                         localGet(0),
                         i32Const(0),
                         i32Const(0),
                         elements,
                         gc(0x13, { 0x01, 0x00 }) }),
          .ordinal = 3 },
    });
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5E, 0x78, 0x01 }); // type 0: (array (mut i8))
    module.typeEntry({ 0x5E, 0x70, 0x01 }); // type 1: (array (mut funcref))
    module.type(FuncType {});               // type 2
    module.dataCount(1);
    module.data(code({ { 0x01 }, vectorOf(Length, 0x2A) }));            // passive
    module.element(code({ { 0x01, 0x00 }, vectorOf(Elements, 0x00) })); // passive funcref, function 0 each
    for (auto const& row: cases)
        module.function(2, row.locals, row.body);
    auto const engine = referenceAndInterpreterOfEachDispatch();
    // Instantiation polls too, as it copies the segments' granules: the trigger counts past those.
    auto instantiation = PollCounter {};
    {
        auto const probe = Harness { module, engine, isoline::runtime::StoreLimits {}, &instantiation };
    }
    for (auto const [index, row]: core::views::enumerate(cases))
    {
        INFO(row.name);
        // A store of its own per case: an interrupt stays raised.
        auto const trigger = instantiation.count(PollSite::BulkGranule) + row.ordinal;
        auto counter = PollCounter { isoline::runtime::testing::PollTrigger { .site = PollSite::BulkGranule,
                                                                              .ordinal = trigger } };
        auto harness = Harness { module, engine, isoline::runtime::StoreLimits {}, &counter };
        counter.interruptAtTrigger(harness.store().interrupter());
        CHECK(harness.trap(static_cast<uint32_t>(index)) == TrapCode::Interrupted);
        CHECK(counter.count(PollSite::BulkGranule) == trigger);
    }
}

TEST_CASE("InterpreterGc.vectorStorage")
{
    // A v128 field and v128 elements keep all 16 bytes on every engine alike: struct.new, struct.set and
    // struct.get of a field; array.new, array.new_data and array.init_data (the segment's bytes
    // little-endian) and array.get of elements.
    auto const vector = Bytes { 0xFD, 0x0C, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                                0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20 };
    auto const ofVector = isoline::runtime::V128 { .lanes = { 0x1817161514131211, 0x201F1E1D1C1B1A19 } };
    auto const ofSegment = isoline::runtime::V128 { .lanes = { 0x0807060504030201, 0x100F0E0D0C0B0A09 } };
    auto const v128 = ValueType { .kind = binary::ValueKind::V128 };
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x01, 0x7B, 0x01 });                // type 0: (struct (mut v128))
    module.typeEntry({ 0x5E, 0x7B, 0x01 });                      // type 1: (array (mut v128))
    module.type(FuncType { .params = {}, .results = { v128 } }); // type 2
    module.dataCount(1);
    module.data({ 0x01,
                  0x10,
                  0x01,
                  0x02,
                  0x03,
                  0x04,
                  0x05,
                  0x06,
                  0x07,
                  0x08,
                  0x09,
                  0x0A,
                  0x0B,
                  0x0C,
                  0x0D,
                  0x0E,
                  0x0F,
                  0x10 }); // passive, 16 bytes
    auto const structLocal = binary::concreteRef(0, binary::Nullable::Yes);
    auto const arrayLocal = binary::concreteRef(1, binary::Nullable::Yes);
    module.function(2, {}, code({ vector, gc(0x00, { 0x00 }), gc(0x02, { 0x00, 0x00 }) }));
    module.function(2,
                    { structLocal },
                    code({ gc(0x01, { 0x00 }),
                           localSet(0),
                           localGet(0),
                           vector,
                           gc(0x05, { 0x00, 0x00 }),
                           localGet(0),
                           gc(0x02, { 0x00, 0x00 }) }));
    module.function(
        2, {}, code({ vector, i32Const(2), gc(0x06, { 0x01 }), i32Const(1), gc(0x0B, { 0x01 }) }));
    module.function(
        2, {}, code({ i32Const(0), i32Const(1), gc(0x09, { 0x01, 0x00 }), i32Const(0), gc(0x0B, { 0x01 }) }));
    module.function(2,
                    { arrayLocal },
                    code({ i32Const(2),
                           gc(0x07, { 0x01 }),
                           localSet(0),
                           localGet(0),
                           i32Const(1),
                           i32Const(0),
                           i32Const(1),
                           gc(0x12, { 0x01, 0x00 }),
                           localGet(0),
                           i32Const(1),
                           gc(0x0B, { 0x01 }) }));
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness = Harness { module, engine };
    CHECK(harness.result(0) == Value { ofVector });
    CHECK(harness.result(1) == Value { ofVector });
    CHECK(harness.result(2) == Value { ofVector });
    CHECK(harness.result(3) == Value { ofSegment });
    CHECK(harness.result(4) == Value { ofSegment });
}

namespace
{

/// The @p T at @p at, as the host stores one: what an element of its width reads.
template <typename T>
[[nodiscard]] uint64_t hostWordAt(std::byte const* at) noexcept
{
    auto value = T {};
    std::memcpy(&value, at, sizeof(T));
    return value;
}

} // namespace

TEST_CASE("InterpreterGc.segmentBytesStoreInHostOrder")
{
    // What array.new_data and array.init_data store of a segment's little-endian bytes on a big-endian host
    // (aggregates::storeLittleEndian(); a little-endian host copies them as they are), run on every host:
    // each width composed byte by byte into its element in host order, a V128 as its two lanes, the low
    // first.
    using isoline::garbagecollection::StorageKind;
    struct Width
    {
        StorageKind kind;
        std::size_t bytes;
        uint64_t (*read)(std::byte const*) noexcept; ///< The element's first word, of its own width.
        uint64_t low;                                ///< What that word holds.
        uint64_t high; ///< A V128's high lane, read as its second 8 bytes; 0 for a number.
    };
    auto const segment = std::to_array<uint8_t>({ 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 });
    for (auto const& width: std::to_array<Width>({
             { .kind = StorageKind::I8, .bytes = 1, .read = &hostWordAt<uint8_t>, .low = 0x01, .high = 0 },
             { .kind = StorageKind::I16,
               .bytes = 2,
               .read = &hostWordAt<uint16_t>,
               .low = 0x0201,
               .high = 0 },
             { .kind = StorageKind::I32,
               .bytes = 4,
               .read = &hostWordAt<uint32_t>,
               .low = 0x0403'0201,
               .high = 0 },
             { .kind = StorageKind::I64,
               .bytes = 8,
               .read = &hostWordAt<uint64_t>,
               .low = 0x0807'0605'0403'0201,
               .high = 0 },
             { .kind = StorageKind::V128,
               .bytes = 16,
               .read = &hostWordAt<uint64_t>,
               .low = 0x0807'0605'0403'0201,
               .high = 0x100F'0E0D'0C0B'0A09 },
         }))
    {
        INFO(width.bytes << " bytes");
        auto element = std::array<std::byte, 16> {};
        isoline::interpreter::aggregates::storeLittleEndian(
            element.data(), width.kind, std::as_bytes(std::span { segment }).first(width.bytes));
        CHECK(width.read(element.data()) == width.low);
        CHECK(hostWordAt<uint64_t>(element.data() + 8) == width.high);
    }
}

TEST_CASE("InterpreterGc.recordingBarrierSeesEveryReferenceStore")
{
    // D4, as ReferenceGc.recordingBarrierSeesEveryReferenceStore: every engine tells a collector that needs
    // the barrier of each reference store, in the reference's order: struct.set, array.set, array.fill,
    // array.copy, up and down, and array.init_elem, ten stores.
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x01, 0x7F, 0x01 });       // type 0: (struct (mut i32))
    module.typeEntry({ 0x5F, 0x01, 0x63, 0x00, 0x01 }); // type 1: (struct (mut (ref null 0)))
    module.typeEntry({ 0x5E, 0x63, 0x00, 0x01 });       // type 2: (array (mut (ref null 0)))
    module.type(FuncType {});                           // type 3
    module.element({ 0x05, 0x63, 0x00, 0x02, 0xD0, 0x00, 0x0B, 0xD0, 0x00, 0x0B }); // passive, two nulls
    module.function(
        3,
        { binary::concreteRef(1, binary::Nullable::Yes), binary::concreteRef(2, binary::Nullable::Yes) },
        code({ gc(0x01, { 0x01 }),
               localSet(0),
               localGet(0),
               gc(0x01, { 0x00 }),
               gc(0x05, { 0x01, 0x00 }), // struct.set 1 0
               i32Const(4),
               gc(0x07, { 0x02 }),
               localSet(1),
               localGet(1),
               i32Const(0),
               { 0xD0, 0x00 },
               gc(0x0E, { 0x02 }), // array.set: element 0
               localGet(1),
               i32Const(1),
               { 0xD0, 0x00 },
               i32Const(2),
               gc(0x10, { 0x02 }), // array.fill: elements 1, 2
               localGet(1),
               i32Const(2),
               localGet(1),
               i32Const(0),
               i32Const(2),
               gc(0x11, { 0x02, 0x02 }), // array.copy up: elements 3, 2
               localGet(1),
               i32Const(0),
               localGet(1),
               i32Const(1),
               i32Const(2),
               gc(0x11, { 0x02, 0x02 }), // array.copy down: elements 0, 1
               localGet(1),
               i32Const(0),
               i32Const(0),
               i32Const(2),
               gc(0x13, { 0x02, 0x00 }) })); // array.init_elem: elements 0, 1
    auto const engine = referenceAndInterpreterOfEachDispatch();
    auto harness =
        Harness { module, engine, +[]() -> std::unique_ptr<isoline::garbagecollection::ICollector> {
                     return std::make_unique<isoline::garbagecollection::testing::RecordingBarrier>(
                         copying());
                 } };
    REQUIRE(harness.outcome(0).has_value());
    auto const& barrier = dynamic_cast<isoline::garbagecollection::testing::RecordingBarrier const&>(
        harness.store().collector());
    auto const stores = barrier.stores();
    REQUIRE(stores.size() == 10);
    auto const& array = harness.store().objectLayouts().layoutOf(harness.instance().types.at(2));
    auto const expected = std::vector<uint32_t> { 0, 1, 2, 3, 2, 0, 1, 0, 1 };
    for (auto const [index, element]: core::views::enumerate(expected))
    {
        INFO("store " << index + 1);
        CHECK(stores[static_cast<std::size_t>(index) + 1].fieldOffset
              == array.fixedBytes + (element * array.elementBytes));
    }
}
