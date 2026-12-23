// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Listing.hpp>
#include <isoline/interpreter/Lowering.hpp>
#include <isoline/interpreter/SlotCodec.hpp>
#include <isoline/interpreter/testing/Engines.hpp>
#include <isoline/interpreter/testing/HostileModules.hpp>
#include <isoline/interpreter/testing/Lowering.hpp>
#include <isoline/runtime/DebugCode.hpp>
#include <isoline/runtime/Value.hpp>

// Debug bodies (BodyForm::Debug): where their stops are, what holds at each, and what they take. That debug
// code computes what the reference interpreter does is every execution test's to show, which run it as one
// more engine (testing/Engines.hpp).

using isoline::binary::FuncType;
using isoline::binary::testing::br;
using isoline::binary::testing::brIf;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::call;
using isoline::binary::testing::code;
using isoline::binary::testing::drop;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::i64Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::localSet;
using isoline::binary::testing::ModuleBuilder;
using isoline::interpreter::BodyForm;
using isoline::interpreter::describe;
using isoline::interpreter::firstIndexOf;
using isoline::interpreter::LoweredFunction;
using isoline::interpreter::LoweredModule;
using isoline::interpreter::LoweringConfig;
using isoline::interpreter::LoweringFailure;
using isoline::interpreter::loweringPeakBound;
using isoline::interpreter::NoNode;
using isoline::interpreter::OperandNodeKind;
using isoline::interpreter::operationExtent;
using isoline::interpreter::OperationId;
using isoline::interpreter::operationOfHeader;
using isoline::interpreter::recordBounds;
using isoline::interpreter::secondIndexOf;
using isoline::interpreter::Word;
using isoline::interpreter::testing::arenaOf;
using isoline::interpreter::testing::functionOf;
using isoline::interpreter::testing::listingOf;
using isoline::interpreter::testing::lowered;
using isoline::interpreter::testing::loweredWithinTheBounds;
using isoline::interpreter::testing::memoryInstruction;
using isoline::interpreter::testing::op;
using isoline::interpreter::testing::operationsOf;
using isoline::interpreter::testing::validated;
using isoline::runtime::DebugCode;

namespace binary = isoline::binary;

namespace
{

/// Lowering to debug code.
constexpr auto Debug = LoweringConfig { .debugCode = DebugCode::Emitted };

/// One DebugStop of a function's code.
struct Stop
{
    std::size_t offset = 0;   ///< The code offset of the operation.
    uint32_t instruction = 0; ///< The index of its instruction in the body.
    uint32_t ordinal = 0;     ///< The ordinal of its instruction in the module.
};

/// The DebugStops of @p function, in code order.
[[nodiscard]] std::vector<Stop> stopsOf(LoweredFunction const& function)
{
    auto stops = std::vector<Stop> {};
    auto const words = std::span { function.code };
    auto offset = std::size_t { 0 };
    while (offset < words.size())
    {
        auto const operation = operationOfHeader(words[offset]);
        if (operation == OperationId::DebugStop)
            stops.push_back({ .offset = offset,
                              .instruction = firstIndexOf(words[offset + 1]),
                              .ordinal = secondIndexOf(words[offset + 1]) });
        offset += operationExtent(operation, words.subspan(offset));
    }
    return stops;
}

/// The body indices of the instructions of @p function that have a stop.
[[nodiscard]] std::vector<uint32_t> stoppedInstructionsOf(LoweredFunction const& function)
{
    // The call form, not views::transform | ranges::to: Clang rejects that pipe over libstdc++ 14's adaptor
    // closure.
    return std::ranges::to<std::vector>(stopsOf(function) | std::views::transform(&Stop::instruction));
}

/// The ordinals @p module's debugStops() has a bit for.
[[nodiscard]] std::vector<uint32_t> ordinalsWithAStop(LoweredModule const& module)
{
    auto ordinals = std::vector<uint32_t> {};
    auto const bits = module.debugStops();
    for (auto const ordinal: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(bits.size() * 64)))
        if (((bits[ordinal / 64] >> (ordinal % 64)) & 1U) != 0)
            ordinals.push_back(ordinal);
    return ordinals;
}

/// The slots of the values @p node of a function of @p module holds.
[[nodiscard]] uint32_t slotsOfNode(binary::Module const& module,
                                   isoline::interpreter::OperandNode const& node)
{
    auto const widthOf = [](binary::ValueType const& type) {
        return isoline::interpreter::slotWidth(isoline::interpreter::slotClassOf(type));
    };
    if (node.kind == OperandNodeKind::Slot)
        return widthOf(binary::ValueType { .kind = static_cast<binary::ValueKind>(node.typeOrSignature) });
    auto const& type = module.funcType(node.typeOrSignature);
    auto slots = uint32_t { 0 };
    for (auto const& value:
         std::span { node.kind == OperandNodeKind::Results ? type.results : type.params }.first(node.count))
        slots += widthOf(value);
    return slots;
}

/// Checks what every debug body promises of its stops: each is a site whose nodes name consecutive slots,
/// from the first above the locals up, none a Local or a Constant; and debugStops() has the bit of each and
/// no other.
void checkStops(binary::Module const& module, LoweredModule const& lowered)
{
    auto const firstOrdinals = binary::firstInstructionOrdinals(module);
    auto ordinals = std::vector<uint32_t> {};
    for (auto const& function: lowered.functions())
    {
        auto site = function.sites.begin();
        for (auto const& stop: stopsOf(function))
        {
            REQUIRE(stop.ordinal == firstOrdinals[function.codeIndex] + stop.instruction);
            ordinals.push_back(stop.ordinal);
            site = std::ranges::find(site, function.sites.end(), stop.offset, [](auto const& record) {
                return std::size_t { record.codeOffset };
            });
            REQUIRE(site != function.sites.end());
            auto node = site->operands;
            if (node == NoNode)
                continue;
            auto const& top = function.operands[node];
            auto above = top.source + slotsOfNode(module, top);
            REQUIRE(above <= function.frameSlots);
            while (node != NoNode)
            {
                auto const& operand = function.operands[node];
                REQUIRE(operand.kind != OperandNodeKind::Local);
                REQUIRE(operand.kind != OperandNodeKind::Constant);
                REQUIRE(operand.source + slotsOfNode(module, operand) == above);
                above = operand.source;
                node = operand.parent;
            }
            REQUIRE(above == function.localSlots);
        }
    }
    CHECK(std::ranges::is_sorted(ordinals));
    CHECK(ordinalsWithAStop(lowered) == ordinals);
}

/// The types of the values on @p function's operand stack at its stop before instruction @p instruction, the
/// bottom first.
[[nodiscard]] std::vector<binary::ValueKind> stackAt(binary::Module const& module,
                                                     LoweredFunction const& function,
                                                     uint32_t instruction)
{
    auto const stops = stopsOf(function);
    auto const stop = std::ranges::find(stops, instruction, &Stop::instruction);
    REQUIRE(stop != stops.end());
    auto const site = std::ranges::find(
        function.sites, stop->offset, [](auto const& record) { return std::size_t { record.codeOffset }; });
    REQUIRE(site != function.sites.end());
    auto kinds = std::vector<binary::ValueKind> {};
    auto node = site->operands;
    while (node != NoNode)
    {
        auto const& operand = function.operands[node];
        node = operand.parent;
        if (operand.kind == OperandNodeKind::Slot)
        {
            kinds.push_back(static_cast<binary::ValueKind>(operand.typeOrSignature));
            continue;
        }
        auto const& type = module.funcType(operand.typeOrSignature);
        auto const& values = operand.kind == OperandNodeKind::Results ? type.results : type.params;
        for (auto const& value: std::span { values }.first(operand.count) | std::views::reverse)
            kinds.push_back(value.kind);
    }
    std::ranges::reverse(kinds);
    return kinds;
}

/// An if of type () -> () on local 0, with body @p body: its branches and the else between them.
[[nodiscard]] Bytes ifOnLocal0(Bytes const& body)
{
    return code({ localGet(0), { 0x04, 0x40 }, body, { 0x0B } });
}

/// nop.
[[nodiscard]] Bytes nop()
{
    return op(0x01);
}

/// else.
[[nodiscard]] Bytes otherwise()
{
    return op(0x05);
}

/// The debug listing of a function (i32) -> () with body @p body.
[[nodiscard]] std::string debugListing(Bytes const& body)
{
    return listingOf(functionOf({ binary::I32 }, {}, {}, body), Debug);
}

/// How many bytes the temporaries of the hostile shapes below may take.
constexpr auto Temporaries = uint64_t { 32 } * 1024 * 1024;

} // namespace

TEST_CASE("DebugLowering.nothingIsMergedAcrossAStop")
{
    // (local.set 0 (i32.add (local.get 0) (i32.const 1))): one operation in production code.
    auto const increment =
        functionOf({ binary::I32 }, {}, {}, code({ localGet(0), i32Const(1), op(0x6A), localSet(0) }));
    CHECK(listingOf(increment, Debug)
          == "debug.stop #0, #0\n"
             "move64 s1, s0\n"
             "debug.stop #1, #1\n"
             "const64 s2, #1\n"
             "debug.stop #2, #2\n"
             "i32.add s1, s1, s2\n"
             "debug.stop #3, #3\n"
             "move64 s0, s1\n"
             "debug.stop #4, #4\n"
             "return s1\n");
}

TEST_CASE("DebugLowering.noFusedOperationInAnyForm")
{
    // Each shape is one operation in production code: a comparison with its br_if or if, a load with the add
    // of its address, a mul with the add of its product, a result with its local.tee.
    auto const debugOperations = [](ModuleBuilder const& module) {
        auto operations = operationsOf(*lowered(validated(module), Debug));
        REQUIRE(operations.erase(OperationId::DebugStop) == 1);
        return operations;
    };
    using Operations = std::set<OperationId>;
    auto const twoParams = [](Bytes const& body) {
        return functionOf({ binary::I32, binary::I32 }, {}, {}, body);
    };
    CHECK(debugOperations(
              twoParams(code({ { 0x02, 0x40 }, localGet(0), localGet(1), op(0x48), brIf(0), { 0x0B } })))
          == Operations { OperationId::Move64, OperationId::I32LtS, OperationId::BrIf, OperationId::Return });
    CHECK(debugOperations(
              twoParams(code({ { 0x03, 0x40 }, localGet(0), i32Const(3), op(0x48), brIf(0), { 0x0B } })))
          == Operations { OperationId::Move64,
                          OperationId::Const64,
                          OperationId::I32LtS,
                          OperationId::BrIfLoop,
                          OperationId::Return });
    CHECK(debugOperations(twoParams(code({ localGet(0), op(0x45), { 0x04, 0x40 }, { 0x0B } })))
          == Operations { OperationId::Move64, OperationId::I32Eqz, OperationId::If, OperationId::Return });
    auto load = twoParams(code(
        { localGet(0), localGet(1), op(0x6A), memoryInstruction(binary::Opcode::I32Load, 4), localSet(0) }));
    load.memory(binary::Limits { .min = 1, .max = std::nullopt });
    CHECK(debugOperations(load)
          == Operations {
              OperationId::Move64, OperationId::I32Add, OperationId::I32Load, OperationId::Return });
    CHECK(
        debugOperations(twoParams(
            code({ localGet(0), localGet(1), localGet(1), op(0x6C), op(0x6A), op(0x22, 0), drop() })))
        == Operations { OperationId::Move64, OperationId::I32Mul, OperationId::I32Add, OperationId::Return });
}

TEST_CASE("DebugLowering.everyStopIsASiteWithTheWholeStack")
{
    // Values of every width and kind, a call's run of results, partly popped, and a block's params and
    // results.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { binary::I32, binary::FuncRef, binary::V128 }, .results = {} });
    builder.type(FuncType { .params = {}, .results = { binary::I64, binary::FuncRef, binary::I32 } });
    builder.type(
        FuncType { .params = { binary::I64, binary::FuncRef }, .results = { binary::I64, binary::FuncRef } });
    builder.function(0,
                     { binary::F64 },
                     code({ localGet(2),    // 0
                            localGet(1),    // 1
                            i32Const(5),    // 2
                            call(1),        // 3
                            { 0x04, 0x02 }, // 4: if (type 2), the call's i32 its condition
                            nop(),          // 5
                            br(0),          // 6
                            otherwise(),    // 7: dead
                            nop(),          // 8
                            br(0),          // 9
                            { 0x0B },       // 10: dead
                            nop(),          // 11
                            drop(),         // 12
                            drop(),         // 13
                            drop(),         // 14
                            drop(),         // 15
                            drop() }));     // 16
    builder.function(1, {}, code({ i64Const(1), { 0xD0, 0x70 }, i32Const(1) }));
    auto const module = validated(builder);
    auto const debug = lowered(module, Debug);
    checkStops(module->module(), *debug);
    auto const& function = debug->functions().front();
    using Kinds = std::vector<binary::ValueKind>;
    using enum binary::ValueKind;
    CHECK(stackAt(module->module(), function, 0).empty());
    CHECK(stackAt(module->module(), function, 1) == Kinds { V128 });
    CHECK(stackAt(module->module(), function, 3) == Kinds { V128, Ref, I32 });
    CHECK(stackAt(module->module(), function, 4) == Kinds { V128, Ref, I32, I64, Ref, I32 });
    CHECK(stackAt(module->module(), function, 5) == Kinds { V128, Ref, I32, I64, Ref });
    CHECK(stackAt(module->module(), function, 8) == Kinds { V128, Ref, I32, I64, Ref });
    CHECK(stackAt(module->module(), function, 11) == Kinds { V128, Ref, I32, I64, Ref });
    CHECK(stackAt(module->module(), function, 13) == Kinds { V128, Ref, I32, I64 });
    CHECK(stackAt(module->module(), function, 17).empty());
}

TEST_CASE("DebugLowering.aBranchLandsAfterItsBlocksEndStop")
{
    SECTION("br_if to a block: only the fall-through executes the end")
    {
        CHECK(debugListing(code({ { 0x02, 0x40 }, localGet(0), brIf(0), nop(), { 0x0B } }))
              == "debug.stop #0, #0\n"
                 "debug.stop #1, #1\n"
                 "move64 s1, s0\n"
                 "debug.stop #2, #2\n"
                 "br_if s1 → @15\n"
                 "debug.stop #3, #3\n"
                 "debug.stop #4, #4\n"
                 "debug.stop #5, #5\n"
                 "return s1\n");
    }
    SECTION("br_if to the function's body: it returns, and executes no end")
    {
        CHECK(debugListing(code({ localGet(0), brIf(0) }))
              == "debug.stop #0, #0\n"
                 "move64 s1, s0\n"
                 "debug.stop #1, #1\n"
                 "br_if s1 → @11\n"
                 "debug.stop #2, #2\n"
                 "return s1\n");
    }
    SECTION("br_if with a value: its one move is the branch's own, past the end's stop")
    {
        // (block (result i32) (i32.const 99) (local.get 0) (local.get 0) (br_if 0) (drop)): the branch
        // leaves 99 behind.
        CHECK(debugListing(code({ { 0x02, 0x7F },
                                  i32Const(99),
                                  localGet(0),
                                  localGet(0),
                                  brIf(0),
                                  drop(),
                                  { 0x0B },
                                  drop() }))
              == "debug.stop #0, #0\n"
                 "debug.stop #1, #1\n"
                 "const64 s1, #99\n"
                 "debug.stop #2, #2\n"
                 "move64 s2, s0\n"
                 "debug.stop #3, #3\n"
                 "move64 s3, s0\n"
                 "debug.stop #4, #4\n"
                 "br_if.move s3, s1, s2, #1 → @25\n"
                 "debug.stop #5, #5\n"
                 "debug.stop #6, #6\n"
                 "debug.stop #7, #7\n"
                 "debug.stop #8, #8\n"
                 "return s1\n");
    }
    SECTION("br_on_null, with a value and the reference left where it does not branch")
    {
        // (block (result i32) (local.get 0) (local.get 0) (local.get 1) (br_on_null 0) (drop) (drop)).
        auto const module = functionOf({ binary::I32, binary::FuncRef },
                                       {},
                                       {},
                                       code({ { 0x02, 0x7F },
                                              localGet(0),
                                              localGet(0),
                                              localGet(1),
                                              { 0xD5, 0x00 },
                                              drop(),
                                              drop(),
                                              { 0x0B },
                                              drop() }));
        CHECK(listingOf(module, Debug)
              == "debug.stop #0, #0\n"
                 "debug.stop #1, #1\n"
                 "move64 s3, s0\n"
                 "debug.stop #2, #2\n"
                 "move64 s4, s0\n"
                 "debug.stop #3, #3\n"
                 "move128 s5, s1\n"
                 "debug.stop #4, #4\n"
                 "br_on_null.move s5, s3, s4, #1 → @26\n"
                 "debug.stop #5, #5\n"
                 "debug.stop #6, #6\n"
                 "debug.stop #7, #7\n"
                 "debug.stop #8, #8\n"
                 "debug.stop #9, #9\n"
                 "return s3\n");
    }
    SECTION("br_on_non_null, whose reference goes with the branch alone")
    {
        // (block (result funcref) (local.get 0) (br_on_non_null 0) (local.get 0)).
        auto const module =
            functionOf({ binary::FuncRef },
                       {},
                       {},
                       code({ { 0x02, 0x70 }, localGet(0), { 0xD6, 0x00 }, localGet(0), { 0x0B }, drop() }));
        CHECK(listingOf(module, Debug)
              == "debug.stop #0, #0\n"
                 "debug.stop #1, #1\n"
                 "move128 s2, s0\n"
                 "debug.stop #2, #2\n"
                 "br_on_non_null s2 → @17\n"
                 "debug.stop #3, #3\n"
                 "move128 s2, s0\n"
                 "debug.stop #4, #4\n"
                 "debug.stop #5, #5\n"
                 "debug.stop #6, #6\n"
                 "return s2\n");
    }
    SECTION("br to a loop: past the loop's stop, which runs once")
    {
        CHECK(debugListing(code({ { 0x03, 0x40 }, localGet(0), brIf(0), { 0x0B } }))
              == "debug.stop #0, #0\n"
                 "debug.stop #1, #1\n"
                 "move64 s1, s0\n"
                 "debug.stop #2, #2\n"
                 "br_if.loop s1 → @2\n"
                 "debug.stop #3, #3\n"
                 "debug.stop #4, #4\n"
                 "return s1\n");
    }
    SECTION("a br_table")
    {
        CHECK(debugListing(code({ { 0x02, 0x40 }, localGet(0), { 0x0E, 0x01, 0x00, 0x01 }, { 0x0B } }))
              == "debug.stop #0, #0\n"
                 "debug.stop #1, #1\n"
                 "move64 s1, s0\n"
                 "debug.stop #2, #2\n"
                 "br_table s1, s1, #0, #1 → @16 s1, @18 s1\n"
                 "debug.stop #4, #4\n"
                 "return s1\n");
    }
    SECTION("a catch clause, whose try_table's end is inside the handler")
    {
        // (block (try_table (catch_all 0) (call $f))): the clause goes on after the block's end, not at its
        // stop.
        auto builder = ModuleBuilder {};
        builder.type(FuncType {});
        builder.function(
            0, {}, code({ { 0x02, 0x40, 0x1F, 0x40, 0x01, 0x02, 0x00 }, call(0), { 0x0B, 0x0B } }));
        auto const module = lowered(validated(builder), Debug);
        auto const& function = module->functions().front();
        auto const stops = stopsOf(function);
        REQUIRE(stoppedInstructionsOf(function) == std::vector<uint32_t> { 0, 1, 2, 3, 4, 5 });
        REQUIRE(function.catches.size() == 1);
        CHECK(function.catches.front().target == stops[5].offset);
        // The stop of each instruction is in the try_table and the labels the instruction is executed in.
        auto const siteOf = [&](uint32_t instruction) {
            return *std::ranges::find(function.sites, stops[instruction].offset, [](auto const& record) {
                return std::size_t { record.codeOffset };
            });
        };
        CHECK(siteOf(1).innermostHandler == isoline::interpreter::NoHandler);
        CHECK(siteOf(1).labelDepth == 1);
        CHECK(siteOf(2).innermostHandler == 0);
        CHECK(siteOf(3).innermostHandler == 0);
        CHECK(siteOf(3).labelDepth == 2);
        CHECK(siteOf(4).innermostHandler == isoline::interpreter::NoHandler);
        CHECK(siteOf(4).labelDepth == 1);
    }
}

TEST_CASE("DebugLowering.elseAndAnIfWithoutElseReachTheEndStop")
{
    SECTION("the then branch executes the else, which goes to the end")
    {
        CHECK(debugListing(ifOnLocal0(code({ nop(), otherwise(), nop() })))
              == "debug.stop #0, #0\n"
                 "move64 s1, s0\n"
                 "debug.stop #1, #1\n"
                 "if s1 → @15\n"
                 "debug.stop #2, #2\n"
                 "debug.stop #3, #3\n"
                 "jump → @17\n"
                 "debug.stop #4, #4\n"
                 "debug.stop #5, #5\n"
                 "debug.stop #6, #6\n"
                 "return s1\n");
    }
    SECTION("a zero condition without an else goes to the end")
    {
        CHECK(debugListing(ifOnLocal0(nop()))
              == "debug.stop #0, #0\n"
                 "move64 s1, s0\n"
                 "debug.stop #1, #1\n"
                 "if s1 → @11\n"
                 "debug.stop #2, #2\n"
                 "debug.stop #3, #3\n"
                 "debug.stop #4, #4\n"
                 "return s1\n");
    }
    SECTION("also where the then branch leaves by a br, past the end's stop")
    {
        CHECK(debugListing(ifOnLocal0(br(0)))
              == "debug.stop #0, #0\n"
                 "move64 s1, s0\n"
                 "debug.stop #1, #1\n"
                 "if s1 → @13\n"
                 "debug.stop #2, #2\n"
                 "jump → @15\n"
                 "debug.stop #3, #3\n"
                 "debug.stop #4, #4\n"
                 "return s1\n");
    }
    SECTION("a dead else branch leaves the end to the then branch")
    {
        CHECK(debugListing(ifOnLocal0(code({ nop(), otherwise(), br(0) })))
              == "debug.stop #0, #0\n"
                 "move64 s1, s0\n"
                 "debug.stop #1, #1\n"
                 "if s1 → @15\n"
                 "debug.stop #2, #2\n"
                 "debug.stop #3, #3\n"
                 "jump → @19\n"
                 "debug.stop #4, #4\n"
                 "jump → @21\n"
                 "debug.stop #5, #5\n"
                 "debug.stop #6, #6\n"
                 "return s1\n");
    }
    SECTION("the result of either branch is in the if's slot at the end's stop")
    {
        // (if (result i32) (local.get 0) (then (i32.const 1)) (else (i32.const 2)))
        auto const chooses = functionOf(
            { binary::I32 },
            { binary::I32 },
            {},
            code({ localGet(0), { 0x04, 0x7F }, i32Const(1), otherwise(), i32Const(2), { 0x0B } }));
        CHECK(listingOf(chooses, Debug)
              == "debug.stop #0, #0\n"
                 "move64 s1, s0\n"
                 "debug.stop #1, #1\n"
                 "if s1 → @18\n"
                 "debug.stop #2, #2\n"
                 "const64 s1, #1\n"
                 "debug.stop #3, #3\n"
                 "jump → @23\n"
                 "debug.stop #4, #4\n"
                 "const64 s1, #2\n"
                 "debug.stop #5, #5\n"
                 "debug.stop #6, #6\n"
                 "return s1\n");
    }
}

TEST_CASE("DebugLowering.deadInstructionsHaveNoStop")
{
    // Both functions alike: a block left by a br, dead code after it with a block of its own, the block's
    // end, which nothing executes, an if both of whose branches leave, then a return and the dead end of the
    // body.
    auto const body = code({ { 0x02, 0x40 }, // 0
                             br(0),          // 1
                             { 0x02, 0x40 }, // 2: dead
                             nop(),          // 3: dead
                             { 0x0B },       // 4: dead
                             { 0x0B },       // 5: dead
                             localGet(0),    // 6
                             { 0x04, 0x40 }, // 7
                             br(0),          // 8
                             otherwise(),    // 9: dead
                             br(0),          // 10
                             { 0x0B },       // 11: dead
                             op(0x0F) });    // 12, and the dead end 13
    auto builder = functionOf({ binary::I32 }, {}, {}, body);
    builder.function(0, {}, body);
    auto const module = validated(builder);
    auto const debug = lowered(module, Debug);
    checkStops(module->module(), *debug);
    auto const reachable = std::vector<uint32_t> { 0, 1, 6, 7, 8, 10, 12 };
    REQUIRE(debug->functions().size() == 2);
    CHECK(stoppedInstructionsOf(debug->functions()[0]) == reachable);
    CHECK(stoppedInstructionsOf(debug->functions()[1]) == reachable);
    // Dead instructions count in the ordinals all the same: the second function's begin at 14.
    CHECK(ordinalsWithAStop(*debug)
          == std::vector<uint32_t> { 0, 1, 6, 7, 8, 10, 12, 14, 15, 20, 21, 22, 24, 26 });
}

TEST_CASE("DebugLowering.staysWithinItsBounds")
{
    namespace hostile = isoline::interpreter::testing;
    auto const check = [](ModuleBuilder const& builder) {
        auto const debug = loweredWithinTheBounds(builder, Temporaries, DebugCode::Emitted);
        auto const module = validated(builder);
        for (auto const& function: debug->functions())
        {
            auto const bounds = recordBounds(module->module().code[function.codeIndex], BodyForm::Debug);
            CHECK(function.sites.size() <= bounds.sites);
            CHECK(function.operands.size() <= bounds.operands);
        }
        // The published peak is budget enough.
        auto const bound = loweringPeakBound(*module, DebugCode::Emitted);
        auto const arena = arenaOf(bound);
        REQUIRE(lower(*module, Debug, arena).has_value());
        CHECK(arena->peak() <= bound);
        return debug;
    };
    SECTION("forwarded locals, constants and drops")
    {
        std::ignore = check(hostile::forwardedStack(5'000, 5'000, 50'000));
        std::ignore = check(hostile::constantsAndDrops(300'000));
    }
    SECTION("nested blocks, loops and ifs")
    {
        for (auto const opcode: { uint8_t { 0x02 }, uint8_t { 0x03 }, uint8_t { 0x04 } })
            std::ignore = check(hostile::nestedBlocks(10'000, opcode));
    }
    SECTION("branches that carry values")
    {
        std::ignore = check(hostile::branchesWithValues(1'000, 10'000));
        std::ignore = check(hostile::branchTableWithValues(1'000, 10'000));
        std::ignore = check(hostile::reenteredBlocks(100, 2'000, 0x02));
        std::ignore = check(hostile::reenteredBlocks(100, 2'000, 0x04));
    }
    SECTION("sites in and out of try_tables")
    {
        std::ignore = check(hostile::exnrefLocalsAroundCalls(5'000, 50'000));
        std::ignore = check(hostile::nestedTryTablesAroundCalls(5'000, 50'000));
    }
    SECTION("wide arithmetic, the most work and the most nodes per instruction")
    {
        auto const debug = check(hostile::wideArithmeticOverResults(200));
        // It comes this close: a bound of one less would not hold.
        CHECK(debug->stats().work
              > (isoline::interpreter::WorkPerDebugBodyUnit - 1) * debug->stats().bodyUnits);
    }
    SECTION("a br that moves its values, again and again")
    {
        // (block (result i32) (i32.const 0) (i32.const 1) (br 0)) (drop): seven words for each br.
        auto body = Bytes {};
        for ([[maybe_unused]] auto const index: std::views::iota(0, 10'000))
            body.insert(body.end(), { 0x02, 0x7F, 0x41, 0x00, 0x41, 0x01, 0x0C, 0x00, 0x0B, 0x1A });
        std::ignore = check(functionOf({}, {}, {}, body));
    }
}

TEST_CASE("DebugLowering.hostileShapesKeepTheirStacks")
{
    // Small ones, as the check walks the whole stack at every stop.
    namespace hostile = isoline::interpreter::testing;
    for (auto const& builder: { hostile::forwardedStack(9, 20, 20),
                                hostile::nestedBlocks(20, 0x02),
                                hostile::nestedBlocks(20, 0x03),
                                hostile::nestedBlocks(20, 0x04),
                                hostile::branchesWithValues(10, 10),
                                hostile::branchTableWithValues(10, 10),
                                hostile::reenteredBlocks(10, 10, 0x02),
                                hostile::reenteredBlocks(10, 10, 0x04),
                                hostile::exnrefLocalsAroundCalls(3, 3),
                                hostile::nestedTryTablesAroundCalls(5, 5),
                                hostile::wideArithmeticOverResults(1) })
    {
        auto const module = validated(builder);
        checkStops(module->module(), *lowered(module, Debug));
    }
}

TEST_CASE("DebugLowering.productionCodeHasNoStop")
{
    auto const module = validated(
        functionOf({ binary::I32 }, {}, {}, code({ localGet(0), i32Const(1), op(0x6A), localSet(0) })));
    auto const production = lowered(module);
    CHECK(production->debugCode() == DebugCode::Omitted);
    CHECK_FALSE(operationsOf(*production).contains(OperationId::DebugStop));
    CHECK(production->debugStops().empty());
    auto const debug = lowered(module, Debug);
    CHECK(debug->debugCode() == DebugCode::Emitted);
    CHECK(debug->debugStops().size() == 1);
}

TEST_CASE("DebugLowering.aFunctionHasOneBody")
{
    // An atomic.fence gives a function an observed body in production code, none in debug code.
    using isoline::interpreter::BodySet;
    auto const module =
        isoline::interpreter::testing::validatedRunnable(functionOf({}, {}, {}, Bytes { 0xFE, 0x03, 0x00 }));
    CHECK(lowered(module)->observedBodies().size() == 1);
    auto const debug = lowered(module, Debug);
    CHECK(debug->observedBodies().empty());
    CHECK(debug->bodies(BodySet::Observed).front() == &debug->functions().front());
    CHECK(debug->stats().observedBodyUnits == 0);
    CHECK(describe(debug->functions().front())
          == "debug.stop #0, #0\natomic.fence\ndebug.stop #1, #1\nreturn s0\n");
}

TEST_CASE("DebugLowering.aModuleOverBudgetInDebugFormOnlyIsRefused")
{
    auto body = Bytes {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 1'000))
        body.insert(body.end(), { 0x41, 0x01, 0x1A }); // i32.const 1, drop
    auto const module = validated(functionOf({}, {}, {}, body));
    auto const budget = loweringPeakBound(*module);
    CHECK(lower(*module, LoweringConfig {}, arenaOf(budget)).has_value());
    auto const arena = arenaOf(budget);
    auto const refused = lower(*module, Debug, arena);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().reason == LoweringFailure::Budget);
    CHECK(refused.error().codeIndex == 0);
    CHECK(refused.error().limit == budget);
    CHECK(arena->peak() <= budget);
    CHECK(arena->charged() == 0);
}
