// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/BranchHints.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/binary/testing/Code.hpp>
#include <isoline/binary/testing/ModuleBuilder.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Printer.hpp>
#include <isoline/compiler/intermediate/TruncationBounds.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/translation/NumericRules.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/compiler/translation/VectorTranslation.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/numerics/Float.hpp>
#include <isoline/runtime/ContextSlot.hpp>
#include <isoline/runtime/CountingArena.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::FeatureSet;
using isoline::binary::AddressType;
using isoline::binary::ExternRef;
using isoline::binary::F32;
using isoline::binary::FuncType;
using isoline::binary::I32;
using isoline::binary::I64;
using isoline::binary::Limits;
using isoline::binary::MemoryType;
using isoline::binary::Sharing;
using isoline::binary::ValueType;
using isoline::binary::testing::br;
using isoline::binary::testing::brIf;
using isoline::binary::testing::Bytes;
using isoline::binary::testing::call;
using isoline::binary::testing::code;
using isoline::binary::testing::drop;
using isoline::binary::testing::encodeName;
using isoline::binary::testing::encodeU32;
using isoline::binary::testing::i32Const;
using isoline::binary::testing::localGet;
using isoline::binary::testing::localSet;
using isoline::binary::testing::loop;
using isoline::binary::testing::ModuleBuilder;
using isoline::binary::testing::unreachable;
using isoline::compiler::CompileCancellation;
using isoline::compiler::CompileError;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::CompileLimits;
using isoline::compiler::ObserverPolls;
using isoline::compiler::PoolCheck;
using isoline::compiler::intermediate::BlockId;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Hotness;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::print;
using isoline::compiler::intermediate::TruncationBoundTable;
using isoline::compiler::translation::ModuleIndex;
using isoline::compiler::translation::NumericRunTable;
using isoline::compiler::translation::PoolEntries;
using isoline::compiler::translation::ReservationCeiling;
using isoline::compiler::translation::translate;
using isoline::compiler::translation::TranslationInput;
using isoline::compiler::translation::translationPoolCap;
using isoline::runtime::ExecutionMode;
using isoline::validate::ValidatedModule;
using namespace isoline::compiler::translation::testing;

TEST_CASE("Translator.entryPollsThenEntersTheFrame")
{
    // The callee's entry in the reference's order: the poll, the frame, then the three context values,
    // then each declared local's zero, a reference local the null of its own heap (extern is heap 1,
    // func heap 0). The exit leaves the frame before returning; the countdown is the one the execution state
    // holds, so it stores nothing.
    auto builder = oneFunction(FuncType { .params = { I32 }, .results = { I32 } },
                               { I64, ExternRef, isoline::binary::FuncRef, I64 },
                               localGet(0));
    builder.memory(Limits { .min = 1, .max = std::nullopt });
    auto const translated = translateOf(builder);
    auto const cost = std::to_string(translated->module->frameCost(0));
    CHECK(translated->text()
          == "b0(v0:i32):\n"
             "  poll_stored [site=0]\n"
             "  enter_frame [frame_cost="
                 + cost
                 + "]\n"
                   "  v1 = load_context [field=step_countdown, type=i64]\n"
                   "  v2 = load_context [field=memory0_base, type=ptr]\n"
                   "  v3 = load_context [field=memory0_bound, type=i64]\n"
                   "  v4 = i64.const [value=0]\n"
                   "  v5 = ref.null [heap=4]\n"
                   "  v6 = ref.null [heap=3]\n"
                   "  leave_frame [frame_cost="
                 + cost
                 + "]\n"
                   "  return v0\n");
}

TEST_CASE("Translator.returnsStoreTheCountdownOnlyWhenItChanged")
{
    // A return stores the countdown for its caller only when the execution state may hold another: after a
    // loop's polls counted it down, or past a merge of a path that did; not where it holds the one loaded at
    // the entry or reloaded after a call (which stored it before), nor past a merge of paths that each held
    // the one they pass.
    struct Row
    {
        std::string_view name;
        Bytes body;
        std::ptrdiff_t stores;
    };
    auto const rows = std::to_array<Row>({
        { "straight-line", code({ localGet(0) }), 0 },
        { "after a call", code({ localGet(0), call(0) }), 0 },
        { "after a loop", code({ { 0x03, 0x40 }, localGet(0), { 0x0D, 0x00, 0x0B }, localGet(0) }), 1 },
        { "after an if/else",
          code({ localGet(0), { 0x04, 0x7F }, localGet(0), { 0x05 }, i32Const(1), { 0x0B } }),
          0 },
        { "after an if/else with a loop in one arm",
          code({ localGet(0),
                 { 0x04, 0x7F },
                 { 0x03, 0x40 },
                 localGet(0),
                 { 0x0D, 0x00, 0x0B },
                 localGet(0),
                 { 0x05 },
                 i32Const(1),
                 { 0x0B } }),
          1 },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const translated =
            translateOf(oneFunction(FuncType { .params = { I32 }, .results = { I32 } }, {}, row.body));
        auto const text = translated->text();
        INFO(text);
        // The returns that store: a leave_frame whose line follows a store_context's.
        auto stores = std::ptrdiff_t { 0 };
        for (auto at = text.find("  leave_frame"); at != std::string::npos;
             at = text.find("  leave_frame", at + 1))
        {
            auto const previous = text.rfind('\n', at - 2); // at − 1 ends the line before
            auto const line =
                text.substr(previous == std::string::npos ? 0 : previous + 1, at - previous - 1);
            if (line.starts_with("  store_context"))
                ++stores;
        }
        CHECK(stores == row.stores);
    }
}

TEST_CASE("Translator.loopHeaderHasParametersOnlyForAssignedLocals")
{
    // Of three locals the loop assigns only local 1: its header takes local 1 and the countdown (no
    // memory, so no base or bound), and the back edge polls in a block of its own.
    auto const translated =
        translateOf(oneFunction(FuncType { .params = { I32 }, .results = {} },
                                { I32, I32 },
                                loop(code({ i32Const(7), localSet(1), localGet(0), brIf(0) }))));
    CHECK(translated->text()
          == "b0(v0:i32):\n"
             "  poll_stored [site=0]\n"
             "  enter_frame [frame_cost="
                 + std::to_string(translated->module->frameCost(0))
                 + "]\n"
                   "  v1 = load_context [field=step_countdown, type=i64]\n"
                   "  v2 = i32.const [value=0]\n"
                   "  jump b1(v2, v1)\n"
                   "b1(v3:i32, v4:i64):\n"
                   "  v5 = i32.const [value=7]\n"
                   "  branch v0, b3(), b2()\n"
                   "b2():\n"
                   "  store_context v4 [field=step_countdown]\n"
                   "  leave_frame [frame_cost="
                 + std::to_string(translated->module->frameCost(0))
                 + "]\n"
                   "  return\n"
                   "b3():\n"
                   "  v6 = interrupt_flag_address\n"
                   "  v7 = poll v4, v6 [site=1]\n"
                   "  jump b1(v5, v7)\n");
}

TEST_CASE("Translator.trivialMergeHasNoParameter")
{
    SECTION("nothing differs: the end takes no parameter")
    {
        auto const translated = translateOf(oneFunction(
            FuncType { .params = { I32 }, .results = { I32 } },
            {},
            code({ isoline::binary::testing::block(code({ localGet(0), brIf(0) })), localGet(0) })));
        auto const text = translated->text();
        CHECK(countOf(text, "jump b2(v0") == 0);
        CHECK(text.contains("b2():\n"));
    }
    SECTION("an assigned local that differs takes one, one that does not none")
    {
        // Local 1 is 5 on the br_if's edge and 6 on the fallthrough; local 2 is 9 on both.
        auto const translated =
            translateOf(oneFunction(FuncType { .params = { I32 }, .results = { I32 } },
                                    { I32, I32 },
                                    code({ isoline::binary::testing::block(code({ i32Const(9),
                                                                                  localSet(2),
                                                                                  i32Const(5),
                                                                                  localSet(1),
                                                                                  localGet(0),
                                                                                  brIf(0),
                                                                                  i32Const(6),
                                                                                  localSet(1) })),
                                           localGet(1),
                                           localGet(2),
                                           { 0x6A } })));
        auto const text = translated->text();
        INFO(text);
        // b1 is the br_if's continuation, b2 the end: one parameter, for local 1; local 2 is the 9.
        CHECK(text.contains("  v3 = i32.const [value=9]\n"
                            "  v4 = i32.const [value=5]\n"
                            "  branch v0, b2(v4), b1()\n"
                            "b1():\n"
                            "  v5 = i32.const [value=6]\n"
                            "  jump b2(v5)\n"
                            "b2(v6:i32):\n"
                            "  v7 = i32.add v6, v3\n"));
    }
}

TEST_CASE("Translator.everyLoopEdgePolls")
{
    // br_if, br_table (twice to the loop) and br, each to the loop: every edge into the header but the
    // entry's comes from a block that polls at LoopBackEdge, and no block that branches or switches does.
    auto const translated = translateOf(oneFunction(
        FuncType { .params = { I32 }, .results = {} },
        {},
        loop(code(
            { localGet(0),
              brIf(0),
              isoline::binary::testing::block(code({ localGet(0), { 0x0E, 0x03, 0x01, 0x00, 0x01, 0x01 } })),
              br(0) }))));
    auto const& function = *translated->function;
    auto const header = BlockId { 1 };
    auto edges = 0;
    for (auto const index: std::views::iota(uint32_t { 1 }, function.blockCount()))
    {
        auto const block = BlockId { index };
        auto const successors = function.successors(block);
        if (!std::ranges::contains(successors, header))
            continue;
        ++edges;
        INFO("block " << index << "\n" << print(function));
        auto const& instructions = function.block(block).instructions;
        CHECK(std::ranges::any_of(instructions, [&](uint32_t instruction) {
            auto const& polled = function.instruction(instruction);
            return polled.operation == Operation::Poll
                   && function.immediates(polled.immediates)[0]
                          == std::to_underlying(isoline::runtime::PollSite::LoopBackEdge);
        }));
        CHECK(function.instruction(*function.terminator(block)).operation == Operation::Jump);
    }
    CHECK(edges == 3); // br_if's, br_table's (one for both of its entries) and br's
    CHECK(instructionsOf(function, Operation::Poll).size() == 3);
    CHECK_FALSE(function.block(header).instructions.empty());
    CHECK(std::ranges::none_of(function.block(header).instructions, [&](uint32_t instruction) {
        return function.instruction(instruction).operation == Operation::Poll;
    }));
}

TEST_CASE("Translator.stepCountdownIsALoopParameter")
{
    // (loop (call $f) (br 0)): the header takes the countdown, stores it before the call and reloads it
    // after; the back edge polls what the call left.
    // The call is a safepoint, as every call of a compile that holds garbage collection is (P20 Decision D5).
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("env", "f", 0).function(0, {}, loop(code({ call(0), br(0) })));
    auto const translated = translateOf(builder);
    auto const text = translated->text();
    INFO(text);
    CHECK(text.contains("b1(v1:i64):\n"
                        "  store_context v1 [field=step_countdown]\n"
                        "  call_import {} [function=0, roots=0, opaque=0, label_depth=1, "
                        "handler=4294967295]\n"
                        "  v2 = load_context [field=step_countdown, type=i64]\n"
                        "  jump b2()\n"
                        "b2():\n"
                        "  v3 = interrupt_flag_address\n"
                        "  v4 = poll v2, v3 [site=1]\n"
                        "  jump b1(v4)\n"));
}

namespace
{

/// One loop whose back edges are counted by how they poll (BackEdgePolls.hpp): the module's last function,
/// (param i32), is the loop; $f is a defined function of no params and results, unless the row imports it.
struct BackEdgeRow
{
    std::string_view name;                                ///< What it shows.
    std::string wat;                                      ///< The module.
    uint32_t codeIndex = 1;                               ///< The loop function, by its code index.
    ExecutionMode mode = ExecutionMode::Production;       ///< The compile's mode.
    ObserverPolls observerPolls = ObserverPolls::Omitted; ///< The compile's observer polls.
    std::size_t interruptTested = 0;                      ///< Back edges polled with `poll`.
    std::size_t countdownOnly = 0;                        ///< Back edges polled with `poll_countdown`.
};

/// The module of a defined `$f`, a tag `$t` and the loop function whose body is @p loop.
std::string moduleAround(std::string_view loop)
{
    return std::format("(module (type $v (func)) (tag $t) (table 1 funcref) (elem declare func $f)"
                       " (func $f (type $v)) (func (param i32) {}))",
                       loop);
}

} // namespace

TEST_CASE("Translator.aLoopThatAlwaysCallsLeavesTheInterruptToTheCallee")
{
    // #42 item 1: in Production code without observer polls, a back edge that a call of a defined function
    // dominates within its loop's body charges its step but leaves the interrupt flag to that callee's entry
    // poll, which every iteration runs before it. Every other back edge tests both, whichever instruction
    // makes it (br, br_if, br_table, a try_table catch clause), and only a direct call of a defined function
    // covers.
    auto const calling = moduleAround("(loop $l (call $f) (br $l))");
    auto const rows = std::vector<BackEdgeRow> {
        { .name = "a call on every path", .wat = calling, .countdownOnly = 1 },
        { .name = "a br_if after the call",
          .wat = moduleAround("(loop $l (call $f) (br_if $l (local.get 0)))"),
          .countdownOnly = 1 },
        { .name = "a call on a conditional path",
          .wat = moduleAround("(loop $l (if (local.get 0) (then (call $f))) (br $l))"),
          .interruptTested = 1 },
        { .name = "a back edge before the call",
          .wat = moduleAround("(loop $l (br_if $l (local.get 0)) (call $f) (br $l))"),
          .interruptTested = 1,
          .countdownOnly = 1 },
        { .name = "a call in a block of the body",
          .wat = moduleAround("(loop $l (block (call $f)) (br $l))"),
          .interruptTested = 1 },
        { .name = "an inner loop after the call, which calls nothing",
          .wat = moduleAround("(loop $l (call $f) (loop $i (br_if $i (local.get 0))) (br $l))"),
          .interruptTested = 1,
          .countdownOnly = 1 },
        { .name = "a br_table to the loop before the call",
          .wat = moduleAround("(loop $l (block $b (br_table $l $b (local.get 0))) (call $f) (br $l))"),
          .interruptTested = 1,
          .countdownOnly = 1 },
        { .name = "a br_table to the loop after the call",
          .wat = moduleAround("(loop $l (call $f) (block $b (br_table $l $b (local.get 0))) (br $l))"),
          .countdownOnly = 2 },
        { .name = "a catch clause to the loop before the call",
          .wat = moduleAround(
              "(loop $l (try_table (catch_all $l) (if (local.get 0) (then (throw $t)))) (call $f) (br $l))"),
          .interruptTested = 1,
          .countdownOnly = 1 },
        { .name = "a catch clause to the loop after the call",
          .wat = moduleAround(
              "(loop $l (call $f) (try_table (catch_all $l) (if (local.get 0) (then (throw $t)))) (br $l))"),
          .countdownOnly = 2 },
        { .name = "a call of an import",
          .wat = R"((module (import "env" "f" (func $f)) (func (param i32) (loop $l (call $f) (br $l)))))",
          .codeIndex = 0,
          .interruptTested = 1 },
        { .name = "a call_indirect",
          .wat = "(module (type $v (func)) (table 1 funcref) (elem (i32.const 0) $f) (func $f (type $v))"
                 " (func (param i32) (loop $l (call_indirect (type $v) (i32.const 0)) (br $l))))",
          .interruptTested = 1 },
        { .name = "a call_ref",
          .wat = moduleAround("(loop $l (call_ref $v (ref.func $f)) (br $l))"),
          .interruptTested = 1 },
        { .name = "Deterministic",
          .wat = calling,
          .mode = ExecutionMode::Deterministic,
          .interruptTested = 1 },
        { .name = "with observer polls",
          .wat = calling,
          .observerPolls = ObserverPolls::Emitted,
          .interruptTested = 1 },
    };
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const bytes = isoline::text::compileText(row.wat, isoline::text::TextLimits {});
        INFO((bytes ? std::string {} : isoline::text::specMessage(bytes.error())));
        REQUIRE(bytes.has_value());
        auto const translated = translateOf(
            *bytes,
            Options { .mode = row.mode, .codeIndex = row.codeIndex, .observerPolls = row.observerPolls });
        REQUIRE(translated->function.has_value());
        auto const text = translated->text();
        INFO(text);
        CHECK(countOf(text, " = poll v") == row.interruptTested);
        CHECK(countOf(text, " = poll_countdown v") == row.countdownOnly);
        // A function whose back edges all leave the flag to a callee needs no flag address at all.
        CHECK(text.contains("interrupt_flag_address") == (row.interruptTested > 0));
    }
}

TEST_CASE("Translator.aCallOfALeafKeepsTheContext")
{
    // #42: a callee of MVP instructions with no loop, no call and no memory.grow charges its entry's step and
    // nothing else, so its caller keeps every context value and takes the countdown as one less
    // (countdown_past_entry) instead of reloading the context. Any other callee's call reloads it.
    struct Row
    {
        std::string_view name;
        std::string_view callee; ///< `$f`'s body, of type (param i32) (result i32).
        bool reloads = false;    ///< Whether the call reloads the context.
    };
    auto const rows = std::to_array<Row>({
        { .name = "an empty callee", .callee = "(local.get 0)" },
        { .name = "branches, memory and globals",
          .callee = "(block (br_if 0 (local.get 0))) (global.set $g (i32.load (local.get 0)))"
                    " (if (result i32) (local.get 0) (then (i32.const 1)) (else (i32.const 2)))" },
        { .name = "a loop", .callee = "(loop $l (br_if $l (local.get 0))) (local.get 0)", .reloads = true },
        { .name = "a call", .callee = "(call $f (local.get 0))", .reloads = true },
        { .name = "a call_indirect",
          .callee = "(call_indirect (param i32) (result i32) (local.get 0) (i32.const 0))",
          .reloads = true },
        { .name = "memory.grow", .callee = "(memory.grow (local.get 0))", .reloads = true },
        { .name = "an instruction of a later proposal",
          .callee = "(i32.extend8_s (local.get 0))",
          .reloads = true },
    });
    for (auto const& row: rows)
    {
        INFO(row.name);
        auto const wat =
            std::format("(module (memory 1) (global $g (mut i32) (i32.const 0)) (table 1 funcref)"
                        " (func $f (param i32) (result i32) {})"
                        " (func (param i32) (result i32) (call $f (local.get 0)))"
                        " (func (param i32) (result i32) (local.get 0)))",
                        row.callee);
        auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
        INFO((bytes ? std::string {} : isoline::text::specMessage(bytes.error())));
        REQUIRE(bytes.has_value());
        auto const caller = translateOf(*bytes, Options { .codeIndex = 1 });
        REQUIRE(caller->function.has_value());
        auto const text = caller->text();
        INFO(text);
        // The entry loads the context, as a function without calls does; a reload loads it all again.
        auto const plain = translateOf(*bytes, Options { .codeIndex = 2 });
        REQUIRE(plain->function.has_value());
        auto const entryLoads = countOf(plain->text(), " = load_context");
        CHECK(countOf(text, " = load_context") == entryLoads * (row.reloads ? 2U : 1U));
        CHECK(countOf(text, " = countdown_past_entry v") == (row.reloads ? 0U : 1U));
    }
}

TEST_CASE("Translator.anEdgeStoresTheCountdownForItselfAlone")
{
    // (loop (br_if 1 (local.get 0)) (unreachable)): the taken br_if returns, in an edge block of its own
    // whose return stores the countdown; the continuation's trap names it to its trap path, as the edge's
    // store is no store on the continuation's path. (Found by the spec suite on compiled code:
    // multi-memory/store2.)
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} })
        .function(0, {}, loop(code({ localGet(0), brIf(1), unreachable() })));
    auto const translated = translateOf(builder);
    auto const text = translated->text();
    INFO(text);
    CHECK(text.contains("b2():\n"
                        "  trap_countdown v2\n"
                        "  trap [trap=0]\n"));
}

TEST_CASE("Translator.deterministicCanonicalizes")
{
    auto const builder = oneFunction(FuncType { .params = { F32, F32 }, .results = { F32 } },
                                     {},
                                     code({ localGet(0), localGet(1), { 0x92 }, { 0x8B } }));
    auto const deterministic = translateOf(builder, Options { .mode = ExecutionMode::Deterministic });
    auto const production = translateOf(builder, Options { .mode = ExecutionMode::Production });
    // f32.add may make a NaN and is canonicalized; f32.abs keeps its operand's bits and is not.
    CHECK(deterministic->text().contains("  v3 = f32.add v0, v1\n"
                                         "  v4 = canonicalize_nan v3\n"
                                         "  v5 = f32.abs v4\n"));
    CHECK(countOf(deterministic->text(), "canonicalize_nan") == 1);
    CHECK(countOf(production->text(), "canonicalize_nan") == 0);
}

TEST_CASE("Translator.divisionChecks")
{
    SECTION("div_s: a zero divisor, then the minimum divided by -1")
    {
        auto const translated =
            translateOf(oneFunction(FuncType { .params = { I32, I32 }, .results = { I32 } },
                                    {},
                                    code({ localGet(0), localGet(1), { 0x6D } })));
        CHECK(translated->text().contains("  v3 = i32.eqz v1\n"
                                          "  trap_if v3 [trap=1]\n"
                                          "  v4 = i32.const [value=2147483648]\n"
                                          "  v5 = i32.const [value=4294967295]\n"
                                          "  v6 = i32.eq v0, v4\n"
                                          "  v7 = i32.eq v1, v5\n"
                                          "  v8 = i32.and v6, v7\n"
                                          "  trap_if v8 [trap=2]\n"
                                          "  v9 = i32.div_s v0, v1\n"));
    }
    SECTION("rem_s, div_u and rem_u: a zero divisor only")
    {
        for (auto const opcode: { uint8_t { 0x6F }, uint8_t { 0x6E }, uint8_t { 0x82 } })
        {
            auto const type = opcode == 0x82 ? I64 : I32;
            auto const translated =
                translateOf(oneFunction(FuncType { .params = { type, type }, .results = { type } },
                                        {},
                                        code({ localGet(0), localGet(1), { opcode } })));
            auto const text = translated->text();
            INFO(text);
            CHECK(countOf(text, "trap_if") == 1);
            CHECK(countOf(text, "[trap=1]") == 1);
        }
    }
    SECTION("a trap site stores a countdown a loop's poll changed, once")
    {
        // In the loop body the countdown is the header's parameter: each trap site names it to its trap
        // path, which stores it as it traps; the exit stores it.
        auto const translated = translateOf(oneFunction(FuncType { .params = { I32, I32 }, .results = {} },
                                                        {},
                                                        loop(code({ localGet(0),
                                                                    localGet(1),
                                                                    { 0x6E },
                                                                    drop(),
                                                                    localGet(0),
                                                                    localGet(1),
                                                                    { 0x6E },
                                                                    drop() }))));
        CHECK(countOf(translated->text(), "trap_countdown") == 2);
        CHECK(countOf(translated->text(), "store_context") == 1); // the exit's
    }
}

TEST_CASE("Translator.truncationChecksMatchTheReference")
{
    // A trapping truncation checks for a NaN, then for an operand outside its TruncationBoundTable row's
    // open interval. Each bound traps IntegerOverflow in the reference's kernel, and the float just
    // inside it converts: the interval is exactly what numerics::truncTrapping converts.
    using isoline::numerics::truncTrapping;
    using isoline::runtime::TrapCode;
    namespace runtime = isoline::runtime;
    using Kernel = std::function<std::optional<TrapCode>(uint64_t)>;
    auto const trapOf = [](auto const& result) -> std::optional<TrapCode> {
        if (result)
            return std::nullopt;
        return result.error().code;
    };
    auto const kernels = std::vector<std::pair<Operation, Kernel>> {
        { Operation::I32TruncF32S,
          [&](uint64_t bits) {
              return trapOf(
                  truncTrapping<runtime::I32, int32_t>(runtime::F32 { static_cast<uint32_t>(bits) }));
          } },
        { Operation::I32TruncF32U,
          [&](uint64_t bits) {
              return trapOf(
                  truncTrapping<runtime::I32, uint32_t>(runtime::F32 { static_cast<uint32_t>(bits) }));
          } },
        { Operation::I32TruncF64S,
          [&](uint64_t bits) {
              return trapOf(truncTrapping<runtime::I32, int32_t>(runtime::F64 { bits }));
          } },
        { Operation::I32TruncF64U,
          [&](uint64_t bits) {
              return trapOf(truncTrapping<runtime::I32, uint32_t>(runtime::F64 { bits }));
          } },
        { Operation::I64TruncF32S,
          [&](uint64_t bits) {
              return trapOf(
                  truncTrapping<runtime::I64, int64_t>(runtime::F32 { static_cast<uint32_t>(bits) }));
          } },
        { Operation::I64TruncF32U,
          [&](uint64_t bits) {
              return trapOf(
                  truncTrapping<runtime::I64, uint64_t>(runtime::F32 { static_cast<uint32_t>(bits) }));
          } },
        { Operation::I64TruncF64S,
          [&](uint64_t bits) {
              return trapOf(truncTrapping<runtime::I64, int64_t>(runtime::F64 { bits }));
          } },
        { Operation::I64TruncF64U,
          [&](uint64_t bits) {
              return trapOf(truncTrapping<runtime::I64, uint64_t>(runtime::F64 { bits }));
          } },
    };
    REQUIRE(kernels.size() == TruncationBoundTable.size());
    for (auto const& row: TruncationBoundTable)
    {
        INFO(isoline::compiler::intermediate::nameOf(row.operation));
        auto const kernel = std::ranges::find(kernels, row.operation, &std::pair<Operation, Kernel>::first);
        REQUIRE(kernel != kernels.end());
        // Both bounds' bits step inward by one: the lower bound is negative, the upper positive.
        CHECK(kernel->second(row.lower) == TrapCode::IntegerOverflow);
        CHECK(kernel->second(row.lower - 1) == std::nullopt);
        CHECK(kernel->second(row.upper) == TrapCode::IntegerOverflow);
        CHECK(kernel->second(row.upper - 1) == std::nullopt);
    }
    // And translation emits the checks in the reference's order: the NaN first.
    auto const translated = translateOf(
        oneFunction(FuncType { .params = { F32 }, .results = { I32 } }, {}, code({ localGet(0), { 0xA8 } })));
    CHECK(translated->text().contains("  v2 = f32.ne v0, v0\n"
                                      "  trap_if v2 [trap=3]\n"
                                      "  v3 = f32.const [value=3472883713]\n"
                                      "  v4 = f32.const [value=1325400064]\n"
                                      "  v5 = f32.gt v0, v3\n"
                                      "  v6 = f32.lt v0, v4\n"
                                      "  v7 = i32.and v5, v6\n"
                                      "  v8 = i32.eqz v7\n"
                                      "  trap_if v8 [trap=2]\n"
                                      "  v9 = i32.trunc_f32_s v0\n"));
}

TEST_CASE("Translator.everyNumericOperationTranslates")
{
    // Every opcode of NumericRunTable but the constants, in a function of its operand types and its
    // signature's results: it translates to its operation and verifies, in both modes.
    auto const operandTypeOf = [](isoline::compiler::intermediate::OperandType type) {
        using isoline::compiler::intermediate::OperandType;
        switch (type)
        {
            case OperandType::I32: return I32;
            case OperandType::I64: return I64;
            case OperandType::F32: return F32;
            case OperandType::F64: return isoline::binary::F64;
            default: FAIL("not a numeric operand"); return I32;
        }
    };
    auto count = 0;
    for (auto const& run: NumericRunTable)
        for (auto const value: std::views::iota(std::size_t { std::to_underlying(run.first) },
                                                std::size_t { std::to_underlying(run.last) } + 1))
        {
            auto const operation = static_cast<Operation>(std::to_underlying(run.operation) + value
                                                          - std::to_underlying(run.first));
            auto const& row = isoline::compiler::intermediate::operationRow(operation);
            if (row.immediates == isoline::compiler::intermediate::ImmediateSchema::Value)
                continue;
            auto const& info = isoline::binary::OpcodeTable[value];
            INFO(info.text);
            auto type = FuncType {};
            auto body = Bytes {};
            for (auto const [position, operand]: core::views::enumerate(
                     isoline::compiler::intermediate::operandSignatureRow(row.operands).fixed()))
            {
                type.params.push_back(operandTypeOf(operand));
                body = code({ body, localGet(static_cast<uint32_t>(position)) });
            }
            // Its results as its signature pushes them: one, or wide arithmetic's two halves.
            for (auto const kind: isoline::binary::signatureInfo(info.signature).resultKinds())
                type.results.push_back(isoline::binary::ValueType { .kind = kind });
            body = info.prefix == isoline::binary::NoPrefix
                       ? code({ body, { static_cast<uint8_t>(info.code) } })
                       : code({ body, { info.prefix }, encodeU32(info.code) });
            for (auto const mode: { ExecutionMode::Production, ExecutionMode::Deterministic })
            {
                auto const translated = translateOf(oneFunction(type, {}, body), Options { .mode = mode });
                CHECK(instructionsOf(*translated->function, operation).size() == 1);
            }
            ++count;
        }
    // Every opcode of the runs but the four constants.
    auto const opcodes = std::ranges::fold_left(NumericRunTable, 0, [](int sum, auto const& run) {
        return sum + std::to_underlying(run.last) - std::to_underlying(run.first) + 1;
    });
    CHECK(count == opcodes - 4);
}

TEST_CASE("Translator.refNullKeepsItsHeap")
{
    // ref.null extern through an if's merge parameter and into a call: heap 1 all the way, never func's 0.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { ExternRef }, .results = {} })
        .type(FuncType { .params = { I32, ExternRef }, .results = {} })
        .importFunction("env", "g", 0)
        .function(1,
                  {},
                  code({ localGet(0),
                         { 0x04 },
                         isoline::binary::testing::encodeValueType(ExternRef),
                         { 0xD0, 0x6F },
                         { 0x05 },
                         localGet(1),
                         { 0x0B },
                         call(0) }));
    auto const translated = translateOf(builder);
    auto const text = translated->text();
    INFO(text);
    CHECK(countOf(text, "ref.null [heap=4]") == 1);
    CHECK(countOf(text, "heap=0") == 0);
    auto const lines = linesOf(text);
    auto const merge = lineWith(lines, ":ref", 1); // past the entry, whose parameter 1 is an externref
    REQUIRE(merge.has_value());
    auto const parameter = std::string { lines[*merge].substr(lines[*merge].find('(') + 1) };
    auto const name = parameter.substr(0, parameter.find(':'));
    REQUIRE(name.starts_with("v"));
    // The call's argument is the merge's parameter; its safepoint's roots follow it (P20 Decision D5).
    CHECK(text.contains("call_import " + name + " {"));
}

TEST_CASE("Translator.callWithAThousandArguments")
{
    // A call of 1'000 arguments verifies and holds them all in the operand pool; a pool cap below them
    // refuses it by name, before the Builder's own bound.
    auto type = FuncType {};
    auto body = Bytes {};
    for (auto const local: std::views::iota(uint32_t { 0 }, uint32_t { 1'000 }))
    {
        type.params.push_back(I32);
        body = code({ body, localGet(local) });
    }
    body = code({ body, call(0) });
    auto const builder = oneFunction(type, {}, body);
    auto const translated = translateOf(builder);
    auto const calls = instructionsOf(*translated->function, Operation::Call);
    REQUIRE(calls.size() == 1);
    CHECK(translated->function->instruction(calls[0]).operands.count == 1'000);
    CHECK(translated->function->operandPoolSize() >= 2'000);

    auto limits = CompileLimits {};
    limits.maxPoolEntries = 2'500;
    auto const refused = translateOf(builder, Options { .limits = limits });
    CHECK(refusalOf(*refused).code == CompileErrorCode::PoolTooLarge);
    CHECK(refusalOf(*refused).function == 0);
    CHECK(refusalOf(*refused).limit == 2'500);
}

TEST_CASE("Translator.deepNestingIsIterative")
{
    // 100'000 nested blocks, each falling through to its end: translation keeps its constructs on the
    // heap and the result verifies (ASan, the default stack).
    constexpr auto Depth = uint32_t { 100'000 };
    auto body = Bytes {};
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, Depth))
        body.insert(body.end(), { 0x02, 0x40 });
    body.insert(body.end(), Depth, 0x0B);
    auto const translated = translateOf(oneFunction(FuncType {}, {}, body));
    CHECK(translated->function->blockCount() == Depth + 1);
}

TEST_CASE("Translator.deadCodeEmitsNothing")
{
    // After unreachable, br and return, nothing until the construct's end.
    auto const translated =
        translateOf(oneFunction(FuncType { .params = {}, .results = { I32 } },
                                {},
                                code({ isoline::binary::testing::block(code({ br(0), i32Const(11), drop() })),
                                       unreachable(),
                                       i32Const(12),
                                       { 0x0F },
                                       i32Const(13) })));
    auto const text = translated->text();
    INFO(text);
    CHECK(countOf(text, "i32.const") == 0);
    CHECK(text.contains("  trap [trap=0]\n"));
    // The trap site after the block's merge names no countdown to its trap path: the block's one edge held
    // the countdown loaded at the entry, which the state still holds.
    CHECK_FALSE(text.contains("trap_countdown"));
}

TEST_CASE("Translator.branchHintsMakeTheUnlikelySuccessorCold")
{
    // `local.get 0 if nop else nop end`: the if sits at offset 3 from the locals declaration (one byte,
    // no locals). An unlikely hint makes the then arm cold, a likely one the else arm.
    auto const hinted = [](uint8_t likelihood) {
        auto builder = oneFunction(FuncType { .params = { I32 }, .results = {} },
                                   {},
                                   code({ localGet(0), { 0x04, 0x40, 0x01, 0x05, 0x01, 0x0B } }));
        auto section = encodeName(isoline::binary::BranchHintSectionName);
        section.insert(section.end(), { 0x01, 0x00, 0x01, 0x03, 0x01, likelihood });
        builder.rawSection(0, std::move(section));
        return builder;
    };
    auto const unlikely = translateOf(hinted(0x00));
    REQUIRE(unlikely->module->module().branchHints.size() == 1);
    CHECK(unlikely->function->block(BlockId { 1 }).hotness == Hotness::Cold);
    CHECK(unlikely->function->block(BlockId { 2 }).hotness == Hotness::Normal);
    auto const likely = translateOf(hinted(0x01));
    CHECK(likely->function->block(BlockId { 1 }).hotness == Hotness::Normal);
    CHECK(likely->function->block(BlockId { 2 }).hotness == Hotness::Cold);
}

TEST_CASE("Translator.globalsSelectAndReferences")
{
    // global.get and global.set through their cells, typed select, ref.func and ref.is_null.
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = { I32 } })
        .global(isoline::binary::GlobalType { .type = I64, .mutability = isoline::binary::Mutability::Var },
                Bytes { 0x42, 0x00 })
        .function(0,
                  {},
                  code({ { 0x23, 0x00 },
                         { 0x24, 0x00 },
                         { 0xD2, 0x00 },
                         { 0xD1 },
                         localGet(0),
                         localGet(0),
                         { 0x1C, 0x01, 0x7F },
                         localGet(0),
                         localGet(0),
                         { 0x1B } }));
    builder.exportFunction("f", 0);
    auto const translated = translateOf(builder);
    auto const text = translated->text();
    INFO(text);
    CHECK(text.contains("= load_global [global=0, type=i64]"));
    CHECK(text.contains("store_global v"));
    CHECK(text.contains("= ref.func [function=0]"));
    CHECK(text.contains("= ref.is_null v"));
    CHECK(countOf(text, "= select v") == 2);
}

TEST_CASE("Translator.refusesPastItsCaps")
{
    auto const builder = oneFunction(FuncType { .params = { I32 }, .results = {} },
                                     { I32 },
                                     loop(code({ i32Const(1), localSet(1), localGet(0), brIf(0) })));
    SECTION("a body of more units than maxFunctionBodyUnits")
    {
        auto limits = CompileLimits {};
        limits.maxFunctionBodyUnits = 3;
        auto const refused = translateOf(builder, Options { .limits = limits });
        CHECK(refusalOf(*refused)
              == CompileError {
                  .code = CompileErrorCode::FunctionTooLarge, .function = 0, .requested = 8, .limit = 3 });
    }
    SECTION("more IR instructions than maxFunctionInstructions")
    {
        auto limits = CompileLimits {};
        limits.maxFunctionInstructions = 4;
        CHECK(refusalOf(*translateOf(builder, Options { .limits = limits })).code
              == CompileErrorCode::TooManyInstructions);
        limits.maxFunctionInstructions = 13;
        CHECK(translateOf(builder, Options { .limits = limits })->function.has_value());
    }
    SECTION("a loop header of more parameters than maxBlockParameters")
    {
        // The header takes local 1 and the countdown.
        auto limits = CompileLimits {};
        limits.maxBlockParameters = 1;
        CHECK(refusalOf(*translateOf(builder, Options { .limits = limits }))
              == CompileError { .code = CompileErrorCode::TooManyBlockParameters,
                                .function = 0,
                                .requested = 2,
                                .limit = 1 });
        limits.maxBlockParameters = 2;
        CHECK(translateOf(builder, Options { .limits = limits })->function.has_value());
    }
    SECTION("more joinings than maxTotalBlockParameters")
    {
        auto limits = CompileLimits {};
        limits.maxTotalBlockParameters = 0;
        CHECK(refusalOf(*translateOf(builder, Options { .limits = limits }))
              == CompileError { .code = CompileErrorCode::TooManyBlockParameters,
                                .function = 0,
                                .requested = 1,
                                .limit = 0 });
    }
    SECTION("a cancelled compile")
    {
        CHECK(refusalOf(*translateOf(builder, Options { .cancellation = Cancellation::Cancelled }))
              == CompileError { .code = CompileErrorCode::Cancelled, .function = 0 });
    }
    // No feature is deferred since P5b Tasks 11 and 18 (an exnref and a v128 both translate), so there is no
    // deferred feature left for translate() to refuse here; FeatureSupport.refusesByUseNotBySet holds the
    // refusal by use (checkOpcodeWithin()).
}

namespace
{

/// The features translation lowers in a compile (Compiler.cpp's).
auto const loweredFeatures = isoline::compiler::compiledFeatures();

/// The layout of an explicit compile: none.
constexpr auto ExplicitLayout = isoline::runtime::MemoryLayout {};

/// A resource that cancels a compile once it has handed out more than a threshold of bytes: the one way
/// a single-threaded test reaches a compile between two of its cancellation polls.
class CancellingResource final: public std::pmr::memory_resource
{
  public:
    CancellingResource(CompileCancellation& cancellation, std::size_t threshold) noexcept:
        _cancellation { cancellation }, _threshold { threshold }
    {
    }

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        _allocated += bytes;
        if (_allocated > _threshold)
            _cancellation.cancel();
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }

    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
    {
        std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    }

    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

    CompileCancellation& _cancellation;
    std::size_t _threshold;
    std::size_t _allocated = 0;
};

/// A body of @p count `i32.const 1; drop`: one IR instruction each.
Bytes constants(uint32_t count)
{
    auto body = Bytes {};
    for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, count))
        body.insert(body.end(), { 0x41, 0x01, 0x1A });
    return body;
}

/// Translates function 0 of @p builder's module on @p memory with @p limits and @p cancellation.
std::expected<Function, CompileError> translateOn(ModuleBuilder const& builder,
                                                  std::pmr::memory_resource& memory,
                                                  CompileCancellation const& cancellation,
                                                  CompileLimits const& limits = {})
{
    auto loaded = ValidatedModule::load(builder.build(), FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(loaded.has_value());
    auto const module = std::move(*loaded);
    auto const index = ModuleIndex { module->module(), memory };
    return translate(
        TranslationInput { .module = *module,
                           .index = index,
                           .codeIndex = 0,
                           .mode = ExecutionMode::Production,
                           .limits = limits,
                           .cancellation = cancellation,
                           .boundsMode = isoline::compiler::BoundsMode::Explicit,
                           .layout = ExplicitLayout,
                           .storeAtomicity = isoline::runtime::StoreFaultAtomicity::AllOrNothing,
                           .features = loweredFeatures,
                           .observerPolls = isoline::compiler::ObserverPolls::Omitted,
                           .exceptionSites = isoline::compiler::translation::ExceptionSites::None,
                           .tracedReferences = isoline::compiler::translation::TracedReferences::Exceptions,
                           .contextSlots = {} },
        memory);
}

/// A switch of @p cases: as many nested blocks, a br_table to each, and case i assigning local i and
/// returning it. Each case's code follows the end of its block, which only the table's edge reaches.
ModuleBuilder switchOf(uint32_t cases)
{
    auto body = Bytes {};
    for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, cases))
        body.insert(body.end(), { 0x02, 0x40 });
    body = code({ body, localGet(0), { 0x0E }, encodeU32(cases - 1) });
    for (auto const label: std::views::iota(uint32_t { 0 }, cases))
        body = code({ body, encodeU32(label) });
    for (auto const label: std::views::iota(uint32_t { 0 }, cases))
        body = code({ body,
                      { 0x0B },
                      i32Const(static_cast<int32_t>(label)),
                      localSet(label),
                      localGet(label),
                      { 0x0F } });
    return oneFunction(FuncType { .params = { I32 }, .results = { I32 } }, std::vector(cases - 1, I32), body);
}

} // namespace

TEST_CASE("Translator.refusesValuesOfFeaturesItDoesNotLower")
{
    // Translation lowers the values of its own features only (TranslationInput::features), wherever it meets
    // one: a parameter, a local, a result, a global, ref.null's heap, a callee's type, a block's type and a
    // table's elements are refused UnsupportedFeature naming the feature, as an instruction of it is.
    struct Row
    {
        std::string_view wat;     ///< The module; its function 0 is translated.
        isoline::Feature feature; ///< The feature left out of the translation's, which it is refused.
    };
    using isoline::Feature;
    for (auto const& [wat, feature]: std::to_array<Row>({
             { "(module (func (param v128)))", Feature::Simd },
             { "(module (func (local v128)))", Feature::Simd },
             { "(module (func (result v128) unreachable))", Feature::Simd },
             { R"((module (import "m" "g" (global v128)) (func (drop (global.get 0)))))", Feature::Simd },
             { R"((module (import "m" "f" (func (result v128))) (func (drop (call 0)))))", Feature::Simd },
             { "(module (type $t (func (result v128))) (table 1 funcref) "
               "(func (drop (call_indirect (type $t) (i32.const 0)))))",
               Feature::Simd },
             { "(module (type $t (func (result v128))) "
               "(func (param (ref null $t)) (drop (call_ref $t (local.get 0)))))",
               Feature::Simd },
             { "(module (func (block (result v128) unreachable) drop))", Feature::Simd },
             { "(module (func (drop (ref.null exn))))", Feature::ExceptionHandling },
             { "(module (table 1 exnref) (func (drop (table.size 0))))", Feature::ExceptionHandling },
             { "(module (type $t (func)) (table 1 (ref null $t)) "
               "(func (call_indirect 0 (type $t) (i32.const 0))))",
               Feature::TypedFunctionReferences },
             // ref.func gives a reference to a concrete type, which needs no more than reference types to
             // translate: what takes it is refused, a global, a callee's parameter, a block's parameter.
             { "(module (type $t (func)) (global (mut (ref null $t)) (ref.null $t)) (elem declare func 1) "
               "(func (global.set 0 (ref.func 1))) (func))",
               Feature::TypedFunctionReferences },
             { "(module (type $t (func)) (elem declare func 2) "
               "(func (call 1 (ref.func 2))) (func (param (ref null $t))) (func))",
               Feature::TypedFunctionReferences },
             { "(module (type $t (func)) (elem declare func 1) "
               "(func (ref.func 1) (block (param (ref $t)) drop)) (func))",
               Feature::TypedFunctionReferences },
         }))
    {
        INFO(wat);
        auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
        INFO((bytes ? std::string {} : isoline::text::specMessage(bytes.error())));
        REQUIRE(bytes.has_value());
        CHECK(translateOf(*bytes)->function.has_value());
        auto const refused = translateOf(
            *bytes, Options { .features = isoline::compiler::translatedFeatures().without(feature) });
        auto const error = refusalOf(*refused);
        CHECK(error.code == CompileErrorCode::UnsupportedFeature);
        CHECK(error.feature == feature);
        CHECK(error.function == 0);
    }
}

TEST_CASE("Translator.cancellationIsPolledEveryIntervalOfIR")
{
    // 200'000 IR instructions; the compile is cancelled once the arena has handed out 1 MiB, well after
    // the first poll: translation stops at a later one. With the threshold out of reach it completes.
    auto const builder = oneFunction(FuncType { .params = {}, .results = {} }, {}, constants(200'000));
    {
        auto cancellation = CompileCancellation {};
        auto memory = CancellingResource { cancellation, std::size_t { 1 } << 20 };
        auto const cancelled = translateOn(builder, memory, cancellation);
        REQUIRE_FALSE(cancelled.has_value());
        CHECK(cancelled.error() == CompileError { .code = CompileErrorCode::Cancelled, .function = 0 });
    }
    {
        auto cancellation = CompileCancellation {};
        auto memory = CancellingResource { cancellation, std::numeric_limits<std::size_t>::max() };
        auto const translated = translateOn(builder, memory, cancellation);
        REQUIRE(translated.has_value());
        CHECK(translated->instructionCount() > 200'000);
    }
}

TEST_CASE("Translator.switchMergesStayLinear")
{
    // A br_table switch of n cases, case i assigning local i: the table's edges pass no locals (nothing is
    // modified on their path), so no case's block takes a parameter, and the operand pool grows linearly.
    // Pinned: at most 5 pool entries per case, at n = 500 and at 2n alike (measured 4.01). The design
    // this replaced passed each block's assigned set on its table edge: n / 2 entries per case.
    auto const entriesPerCase = [](uint32_t cases) {
        auto const translated = translateOf(switchOf(cases));
        auto const& function = *translated->function;
        for (auto const block: std::views::iota(uint32_t { 1 }, function.blockCount()))
            CHECK(function.block(BlockId { block }).parameters.count == 0);
        return static_cast<double>(function.operandPoolSize()) / cases;
    };
    auto const small = entriesPerCase(500);
    auto const large = entriesPerCase(1'000);
    INFO("pool entries per case: " << small << " at 500 cases, " << large << " at 1'000");
    CHECK(small <= 5);
    CHECK(large <= 5);
    CHECK(large / small < 1.1);
}

TEST_CASE("Translator.branchArgumentsAreCharged", "[.hostile]")
{
    // A loop assigning 5'000 locals, then k × `local.get 0; br_if 0`: each back edge passes the 5'000, so
    // the function asks for 5'000 k branch arguments from 3 k bytes. It is refused TooManyBranchArguments
    // at the cap's edge, whatever k: the arena's peak is the same at k and 2k (pinned: within 5 %). Run
    // capped (tests/CMakeLists.txt), on an arena that refuses past 1 GiB.
    constexpr auto Locals = uint32_t { 5'000 };
    auto const peakFor = [](uint32_t branches) {
        auto inner = Bytes {};
        for (auto const local: std::views::iota(uint32_t { 1 }, Locals + 1))
            inner = code({ inner, i32Const(0), localSet(local) });
        inner.reserve(inner.size() + (std::size_t { 3 } * branches));
        for ([[maybe_unused]] auto const branch: std::views::iota(uint32_t { 0 }, branches))
            inner.insert(inner.end(), { 0x20, 0x00, 0x0D, 0x00 });
        auto const builder =
            oneFunction(FuncType { .params = { I32 }, .results = {} }, std::vector(Locals, I32), loop(inner));
        auto arena =
            isoline::runtime::CountingArena { uint64_t { 1 } << 30, *std::pmr::new_delete_resource() };
        auto cancellation = CompileCancellation {};
        auto const refused = translateOn(builder, arena, cancellation);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == CompileErrorCode::TooManyBranchArguments);
        CHECK(refused.error().limit == 16'000'000);
        return static_cast<double>(arena.peak());
    };
    auto const small = peakFor(100'000);
    auto const large = peakFor(200'000);
    INFO("arena peak: " << small << " bytes at 100'000 branches, " << large << " at 200'000");
    CHECK(large / small < 1.05);
}

TEST_CASE("Translator.deadPathModificationsAreUndone")
{
    SECTION("a block's end reached only by an edge before the assignment")
    {
        // block { br_if 0; local 1 = 5; return 7 } local.get 1: after the block, local 1 is its zero.
        auto const translated = translateOf(oneFunction(
            FuncType { .params = { I32 }, .results = { I32 } },
            { I32 },
            code({ isoline::binary::testing::block(
                       code({ localGet(0), brIf(0), i32Const(5), localSet(1), i32Const(7), { 0x0F } })),
                   localGet(1) })));
        auto const text = translated->text();
        INFO(text);
        CHECK(text.contains("  v2 = i32.const [value=0]\n"));
        CHECK(text.ends_with("  return v2\n"));
    }
    SECTION("an else arm starts from the if's entry values")
    {
        // if { local 1 = 5 } else { local 2 = local 1 } local.get 2: the else arm reads local 1's zero,
        // so local 2 is the zero on both arms and takes no parameter; local 1 takes one.
        auto const translated = translateOf(oneFunction(FuncType { .params = { I32 }, .results = { I32 } },
                                                        { I32, I32 },
                                                        code({ localGet(0),
                                                               { 0x04, 0x40 },
                                                               i32Const(5),
                                                               localSet(1),
                                                               { 0x05 },
                                                               localGet(1),
                                                               localSet(2),
                                                               { 0x0B },
                                                               localGet(2) })));
        auto const text = translated->text();
        INFO(text);
        CHECK(text.contains(
            "b1():\n  v3 = i32.const [value=5]\n  jump b3(v3)\nb2():\n  jump b3(v2)\nb3(v4:i32):\n"));
        CHECK(text.ends_with("  return v2\n"));
    }
}

TEST_CASE("Translator.branchAndMergeChargesArePinned")
{
    // block { local 1 = 5; br_if 0 (local 0); [local 1 = 6] }: each forward edge is charged its results
    // (none) and the one local its path modified; the merge, when local 1 differs, one parameter per edge.
    auto const builderOf = [](Bytes const& tail) {
        return oneFunction(
            FuncType { .params = { I32 }, .results = {} },
            { I32 },
            isoline::binary::testing::block(code({ i32Const(5), localSet(1), localGet(0), brIf(0), tail })));
    };
    auto const chargedUpTo = [](ModuleBuilder const& builder, uint64_t limit) {
        auto limits = CompileLimits {};
        limits.maxBranchArguments = limit;
        return translateOf(builder, Options { .limits = limits });
    };
    SECTION("the forward edges: the br_if's and the fallthrough's, one local each")
    {
        auto const same = builderOf({});
        CHECK(refusalOf(*chargedUpTo(same, 1))
              == CompileError { .code = CompileErrorCode::TooManyBranchArguments,
                                .function = 0,
                                .requested = 2,
                                .limit = 1 });
        CHECK(chargedUpTo(same, 2)->function.has_value());
    }
    SECTION("the merge: one parameter for each of the two edges")
    {
        auto const differing = builderOf(code({ i32Const(6), localSet(1) }));
        CHECK(refusalOf(*chargedUpTo(differing, 3))
              == CompileError { .code = CompileErrorCode::TooManyBranchArguments,
                                .function = 0,
                                .requested = 4,
                                .limit = 3 });
        CHECK(chargedUpTo(differing, 4)->function.has_value());
    }
}

namespace
{

/// block { if (local 0) { k × (local.get i; local.set i); br 1 } end; k × (local.get 0; br_if 0) } end:
/// one edge passes k locals, k edges pass none, into one end.
ModuleBuilder wideUnionOf(uint32_t locals)
{
    auto arm = Bytes {};
    for (auto const local: std::views::iota(uint32_t { 1 }, locals + 1))
        arm = code({ arm, localGet(local), localSet(local) });
    auto body = code({ { 0x02, 0x40 }, localGet(0), { 0x04, 0x40 }, arm, br(1), { 0x0B } });
    body.reserve(body.size() + (std::size_t { 4 } * locals) + 1);
    for ([[maybe_unused]] auto const branch: std::views::iota(uint32_t { 0 }, locals))
        body.insert(body.end(), { 0x20, 0x00, 0x0D, 0x00 });
    body.push_back(0x0B);
    return oneFunction(FuncType { .params = { I32 }, .results = {} }, std::vector(locals, I32), body);
}

/// The fastest translation of function 0 of each of @p builders, in seconds, from runs that interleave
/// them (each builder once per round, five rounds): a load burst on the machine then slows every builder
/// alike rather than the one whose runs it happens to overlap.
std::vector<double> interleavedTranslationSeconds(std::span<ModuleBuilder const> builders)
{
    auto modules = std::vector<std::shared_ptr<ValidatedModule const>> {};
    for (auto const& builder: builders)
    {
        auto loaded =
            ValidatedModule::load(builder.build(), FeatureSet::all(), isoline::binary::DecodeLimits {});
        REQUIRE(loaded.has_value());
        modules.push_back(std::move(*loaded));
    }
    auto best = std::vector<double>(modules.size(), std::numeric_limits<double>::max());
    for ([[maybe_unused]] auto const round: std::views::iota(0, 5))
        for (auto const [position, module]: core::views::enumerate(modules))
        {
            auto memory = std::pmr::monotonic_buffer_resource {};
            auto const index = ModuleIndex { module->module(), memory };
            auto const cancellation = CompileCancellation {};
            auto const limits = CompileLimits {};
            auto const start = std::chrono::steady_clock::now();
            auto const translated = translate(
                TranslationInput { .module = *module,
                                   .index = index,
                                   .codeIndex = 0,
                                   .mode = ExecutionMode::Production,
                                   .limits = limits,
                                   .cancellation = cancellation,
                                   .boundsMode = isoline::compiler::BoundsMode::Explicit,
                                   .layout = ExplicitLayout,
                                   .storeAtomicity = isoline::runtime::StoreFaultAtomicity::AllOrNothing,
                                   .features = loweredFeatures,
                                   .observerPolls = isoline::compiler::ObserverPolls::Omitted,
                                   .exceptionSites = isoline::compiler::translation::ExceptionSites::None,
                                   .tracedReferences =
                                       isoline::compiler::translation::TracedReferences::Exceptions,
                                   .contextSlots = {} },
                memory);
            auto const seconds =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            REQUIRE(translated.has_value());
            best[position] = std::min(best[position], seconds);
        }
    return best;
}

} // namespace

TEST_CASE("Translator.sealTimeIsLinear", "[.timing]")
{
    // One edge passing k locals and k edges passing none, into one end: the seal costs what the edges
    // passed, k, not edges × union, k². Pinned: doubling k at most triples the translation time. Its own
    // ctest row, run serially (tests/CMakeLists.txt).
    auto const builders = std::to_array({ wideUnionOf(10'000), wideUnionOf(20'000) });
    auto const seconds = interleavedTranslationSeconds(builders);
    auto const small = seconds[0];
    auto const large = seconds[1];
    INFO("translation: " << small << " s at k = 10'000, " << large << " s at k = 20'000");
    CHECK(large / small < 3.0);
}

namespace
{

/// One function of every construct whose translation reserves, charges or caps: if with and without an
/// else (a call in one arm, so the context values differ at the merge), a block of a type index with a
/// br_if, nested blocks whose br_table reaches the function and whose lists both name one local, a loop of
/// a type index with a br_if, a loop a br_table reaches, a return, and a block whose end no path reaches.
ModuleBuilder everyConstruct()
{
    auto builder = ModuleBuilder {};
    builder.type(FuncType { .params = { I32 }, .results = {} });
    builder.type(FuncType { .params = { I32 }, .results = { I32 } });
    builder.function(0,
                     { I32, I32 },
                     Bytes {
                         0x20, 0x00, 0x04, 0x40,                         // local.get 0; if
                         0x20, 0x00, 0x21, 0x01,                         //   local.set 1
                         0x20, 0x00, 0x10, 0x01, 0x1A,                   //   call 1; drop
                         0x05, 0x41, 0x02, 0x21, 0x01, 0x0B,             // else local.set 1 end
                         0x20, 0x00, 0x04, 0x40, 0x41, 0x03, 0x21, 0x02, // if local.set 2
                         0x0B,                                           // end
                         0x41, 0x07, 0x02, 0x01,                         // block (type 1)
                         0x21, 0x02, 0x20, 0x02, 0x20, 0x00, 0x0D, 0x00, //   br_if 0
                         0x1A, 0x20, 0x01, 0x0B, 0x1A,                   // end; drop
                         0x02, 0x40, 0x20, 0x00, 0x21, 0x02,             // block local.set 2
                         0x02, 0x40, 0x20, 0x01, 0x21, 0x02,             //   block local.set 2
                         0x20, 0x00, 0x0E, 0x02, 0x00, 0x01, 0x02, 0x0B, //     br_table 0 1 2 end
                         0x20, 0x00, 0x0D, 0x00, 0x0C, 0x00, 0x0B,       //   br_if 0; br 0 end
                         0x41, 0x03, 0x03, 0x01,                         // loop (type 1)
                         0x20, 0x00, 0x21, 0x01, 0x20, 0x00, 0x0D, 0x00, //   br_if 0
                         0x0B, 0x1A,                                     // end; drop
                         0x02, 0x40, 0x03, 0x40,                         // block loop
                         0x20, 0x00, 0x0E, 0x01, 0x00, 0x01, 0x0B, 0x0B, //   br_table 0 1 end end
                         0x20, 0x00, 0x04, 0x40, 0x0F, 0x0B,             // if return end
                         0x02, 0x40, 0x00, 0x0B,                         // block unreachable end
                     });
    builder.function(1, {}, localGet(0));
    return builder;
}

} // namespace

TEST_CASE("Translator.refusesAtEveryCapItReaches")
{
    // Every cap swept from 0 up to the value the function needs: each run translates or refuses with the
    // cap's own code, the first refusal at each site of the body. The translation at the full caps verifies.
    auto const builder = everyConstruct();
    REQUIRE(translateOf(builder)->function.has_value());
    struct Sweep
    {
        CompileErrorCode code;
        std::function<void(CompileLimits&, uint64_t)> set;
        uint64_t last;
    };
    auto const sweeps = std::to_array<Sweep>({
        { CompileErrorCode::PoolTooLarge,
          [](CompileLimits& limits, uint64_t value) {
              limits.maxPoolEntries = static_cast<decltype(limits.maxPoolEntries)>(value);
          },
          1'400 },
        { CompileErrorCode::TooManyBranchArguments,
          [](CompileLimits& limits, uint64_t value) {
              limits.maxBranchArguments = static_cast<decltype(limits.maxBranchArguments)>(value);
          },
          200 },
        { CompileErrorCode::TooManyBlockParameters,
          [](CompileLimits& limits, uint64_t value) {
              limits.maxBlockParameters = static_cast<decltype(limits.maxBlockParameters)>(value);
          },
          20 },
        { CompileErrorCode::TooManyInstructions,
          [](CompileLimits& limits, uint64_t value) {
              limits.maxFunctionInstructions = static_cast<decltype(limits.maxFunctionInstructions)>(value);
          },
          300 },
    });
    for (auto const& sweep: sweeps)
    {
        auto translated = 0;
        for (auto const value: std::views::iota(uint64_t { 0 }, sweep.last + 1))
        {
            auto limits = CompileLimits {};
            sweep.set(limits, value);
            auto const result = translateOf(builder, Options { .limits = limits });
            if (result->function)
            {
                ++translated;
                continue;
            }
            INFO("cap " << value);
            CHECK(result->error->code == sweep.code);
            if (sweep.code == CompileErrorCode::PoolTooLarge)
                CHECK(result->error->poolCheck == PoolCheck::Reservation);
        }
        // The largest values translate.
        CHECK(translated > 0);
    }
}

TEST_CASE("Translator.refusesAtAnElsesReservation")
{
    // An else of a reachable then-arm ends that arm with a jump that passes the if's results, which it
    // reserves first. Sixty-four results taken from a local add nothing to the pools before it, so every cap
    // between what the instructions before need and what the jump does is refused at the else: the sweep
    // passes through those caps, each refused at a reservation, and the largest translate. Each reservation
    // holds a constant part of 1'024 entries (FixedEmission) besides what it names.
    auto results = std::string {};
    auto gets = std::string {};
    auto drops = std::string {};
    for ([[maybe_unused]] auto const index: std::views::iota(0, 64))
    {
        results += " i32";
        gets += " (local.get 0)";
        drops += " drop";
    }
    auto const wat = std::format(
        "(module (func (param i32) (if (result{0}) (local.get 0) (then{1}) (else unreachable)){2}))",
        results,
        gets,
        drops);
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    REQUIRE(translateOf(*bytes)->function.has_value());
    auto refused = 0;
    auto translated = 0;
    for (auto const cap: std::views::iota(uint64_t { 0 }, uint64_t { 1'300 }))
    {
        auto limits = CompileLimits {};
        limits.maxPoolEntries = cap;
        auto const result = translateOf(*bytes, Options { .limits = limits });
        if (result->function)
        {
            ++translated;
            continue;
        }
        INFO("cap " << cap);
        ++refused;
        CHECK(result->error->code == CompileErrorCode::PoolTooLarge);
        CHECK(result->error->poolCheck == PoolCheck::Reservation);
    }
    // The else's reservation alone asks for the constant part and the sixty-four results.
    CHECK(refused >= 1'024 + 64);
    CHECK(translated > 0);
}

TEST_CASE("Translator.callRefChecksNullOnly")
{
    // call_ref (P5b Decision D8): checkFunctionReference traps NullFunctionReference on a null reference and
    // gives the row callReference calls through; the validator typed the reference, so no TypeId is
    // compared, and the store issued its address, so no bound traps either.
    constexpr auto Wat = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (func (param $f (ref null $unary)) (param $x i32) (result i32)
    (call_ref $unary (local.get $x) (local.get $f))))
)" };
    auto const bytes = isoline::text::compileText(Wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const translated = translateOf(*bytes);
    REQUIRE(translated->function.has_value());
    auto const text = translated->text();
    INFO(text);
    CHECK(countOf(text, "check_function_reference") == 1);
    CHECK(countOf(text,
                  std::format("[trap={}, nullness=0]",
                              std::to_underlying(isoline::runtime::TrapCode::NullFunctionReference)))
          == 1);
    CHECK(countOf(text, "call_reference") == 1);
    CHECK(countOf(text, "type_id") == 0);
    CHECK(countOf(text, "load_dispatch_type") == 0);
    CHECK(countOf(text, "load_table_row") == 0);
    CHECK(countOf(text, "trap_if") == 0);
}

TEST_CASE("Translator.exceptionReferencesTranslateWhereTheyAppear")
{
    // An exception reference at each position translation meets one, and try_table: translated, one Ref word
    // each, since exception handling is (P5b Task 11), while checkModule() refuses the module until a target
    // lowers it. No deferred type is left to refuse here: a typed function reference is staged (P5b Decision
    // D2) and a v128 translated since P5b Task 18.
    auto const exceptionReference = isoline::binary::ExnRef;
    struct Case
    {
        std::string_view name;
        std::function<ModuleBuilder()> build;
    };
    auto const cases = std::vector<Case> {
        { "try_table, an opcode of exception handling",
          [&] {
              return oneFunction(FuncType { .params = {}, .results = {} },
                                 {},
                                 { 0x1F, 0x40, 0x00, 0x0B }); // try_table with no clause
          } },
        { "global.set of an exnref global",
          [&] {
              auto builder =
                  oneFunction(FuncType { .params = {}, .results = {} }, {}, { 0xD0, 0x69, 0x24, 0x00 });
              builder.global(isoline::binary::GlobalType { .type = exceptionReference,
                                                           .mutability = isoline::binary::Mutability::Var },
                             { 0xD0, 0x69 });
              return builder;
          } },
        { "ref.null of the exception heap",
          [&] { return oneFunction(FuncType { .params = {}, .results = {} }, {}, { 0xD0, 0x69, 0x1A }); } },
        { "a call of an exnref parameter",
          [&] {
              auto builder = ModuleBuilder {};
              builder.type(FuncType { .params = {}, .results = {} });
              builder.type(FuncType { .params = { exceptionReference }, .results = {} });
              builder.function(0, {}, { 0xD0, 0x69, 0x10, 0x01 }).function(1, {}, {});
              return builder;
          } },
        { "a call_indirect of an exnref parameter",
          [&] {
              auto builder = ModuleBuilder {};
              builder.type(FuncType { .params = {}, .results = {} });
              builder.type(FuncType { .params = { exceptionReference }, .results = {} });
              builder.function(0, {}, { 0xD0, 0x69, 0x41, 0x00, 0x11, 0x01, 0x00 });
              builder.table(
                  isoline::binary::TableType { .limits = Limits { .min = 1, .max = std::nullopt } });
              return builder;
          } },
        { "a block of an exnref parameter",
          [&] {
              auto builder = ModuleBuilder {};
              builder.type(FuncType { .params = {}, .results = {} });
              builder.type(FuncType { .params = { exceptionReference }, .results = {} });
              builder.function(0, {}, { 0xD0, 0x69, 0x02, 0x01, 0x1A, 0x0B });
              return builder;
          } },
    };
    for (auto const& entry: cases)
    {
        INFO(entry.name);
        auto const translated = translateOf(entry.build());
        CHECK(translated->function.has_value());
    }
}

TEST_CASE("Translator.hintsOfDeadCodeAreSkipped")
{
    // block { br 0; local.get 0; if nop end } local.get 0; if nop end: the first if is dead code, never
    // asked for its hint, so the second's lookup steps over it. Its unlikely hint makes its then arm cold.
    auto builder = oneFunction(FuncType { .params = { I32 }, .results = {} },
                               {},
                               { 0x02,
                                 0x40,
                                 0x0C,
                                 0x00,
                                 0x20,
                                 0x00,
                                 0x04,
                                 0x40,
                                 0x01,
                                 0x0B,
                                 0x0B,
                                 0x20,
                                 0x00,
                                 0x04,
                                 0x40,
                                 0x01,
                                 0x0B });
    auto section = encodeName(isoline::binary::BranchHintSectionName);
    section.insert(section.end(), { 0x01, 0x00, 0x02, 0x07, 0x01, 0x00, 0x0E, 0x01, 0x00 });
    builder.rawSection(0, std::move(section));
    auto const translated = translateOf(builder);
    REQUIRE(translated->module->module().branchHints.size() == 2);
    auto cold = 0;
    for (auto const block: std::views::iota(uint32_t { 0 }, translated->function->blockCount()))
        cold += translated->function->block(BlockId { block }).hotness == Hotness::Cold ? 1 : 0;
    CHECK(cold == 1);
}

TEST_CASE("Translator.truncationBoundsOnlyForTruncations")
{
    using isoline::compiler::intermediate::truncationBoundsOf;
    CHECK(truncationBoundsOf(Operation::I32TruncF32S).has_value());
    CHECK_FALSE(truncationBoundsOf(Operation::I32TruncSatF32S).has_value());
    CHECK_FALSE(truncationBoundsOf(Operation::I32Add).has_value());
}

TEST_CASE("Translator.poolCapLeavesHeadroom")
{
    // The cap translation holds each pool to: the configured one up to half of what a pool index
    // addresses, never more, so that the backstop's refusal, one instruction past the cap, comes long
    // before the pool index's own limit. The default cap, what a pool index addresses, is halved.
    using isoline::compiler::intermediate::MaxPoolEntries;
    auto const capOf = [](uint64_t maxPoolEntries) {
        auto limits = CompileLimits {};
        limits.maxPoolEntries = maxPoolEntries;
        return translationPoolCap(limits);
    };
    CHECK(translationPoolCap(CompileLimits {}) == MaxPoolEntries / 2);
    CHECK(capOf(0) == 0);
    CHECK(capOf(2'500) == 2'500);
    CHECK(capOf(MaxPoolEntries / 2) == MaxPoolEntries / 2);
    CHECK(capOf((MaxPoolEntries / 2) + 1) == MaxPoolEntries / 2);
    CHECK(capOf(MaxPoolEntries) == MaxPoolEntries / 2);
    CHECK(capOf(std::numeric_limits<uint64_t>::max()) == MaxPoolEntries / 2);
}

TEST_CASE("Translator.reservationCeilingHoldsAtAnyFill")
{
    // A reservation's ceiling is the pools as they stood plus what it reserved, each pool its own: whatever
    // the pools' fill, an append within it passes and one entry past it, in either pool, does not. So a
    // construct that outruns its reservation is caught where it runs, not only where it meets the cap.
    constexpr auto Demand = PoolEntries { .operands = 1'000 + 1'024, .immediates = 2 + 1'024 };
    for (auto const fill: { uint64_t { 0 }, uint64_t { 37 }, uint64_t { 50'000 }, uint64_t { 1 } << 30U })
    {
        INFO("fill " << fill);
        auto const pools = PoolEntries { .operands = fill, .immediates = fill / 2 };
        auto const ceiling = ReservationCeiling { pools, Demand };
        CHECK(ceiling.covers(pools));
        CHECK(ceiling.covers(PoolEntries { .operands = pools.operands + Demand.operands,
                                           .immediates = pools.immediates + Demand.immediates }));
        CHECK_FALSE(ceiling.covers(PoolEntries { .operands = pools.operands + Demand.operands + 1,
                                                 .immediates = pools.immediates }));
        CHECK_FALSE(ceiling.covers(PoolEntries { .operands = pools.operands,
                                                 .immediates = pools.immediates + Demand.immediates + 1 }));
    }
    // Before the first reservation nothing is reserved: no append is covered.
    CHECK(ReservationCeiling { PoolEntries {}, PoolEntries {} }.covers(PoolEntries {}));
    CHECK_FALSE(ReservationCeiling { PoolEntries {}, PoolEntries {} }.covers(PoolEntries { .operands = 1 }));
}

// A construct that reserves its width but one and appends its width, far from any cap: the ceiling check
// ends the process (isoline::runtime::testing::endAtContractViolation()).
TEST_CASE("Contract.Translator.constructOutrunsItsReservation", "[.contract]")
{
    isoline::runtime::testing::endAtContractViolation();
    constexpr auto Width = uint64_t { 1'000 };
    constexpr auto Fill = uint64_t { 12'345 };
    auto const ceiling = ReservationCeiling { PoolEntries { .operands = Fill, .immediates = Fill },
                                              PoolEntries { .operands = Width - 1, .immediates = 0 } };
    ceiling.check(PoolEntries { .operands = Fill + Width, .immediates = Fill });
    FAIL("SURVIVED: a construct appended more than it reserved");
}

TEST_CASE("Translator.wideConstructsReserveBeforeTheyEmit")
{
    // Constructs whose emission is wide where nothing before them emits much: the end of an if without an
    // else and a br out of a block, each of 1'000 values (pushed by local.get, which emits nothing), a
    // function's end of 1'000 results, and a call and a call_ref of 1'000 arguments and 1'000 results after
    // which nothing reserves (an unreachable follows). Each reserves its own width, so a pool cap swept by
    // one up to what the function needs refuses at that construct first, just below the smallest cap that
    // translates. A call's arguments and results pass the room every instruction reserves for its fixed
    // part (FixedEmission, 1'024): one that emitted without its own reservation would pass the cap,
    // which the next check of the pools refuses. So do a loop of 2'049 header parameters (its body
    // sets as many locals) and the end of an if without an else whose then arm sets 1'025 locals: their
    // blocks' parameter runs, grown by doubling from 4, would take up to twice the count reserved for them,
    // past that room; each run is sized once instead (Builder::reserveParameters). So do the entry's 1'000
    // parameters (enter()), and a br_table to each of 2'048 nested loops, whose edge blocks each poll before
    // their jump: four operand pool entries per loop beyond its arguments, 8'192 in all. The same table
    // after an atomic.fence on a shared memory 0 settles each edge too, its stale bound loaded on the edge
    // (EdgeSettle): one operand pool entry more per loop.
    //
    // A cap an emitter passes by outrunning its reservation is refused too, by the translation's backstop
    // (PoolCheck::Backstop), never ended on; the sweep requires every refusal to be the reservation's.
    constexpr auto Width = uint32_t { 1'000 };
    auto pushEvery = Bytes {};
    for ([[maybe_unused]] auto const value: std::views::iota(uint32_t { 0 }, Width))
        pushEvery.insert(pushEvery.end(), { 0x20, 0x00 });
    auto dropEvery = Bytes(Width, 0x1A);
    // The then arm modifies some locals, so that its end passes more than the else arm's: its reservation
    // is then the widest of the function.
    constexpr auto Modified = uint32_t { 50 };
    auto setSome = Bytes {};
    for (auto const local: std::views::iota(uint32_t { 1 }, Modified + 1))
        setSome = code({ setSome, localGet(0), localSet(local) });
    // Type 0 takes the i32 every function does, type 1 is Width values to Width values.
    auto const wide = [&](Bytes const& body, std::vector<ValueType> results = {}) {
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { I32 }, .results = std::move(results) });
        builder.type(FuncType { .params = std::vector(Width, I32), .results = std::vector(Width, I32) });
        builder.function(0, std::vector(Modified, I32), body);
        return builder;
    };
    auto callee = ModuleBuilder {};
    callee.type(FuncType { .params = { I32 }, .results = {} });
    callee.type(FuncType { .params = std::vector(Width, I32), .results = std::vector(Width, I32) });
    callee.function(0, {}, code({ pushEvery, call(1), unreachable() }));
    callee.function(1, {}, pushEvery);
    // The same call through a reference: ref.func, then call_ref of Width arguments.
    auto referenceCallee = ModuleBuilder {};
    referenceCallee.type(FuncType { .params = { I32 }, .results = {} });
    referenceCallee.type(FuncType { .params = std::vector(Width, I32), .results = std::vector(Width, I32) });
    referenceCallee.function(0, {}, code({ pushEvery, { 0xD2, 0x01, 0x14, 0x01 }, unreachable() }));
    referenceCallee.function(1, {}, pushEvery);
    referenceCallee.element({ 0x03, 0x00, 0x01, 0x01 });
    // A construct whose block takes Count locals as parameters: each set within it from the i32 parameter.
    auto const settingLocals = [](uint32_t count, Bytes const& opening) {
        auto setEvery = Bytes {};
        for (auto const local: std::views::iota(uint32_t { 1 }, count + 1))
            setEvery = code({ setEvery, localGet(0), localSet(local) });
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { I32 }, .results = {} });
        builder.function(0, std::vector(count, I32), code({ opening, setEvery, { 0x0B } }));
        return builder;
    };
    // Loops nested that deep, the innermost a br_table of the constant 0 to every one of them, after ten
    // calls of Width arguments and results: their 20'000 operands, which take no immediates, make the operand
    // pool the one the table's reservation is held to (its immediates, 8 per target, would dominate
    // otherwise). The table reserves 10 immediates per loop target and appends 5 (its switch's 2, the edge
    // block's 3), so the operand pool must lead the immediate pool by more than 5 per loop for the operands
    // to bind, and by FixedEmission and a sampling step more for a cap the edge polls' operands
    // (LoopEdgePoll, 4 per loop) would pass beyond a short reservation to be sampled: its minimumLead.
    constexpr auto TableLoops = uint32_t { 2'048 };
    constexpr auto TableStep = uint64_t { 61 };
    constexpr auto TableLead = (uint64_t { 5 } * TableLoops) + 1'024 + TableStep;
    // The settling table's edge blocks append 2 immediates more each, its bound's load.
    constexpr auto SettlingTableLead = (uint64_t { 7 } * TableLoops) + 1'024 + TableStep;
    // Before the table, in the innermost loop: an atomic.fence, which makes memory 0's bound stale.
    auto const fence = Bytes { 0xFE, 0x03, 0x00 };
    auto const loopTable = [&](uint32_t loops, Bytes const& beforeTable = {}) {
        auto body = Bytes {};
        for ([[maybe_unused]] auto const repetition: std::views::iota(0, 10))
            body = code({ body, pushEvery, call(1), dropEvery });
        for ([[maybe_unused]] auto const level: std::views::iota(uint32_t { 0 }, loops))
            body.insert(body.end(), { 0x03, 0x40 });
        body = code({ body, beforeTable, i32Const(0), { 0x0E }, encodeU32(loops - 1) });
        for (auto const label: std::views::iota(uint32_t { 0 }, loops))
            body = code({ body, encodeU32(label) });
        body = code({ body, Bytes(loops, 0x0B) });
        auto builder = ModuleBuilder {};
        builder.type(FuncType { .params = { I32 }, .results = {} });
        builder.type(FuncType { .params = std::vector(Width, I32), .results = std::vector(Width, I32) });
        builder.function(0, {}, body);
        builder.function(1, {}, pushEvery);
        return builder;
    };
    auto settlingTable = loopTable(TableLoops, fence);
    settlingTable.memory(
        MemoryType { .limits = Limits { .min = 1, .max = 1, .addressType = AddressType::I32 },
                     .sharing = Sharing::Shared });
    // The entry's parameters, as many as a function type may take (DecodeLimits::maxParams), and no body.
    auto parameters = ModuleBuilder {};
    parameters.type(FuncType { .params = std::vector(Width, I32), .results = {} });
    parameters.function(0, {}, {});
    // Each builder with the step of the caps sampled below its smallest: one a construct outrunning its
    // reservation passes lies within its excess past FixedEmission of where the reservation would refuse.
    // A row whose construct is seen only while its operand pool binds names the lead over the immediate pool
    // it needs at the smallest cap that translates (minimumLead): it fails, rather than passing without
    // testing anything, once the immediate pool binds instead.
    // The entry's run, grown by doubling from 4, would take 2'044 entries for its 1'000: 21 past what it
    // and FixedEmission reserve, too few for every 61st cap, so every cap is swept.
    struct Row
    {
        ModuleBuilder builder;
        uint64_t step;
        uint64_t minimumLead = 0; ///< The operand pool's lead it needs; 0 for none.
        FeatureSet features = isoline::compiler::translatedFeatures(); ///< What it is translated with.
    };
    auto const rows = std::to_array<Row>({
        { .builder = wide(code({ pushEvery, localGet(0), { 0x04, 0x01 }, setSome, { 0x0B }, dropEvery })),
          .step = 61 },
        { .builder = wide(code({ pushEvery, { 0x02, 0x01 }, br(0), { 0x0B }, dropEvery })), .step = 61 },
        { .builder = wide(pushEvery, std::vector(Width, I32)), .step = 61 },
        { .builder = callee, .step = 61 },
        { .builder = referenceCallee, .step = 61 },
        { .builder = settingLocals(2'049, { 0x03, 0x40 }), .step = 61 },
        { .builder = settingLocals(1'025, code({ localGet(0), { 0x04, 0x40 } })), .step = 61 },
        { .builder = loopTable(TableLoops), .step = TableStep, .minimumLead = TableLead },
        { .builder = settlingTable,
          .step = TableStep,
          .minimumLead = SettlingTableLead,
          .features = isoline::compiler::translatedFeatures().with(isoline::Feature::Threads) },
        { .builder = parameters, .step = 1 },
    });
    for (auto const& [builder, step, minimumLead, features]: rows)
    {
        auto const translatesAt = [&builder, &features](uint64_t cap) {
            auto limits = CompileLimits {};
            limits.maxPoolEntries = cap;
            auto const result = translateOf(builder, Options { .limits = limits, .features = features });
            if (!result->function)
            {
                INFO("cap " << cap);
                CHECK(result->error->code == CompileErrorCode::PoolTooLarge);
                CHECK(result->error->poolCheck == PoolCheck::Reservation);
            }
            return result->function.has_value();
        };
        // The smallest cap that translates, by bisection, then every cap of the 64 below it refuses.
        auto low = uint64_t { 0 };
        auto high = uint64_t { 1 } << 16U;
        REQUIRE(translatesAt(high));
        while (low + 1 < high)
        {
            auto const middle = low + ((high - low) / 2);
            (translatesAt(middle) ? high : low) = middle;
        }
        CHECK(high > Width);
        if (minimumLead > 0)
        {
            auto limits = CompileLimits {};
            limits.maxPoolEntries = high;
            auto const result = translateOf(builder, Options { .limits = limits, .features = features });
            REQUIRE(result->function);
            auto const operands = result->function->operandPoolSize();
            auto const immediates = result->function->immediatePoolSize();
            INFO("operand pool " << operands << ", immediate pool " << immediates);
            CHECK(operands > immediates + minimumLead);
        }
        for (auto const cap: std::views::iota(high - 64, high))
            CHECK_FALSE(translatesAt(cap));
        // And every step-th cap below, each refused by the reservation, never by the backstop.
        for (auto const cap: std::views::iota(uint64_t { 0 }, high / step)
                                 | std::views::transform([step](uint64_t index) { return index * step; }))
            CHECK_FALSE(translatesAt(cap));
    }
}

namespace
{

/// Function @p codeIndex of the module @p wat spells, translated (and verified: translateOf()).
std::unique_ptr<Translated> translatedText(std::string_view wat, uint32_t codeIndex = 0)
{
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto translated = translateOf(*bytes, Options { .codeIndex = codeIndex });
    REQUIRE(translated->function.has_value());
    return translated;
}

/// The index of the line of @p lines that holds @p needle as its operation: its text after "= " or the
/// indentation, followed by a space or the line's end; fails the test without one.
std::size_t operationLine(std::vector<std::string_view> const& lines, std::string_view needle)
{
    for (auto const index: std::views::iota(std::size_t { 0 }, lines.size()))
    {
        auto line = lines[index];
        if (auto const assigned = line.find("= "); assigned != std::string_view::npos)
            line.remove_prefix(assigned + 2);
        while (line.starts_with(' '))
            line.remove_prefix(1);
        if (line.starts_with(needle) && (line.size() == needle.size() || line[needle.size()] == ' '))
            return index;
    }
    FAIL("no " << needle);
    return 0;
}

} // namespace

TEST_CASE("Translator.immutableConstantGlobalsFold")
{
    // global.get of a defined, immutable global whose initializer is one numeric constant is that constant,
    // and loads nothing; a mutable, imported or computed one still loads its cell.
    constexpr auto Wat = std::string_view { R"((module
  (import "host" "imported" (global $imported i32))
  (global $base i32 (i32.const 256))
  (global $wide i64 (i64.const -5))
  (global $single f32 (f32.const 1.5))
  (global $double f64 (f64.const 2.5))
  (global $counter (mut i32) (i32.const 7))
  (global $copied i32 (global.get $imported))
  (func (result i32 i64 f32 f64 i32 i32)
    (global.get $base) (global.get $wide) (global.get $single) (global.get $double) (global.get $counter)
    (global.get $copied)))
)" };
    auto const text = translatedText(Wat)->text();
    INFO(text);
    CHECK(text.contains("= i32.const [value=256]\n"));
    CHECK(text.contains(std::format("= i64.const [value={}]\n", static_cast<uint64_t>(int64_t { -5 }))));
    CHECK(text.contains(std::format("= f32.const [value={}]\n", std::bit_cast<uint32_t>(1.5F))));
    CHECK(text.contains(std::format("= f64.const [value={}]\n", std::bit_cast<uint64_t>(2.5))));
    CHECK(text.contains("= load_global [global=5, type=i32]\n"));
    CHECK(text.contains("= load_global [global=6, type=i32]\n"));
    CHECK(countOf(text, "= load_global") == 2);
}

TEST_CASE("Translator.returnCallLeavesTheFrameFirst")
{
    // The reference's tailCall (P5b Decision D7): the countdown stored, the frame released, then the jump;
    // the callee's FunctionEntry poll and enterFrame follow in the callee. The loop counts the countdown
    // down, so that the execution state no longer holds it and the tail call must store it.
    constexpr auto Wat = std::string_view { R"((module
  (func $callee (param i32) (result i32) (local.get 0))
  (func (param i32) (result i32)
    (loop $again (br_if $again (i32.eqz (local.get 0))))
    (return_call $callee (local.get 0))
    (i32.const 7)))
)" };
    auto const translated = translatedText(Wat, 1);
    auto const text = translated->text();
    INFO(text);
    auto const lines = linesOf(text);
    auto const jump = operationLine(lines, "return_call");
    REQUIRE(jump >= 2);
    CHECK(lines[jump - 2].contains("store_context"));
    CHECK(lines[jump - 1].contains("leave_frame"));
    CHECK(lines[jump].contains("[function=0]"));
    // The callee's results are the caller's: nothing is reloaded after it, and the dead code after it emits
    // nothing, no return among it.
    CHECK(countOf(text, "leave_frame") == 1);
    CHECK(countOf(text, "  return ") == 0);
    CHECK(countOf(text, "i32.const [value=7]") == 0);
}

TEST_CASE("Translator.returnCallIndirectChecksBeforeLeaving")
{
    // Every check of the callee traps with the frame still charged, as the reference's indirectCallee does
    // before its tailCall: the element, a null element, the dispatch row, the type; only then the frame is
    // released, right before the terminator.
    SECTION("return_call_indirect")
    {
        constexpr auto Wat = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (table 1 funcref)
  (func (param i32) (param i32) (result i32)
    (return_call_indirect (type $unary) (local.get 0) (local.get 1))))
)" };
        auto const translated = translatedText(Wat);
        auto const text = translated->text();
        INFO(text);
        auto const lines = linesOf(text);
        auto const leave = operationLine(lines, "leave_frame");
        auto const jump = operationLine(lines, "return_call_indirect");
        CHECK(jump == leave + 1);
        for (auto const check:
             { "check_table", "load_table_row", "load_dispatch_type", "type_id", "trap_if" })
        {
            INFO(check);
            CHECK(operationLine(lines, check) < leave);
        }
        CHECK(countOf(text, "load_context") == 1); // the entry's alone: nothing is reloaded after the jump
    }
    SECTION("return_call_ref")
    {
        constexpr auto Wat = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (func (param $f (ref null $unary)) (param $x i32) (result i32)
    (return_call_ref $unary (local.get $x) (local.get $f))))
)" };
        auto const translated = translatedText(Wat);
        auto const text = translated->text();
        INFO(text);
        auto const lines = linesOf(text);
        auto const leave = operationLine(lines, "leave_frame");
        CHECK(operationLine(lines, "check_function_reference") < leave);
        CHECK(operationLine(lines, "return_call_reference") == leave + 1);
    }
}

TEST_CASE("Translator.returnCallOfAWasmImportJumpsThroughTheRow")
{
    // A return_call of an import is a true tail call through the import's row, as return_call_indirect's is
    // (P5b Decision D7): one terminator, return_call_import naming the import (as a call of one is
    // call_import), after the frame's release, never a
    // call_import followed by a return. Like return_call_indirect, it makes its module reload the context
    // after every call (contextReloadOf()), since the import may be another instance's function; a
    // return_call of the module's own function does not. Going through the row is the targets' (P5b Tasks 6
    // and 7: the same machine terminator as return_call_indirect). Whether the row is a host function's is
    // known only at run time, so a host import's return_call translates alike; its call-then-return
    // execution is the targets' to pin (Tasks 6 and 7), and its Discarded exception site Task 12's. The loop
    // counts the countdown down, so that the tail call must store it before the release.
    constexpr auto Imported = std::string_view { R"((module
  (import "m" "f" (func $f (param i32) (result i32)))
  (func (param i32) (result i32)
    (loop $again (br_if $again (i32.eqz (local.get 0))))
    (return_call $f (local.get 0))))
)" };
    auto const translated = translatedText(Imported);
    auto const text = translated->text();
    INFO(text);
    auto const lines = linesOf(text);
    auto const jump = operationLine(lines, "return_call_import");
    REQUIRE(jump >= 2);
    CHECK(lines[jump].contains("[function=0]"));
    CHECK(lines[jump - 1].contains("leave_frame"));
    CHECK(lines[jump - 2].contains("store_context"));
    CHECK(countOf(text, "leave_frame") == 1);
    CHECK(countOf(text, "call_import") == countOf(text, "return_call_import")); // no call_import of its own
    // Nothing after it: no reload of the context, no return of the results, which the callee returns.
    REQUIRE(jump + 1 < lines.size());
    CHECK_FALSE(lines[jump + 1].starts_with("  ")); // the block's last line: a block label or the text's end
    using isoline::compiler::machine::ContextReload;
    using isoline::compiler::translation::contextReloadOf;
    CHECK(contextReloadOf(*translated->module) == ContextReload::AfterEveryCall);

    constexpr auto Indirect = std::string_view { R"((module
  (type $unary (func (param i32) (result i32)))
  (table 1 funcref)
  (func (param i32) (result i32) (return_call_indirect (type $unary) (local.get 0) (i32.const 0))))
)" };
    CHECK(contextReloadOf(*translatedText(Indirect)->module) == ContextReload::AfterEveryCall);
    constexpr auto SameModule = std::string_view { R"((module
  (import "m" "f" (func $f (param i32) (result i32)))
  (func $own (param i32) (result i32) (call $f (local.get 0)))
  (func (param i32) (result i32) (return_call $own (local.get 0))))
)" };
    CHECK(contextReloadOf(*translatedText(SameModule, 1)->module) == ContextReload::None);
}

TEST_CASE("Translator.contextOnReturnFollowsAChainOfTailCalls")
{
    // A function returns with its caller's context unless a tail call through a row (return_call_indirect,
    // return_call_ref) or of an import, its own or one of a function of the module it tail-calls, directly
    // or through others, returned from another instance (contextOnReturnOf()). Its own calls do not count: a
    // dispatched one restores the context, a direct one reloads it where needed. A chain back to such a
    // function is found whatever the order of the functions.
    using isoline::compiler::machine::ContextOnReturn;
    constexpr auto Wat = std::string_view { R"((module
  (import "m" "f" (func $f (param i32) (result i32)))
  (type $unary (func (param i32) (result i32)))
  (table 1 funcref)
  (func $first (param i32) (result i32) (return_call $second (local.get 0)))
  (func $second (param i32) (result i32) (return_call $third (local.get 0)))
  (func $third (param i32) (result i32) (return_call_indirect (type $unary) (local.get 0) (i32.const 0)))
  (func $import (param i32) (result i32) (return_call $f (local.get 0)))
  (func $calls (param i32) (result i32) (call_indirect (type $unary) (call $third (local.get 0)) (i32.const 0)))
  (func $own (param i32) (result i32) (return_call $calls (local.get 0)))
  (func $leaf (param i32) (result i32) (local.get 0)))
)" };
    auto const translated = translatedText(Wat);
    auto const contexts = isoline::compiler::translation::contextOnReturnOf(*translated->module);
    CHECK(contexts
          == std::vector { ContextOnReturn::MayDiffer,
                           ContextOnReturn::MayDiffer,
                           ContextOnReturn::MayDiffer,
                           ContextOnReturn::MayDiffer,
                           ContextOnReturn::Kept,
                           ContextOnReturn::Kept,
                           ContextOnReturn::Kept });
}

// --- Vectors (P5b Task 18) -------------------------------------------------------------------------------

namespace
{

/// Function @p codeIndex of the module @p wat spells, translated in @p mode with every feature translation
/// lowers; it must translate.
std::unique_ptr<Translated> vectorText(std::string_view wat, ExecutionMode mode, uint32_t codeIndex = 0)
{
    auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto translated = translateOf(*bytes, Options { .mode = mode, .codeIndex = codeIndex });
    if (translated->error)
        FAIL(isoline::compiler::describe(*translated->error));
    REQUIRE(translated->function.has_value());
    return translated;
}

/// The value a line of the Printer's text defines: "vN" of "  vN = ...".
std::string_view definedBy(std::string_view line)
{
    auto const begin = line.find('v');
    auto const end = line.find(' ', begin);
    REQUIRE(begin != std::string_view::npos);
    REQUIRE(end != std::string_view::npos);
    return line.substr(begin, end - begin);
}

/// The text format's name of a value of @p kind, a number or a v128.
std::string_view spelledKind(isoline::binary::ValueKind kind)
{
    using isoline::binary::ValueKind;
    switch (kind)
    {
        case ValueKind::I32: return "i32";
        case ValueKind::I64: return "i64";
        case ValueKind::F32: return "f32";
        case ValueKind::F64: return "f64";
        case ValueKind::V128: return "v128";
        case ValueKind::Ref: break;
    }
    FAIL("no number or vector");
    return "";
}

/// A module of one function applying vector instruction @p info, which takes no immediate, to its
/// parameters, one per operand, and returning its result.
std::string appliedToParameters(isoline::binary::OpcodeInfo const& info)
{
    auto params = std::string {};
    auto operands = std::string {};
    auto const& signature = isoline::binary::signatureInfo(info.signature);
    for (auto const [position, kind]: core::views::enumerate(signature.paramKinds()))
    {
        params += std::format(" {}", spelledKind(kind));
        operands += std::format(" (local.get {})", position);
    }
    return std::format("(module (func (param{}) (result {}) ({}{})))",
                       params,
                       spelledKind(signature.resultKinds().front()),
                       info.text,
                       operands);
}

/// Whether @p info is a vector instruction that takes no immediate.
bool isPlainVector(isoline::binary::OpcodeInfo const& info)
{
    return (info.proposal == isoline::Feature::Simd || info.proposal == isoline::Feature::RelaxedSimd)
           && info.immediate == isoline::binary::ImmediateKind::None;
}

} // namespace

TEST_CASE("Translator.vectorLoadsGoThroughCheckMemory")
{
    // Every vector access checks its own width, as a scalar one does: checkMemory's span is the bytes it
    // moves (16 for v128.load and v128.store, 8 for an extending load and a 64-bit splat or zero load, 4 and
    // 1 for the narrower ones, a lane's width for a lane's load or store), and the access takes the address
    // the check returned, with that size. A lane's access names its lane.
    struct Case
    {
        std::string_view instruction; ///< The instruction, as the text format spells it with its lane.
        uint64_t width;               ///< The bytes it moves.
        std::string_view access;      ///< The operation that moves them.
        std::string_view lane;        ///< Its lane immediate, as the Printer spells it; empty for none.
    };
    for (auto const& [instruction, width, access, lane]: std::to_array<Case>({
             { "v128.load", 16, "load_vector", "" },
             { "v128.load8x8_s", 8, "load_vector", "" },
             { "v128.load16x4_u", 8, "load_vector", "" },
             { "v128.load32x2_s", 8, "load_vector", "" },
             { "v128.load64_zero", 8, "load_vector", "" },
             { "v128.load32_zero", 4, "load_vector", "" },
             { "v128.load8_splat", 1, "load_vector", "" },
             { "v128.load16_splat", 2, "load_vector", "" },
             { "v128.load32_splat", 4, "load_vector", "" },
             { "v128.load64_splat", 8, "load_vector", "" },
             { "v128.load8_lane 15", 1, "load_lane", "lane=15" },
             { "v128.load16_lane 7", 2, "load_lane", "lane=7" },
             { "v128.load32_lane 3", 4, "load_lane", "lane=3" },
             { "v128.load64_lane 1", 8, "load_lane", "lane=1" },
             { "v128.store", 16, "store", "" },
             { "v128.store8_lane 9", 1, "store_lane", "lane=9" },
             { "v128.store16_lane 6", 2, "store_lane", "lane=6" },
             { "v128.store32_lane 2", 4, "store_lane", "lane=2" },
             { "v128.store64_lane 0", 8, "store_lane", "lane=0" },
         }))
    {
        INFO(instruction);
        auto const isLoad = instruction.starts_with("v128.load");
        auto const takesVector = !isLoad || !lane.empty();
        auto const applied =
            std::format("({} (local.get 0){})", instruction, takesVector ? " (local.get 1)" : "");
        auto const wat = std::format("(module (memory 1) (func (param i32 v128) {}))",
                                     isLoad ? std::format("(drop {})", applied) : applied);
        auto const translated = vectorText(wat, ExecutionMode::Production);
        auto const text = translated->text();
        INFO(text);
        auto const lines = linesOf(text);
        CHECK(countOf(text, "check_memory") == 1);
        auto const check = operationLine(lines, "check_memory");
        CHECK(lines[check].contains(std::format("check_memory v0, ")));
        CHECK(lines[check].ends_with(std::format("[memory=0, offset=0, span={}]", width)));
        auto const at = operationLine(lines, access);
        CHECK(at > check);
        CHECK(lines[at].contains(std::format("{} {}", access, definedBy(lines[check]))));
        CHECK(lines[at].contains(std::format("size={}", width)));
        if (!lane.empty())
            CHECK(lines[at].contains(lane));
    }
}

TEST_CASE("Translator.vectorLoadOfNamesWholeVectorLoadsAlone")
{
    // vectorLoadOf() gives the form of a v128 load that is not a lane's, and none for a scalar load, a lane's
    // load, a store, or a load of a shape and width no row has.
    using isoline::binary::memoryAccessOf;
    using isoline::binary::Opcode;
    using isoline::compiler::intermediate::VectorLoad;
    using isoline::compiler::translation::vectorLoadOf;
    auto const accessOf = [](Opcode opcode) {
        auto const* const access = memoryAccessOf(opcode);
        Require(access != nullptr); // every opcode here has its row
        return *access;
    };
    CHECK(vectorLoadOf(accessOf(Opcode::V128Load)) == VectorLoad::Plain);
    CHECK(vectorLoadOf(accessOf(Opcode::V128Load8x8S)) == VectorLoad::Extend8x8S);
    for (auto const opcode: { Opcode::I32Load, Opcode::I64Load32U, Opcode::V128Load8Lane, Opcode::V128Store })
    {
        INFO(isoline::binary::opcodeInfo(opcode).text);
        CHECK_FALSE(vectorLoadOf(accessOf(opcode)).has_value());
    }
    auto unlisted = accessOf(Opcode::V128Load32Splat);
    unlisted.width = 16;
    CHECK_FALSE(vectorLoadOf(unlisted).has_value());
}

TEST_CASE("Translator.vectorAccessPastTwoToThe64Traps")
{
    // A memory64 vector access whose offset and width pass 2^64 - 1 fits no index: it traps
    // OutOfBoundsMemoryAccess with its operands evaluated, and checks nothing, as a scalar one does.
    for (auto const* const instruction:
         { "(drop (v128.load offset=18446744073709551615 (local.get 0)))",
           "(v128.store offset=18446744073709551600 (local.get 0) (local.get 1))",
           "(drop (v128.load32_lane offset=18446744073709551613 1 (local.get 0) "
           "(local.get 1)))" })
    {
        INFO(instruction);
        auto const translated =
            vectorText(std::format("(module (memory i64 1) (func (param i64 v128) {}))", instruction),
                       ExecutionMode::Production);
        auto const text = translated->text();
        INFO(text);
        CHECK(countOf(text, "check_memory") == 0);
        CHECK(countOf(text,
                      std::format("[trap={}]",
                                  std::to_underlying(isoline::runtime::TrapCode::OutOfBoundsMemoryAccess)))
              == 1);
    }
}

TEST_CASE("Translator.deterministicCanonicalizesEveryLane")
{
    // Deterministic mode follows every vector operation that may make a NaN with canonicalizeNanVector of its
    // result's lane type (P5b Decision D13): f32x4's and f64x2's arithmetic, square root, rounding, min and
    // max, the conversions between the two widths, and the relaxed madd, nmadd, min and max, whose
    // deterministic profile computes them so. Nothing else, and nothing in Production mode: the bit
    // operations (abs, neg, pmin, pmax) and the integer conversions keep what their lanes hold.
    /// The lane type an instruction's NaNs are canonicalized as, by an oracle of the instruction's name.
    auto const canonicalizedAs = [](std::string_view text) -> std::optional<std::string_view> {
        if (text == "f32x4.demote_f64x2_zero")
            return "f32";
        if (text == "f64x2.promote_low_f32x4")
            return "f64";
        for (auto const& [prefix, lanes]: std::to_array<std::pair<std::string_view, std::string_view>>(
                 { { "f32x4.", "f32" }, { "f64x2.", "f64" } }))
        {
            if (!text.starts_with(prefix))
                continue;
            auto const operation = text.substr(prefix.size());
            for (auto const producing: { "add",
                                         "sub",
                                         "mul",
                                         "div",
                                         "sqrt",
                                         "min",
                                         "max",
                                         "ceil",
                                         "floor",
                                         "trunc",
                                         "nearest",
                                         "relaxed_madd",
                                         "relaxed_nmadd",
                                         "relaxed_min",
                                         "relaxed_max" })
                if (operation == producing)
                    return lanes;
        }
        return std::nullopt;
    };
    auto canonicalized = 0;
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        if (!isPlainVector(info)
            || isoline::binary::signatureInfo(info.signature).resultKinds().front()
                   != isoline::binary::ValueKind::V128)
            continue;
        INFO(info.text);
        auto const wat = appliedToParameters(info);
        auto const deterministic = vectorText(wat, ExecutionMode::Deterministic)->text();
        auto const production = vectorText(wat, ExecutionMode::Production)->text();
        INFO(deterministic);
        CHECK(countOf(production, "canonicalize_nan_vector") == 0);
        auto const lanes = canonicalizedAs(info.text);
        if (!lanes)
        {
            CHECK(countOf(deterministic, "canonicalize_nan_vector") == 0);
            continue;
        }
        ++canonicalized;
        CHECK(countOf(deterministic, "canonicalize_nan_vector") == 1);
        auto const lines = linesOf(deterministic);
        auto const made = operationLine(lines, info.text);
        CHECK(deterministic.contains(
            std::format("= canonicalize_nan_vector {} [lanes={}]\n", definedBy(lines[made]), *lanes)));
    }
    // Eleven of each width, the two conversions, and four relaxed ones of each width.
    CHECK(canonicalized == 2 + (2 * 11) + (2 * 4));
}

TEST_CASE("Translator.relaxedFollowsTheMode")
{
    // A relaxed instruction is its RelaxedTranslationTable row's deterministic operation in Deterministic
    // mode, the one of its own name, which computes the wg-3.0 text's deterministic profile, and the row's
    // production operation in Production mode: the choice the target's selection row names, or the fused
    // multiply-add (P5b Decision D14). Every relaxed instruction has its row.
    auto const productionOf = std::to_array<std::pair<std::string_view, std::string_view>>({
        { "i8x16.relaxed_swizzle", "i8x16.relaxed_swizzle_production" },
        { "i32x4.relaxed_trunc_f32x4_s", "i32x4.relaxed_trunc_f32x4_s_production" },
        { "i32x4.relaxed_trunc_f32x4_u", "i32x4.relaxed_trunc_f32x4_u_production" },
        { "i32x4.relaxed_trunc_f64x2_s_zero", "i32x4.relaxed_trunc_f64x2_s_zero_production" },
        { "i32x4.relaxed_trunc_f64x2_u_zero", "i32x4.relaxed_trunc_f64x2_u_zero_production" },
        { "f32x4.relaxed_madd", "f32x4.fused_multiply_add" },
        { "f32x4.relaxed_nmadd", "f32x4.fused_negated_multiply_add" },
        { "f64x2.relaxed_madd", "f64x2.fused_multiply_add" },
        { "f64x2.relaxed_nmadd", "f64x2.fused_negated_multiply_add" },
        { "i8x16.relaxed_laneselect", "i8x16.relaxed_laneselect_production" },
        { "i16x8.relaxed_laneselect", "i16x8.relaxed_laneselect_production" },
        { "i32x4.relaxed_laneselect", "i32x4.relaxed_laneselect_production" },
        { "i64x2.relaxed_laneselect", "i64x2.relaxed_laneselect_production" },
        { "f32x4.relaxed_min", "f32x4.relaxed_min_production" },
        { "f32x4.relaxed_max", "f32x4.relaxed_max_production" },
        { "f64x2.relaxed_min", "f64x2.relaxed_min_production" },
        { "f64x2.relaxed_max", "f64x2.relaxed_max_production" },
        { "i16x8.relaxed_q15mulr_s", "i16x8.relaxed_q15mulr_s_production" },
        { "i16x8.relaxed_dot_i8x16_i7x16_s", "i16x8.relaxed_dot_i8x16_i7x16_s_production" },
        { "i32x4.relaxed_dot_i8x16_i7x16_add_s", "i32x4.relaxed_dot_i8x16_i7x16_add_s_production" },
    });
    auto relaxed = std::size_t { 0 };
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        if (info.proposal != isoline::Feature::RelaxedSimd)
            continue;
        INFO(info.text);
        ++relaxed;
        auto const found =
            std::ranges::find(productionOf, info.text, &std::pair<std::string_view, std::string_view>::first);
        REQUIRE(found != productionOf.end());
        auto const wat = appliedToParameters(info);
        auto const deterministic = vectorText(wat, ExecutionMode::Deterministic)->text();
        auto const production = vectorText(wat, ExecutionMode::Production)->text();
        INFO(deterministic << "\n" << production);
        CHECK(countOf(deterministic, std::format("= {} v", info.text)) == 1);
        CHECK(countOf(deterministic, std::format("= {} v", found->second)) == 0);
        CHECK(countOf(production, std::format("= {} v", found->second)) == 1);
        CHECK(countOf(production, std::format("= {} v", info.text)) == 0);
    }
    CHECK(relaxed == productionOf.size());
}

TEST_CASE("Translator.vectorImmediatesReachTheirOperations")
{
    // v128.const's sixteen bytes become two words, the lower first, and i8x16.shuffle's sixteen lane indices
    // sixteen immediates; a lane's extract names the lane, its width, its extension and its scalar type, a
    // lane's replace the lane and its width; a v128 global, local, select and call carry a V128 value.
    constexpr auto Wat = std::string_view { R"((module
  (global $g (mut v128) (v128.const i64x2 0 0))
  (func $callee (param v128) (result v128) (local.get 0))
  (func (param v128 v128 i32) (result i32)
    (local v128)
    (local.set 3 (v128.const i64x2 0x0706050403020100 0x0F0E0D0C0B0A0908))
    (global.set $g (i8x16.shuffle 31 0 30 1 29 2 28 3 27 4 26 5 25 6 24 7 (local.get 0) (local.get 3)))
    (local.set 3 (i16x8.replace_lane 5 (local.get 1) (local.get 2)))
    (local.set 3 (call $callee (select (local.get 3) (global.get $g) (local.get 2))))
    (i32.add (i8x16.extract_lane_s 15 (local.get 3)) (i32x4.extract_lane 3 (local.get 3)))))
)" };
    auto const text = vectorText(Wat, ExecutionMode::Production, 1)->text();
    INFO(text);
    CHECK(text.contains("= v128.const [value=506097522914230528, value=1084818905618843912]\n"));
    CHECK(text.contains("= i8x16.shuffle v0, v"));
    CHECK(text.contains("[shuffle_lane=31, shuffle_lane=0, shuffle_lane=30, shuffle_lane=1, shuffle_lane=29, "
                        "shuffle_lane=2, shuffle_lane=28, shuffle_lane=3, shuffle_lane=27, shuffle_lane=4, "
                        "shuffle_lane=26, shuffle_lane=5, shuffle_lane=25, shuffle_lane=6, shuffle_lane=24, "
                        "shuffle_lane=7]\n"));
    CHECK(text.contains("= replace_lane v1, v2 [lane=5, size=2]\n"));
    CHECK(text.contains("[lane=15, size=1, extension=1, type=i32]\n"));
    CHECK(text.contains("[lane=3, size=4, extension=0, type=i32]\n"));
    CHECK(text.contains("store_global v"));
    CHECK(text.contains("= load_global [global=0, type=v128]\n"));
    CHECK(text.contains("= select v"));
    CHECK(text.contains("= call v"));
}

TEST_CASE("Translator.everyVectorInstructionTranslates")
{
    // Every instruction of SIMD and relaxed SIMD that takes no immediate translates, in both modes, to an
    // operation of its own name in Deterministic mode (a relaxed one's production operation in Production
    // mode), and its function verifies.
    auto plain = 0;
    for (auto const& info: isoline::binary::OpcodeTable)
    {
        if (!isPlainVector(info))
            continue;
        INFO(info.text);
        ++plain;
        auto const wat = appliedToParameters(info);
        CHECK(
            vectorText(wat, ExecutionMode::Deterministic)->text().contains(std::format("= {} v", info.text)));
        std::ignore = vectorText(wat, ExecutionMode::Production);
    }
    CHECK(plain == 218);
}

TEST_CASE("Translator.callRefOmitsTheNullTestOfAProvedReference")
{
    // A reference br_on_null fell through with, or ref.as_non_null passed, is not null for the rest of the
    // construct it was proved in (Nullness::NonNull), and only there: an if's else arm and the code after a
    // block are reached by paths that never proved it (Nullness::MaybeNull).
    struct Case
    {
        std::string_view name;     ///< What it is.
        std::string_view body;     ///< The function's body.
        std::vector<int> nullness; ///< Each check_function_reference's, in order.
    };
    auto const cases = std::to_array<Case>({
        { "not proved", "(call_ref $unary (local.get $x) (local.get $f))", { 0 } },
        { "ref.as_non_null", "(call_ref $unary (local.get $x) (ref.as_non_null (local.get $f)))", { 1 } },
        { "br_on_null's fall-through",
          "(block $null (return (call_ref $unary (local.get $x) (br_on_null $null (local.get $f))))) "
          "(i32.const -1)",
          { 1 } },
        { "a proof before the call, the local read again",
          "(drop (ref.as_non_null (local.get $f))) (call_ref $unary (local.get $x) (local.get $f))",
          { 1 } },
        { "a proof in the then arm reaches neither the else arm nor the code after the if",
          "(drop (if (result i32) (local.get $x)"
          " (then (call_ref $unary (local.get $x) (ref.as_non_null (local.get $f))))"
          " (else (call_ref $unary (local.get $x) (local.get $f)))))"
          " (call_ref $unary (local.get $x) (local.get $f))",
          { 1, 0, 0 } },
        { "a proof in a block does not reach past its end",
          "(block $skip (br_if $skip (local.get $x)) (drop (ref.as_non_null (local.get $f))))"
          " (call_ref $unary (local.get $x) (local.get $f))",
          { 0 } },
        { "a proof before a loop holds in it",
          "(drop (ref.as_non_null (local.get $f)))"
          " (loop $again (br_if $again (call_ref $unary (local.get $x) (local.get $f)))) (i32.const 0)",
          { 1 } },
        { "a proof inside a construct, the call after it in the same construct",
          "(block (result i32) (drop (ref.as_non_null (local.get $f)))"
          " (call_ref $unary (local.get $x) (local.get $f)))",
          { 1 } },
    });
    for (auto const& [name, body, nullness]: cases)
    {
        INFO(name);
        auto const wat = std::format(R"((module
  (type $unary (func (param i32) (result i32)))
  (func (param $f (ref null $unary)) (param $x i32) (result i32) {}))
)",
                                     body);
        auto const translated = translatedText(wat);
        auto const text = translated->text();
        INFO(text);
        auto found = std::vector<int> {};
        for (auto const line: text | std::views::split('\n'))
        {
            auto const view = std::string_view { line.begin(), line.end() };
            if (!view.contains("check_function_reference"))
                continue;
            auto const at = view.find("nullness=");
            REQUIRE(at != std::string_view::npos);
            found.push_back(view[at + 9] - '0');
        }
        CHECK(found == nullness);
    }
}

TEST_CASE("Translator.contextOnReturnFollowsTheTailCalls")
{
    // Which functions return with the InstanceContext they were entered with (P5b Decision D7): a tail call
    // that may cross instances (return_call_indirect, return_call_ref, a return_call of an import) makes its
    // function MayDiffer, and so does a direct return_call of a MayDiffer function, through any chain or
    // cycle; a returning call never does, whatever it calls.
    constexpr auto Wat = std::string_view { R"((module
  (type $t (func (result i32)))
  (import "m" "f" (func $import (result i32)))
  (table 1 funcref)
  (func $leaf (result i32) (i32.const 1))
  (func $crosses (result i32) (return_call_indirect (type $t) (i32.const 0)))
  (func $tailsImport (result i32) (return_call $import))
  (func $chain (result i32) (return_call $crosses))
  (func $chainOfChain (result i32) (return_call $chain))
  (func $callsCrossing (result i32) (call $crosses))
  (func $callsImport (result i32) (call $import))
  (func $ping (param i32) (result i32)
    (if (result i32) (local.get 0) (then (return_call $pong (i32.sub (local.get 0) (i32.const 1))))
      (else (i32.const 0))))
  (func $pong (param i32) (result i32) (return_call $ping (local.get 0)))
  (func $tailsLeaf (result i32) (return_call $leaf))
  (func $dead (result i32) (return (i32.const 0)) (return_call_indirect (type $t) (i32.const 0))))
)" };
    using isoline::compiler::machine::ContextOnReturn;
    using enum ContextOnReturn;
    auto const translated = translatedText(Wat);
    CHECK(isoline::compiler::translation::contextOnReturnOf(*translated->module)
          == std::vector<ContextOnReturn> {
              Kept, MayDiffer, MayDiffer, MayDiffer, MayDiffer, Kept, Kept, Kept, Kept, Kept, MayDiffer });
}

namespace
{

using isoline::runtime::ContextSlotDirection;
using isoline::runtime::ContextSlotImport;
using isoline::runtime::ContextSlotWidth;

/// The get and the set of slot 0 as an i32, functions 0 and 1 of slotModule()'s modules.
std::vector<ContextSlotImport> const& stackPointerSlots()
{
    static auto const slots = std::vector<ContextSlotImport> {
        { .function = 0,
          .access = { .direction = ContextSlotDirection::Get,
                      .width = ContextSlotWidth::Bits32,
                      .slot = 0 } },
        { .function = 1,
          .access = { .direction = ContextSlotDirection::Set,
                      .width = ContextSlotWidth::Bits32,
                      .slot = 0 } },
    };
    return slots;
}

/// A module that imports a get, a set and another function, and defines @p function.
std::string slotModule(std::string_view function)
{
    return std::format(R"((module
  (import "m" "get" (func $get (result i32)))
  (import "m" "set" (func $set (param i32)))
  (import "m" "other" (func $other))
  {}))",
                       function);
}

/// Whether a test runs the optimization passes after translation.
enum class Passes : uint8_t
{
    Skipped, ///< The translation as it is.
    Run,     ///< PassTable's passes, verified after each.
};

/// Function 0 of slotModule() of @p function, translated with @p contextSlots.
std::unique_ptr<Translated> translatedSlots(std::string_view function,
                                            std::vector<ContextSlotImport> const& contextSlots,
                                            Passes passes = Passes::Skipped)
{
    namespace optimization = isoline::compiler::optimization;
    auto const bytes = isoline::text::compileText(slotModule(function), isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto translated = translateOf(*bytes, Options { .contextSlots = contextSlots });
    REQUIRE(translated->function.has_value());
    if (passes == Passes::Skipped)
        return translated;
    auto const config =
        isoline::compiler::CompileConfig { isoline::compiler::machine::TargetDescription {
                                               .architecture =
                                                   isoline::compiler::machine::Architecture::Arm64,
                                               .abi = isoline::compiler::machine::OperatingSystemAbi::SystemV,
                                               .features = {} },
                                           ExecutionMode::Production,
                                           isoline::compiler::SpectreGuard::Enabled };
    auto const cancellation = CompileCancellation {};
    auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
    auto const& module = *translated->module;
    auto const minimums = optimization::memoryMinimumBytesOf(module, translated->memory);
    auto const pageSizes = optimization::memoryPageSizeLog2sOf(module, translated->memory);
    auto context = optimization::PassContext { .module = module,
                                               .config = config,
                                               .interruption = interruption,
                                               .memory = translated->memory,
                                               .verification = optimization::Verification::AfterEachPass,
                                               .codeIndex = 0,
                                               .memoryMinimumBytes = minimums,
                                               .memoryPageSizeLog2s = pageSizes };
    REQUIRE(optimization::runPasses(*translated->function, context, optimization::PassTable).has_value());
    return translated;
}

} // namespace

TEST_CASE("Translator.contextSlotImportsAreNoCalls")
{
    // A direct call of a listed import is one operation: no call, no countdown stored for a callee and no
    // context reloaded after one. A call of any other import is still a call, and so is every call of a
    // module compiled without a list.
    constexpr auto Function =
        std::string_view { "(func (param i32) (result i32) (call $set (local.get 0)) (call $get))" };
    auto const listed = translatedSlots(Function, stackPointerSlots());
    auto const cost = std::to_string(listed->module->frameCost(0));
    CHECK(listed->text()
          == "b0(v0:i32):\n"
             "  poll_stored [site=0]\n"
             "  enter_frame [frame_cost="
                 + cost
                 + "]\n"
                   "  v1 = load_context [field=step_countdown, type=i64]\n"
                   "  context_slot_set32 v0 [slot=0]\n"
                   "  v2 = context_slot_get32 [slot=0]\n"
                   "  leave_frame [frame_cost="
                 + cost
                 + "]\n"
                   "  return v2\n");

    auto const unlisted = translatedSlots(Function, {});
    CHECK(instructionsOf(*unlisted->function, Operation::CallImport).size() == 2);
    CHECK(instructionsOf(*unlisted->function, Operation::ContextSlotGet32).empty());
    CHECK(instructionsOf(*unlisted->function, Operation::ContextSlotSet32).empty());

    auto const other = translatedSlots("(func (call $other) (drop (call $get)))", stackPointerSlots());
    CHECK(instructionsOf(*other->function, Operation::CallImport).size() == 1);
    CHECK(instructionsOf(*other->function, Operation::ContextSlotGet32).size() == 1);
}

TEST_CASE("Translator.contextSlotAccessesStoreNoCountdown")
{
    // In a loop, whose polls change the countdown, only the function's exit stores it.
    auto const translated = translatedSlots(
        "(func (param i32) (loop $l (call $set (call $get)) (br_if $l (local.get 0))))", stackPointerSlots());
    auto const text = translated->text();
    INFO(text);
    CHECK(countOf(text, "store_context") == 1);
    CHECK(countOf(text, "load_context") == 1);
    CHECK(text.find("store_context") > text.find("context_slot_set32"));
}

TEST_CASE("Translator.contextSlotImportTakesItsAccess")
{
    // Each direction, width and slot of the list is its operation, and the slot its immediate.
    struct Row
    {
        ContextSlotDirection direction;
        ContextSlotWidth width;
        std::string_view type;
        std::string_view operation;
    };
    auto const rows = std::to_array<Row>({
        { ContextSlotDirection::Get, ContextSlotWidth::Bits32, "i32", "= context_slot_get32 [slot={}]\n" },
        { ContextSlotDirection::Get, ContextSlotWidth::Bits64, "i64", "= context_slot_get64 [slot={}]\n" },
        { ContextSlotDirection::Set, ContextSlotWidth::Bits32, "i32", "  context_slot_set32 v0 [slot={}]\n" },
        { ContextSlotDirection::Set, ContextSlotWidth::Bits64, "i64", "  context_slot_set64 v0 [slot={}]\n" },
    });
    for (auto const& row: rows)
        for (auto const slot: { uint8_t { 0 }, uint8_t { 1 } })
        {
            CAPTURE(row.operation, slot);
            auto const isGet = row.direction == ContextSlotDirection::Get;
            auto const wat = std::format(R"((module (import "m" "f" (func $f ({} {})))
  (func (param {}) {}))
)",
                                         isGet ? "result" : "param",
                                         row.type,
                                         row.type,
                                         isGet ? "(drop (call $f))" : "(call $f (local.get 0))");
            auto const bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
            REQUIRE(bytes.has_value());
            auto const translated = translateOf(
                *bytes,
                Options {
                    .contextSlots = {
                        { .function = 0,
                          .access = { .direction = row.direction, .width = row.width, .slot = slot } } } });
            CHECK(countOf(translated->text(), std::vformat(row.operation, std::make_format_args(slot))) == 1);
        }
}

TEST_CASE("Translator.tailCallOfAContextSlotReturns")
{
    // return_call of a listed import is its access, then the function's ordinary return.
    CHECK(translatedSlots("(func (result i32) (return_call $get))", stackPointerSlots())->text()
          == translatedSlots("(func (result i32) (return (call $get)))", stackPointerSlots())->text());
    CHECK(translatedSlots("(func (param i32) (return_call $set (local.get 0)))", stackPointerSlots())->text()
          == translatedSlots("(func (param i32) (call $set (local.get 0)) (return))", stackPointerSlots())
                 ->text());
    // Below other operands, and out of a loop: the operands left over are dropped, the loop left.
    auto const nested = translatedSlots(
        "(func (result i32) (i32.const 7) (loop (return_call $get)) (unreachable))", stackPointerSlots());
    CHECK(instructionsOf(*nested->function, Operation::ContextSlotGet32).size() == 1);
    CHECK(instructionsOf(*nested->function, Operation::ReturnCallImport).empty());
    CHECK(instructionsOf(*nested->function, Operation::LeaveFrame).size() == 1);
    // In a try_table: the return leaves it, with no edge to its clause.
    auto const caught = translatedSlots("(func (result i32) (block $h (result exnref)"
                                        " (try_table (catch_all_ref $h) (return_call $get)) (unreachable))"
                                        " (drop) (i32.const 0))",
                                        stackPointerSlots());
    auto const text = caught->text();
    INFO(text);
    CHECK(instructionsOf(*caught->function, Operation::ReturnCallImport).empty());
    auto const lines = linesOf(text);
    auto const access = lineWith(lines, "context_slot_get32");
    REQUIRE(access.has_value());
    CHECK(lines.at(*access + 1).contains("leave_frame"));
    CHECK(lines.at(*access + 2).contains("return v"));
}

TEST_CASE("Translator.contextSlotAccessIsNoSafepoint")
{
    // Inside a try_table every call is a safepoint with an edge per clause; an access has neither.
    auto const translated = translatedSlots(
        "(func (result i32) (block $h (result exnref) (try_table (result i32) (catch_all_ref $h) (call $get))"
        " (return)) (drop) (i32.const 0))",
        stackPointerSlots());
    auto const text = translated->text();
    INFO(text);
    CHECK(countOf(text, "= context_slot_get32 [slot=0]\n") == 1);
    CHECK(countOf(text, "call_import") == 0);
}

TEST_CASE("Translator.accessesAreNotMergedAcrossCalls")
{
    // A callee may switch threads, and a set changes the slot: the passes keep every access, in order.
    SECTION("get, call, get")
    {
        auto const translated =
            translatedSlots("(func (result i32) (call $get) (call $other) (i32.add (call $get)))",
                            stackPointerSlots(),
                            Passes::Run);
        auto const text = translated->text();
        INFO(text);
        auto const lines = linesOf(text);
        auto const first = lineWith(lines, "context_slot_get32");
        REQUIRE(first.has_value());
        auto const called = lineWith(lines, "call_import", *first);
        REQUIRE(called.has_value());
        CHECK(lineWith(lines, "context_slot_get32", *called).has_value());
        CHECK(countOf(text, "context_slot_get32") == 2);
    }
    SECTION("get, set, get")
    {
        auto const translated = translatedSlots(
            "(func (param i32) (result i32) (drop (call $get)) (call $set (local.get 0)) (call $get))",
            stackPointerSlots(),
            Passes::Run);
        auto const& function = *translated->function;
        INFO(translated->text());
        auto const gets = instructionsOf(function, Operation::ContextSlotGet32);
        auto const returns = instructionsOf(function, Operation::Return);
        REQUIRE(gets.size() == 2);
        REQUIRE(returns.size() == 1);
        // The value returned is the one read after the set.
        CHECK(function.operands(function.instruction(returns[0]).operands)[0]
              == function.operands(function.instruction(gets[1]).results)[0]);
    }
    SECTION("a get in a loop stays behind the back edge's poll")
    {
        auto const translated = translatedSlots("(func (param i32) (result i32) (local i32)"
                                                " (loop $l (local.set 1 (i32.add (local.get 1) (call $get)))"
                                                " (br_if $l (local.get 0))) (local.get 1))",
                                                stackPointerSlots(),
                                                Passes::Run);
        auto const text = translated->text();
        INFO(text);
        // The header's line comes first: the get is in the loop's body, not before it.
        CHECK(text.find("context_slot_get32") > text.find("\nb1("));
        CHECK(countOf(text, "context_slot_get32") == 1);
    }
}

TEST_CASE("Translator.contextSlotImportsNameImportsOfTheirType")
{
    // What a compile requires of its list: ascending functions without repeats, each an import whose type is
    // its access's, of a slot there is.
    using isoline::compiler::translation::areContextSlotImports;
    auto const bytes = isoline::text::compileText(slotModule("(func (result i32) (i32.const 0))"),
                                                  isoline::text::TextLimits {});
    REQUIRE(bytes.has_value());
    auto const loaded = ValidatedModule::load(*bytes, FeatureSet::all(), isoline::binary::DecodeLimits {});
    REQUIRE(loaded.has_value());
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const index = ModuleIndex { (*loaded)->module(), memory };
    auto const get = stackPointerSlots()[0];
    auto const set = stackPointerSlots()[1];
    auto const changed = [](ContextSlotImport import, auto change) {
        change(import);
        return import;
    };
    CHECK(areContextSlotImports(index, {}));
    CHECK(areContextSlotImports(index, std::array { get, set }));
    CHECK(areContextSlotImports(index, std::array { set }));
    CHECK_FALSE(areContextSlotImports(index, std::array { set, get }));
    CHECK_FALSE(areContextSlotImports(index, std::array { get, get }));
    // A function of the module's own, whose type fits.
    CHECK_FALSE(areContextSlotImports(index, std::array { changed(get, [](auto& it) { it.function = 3; }) }));
    // Another type: a set for a get, an i64 for an i32, () -> ().
    CHECK_FALSE(areContextSlotImports(index, std::array { changed(get, [](auto& it) { it.function = 1; }) }));
    CHECK_FALSE(areContextSlotImports(
        index, std::array { changed(get, [](auto& it) { it.access.width = ContextSlotWidth::Bits64; }) }));
    CHECK_FALSE(areContextSlotImports(index, std::array { changed(set, [](auto& it) { it.function = 2; }) }));
    // A slot past the last.
    CHECK_FALSE(areContextSlotImports(index, std::array { changed(get, [](auto& it) {
                                          it.access.slot = isoline::runtime::ContextSlotCount;
                                      }) }));
}
