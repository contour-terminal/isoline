// SPDX-License-Identifier: Apache-2.0
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/garbagecollection/Collector.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/garbagecollection/testing/RecordingBarrier.hpp>
#include <isoline/garbagecollection/testing/StressCollector.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/Instantiate.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/LinearMemory.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/runtime/testing/PollCounter.hpp>
#include <isoline/validate/ValidatedModule.hpp>

// The reference interpreter's garbage collection (P20 Task 12): the oracle every other engine's GC is checked
// against. Modules are written in bytes: GC instructions are 0xFB and a LEB128 index, ref.eq 0xD3.

using isoline::FeatureSet;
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
using isoline::garbagecollection::ICollector;
using isoline::garbagecollection::testing::RecordedStore;
using isoline::garbagecollection::testing::RecordingBarrier;
using isoline::reference::ReferenceInterpreter;
using isoline::runtime::Abrupt;
using isoline::runtime::ExternValue;
using isoline::runtime::HeapMemoryAllocator;
using isoline::runtime::I32;
using isoline::runtime::PollSite;
using isoline::runtime::Ref;
using isoline::runtime::RefKind;
using isoline::runtime::Store;
using isoline::runtime::StoreLimits;
using isoline::runtime::StoreServices;
using isoline::runtime::TrapCode;
using isoline::runtime::Value;
using isoline::runtime::testing::PollCounter;

namespace
{

using AbstractHeap = isoline::binary::AbstractHeapType;

/// What builds a store's collector.
using CollectorFactory = std::unique_ptr<ICollector> (*)();

/// The copying collector, the default.
CollectorFactory const copying = CollectorTable[std::to_underlying(CollectorKind::Copying)].factory;

/// A recording barrier over the copying collector.
std::unique_ptr<ICollector> recordingCollector()
{
    return std::make_unique<RecordingBarrier>(copying());
}

/// A GC instruction: 0xFB, its index, then its immediates, each one byte (every index here is below 128).
Bytes gc(uint8_t index, Bytes const& immediates = {})
{
    auto bytes = Bytes { 0xFB, index };
    bytes.insert(bytes.end(), immediates.begin(), immediates.end());
    return bytes;
}

/// The value type (ref null @p heap) of an abstract heap, by its one-byte code.
ValueType nullableRef(AbstractHeap heap)
{
    return ValueType { .kind = isoline::binary::ValueKind::Ref,
                       .nullable = isoline::binary::Nullable::Yes,
                       .heap = { .kind = heap } };
}

constexpr auto I32Type = isoline::binary::I32;

Value i32(int32_t value)
{
    return I32 { static_cast<uint32_t>(value) };
}

/// One module instantiated on a fresh store of the reference interpreter, its collector and poll observer
/// chosen.
class Machine
{
  public:
    /// Decodes, validates (GC runnable) and instantiates @p builder's module.
    /// @param collector Builds the store's collector.
    /// @param observer Observes the store's polls; none when null.
    /// @param imports What its imports bind to, which @p bind adds to the store.
    explicit Machine(ModuleBuilder const& builder,
                     CollectorFactory collector = copying,
                     PollCounter* observer = nullptr,
                     std::function<std::vector<ExternValue>(Store&)> const& bind = {}):
        _store { StoreLimits {},
                 StoreServices { .allocator = _allocator, .pollObserver = observer, .collector = collector } }
    {
        auto validated =
            isoline::validate::ValidatedModule::load(builder.build(),
                                                     FeatureSet::wasm3(),
                                                     isoline::binary::DecodeLimits {},
                                                     isoline::validate::BodyOrder::InSectionOrder,
                                                     FeatureSet::none());
        REQUIRE(validated.has_value());
        auto const imports = bind ? bind(_store) : std::vector<ExternValue> {};
        auto const instance =
            isoline::runtime::instantiate(_store, _interpreter, std::move(*validated), imports);
        REQUIRE(instance.has_value());
        _instance = *instance;
    }

    /// Invokes the module's function @p index.
    std::expected<std::vector<Value>, Abrupt> outcome(uint32_t index, std::vector<Value> const& args = {})
    {
        auto const address = _store.moduleInstance(_instance).functions.at(index);
        auto results = std::vector<Value>(_store.functionType(address).results.size());
        return isoline::runtime::invokeChecked(_store, _interpreter, address, args, results)
            .outcome.transform([&] { return results; });
    }

    /// The single result of function @p index, which must not trap.
    Value result(uint32_t index, std::vector<Value> const& args = {})
    {
        auto const results = outcome(index, args);
        REQUIRE(results.has_value());
        REQUIRE(results->size() == 1);
        return results->front();
    }

    /// The trap function @p index ends with, which it must.
    TrapCode trap(uint32_t index, std::vector<Value> const& args = {})
    {
        auto const ended = outcome(index, args);
        REQUIRE_FALSE(ended.has_value());
        REQUIRE(std::holds_alternative<isoline::runtime::Trap>(ended.error()));
        return std::get<isoline::runtime::Trap>(ended.error()).code;
    }

    [[nodiscard]] Store& store() noexcept { return _store; }

    [[nodiscard]] isoline::runtime::ModuleInstance const& instance() const
    {
        return _store.moduleInstance(_instance);
    }

  private:
    HeapMemoryAllocator _allocator;
    Store _store;
    ReferenceInterpreter _interpreter;
    uint32_t _instance = 0;
};

/// (struct (field (mut i32))), as a type entry.
Bytes structOfI32()
{
    return { 0x5F, 0x01, 0x7F, 0x01 };
}

/// (array (mut i8)), as a type entry.
Bytes arrayOfI8()
{
    return { 0x5E, 0x78, 0x01 };
}

} // namespace

TEST_CASE("ReferenceGc.allocationKeepsPoppedOperands")
{
    // Review Focus 1: (struct.new $pair (struct.new $box 7) (struct.new $box 9)) under the stress collector,
    // which moves every object at every allocation and poisons from-space: the first box waits on the operand
    // stack while the second is allocated, and both wait in the pair's pending fields while the pair is. An
    // operand popped into a C++ local before the allocation would keep its from-space offset.
    auto module = ModuleBuilder {};
    module.typeEntry(structOfI32());                                      // type 0: $box
    module.typeEntry({ 0x5F, 0x02, 0x63, 0x00, 0x00, 0x63, 0x00, 0x00 }); // type 1: $pair of (ref null $box)
    module.type(FuncType { .params = {}, .results = { I32Type } });       // type 2
    // (struct.get $box 0 (struct.get $pair 0 p)) * 100 + (struct.get $box 0 (struct.get $pair 1 p))
    module.function(2,
                    { isoline::binary::concreteRef(1, isoline::binary::Nullable::Yes) },
                    code({ i32Const(7),
                           gc(0x00, { 0x00 }),
                           i32Const(9),
                           gc(0x00, { 0x00 }),
                           gc(0x00, { 0x01 }),
                           localSet(0),
                           localGet(0),
                           gc(0x02, { 0x01, 0x00 }),
                           gc(0x02, { 0x00, 0x00 }),
                           i32Const(100),
                           { 0x6C },
                           localGet(0),
                           gc(0x02, { 0x01, 0x01 }),
                           gc(0x02, { 0x00, 0x00 }),
                           { 0x6A } }));
    for (auto const collector: { copying, isoline::garbagecollection::testing::makeStressCollector })
    {
        auto machine = Machine { module, collector };
        CHECK(machine.result(0) == i32(709));
        CHECK(machine.result(0) == i32(709));
    }
}

TEST_CASE("Contract.ReferenceGc.fieldsSpanNeverAliasesTheStack", "[.contract]")
{
    // D18: an allocation's pending values are a span of their own; a view over a registered source's cells,
    // as the reference interpreter's operand stack, would be visited twice and forwarded once.
    auto module = ModuleBuilder {};
    module.typeEntry(structOfI32());
    auto machine = Machine { module };
    auto stack = std::vector<Value> { i32(1), i32(2) };
    auto source =
        isoline::garbagecollection::VectorRoots<Value, isoline::garbagecollection::RootEncoding::ValueCell> {
            stack
        };
    isoline::garbagecollection::RootSourceRegistration const registration { machine.store().rootSources(),
                                                                            source };
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = machine.store().allocateStruct(machine.instance().types.at(0), std::span { stack }.last(1));
    FAIL("SURVIVED: an allocation's fields a view over a registered source's cells");
}

TEST_CASE("ReferenceGc.refEqIgnoresView")
{
    // D2: ref.eq compares referents, never Ref's ==, which compares heaps too. A struct and itself
    // externalized and internalized again are ref.eq; so are it and the same object handed to a host and
    // back, which the host holds as a handle (D9) and the guest gets back resolved; two structs of equal
    // fields are not, nor a struct and null; two nulls are.
    auto module = ModuleBuilder {};
    module.typeEntry(structOfI32()); // type 0
    module.type(FuncType { .params = { nullableRef(AbstractHeap::Any) },
                           .results = { nullableRef(AbstractHeap::Any) } }); // type 1: the host's
    module.type(FuncType { .params = {}, .results = { I32Type } });          // type 2
    module.importFunction("host", "same", 1);
    auto const eqRef = nullableRef(AbstractHeap::Eq);
    // Function 1: a struct, round-tripped through extern.
    module.function(2,
                    { eqRef },
                    code({ i32Const(5),
                           gc(0x00, { 0x00 }),
                           localSet(0),
                           localGet(0),
                           localGet(0),
                           gc(0x1B),
                           gc(0x1A),
                           gc(0x16, { 0x6D }), // ref.cast (ref eq)
                           { 0xD3 } }));
    // Function 2: a struct, and what the host hands back for it.
    module.function(2,
                    { eqRef },
                    code({ i32Const(5),
                           gc(0x00, { 0x00 }),
                           localSet(0),
                           localGet(0),
                           localGet(0),
                           { 0x10, 0x00 },
                           gc(0x16, { 0x6D }),
                           { 0xD3 } }));
    // Function 3: two structs of equal fields.
    module.function(
        2, {}, code({ i32Const(5), gc(0x00, { 0x00 }), i32Const(5), gc(0x00, { 0x00 }), { 0xD3 } }));
    // Function 4: a struct and null; function 5: two nulls of different static heaps.
    module.function(2, {}, code({ i32Const(5), gc(0x00, { 0x00 }), { 0xD0, 0x6D }, { 0xD3 } }));
    module.function(2, {}, code({ { 0xD0, 0x71 }, { 0xD0, 0x6B }, { 0xD3 } }));
    auto const bind = [](Store& store) {
        auto const host =
            store.addHostFunction(FuncType { .params = { nullableRef(AbstractHeap::Any) },
                                             .results = { nullableRef(AbstractHeap::Any) } },
                                  isoline::runtime::makeHostFunction(
                                      [](isoline::runtime::HostContext& /*context*/,
                                         std::span<Value const> args,
                                         std::span<Value> results) noexcept -> std::expected<void, Abrupt> {
                                          // Its handle (D9), which the guest gets back resolved.
                                          results.front() = args.front();
                                          return {};
                                      }));
        REQUIRE(host.has_value());
        return std::vector<ExternValue> { ExternValue { isoline::binary::ExternKind::Func, *host } };
    };
    auto machine = Machine { module, copying, nullptr, bind };
    CHECK(machine.result(1) == i32(1));
    CHECK(machine.result(2) == i32(1));
    CHECK(machine.result(3) == i32(0));
    CHECK(machine.result(4) == i32(0));
    CHECK(machine.result(5) == i32(1));
}

namespace
{

/// The function type () -> (i32).
FuncType nullaryToI32()
{
    return FuncType { .params = {}, .results = { I32Type } };
}

/// The value bytes of a vector of @p count bytes, as a segment or a vec(…) encodes its length first.
Bytes vectorOf(uint32_t count, uint8_t item)
{
    auto bytes = isoline::binary::testing::encodeU32(count);
    bytes.insert(bytes.end(), count, item);
    return bytes;
}

/// A null of a reference result, as the interpreter returns it.
Ref referenceOf(Value const& value)
{
    REQUIRE(std::holds_alternative<Ref>(value));
    return std::get<Ref>(value);
}

} // namespace

TEST_CASE("ReferenceGc.nullFieldReadsBackAsBottom")
{
    // D2, D3: a defaulted field of each hierarchy holds the null of its bottom, and reads back so, whatever
    // the field's declared heap: (ref null $self) none, externref noextern, funcref nofunc.
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5F, 0x03, 0x63, 0x00, 0x01, 0x6F, 0x01, 0x70, 0x01 }); // type 0
    module.type(FuncType { .params = {},
                           .results = { isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes) } });
    module.type(FuncType { .params = {}, .results = { isoline::binary::ExternRef } });
    module.type(FuncType { .params = {}, .results = { isoline::binary::FuncRef } });
    module.function(1, {}, code({ gc(0x01, { 0x00 }), gc(0x02, { 0x00, 0x00 }) }));
    module.function(2, {}, code({ gc(0x01, { 0x00 }), gc(0x02, { 0x00, 0x01 }) }));
    module.function(3, {}, code({ gc(0x01, { 0x00 }), gc(0x02, { 0x00, 0x02 }) }));
    // A null stored by struct.set from ref.null $self reads back the same.
    module.function(1,
                    { isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes) },
                    code({ gc(0x01, { 0x00 }),
                           localSet(0),
                           localGet(0),
                           { 0xD0, 0x00 },
                           gc(0x05, { 0x00, 0x00 }),
                           localGet(0),
                           gc(0x02, { 0x00, 0x00 }) }));
    auto machine = Machine { module };
    auto const bottomOf = [&](uint32_t function) {
        auto const reference = referenceOf(machine.result(function));
        CHECK(reference.kind == RefKind::Null);
        CHECK(reference.heap.typeIndex == 0);
        return reference.heap.kind;
    };
    CHECK(bottomOf(0) == AbstractHeap::None);
    CHECK(bottomOf(1) == AbstractHeap::NoExtern);
    CHECK(bottomOf(2) == AbstractHeap::NoFunc);
    CHECK(bottomOf(3) == AbstractHeap::None);
}

TEST_CASE("ReferenceGc.arrayFillPollsPerGranule")
{
    // D5: a bulk array instruction polls at BulkGranule before every BulkPollBytes bytes of its elements (an
    // i8 array's 65,536 elements, a funcref array's 8,192), array.new and array.new_default only when they
    // take more than one granule; array.copy down and up alike.
    constexpr auto Granule = uint32_t { 65'536 };
    constexpr auto Length = (2 * Granule) + 1;    // three granules
    constexpr auto Elements = uint32_t { 8'193 }; // two granules of references
    auto module = ModuleBuilder {};
    module.typeEntry(arrayOfI8());                                  // type 0
    module.typeEntry({ 0x5E, 0x70, 0x01 });                         // type 1: (array (mut funcref))
    module.type(FuncType { .params = { I32Type }, .results = {} }); // type 2
    module.dataCount(1);
    module.data(code({ { 0x01 }, vectorOf(Length, 0x2A) }));            // passive
    module.element(code({ { 0x01, 0x00 }, vectorOf(Elements, 0x00) })); // passive funcref, function 0 each
    auto const arrayLocal = isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes);
    // Function 0: array.new_default 0 (n), dropped.
    module.function(2, {}, code({ localGet(0), gc(0x07, { 0x00 }), { 0x1A } }));
    // Function 1: array.new 0 (3) (n), dropped.
    module.function(2, {}, code({ i32Const(3), localGet(0), gc(0x06, { 0x00 }), { 0x1A } }));
    // Function 2: array.fill of n elements, of an array of n.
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
    // Functions 3 and 4: array.copy of n elements up by 2 and down by 2, within an array of n + 2.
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
    // Function 5: array.new_data 0 of the whole segment (n is ignored).
    module.function(
        2,
        {},
        code({ i32Const(0), i32Const(static_cast<int32_t>(Length)), gc(0x09, { 0x00, 0x00 }), { 0x1A } }));
    // Function 6: array.init_elem of the whole segment into a new funcref array of its size.
    module.function(2,
                    { isoline::binary::concreteRef(1, isoline::binary::Nullable::Yes) },
                    code({ i32Const(static_cast<int32_t>(Elements)),
                           gc(0x07, { 0x01 }),
                           localSet(1),
                           localGet(1),
                           i32Const(0),
                           i32Const(0),
                           i32Const(static_cast<int32_t>(Elements)),
                           gc(0x13, { 0x01, 0x00 }) }));
    auto counter = PollCounter {};
    auto machine = Machine { module, copying, &counter };
    auto const granulePolls = [&](uint32_t function, uint32_t length) {
        auto const before = counter.count(PollSite::BulkGranule);
        REQUIRE(machine.outcome(function, { i32(static_cast<int32_t>(length)) }).has_value());
        return counter.count(PollSite::BulkGranule) - before;
    };
    CHECK(granulePolls(0, Length) == 3);
    CHECK(granulePolls(0, Granule) == 0);
    CHECK(granulePolls(1, Length) == 3);
    CHECK(granulePolls(1, 10) == 0);
    // array.fill polls before every granule, a single one too, beside its array's allocation.
    CHECK(granulePolls(2, Length) == 3 + 3);
    CHECK(granulePolls(2, 10) == 0 + 1);
    CHECK(granulePolls(2, 0) == 0);
    CHECK(granulePolls(3, Length) == 3 + 3);
    CHECK(granulePolls(4, Length) == 3 + 3);
    CHECK(granulePolls(5, 0) == 3);
    CHECK(granulePolls(6, 0) == 2 + 2);
}

TEST_CASE("ReferenceGc.castFailureTraps")
{
    // ref.cast traps with CastFailure where the reference is not of the target type: another struct type, an
    // i31 cast to struct, a null cast to a non-null type; it succeeds on the type itself and a null cast to
    // a nullable one.
    auto module = ModuleBuilder {};
    module.typeEntry(structOfI32());              // type 0
    module.typeEntry({ 0x5F, 0x01, 0x7E, 0x01 }); // type 1: (struct (mut i64))
    module.type(nullaryToI32());                  // type 2
    auto const castThenOne = [](Bytes const& operand, Bytes const& cast) {
        return code({ operand, cast, { 0x1A }, i32Const(1) });
    };
    auto const structOf0 = code({ i32Const(5), gc(0x00, { 0x00 }) });
    module.function(2, {}, castThenOne(structOf0, gc(0x16, { 0x01 }))); // 0: to $1
    module.function(
        2, {}, castThenOne(code({ i32Const(5), gc(0x1C) }), gc(0x16, { 0x6B }))); // 1: i31 to struct
    module.function(2, {}, castThenOne({ 0xD0, 0x6E }, gc(0x16, { 0x6E })));      // 2: null to any
    module.function(2, {}, castThenOne({ 0xD0, 0x6E }, gc(0x17, { 0x6E })));      // 3: null to null any
    module.function(2, {}, code({ structOf0, gc(0x16, { 0x00 }), gc(0x02, { 0x00, 0x00 }) })); // 4: to $0
    module.function(2, {}, castThenOne(structOf0, gc(0x16, { 0x6D })));                        // 5: to eq
    auto machine = Machine { module };
    CHECK(machine.trap(0) == TrapCode::CastFailure);
    CHECK(machine.trap(1) == TrapCode::CastFailure);
    CHECK(machine.trap(2) == TrapCode::CastFailure);
    CHECK(machine.result(3) == i32(1));
    CHECK(machine.result(4) == i32(5));
    CHECK(machine.result(5) == i32(1));
}

TEST_CASE("ReferenceGc.brOnCastBothFlags")
{
    // br_on_cast and br_on_cast_fail under the flags that make the target nullable or not: a null matches a
    // nullable target only, an i31 (ref i31) either way, a struct neither. Each function returns 1 when it
    // branched.
    auto module = ModuleBuilder {};
    module.typeEntry(structOfI32());
    module.type(nullaryToI32());
    struct Case
    {
        Bytes operand;
        uint8_t instruction; ///< 0x18 br_on_cast, 0x19 br_on_cast_fail.
        uint8_t flags;       ///< Bit 0: the source nullable; bit 1: the target.
        int32_t branched;
    };
    auto const null = Bytes { 0xD0, 0x6E };
    auto const i31 = code({ i32Const(5), gc(0x1C) });
    auto const object = code({ i32Const(5), gc(0x00, { 0x00 }) });
    auto const cases = std::vector<Case> {
        { .operand = null, .instruction = 0x18, .flags = 3, .branched = 1 },
        { .operand = i31, .instruction = 0x18, .flags = 3, .branched = 1 },
        { .operand = object, .instruction = 0x18, .flags = 3, .branched = 0 },
        { .operand = null, .instruction = 0x18, .flags = 1, .branched = 0 },
        { .operand = i31, .instruction = 0x18, .flags = 1, .branched = 1 },
        { .operand = null, .instruction = 0x19, .flags = 3, .branched = 0 },
        { .operand = i31, .instruction = 0x19, .flags = 3, .branched = 0 },
        { .operand = object, .instruction = 0x19, .flags = 3, .branched = 1 },
        { .operand = null, .instruction = 0x19, .flags = 1, .branched = 1 },
        { .operand = i31, .instruction = 0x19, .flags = 1, .branched = 0 },
    };
    for (auto const& entry: cases)
        // block (result anyref) operand br_on_cast(_fail) 0 any i31; drop; i32.const 0; return; end; drop; 1
        module.function(1,
                        {},
                        code({ { 0x02, 0x6E },
                               entry.operand,
                               gc(entry.instruction, { entry.flags, 0x00, 0x6E, 0x6C }),
                               { 0x1A },
                               i32Const(0),
                               { 0x0F, 0x0B, 0x1A },
                               i32Const(1) }));
    auto machine = Machine { module };
    for (auto const [index, entry]: core::views::enumerate(cases))
    {
        INFO("case " << index);
        CHECK(machine.result(static_cast<uint32_t>(index)) == i32(entry.branched));
    }
}

TEST_CASE("ReferenceGc.refTestNullable")
{
    // ref.test of a null is whether the target is nullable; a non-null reference tests by its kind and, for
    // a concrete target, by its object's declared type and supertypes.
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x50, 0x00, 0x5F, 0x01, 0x7F, 0x01 }); // type 0: (sub (struct i32))
    module.typeEntry(
        { 0x50, 0x01, 0x00, 0x5F, 0x02, 0x7F, 0x01, 0x7F, 0x01 }); // type 1: (sub 0 (struct i32 i32))
    module.type(nullaryToI32());                                   // type 2
    auto const null = Bytes { 0xD0, 0x6E };
    auto const i31 = code({ i32Const(5), gc(0x1C) });
    auto const of0 = code({ i32Const(5), gc(0x00, { 0x00 }) });
    auto const of1 = code({ i32Const(5), i32Const(6), gc(0x00, { 0x01 }) });
    struct Case
    {
        Bytes operand;
        Bytes test;
        int32_t result;
    };
    auto const cases = std::vector<Case> {
        { .operand = null, .test = gc(0x14, { 0x6E }), .result = 0 },
        { .operand = null, .test = gc(0x15, { 0x6E }), .result = 1 },
        { .operand = null, .test = gc(0x15, { 0x6B }), .result = 1 },
        { .operand = null, .test = gc(0x15, { 0x00 }), .result = 1 },
        { .operand = i31, .test = gc(0x14, { 0x6C }), .result = 1 },
        { .operand = i31, .test = gc(0x14, { 0x6D }), .result = 1 },
        { .operand = i31, .test = gc(0x14, { 0x6B }), .result = 0 },
        { .operand = of0, .test = gc(0x14, { 0x6C }), .result = 0 },
        { .operand = of0, .test = gc(0x14, { 0x6D }), .result = 1 },
        { .operand = of0, .test = gc(0x14, { 0x00 }), .result = 1 },
        { .operand = of0, .test = gc(0x14, { 0x01 }), .result = 0 },
        { .operand = of1, .test = gc(0x14, { 0x00 }), .result = 1 },
        { .operand = of1, .test = gc(0x14, { 0x6A }), .result = 0 },
    };
    for (auto const& entry: cases)
        module.function(2, {}, code({ entry.operand, entry.test }));
    auto machine = Machine { module };
    for (auto const [index, entry]: core::views::enumerate(cases))
    {
        INFO("case " << index);
        CHECK(machine.result(static_cast<uint32_t>(index)) == i32(entry.result));
    }
}

TEST_CASE("ReferenceGc.convertRoundTripsHostExternref")
{
    // D2: any.convert_extern views a host's externref by any, {extern, heap any}, and extern.convert_any
    // gives it back exactly; a null becomes the other hierarchy's bottom, and back.
    auto module = ModuleBuilder {};
    module.type(
        FuncType { .params = { isoline::binary::ExternRef }, .results = { isoline::binary::ExternRef } });
    module.type(
        FuncType { .params = { isoline::binary::ExternRef }, .results = { nullableRef(AbstractHeap::Any) } });
    module.function(0, {}, code({ localGet(0), gc(0x1A), gc(0x1B) }));
    module.function(1, {}, code({ localGet(0), gc(0x1A) }));
    auto machine = Machine { module };
    auto const host =
        Ref { .kind = RefKind::Extern, .heap = { .kind = AbstractHeap::Extern }, .address = 1234 };
    CHECK(referenceOf(machine.result(0, { host })) == host);
    CHECK(referenceOf(machine.result(1, { host }))
          == Ref { .kind = RefKind::Extern, .heap = { .kind = AbstractHeap::Any }, .address = 1234 });
    auto const null = Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeap::NoExtern } };
    CHECK(referenceOf(machine.result(0, { null })) == null);
    CHECK(referenceOf(machine.result(1, { null }))
          == Ref { .kind = RefKind::Null, .heap = { .kind = AbstractHeap::None } });
}

TEST_CASE("ReferenceGc.arrayNewDataIsLittleEndian")
{
    // D3: array.new_data and array.init_data read a data segment's elements little-endian, on a host of
    // either byte order; a range past the segment traps out of bounds of memory.
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5E, 0x77, 0x00 }); // type 0: (array i16)
    module.typeEntry({ 0x5E, 0x7F, 0x00 }); // type 1: (array i32)
    module.typeEntry({ 0x5E, 0x77, 0x01 }); // type 2: (array (mut i16))
    module.type(nullaryToI32());            // type 3
    module.dataCount(1);
    module.data({ 0x01, 0x08, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 });
    module.function(
        3, {}, code({ i32Const(0), i32Const(2), gc(0x09, { 0x00, 0x00 }), i32Const(1), gc(0x0D, { 0x00 }) }));
    module.function(
        3, {}, code({ i32Const(4), i32Const(1), gc(0x09, { 0x01, 0x00 }), i32Const(0), gc(0x0B, { 0x01 }) }));
    module.function(3,
                    { isoline::binary::concreteRef(2, isoline::binary::Nullable::Yes) },
                    code({ i32Const(2),
                           gc(0x07, { 0x02 }),
                           localSet(0),
                           localGet(0),
                           i32Const(1),
                           i32Const(1),
                           i32Const(1),
                           gc(0x12, { 0x02, 0x00 }),
                           localGet(0),
                           i32Const(1),
                           gc(0x0D, { 0x02 }) }));
    module.function(3, {}, code({ i32Const(7), i32Const(1), gc(0x09, { 0x00, 0x00 }), gc(0x0F) }));
    auto machine = Machine { module };
    CHECK(machine.result(0) == i32(0x0403));
    CHECK(machine.result(1) == i32(0x08070605));
    CHECK(machine.result(2) == i32(0x0302));
    CHECK(machine.trap(3) == TrapCode::OutOfBoundsMemoryAccess);
}

TEST_CASE("ReferenceGc.arrayCopyOverlapping")
{
    // array.copy within one array copies as if through a temporary: up and down by two over [0, 10); a
    // range past either array traps.
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x5E, 0x7F, 0x01 }); // type 0: (array (mut i32))
    module.type(FuncType { .params = { I32Type, I32Type }, .results = std::vector<ValueType>(10, I32Type) });
    auto body = Bytes {};
    for (auto const value: std::views::iota(0, 10))
    {
        auto const constant = i32Const(value);
        body.insert(body.end(), constant.begin(), constant.end());
    }
    body = code({ body,
                  gc(0x08, { 0x00, 0x0A }),
                  localSet(2),
                  localGet(2),
                  localGet(0),
                  localGet(2),
                  localGet(1),
                  i32Const(5),
                  gc(0x11, { 0x00, 0x00 }) });
    for (auto const index: std::views::iota(0, 10))
        body = code({ body, localGet(2), i32Const(index), gc(0x0B, { 0x00 }) });
    module.function(1, { isoline::binary::concreteRef(0, isoline::binary::Nullable::Yes) }, body);
    auto machine = Machine { module };
    auto const elements = [&](int32_t destination, int32_t source) {
        auto const results = machine.outcome(0, { i32(destination), i32(source) });
        REQUIRE(results.has_value());
        auto values = std::vector<int32_t> {};
        for (auto const& value: *results)
            values.push_back(static_cast<int32_t>(std::get<I32>(value).bits));
        return values;
    };
    CHECK(elements(2, 0) == std::vector<int32_t> { 0, 1, 0, 1, 2, 3, 4, 7, 8, 9 });
    CHECK(elements(0, 2) == std::vector<int32_t> { 2, 3, 4, 5, 6, 5, 6, 7, 8, 9 });
    CHECK(machine.trap(0, { i32(6), i32(0) }) == TrapCode::ArrayOutOfBounds);
    CHECK(machine.trap(0, { i32(0), i32(6) }) == TrapCode::ArrayOutOfBounds);
}

TEST_CASE("ReferenceGc.callIndirectAcceptsDeclaredSubtype")
{
    // Review Focus 3: call_indirect of a type accepts a function of a type declared below it, and traps with
    // IndirectCallTypeMismatch on a function of a supertype.
    auto module = ModuleBuilder {};
    module.typeEntry({ 0x50, 0x00, 0x60, 0x00, 0x01, 0x7F });       // type 0: (sub (func (result i32)))
    module.typeEntry({ 0x50, 0x01, 0x00, 0x60, 0x00, 0x01, 0x7F }); // type 1: (sub 0 (func (result i32)))
    module.function(1, {}, i32Const(1));                            // 0, of the subtype
    module.function(0, {}, i32Const(2));                            // 1, of the supertype
    module.table(isoline::binary::TableType { .element = isoline::binary::FuncRef,
                                              .limits = { .min = 2, .max = std::nullopt } });
    module.element({ 0x00, 0x41, 0x00, 0x0B, 0x02, 0x00, 0x01 });
    module.function(0, {}, code({ i32Const(0), { 0x11, 0x00, 0x00 } })); // 2: the subtype's as type 0
    module.function(0, {}, code({ i32Const(1), { 0x11, 0x01, 0x00 } })); // 3: the supertype's as type 1
    module.function(0, {}, code({ i32Const(1), { 0x11, 0x00, 0x00 } })); // 4: the supertype's as itself
    auto machine = Machine { module };
    CHECK(machine.result(2) == i32(1));
    CHECK(machine.trap(3) == TrapCode::IndirectCallTypeMismatch);
    CHECK(machine.result(4) == i32(2));
}

TEST_CASE("ReferenceGc.recordingBarrierSeesEveryReferenceStore")
{
    // D4: the write barrier is told of every reference store, in order (struct.set, array.set, array.fill,
    // array.copy up and down, array.init_elem), and of nothing else: not a numeric field's, nor an
    // allocation's initialization (array.new_fixed, array.new_elem).
    auto module = ModuleBuilder {};
    module.typeEntry(structOfI32());                    // type 0
    module.typeEntry({ 0x5F, 0x01, 0x63, 0x00, 0x01 }); // type 1: (struct (mut (ref null 0)))
    module.typeEntry({ 0x5E, 0x63, 0x00, 0x01 });       // type 2: (array (mut (ref null 0)))
    module.type(FuncType {});                           // type 3
    module.element({ 0x05, 0x63, 0x00, 0x02, 0xD0, 0x00, 0x0B, 0xD0, 0x00, 0x0B }); // passive, two nulls
    module.function(3,
                    { isoline::binary::concreteRef(1, isoline::binary::Nullable::Yes),
                      isoline::binary::concreteRef(2, isoline::binary::Nullable::Yes) },
                    code({ gc(0x01, { 0x01 }),
                           localSet(0),
                           localGet(0),
                           gc(0x01, { 0x00 }),
                           gc(0x05, { 0x01, 0x00 }), // struct.set 1 0: recorded
                           gc(0x01, { 0x00 }),
                           i32Const(1),
                           gc(0x05, { 0x00, 0x00 }), // struct.set 0 0, numeric: not recorded
                           { 0xD0, 0x00 },
                           gc(0x08, { 0x02, 0x01 }), // array.new_fixed: not recorded
                           { 0x1A },
                           i32Const(0),
                           i32Const(2),
                           gc(0x0A, { 0x02, 0x00 }), // array.new_elem: not recorded
                           { 0x1A },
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
    auto machine = Machine { module, recordingCollector };
    REQUIRE(machine.outcome(0).has_value());
    auto const& barrier = dynamic_cast<RecordingBarrier const&>(machine.store().collector());
    auto const stores = barrier.stores();
    REQUIRE(stores.size() == 10);
    auto const& layouts = machine.store().objectLayouts();
    auto const fieldOffset = layouts.layoutOf(machine.instance().types.at(1)).fieldOffsets.at(0);
    auto const& array = layouts.layoutOf(machine.instance().types.at(2));
    auto const element = [&](uint32_t index) {
        return array.fixedBytes + (index * array.elementBytes);
    };
    CHECK(stores[0].fieldOffset == fieldOffset);
    auto const arrayObject = stores[1].object;
    CHECK(arrayObject != stores[0].object);
    auto const expected = std::vector<uint32_t> { element(0), element(1), element(2), element(3), element(2),
                                                  element(0), element(1), element(0), element(1) };
    for (auto const [index, offset]: core::views::enumerate(expected))
    {
        INFO("store " << index + 1);
        CHECK(stores[static_cast<std::size_t>(index) + 1]
              == RecordedStore { .object = arrayObject, .fieldOffset = offset });
    }
}
