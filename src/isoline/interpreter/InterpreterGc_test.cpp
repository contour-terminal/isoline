// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/HeapMemory.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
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
    if (!engine.dispatch)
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
        if (!engine.dispatch)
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
    for (auto const [destination, source]: { std::pair { 2, 0 }, std::pair { 0, 2 } })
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
