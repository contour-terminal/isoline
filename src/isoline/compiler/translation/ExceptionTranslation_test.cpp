// SPDX-License-Identifier: Apache-2.0
// Exception handling's translation (P5b Decisions D15 and D16): safepoints, their roots and exception edges,
// landing pads, handler records and the edge cap.

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/Features.hpp>
#include <isoline/binary/DecodeLimits.hpp>
#include <isoline/binary/Module.hpp>
#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/CompilerFeatureTable.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Printer.hpp>
#include <isoline/compiler/intermediate/Verifier.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/translation/ExceptionTranslation.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/compiler/translation/testing/Translation.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/MemoryLayout.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>
#include <isoline/validate/ValidatedModule.hpp>

using isoline::binary::CatchKind;
using isoline::compiler::CatchRecord;
using isoline::compiler::CompileErrorCode;
using isoline::compiler::CompileLimits;
using isoline::compiler::HandlerRecord;
using isoline::compiler::NoHandler;
using isoline::compiler::intermediate::BlockId;
using isoline::compiler::intermediate::Function;
using isoline::compiler::intermediate::Instruction;
using isoline::compiler::intermediate::Operation;
using isoline::compiler::intermediate::Safepoint;
using isoline::compiler::intermediate::Type;
using isoline::compiler::intermediate::ValueId;
using isoline::compiler::translation::ExceptionSites;
using isoline::compiler::translation::exceptionSitesOf;
using isoline::compiler::translation::ModuleIndex;
using isoline::compiler::translation::translate;
using isoline::compiler::translation::TranslationInput;
using isoline::validate::ValidatedModule;
using namespace isoline::compiler::translation::testing;

namespace
{

/// The module @p wat spells, in the binary format.
std::vector<std::byte> bytesOf(std::string_view wat)
{
    auto bytes = isoline::text::compileText(wat, isoline::text::TextLimits {});
    INFO((bytes ? std::string {} : isoline::text::specMessage(bytes.error())));
    REQUIRE(bytes.has_value());
    return std::move(*bytes);
}

/// Function @p codeIndex of the module @p wat spells, translated and verified, under @p options.
std::unique_ptr<Translated> translated(std::string_view wat, uint32_t codeIndex = 0, Options options = {})
{
    options.codeIndex = codeIndex;
    auto result = translateOf(bytesOf(wat), options);
    REQUIRE(result->function.has_value());
    return result;
}

/// One safepoint of a function: its instruction and what it carries.
struct Site
{
    uint32_t index = 0;     ///< Its instruction.
    Safepoint safepoint {}; ///< Its site, roots and edge count.
};

/// The safepoints of @p function, in instruction order.
std::vector<Site> sitesOf(Function const& function)
{
    auto sites = std::vector<Site> {};
    for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        if (auto const safepoint = function.safepointOf(function.instruction(index)))
            sites.push_back(Site { .index = index, .safepoint = *safepoint });
    return sites;
}

/// The block that lists instruction @p index.
BlockId blockOf(Function const& function, uint32_t index)
{
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        if (std::ranges::contains(function.block(BlockId { block }).instructions, index))
            return BlockId { block };
    FAIL("instruction " << index << " is in no block");
    return BlockId {};
}

/// A memory resource that counts the bytes it holds at its peak, from the heap.
class PeakResource final: public std::pmr::memory_resource
{
  public:
    [[nodiscard]] std::size_t peak() const noexcept { return _peak; }

  private:
    void* do_allocate(std::size_t bytes, std::size_t alignment) override
    {
        _held += bytes;
        _peak = std::max(_peak, _held);
        return std::pmr::new_delete_resource()->allocate(bytes, alignment);
    }

    void do_deallocate(void* pointer, std::size_t bytes, std::size_t alignment) override
    {
        _held -= bytes;
        std::pmr::new_delete_resource()->deallocate(pointer, bytes, alignment);
    }

    [[nodiscard]] bool do_is_equal(std::pmr::memory_resource const& other) const noexcept override
    {
        return this == &other;
    }

    std::size_t _held = 0;
    std::size_t _peak = 0;
};

} // namespace

TEST_CASE("Translator.tryTableCallsGetExceptionEdges")
{
    // A call inside a try_table carries one exception edge per clause, each passing the locals to a landing
    // pad of its own (here none: the function has no locals); the call's block ends with a jump. The pad
    // reads the payload and the exnref from the host scratch cells, loads the context, and branches to the
    // clause's label as from outside the try_table: catch_ref to one block, catch_all_ref to the one around
    // it.
    auto const function = translated(R"((module
  (type $t (func (param i32)))
  (import "m" "f" (func $f))
  (tag $e (type $t))
  (func (result i32 exnref)
    (block $any (result exnref)
      (block $outer (result i32 exnref)
        (try_table (catch_ref $e $outer) (catch_all_ref $any)
          (call $f))
        (unreachable))
      (return))
    (unreachable)))
)");
    CHECK(function->text() == R"(b0():
  poll_stored [site=0]
  enter_frame [frame_cost=6]
  v0 = load_context [field=step_countdown, type=i64]
  call_import {}, b1(), b2() [function=0, roots=0, opaque=0, label_depth=3, handler=0]
  jump b3()
b1() cold:
  v1 = caught_value [cell=0, type=i32]
  v2 = caught_value [cell=1, type=ref]
  v3 = load_context [field=step_countdown, type=i64]
  jump b4()
b2() cold:
  v4 = caught_value [cell=0, type=ref]
  v5 = load_context [field=step_countdown, type=i64]
  jump b5()
b3():
  v6 = load_context [field=step_countdown, type=i64]
  jump b6()
b4():
  leave_frame [frame_cost=6]
  return v1, v2
b5():
  trap [trap=0]
b6():
  trap [trap=0]
)");
}

TEST_CASE("Translator.tryTableKeepsTheContextInItsFrame")
{
    // The unwinder matches a frame's catch clauses through the frame's own instance, which it reads from the
    // frame's context slot (P5b D6, D15): a module with a try_table keeps its context in that slot and
    // reloads it after every call (contextReloadOf()), as one with a cross-instance tail call does. A module
    // that throws and calls, but has neither, keeps P5's code.
    using isoline::compiler::machine::ContextReload;
    using isoline::compiler::translation::contextReloadOf;
    auto const catching = translated(R"((module
  (import "m" "f" (func $f))
  (func
    (block $caught
      (try_table (catch_all $caught)
        (call $f)))))
)");
    CHECK(contextReloadOf(*catching->module) == ContextReload::AfterEveryCall);
    auto const throwing = translated(R"((module
  (import "m" "f" (func $f))
  (tag $e)
  (func (call $f) (throw $e)))
)");
    CHECK(contextReloadOf(*throwing->module) == ContextReload::None);
}

TEST_CASE("Translator.callWithEdgesEndsItsBlock")
{
    // Every call with exception edges is followed only by its block's jump (the verifier holds every function
    // to it: EdgesNotBeforeJump), and its edges are successors of its block beside the jump's target.
    auto const function = translated(R"((module
  (import "m" "f" (func $f (param i32) (result i32)))
  (func (param i32) (result i32)
    (block $caught
      (try_table (catch_all $caught)
        (drop (call $f (call $f (local.get 0))))))
    (i32.const 0)))
)");
    auto const& ir = *function->function;
    auto withEdges = 0;
    for (auto const& site: sitesOf(ir))
    {
        INFO("instruction " << site.index);
        REQUIRE(site.safepoint.edgeCount == 1);
        ++withEdges;
        auto const block = blockOf(ir, site.index);
        auto const& listed = ir.block(block).instructions;
        auto const at = std::ranges::find(listed, site.index);
        REQUIRE(std::next(at) != listed.end());
        CHECK(ir.instruction(*std::next(at)).operation == Operation::Jump);
        CHECK(ir.terminator(block) == std::optional { *std::next(at) });
        CHECK(ir.edgeCall(block) == std::optional { site.index });
        CHECK(ir.successors(block).size() == 2);
    }
    CHECK(withEdges == 2);
}

TEST_CASE("Translator.landingArgumentsAreTheLocalsAtTheSite")
{
    // Each exception edge passes every local's value at the site, in local order: a parameter set before the
    // call, a declared local still at its zero, an exnref local; its landing pad takes one parameter per
    // local, of the local's type, and branches on with them.
    auto const function = translated(R"((module
  (import "m" "f" (func $f))
  (func (param i32) (local i64 exnref)
    (local.set 0 (i32.const 7))
    (block $done
      (try_table (catch_all $done)
        (call $f)))))
)");
    auto const& ir = *function->function;
    auto const sites = sitesOf(ir);
    REQUIRE(sites.size() == 1);
    auto const& call = ir.instruction(sites[0].index);
    auto const targets = ir.targets(call);
    REQUIRE(targets.size() == 1);
    auto const arguments = ir.operands(targets[0].arguments);
    REQUIRE(arguments.size() == 3);
    auto const definitionOf = [&](ValueId value) -> Instruction const& {
        for (auto const index: std::views::iota(uint32_t { 0 }, ir.instructionCount()))
            if (std::ranges::contains(ir.operands(ir.instruction(index).results), value))
                return ir.instruction(index);
        FAIL("no definition of v" << std::to_underlying(value));
        return ir.instruction(0);
    };
    auto const& seven = definitionOf(arguments[0]);
    CHECK(seven.operation == Operation::I32Const);
    CHECK(ir.immediates(seven.immediates)[0] == 7);
    CHECK(definitionOf(arguments[1]).operation == Operation::I64Const);
    CHECK(definitionOf(arguments[2]).operation == Operation::RefNull);
    auto const parameters = ir.operands(ir.block(targets[0].block).parameters);
    REQUIRE(parameters.size() == 3);
    CHECK(ir.typeOf(parameters[0]) == Type::I32);
    CHECK(ir.typeOf(parameters[1]) == Type::I64);
    CHECK(ir.typeOf(parameters[2]) == Type::Ref);
}

TEST_CASE("Translator.landingPadsToALoopShareOneBackEdgePoll")
{
    // Three calls inside a try_table whose two clauses catch to the loop around it: six landing pads, each a
    // back edge. Each pad jumps to one cold block of the loop that polls at LoopBackEdge, once, and jumps on
    // to the header, rather than polling itself: a poll's out-of-line slow path keeps every caller-saved
    // register, so a poll per pad made the code grow with calls times clauses (a fuzz finding refused
    // ArtifactTooLarge). In both modes, each taken edge still charges its one step.
    auto const mode =
        GENERATE(isoline::runtime::ExecutionMode::Production, isoline::runtime::ExecutionMode::Deterministic);
    auto const function = translated(R"((module
  (import "m" "f" (func $f))
  (tag $e (param i32))
  (func (param i32) (local i64 v128)
    (local.get 0)
    (loop $l (param i32)
      (local.set 1 (i64.extend_i32_u))
      (try_table (catch $e $l) (catch $e $l)
        (call $f)
        (call $f)
        (call $f))
      (unreachable))))
)",
                                     0,
                                     Options { .mode = mode });
    auto const& ir = *function->function;
    INFO(print(ir));
    auto const header = BlockId { 1 };
    auto shared = std::optional<BlockId> {};
    auto pads = 0;
    for (auto const& site: sitesOf(ir))
        for (auto const& target: ir.targets(ir.instruction(site.index)))
        {
            ++pads;
            auto const successors = ir.successors(target.block);
            REQUIRE(successors.size() == 1);
            CHECK(successors[0] != header);
            if (!shared)
                shared = successors[0];
            CHECK(successors[0] == *shared);
        }
    CHECK(pads == 6);
    REQUIRE(shared.has_value());
    CHECK(ir.successors(*shared).size() == 1);
    CHECK(ir.successors(*shared)[0] == header);
    auto const polls = instructionsOf(ir, Operation::Poll);
    REQUIRE(polls.size() == 1);
    CHECK(blockOf(ir, polls[0]) == *shared);
    CHECK(ir.immediates(ir.instruction(polls[0]).immediates)[0]
          == std::to_underlying(isoline::runtime::PollSite::LoopBackEdge));
}

TEST_CASE("Translator.exnrefRootsAtEverySafepoint")
{
    // A safepoint's roots are the exnrefs of the reference's root set, every local then every operand below
    // its own, dead ones included (the parameter is never read after the first call, the caught exnref never
    // at all); a constant null counts as opaque; opaqueCount is the locals and operands below, less the
    // roots.
    constexpr auto Wat = R"((module
  (import "m" "f" (func $f (param i32)))
  (tag $e)
  (func (param exnref) (local exnref i32)
    (local.get 0)
    (call $f (i32.const 1))
    (drop)
    (call $f (i32.const 2))
    (block $caught (result exnref)
      (try_table (catch_all_ref $caught)
        (throw $e))
      (unreachable))
    (local.set 1)
    (call $f (i32.const 3))
    (i32.const 4)
    (throw $e)))
)";
    auto const function = translated(Wat);
    auto const& ir = *function->function;
    auto const sites = sitesOf(ir);
    REQUIRE(sites.size() == 5);
    auto const parameter = ir.operands(ir.block(BlockId { 0 }).parameters)[0];
    auto const rootsAt = [&](Site const& site) {
        auto const roots = ir.operands(site.safepoint.roots);
        return std::vector<ValueId>(roots.begin(), roots.end());
    };
    // The first call: the parameter as a local and as the operand below the argument; the null local and
    // the i32 local opaque.
    CHECK(rootsAt(sites[0]) == std::vector { parameter, parameter });
    CHECK(sites[0].safepoint.site.opaqueCount == 3 + 1 - 2);
    // The second: the parameter, dead from here on, as a local only.
    CHECK(rootsAt(sites[1]) == std::vector { parameter });
    CHECK(sites[1].safepoint.site.opaqueCount == 3 - 1);
    // The throw inside the try_table: no payload, the parameter its one root.
    CHECK(ir.instruction(sites[2].index).operation == Operation::Throw);
    CHECK(rootsAt(sites[2]) == std::vector { parameter });
    CHECK(sites[2].safepoint.site.opaqueCount == 2);
    CHECK(sites[2].safepoint.edgeCount == 1);
    // The third call: local 1 now holds the caught exnref, which no instruction reads again.
    auto const third = rootsAt(sites[3]);
    REQUIRE(third.size() == 2);
    CHECK(third[0] == parameter);
    CHECK(third[1] != parameter);
    CHECK(sites[3].safepoint.site.opaqueCount == 1);
    // The last throw: its payload is none, the i32 below it is opaque.
    CHECK(rootsAt(sites[4]) == third);
    CHECK(sites[4].safepoint.site.opaqueCount == 3 + 1 - 2);
    for (auto const& site: sites)
    {
        auto const roots = ir.operands(site.safepoint.roots);
        CHECK(std::ranges::all_of(roots, [&](ValueId root) { return ir.typeOf(root) == Type::Ref; }));
    }
}

TEST_CASE("Translator.safepointsReserveTheirRoots")
{
    // A safepoint appends a root each beyond its own operands, and its site's immediates: more roots than the
    // room every instruction reserves for its fixed part (FixedEmission, 1'024) pass a reservation that
    // counts only its own operands, which the debug builds' reservation ceiling (ReservationCeiling) ends on
    // (#261: Hostile.fiftyThousandExnrefLocalsAcrossCalls). A call, a throw and a throw_ref, each outside any
    // try_table and inside one, with 2'048 exnref locals set from the parameter across them, each a root.
    constexpr auto Locals = 2'048;
    auto declared = std::string {};
    auto set = std::string {};
    for (auto const local: std::views::iota(1, Locals + 1))
    {
        declared += " exnref";
        set += std::format(" (local.set {} (local.get 0))", local);
    }
    auto const wat = std::format(R"((module
  (import "m" "f" (func $f (param i32)))
  (tag $e)
  (func (param exnref) (local{}){}
    (call $f (i32.const 1))
    (block $caught (result exnref)
      (try_table (catch_all_ref $caught)
        (call $f (i32.const 2))
        (throw $e))
      (unreachable))
    (block $again (result exnref)
      (try_table (catch_all_ref $again)
        (throw_ref (local.get 0)))
      (unreachable))
    (throw_ref)))
)",
                                 declared,
                                 set);
    auto const function = translated(wat);
    auto const& ir = *function->function;
    auto const sites = sitesOf(ir);
    REQUIRE(sites.size() == 5);
    for (auto const& site: sites)
        CHECK(ir.operands(site.safepoint.roots).size() >= Locals);
}

TEST_CASE("Translator.siteRecordsLabelDepth")
{
    // A site records the labels open at it and its innermost try_table with clauses; each try_table with
    // clauses records its handler (the labels open inside it, its own included; the one around it; its
    // clauses, by kind and tag), and one without is a label only.
    auto const function = translated(R"((module
  (import "m" "f" (func $f))
  (tag $e)
  (func
    (call $f)
    (block $a
      (try_table (catch $e $a) (catch_all $a)
        (block
          (call $f)
          (try_table
            (try_table (catch_all 3)
              (throw $e))))))))
)");
    auto const& ir = *function->function;
    auto const handlers = std::vector<HandlerRecord>(ir.handlers().begin(), ir.handlers().end());
    CHECK(handlers
          == std::vector {
              HandlerRecord { .labelDepth = 2, .parent = NoHandler, .clausesBegin = 0, .clausesCount = 2 },
              HandlerRecord { .labelDepth = 5, .parent = 0, .clausesBegin = 2, .clausesCount = 1 },
          });
    CHECK(std::vector<CatchRecord>(ir.catches().begin(), ir.catches().end())
          == std::vector {
              CatchRecord { .kind = CatchKind::Catch, .tag = 0 },
              CatchRecord { .kind = CatchKind::CatchAll, .tag = 0 },
              CatchRecord { .kind = CatchKind::CatchAll, .tag = 0 },
          });
    auto const sites = sitesOf(ir);
    REQUIRE(sites.size() == 3);
    CHECK(sites[0].safepoint.site.labelDepth == 0);
    CHECK(sites[0].safepoint.site.handler == NoHandler);
    CHECK(sites[0].safepoint.edgeCount == 0);
    CHECK(sites[1].safepoint.site.labelDepth == 3);
    CHECK(sites[1].safepoint.site.handler == 0);
    CHECK(sites[1].safepoint.edgeCount == 2);
    CHECK(ir.instruction(sites[2].index).operation == Operation::Throw);
    CHECK(sites[2].safepoint.site.labelDepth == 5);
    CHECK(sites[2].safepoint.site.handler == 1);
    CHECK(sites[2].safepoint.edgeCount == 3);
}

TEST_CASE("Translator.deepTryNestingIsIterative")
{
    // 100'000 nested try_tables, each catching all to the one around it, around one call: translation keeps
    // its constructs, the handler chain and the landing pads on the heap, the call carries an edge per clause
    // and the result verifies (ASan, the default stack).
    constexpr auto Depth = std::size_t { 100'000 };
    // Past the text format's nesting limit: the body in the binary format. try_table (0x1F) of no result
    // (0x40) with one clause, catch_all (0x02) to label 0; call 0; then the ends.
    auto body = Bytes {};
    for ([[maybe_unused]] auto const level: std::views::iota(std::size_t { 0 }, Depth))
        body.insert(body.end(), { 0x1F, 0x40, 0x01, 0x02, 0x00 });
    body.insert(body.end(), { 0x10, 0x00 });
    body.insert(body.end(), Depth, 0x0B);
    auto builder = ModuleBuilder {};
    builder.type(FuncType {}).importFunction("m", "f", 0).function(0, {}, body);
    auto const result = translateOf(builder);
    REQUIRE(result->function.has_value());
    auto const& ir = *result->function;
    CHECK(ir.handlers().size() == Depth);
    auto const sites = sitesOf(ir);
    REQUIRE(sites.size() == 1);
    CHECK(sites[0].safepoint.edgeCount == Depth);
    CHECK(sites[0].safepoint.site.labelDepth == Depth);
}

TEST_CASE("Translator.refusesPastTheEdgeCap")
{
    // A nest of try_tables around many calls asks for the product of the two in exception edges: refused
    // TooManyExceptionEdges at the safepoint that passes the cap, before its landing pads are made, so the
    // refusal costs memory proportional to the cap, not to what was asked.
    constexpr auto Nesting = std::size_t { 1'000 };
    constexpr auto Calls = std::size_t { 1'000 };
    auto wat = std::string { "(module (import \"m\" \"f\" (func $f)) (func\n" };
    for ([[maybe_unused]] auto const level: std::views::iota(std::size_t { 0 }, Nesting))
        wat += "(try_table (catch_all 0)\n";
    for ([[maybe_unused]] auto const call: std::views::iota(std::size_t { 0 }, Calls))
        wat += "(call $f)\n";
    wat.append(Nesting, ')');
    wat += "))";
    auto const bytes = bytesOf(wat);
    auto limits = CompileLimits {};
    limits.maxExceptionEdges = 10'000;
    auto const refused = translateOf(bytes, Options { .limits = limits });
    auto const error = refusalOf(*refused);
    CHECK(error.code == CompileErrorCode::TooManyExceptionEdges);
    CHECK(error.function == 0);
    CHECK(error.limit == 10'000);
    // What was asked: the edges carried so far, with the first past the cap.
    CHECK(error.requested == 10'001);

    // Refused before its landing pads are made: the memory it took is what the cap's edges take, not the
    // million asked for.
    auto peak = PeakResource {};
    {
        auto memory = std::pmr::monotonic_buffer_resource { &peak };
        auto const module = ValidatedModule::load(bytes,
                                                  isoline::FeatureSet::all(),
                                                  isoline::binary::DecodeLimits {},
                                                  isoline::validate::BodyOrder::InSectionOrder,
                                                  isoline::FeatureSet::none());
        REQUIRE(module.has_value());
        auto const index = ModuleIndex { (*module)->module(), memory };
        auto const cancellation = isoline::compiler::CompileCancellation {};
        auto const layout = isoline::runtime::MemoryLayout {};
        auto const features = isoline::compiler::translatedFeatures();
        auto const outcome = translate(
            TranslationInput { .module = **module,
                               .index = index,
                               .codeIndex = 0,
                               .mode = isoline::runtime::ExecutionMode::Production,
                               .limits = limits,
                               .cancellation = cancellation,
                               .boundsMode = isoline::compiler::BoundsMode::Explicit,
                               .layout = layout,
                               .storeAtomicity = isoline::runtime::StoreFaultAtomicity::AllOrNothing,
                               .features = features,
                               .observerPolls = isoline::compiler::ObserverPolls::Omitted,
                               .exceptionSites = isoline::compiler::translation::ExceptionSites::None,
                               .tracedReferences =
                                   isoline::compiler::translation::TracedReferences::Exceptions,
                               .contextSlots = {} },
            memory);
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().code == CompileErrorCode::TooManyExceptionEdges);
    }
    CHECK(peak.peak() < std::size_t { 32 } << 20U);
    CHECK(exceptionSitesOf(isoline::binary::Module {}) == ExceptionSites::None);
}

TEST_CASE("Translator.refusesAtEveryCapAroundExceptions")
{
    // As refusesAtEveryCapItReaches, over the exception sites: a call in a try_table that catches to its
    // loop, which sets a local the back edge passes, a throw and a throw_ref each in a try_table, with exnref
    // locals that are roots at each. Every cap
    // swept from 0 refuses with its own code, at each site the sweep reaches first, until the function
    // translates.
    constexpr auto Wat = std::string_view { R"((module
  (import "m" "f" (func $f))
  (tag $e (param i32))
  (func (param $x exnref) (local $i i32) (local $r exnref)
    (local.set $r (local.get $x))
    (loop $l
      (local.set $i (i32.const 1))
      (try_table (catch_all $l)
        (call $f)))
    (local.set $r
      (block $b (result exnref)
        (try_table (catch_all_ref $b)
          (throw $e (i32.const 1)))
        (unreachable)))
    (drop
      (block $c (result exnref)
        (try_table (catch_all_ref $c)
          (throw_ref (local.get $r)))
        (unreachable)))))
)" };
    auto const bytes = bytesOf(Wat);
    REQUIRE(translateOf(bytes)->function.has_value());
    struct Sweep
    {
        CompileErrorCode code;
        void (*set)(CompileLimits&, uint64_t);
    };
    for (auto const &sweep: std::to_array<Sweep>({
             { CompileErrorCode::PoolTooLarge,
               [](CompileLimits& limits, uint64_t value) { limits.maxPoolEntries = value; } },
             { CompileErrorCode::TooManyBranchArguments,
               [](CompileLimits& limits, uint64_t value) { limits.maxBranchArguments = value; } },
             { CompileErrorCode::TooManyBlockParameters,
               [](CompileLimits& limits, uint64_t value) {
                   limits.maxBlockParameters = static_cast<uint32_t>(value);
               } },
             { CompileErrorCode::TooManyInstructions,
               [](CompileLimits& limits, uint64_t value) { limits.maxFunctionInstructions = value; } },
             { CompileErrorCode::TooManyStackMapSlots,
               [](CompileLimits& limits, uint64_t value) { limits.maxStackMapSlots = value; } },
             { CompileErrorCode::TooManyExceptionEdges,
               [](CompileLimits& limits, uint64_t value) { limits.maxExceptionEdges = value; } },
         }))
    {
        INFO(isoline::compiler::compileErrorRow(sweep.code).text);
        auto refused = 0;
        for (auto const value: std::views::iota(uint64_t { 0 }))
        {
            REQUIRE(value < 10'000);
            auto limits = CompileLimits {};
            sweep.set(limits, value);
            auto const result = translateOf(bytes, Options { .limits = limits });
            if (result->function)
                break;
            INFO("cap " << value);
            CHECK(result->error->code == sweep.code);
            ++refused;
        }
        CHECK(refused > 0);
    }
}

TEST_CASE("Translator.refusesAtEveryCapAroundAllocationsAndWaits")
{
    // As refusesAtEveryCapAroundExceptions, over the other sites whose roots are recorded where calls are
    // sites (a tag makes them so): an allocation, whose objects are roots under garbage collection, and a
    // wait, which may suspend its fiber, each first in a function of its own, with anyref locals live at
    // each; and an allocation of a struct past the inline path's bytes, which takes the stub. The pool and
    // stack-map caps swept from 0 refuse with their own codes, at each site the sweep reaches first, until
    // each translates.
    constexpr auto Wat = std::string_view { R"((module
  (type $s (struct (field (mut i32)) (field (mut anyref))))
  (type $big (struct
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)
    (field i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64)))
  (memory 1 1 shared)
  (tag $e)
  (func (param $x anyref) (param $a i32) (result i32) (local $r anyref)
    (local.set $r (local.get $x))
    (drop (memory.atomic.wait32 (local.get $a) (i32.const 0) (i64.const 0)))
    (drop (struct.new $s (local.get $a) (local.get $r)))
    (i32.const 0))
  (func (param $x anyref) (param $a i32) (result i32) (local $r anyref)
    (local.set $r (local.get $x))
    (drop (struct.new $s (local.get $a) (local.get $r)))
    (drop (struct.new_default $big))
    (drop (memory.atomic.wait32 (local.get $a) (i32.const 0) (i64.const 0)))
    (i32.const 0)))
)" };
    auto const bytes = bytesOf(Wat);
    auto const features = isoline::compiler::compiledFeatures().with(isoline::Feature::Threads);
    struct Sweep
    {
        CompileErrorCode code;
        void (*set)(CompileLimits&, uint64_t);
    };
    for (auto const codeIndex: { uint32_t { 0 }, uint32_t { 1 } })
    {
        REQUIRE(translateOf(bytes, Options { .codeIndex = codeIndex, .features = features })
                    ->function.has_value());
        for (auto const &sweep: std::to_array<Sweep>({
                 { CompileErrorCode::PoolTooLarge,
                   [](CompileLimits& limits, uint64_t value) { limits.maxPoolEntries = value; } },
                 { CompileErrorCode::TooManyStackMapSlots,
                   [](CompileLimits& limits, uint64_t value) { limits.maxStackMapSlots = value; } },
             }))
        {
            INFO("function " << codeIndex << ": " << isoline::compiler::compileErrorRow(sweep.code).text);
            auto refused = 0;
            for (auto const value: std::views::iota(uint64_t { 0 }))
            {
                REQUIRE(value < 10'000);
                auto limits = CompileLimits {};
                sweep.set(limits, value);
                auto const result = translateOf(
                    bytes, Options { .limits = limits, .codeIndex = codeIndex, .features = features });
                if (result->function)
                    break;
                INFO("cap " << value);
                CHECK(result->error->code == sweep.code);
                ++refused;
            }
            CHECK(refused > 0);
        }
    }
}

TEST_CASE("Translator.selectedExnrefIsARoot")
{
    // A typed select of exnref holds an exnref whatever its operands are: with a constant null first and a
    // live exnref second, its result left below a call's arguments is a root there, beside the parameter.
    auto const function = translated(R"((module
  (import "m" "f" (func $f))
  (func (param exnref i32) (result exnref)
    (select (result exnref) (ref.null exn) (local.get 0) (local.get 1))
    (call $f)))
)");
    auto const& ir = *function->function;
    auto const sites = sitesOf(ir);
    REQUIRE(sites.size() == 1);
    auto const parameter = ir.operands(ir.block(BlockId { 0 }).parameters)[0];
    auto const roots = ir.operands(sites[0].safepoint.roots);
    REQUIRE(roots.size() == 2);
    CHECK(roots[0] == parameter);
    CHECK(roots[1] != parameter);
    CHECK(sites[0].safepoint.site.opaqueCount == 1);
}

TEST_CASE("Optimization.passesKeepExceptionEdges")
{
    // The passes over a function with exception edges: a call inside a try_table in a loop, its clauses
    // catching to blocks and out of the loop, locals changed around it. Every pass sees the landing pads as
    // successors (none removes one as unreachable, none merges past the edge call), the function verifies
    // after each pass, and the edge calls keep their edges.
    auto const function = translated(R"((module
  (import "m" "f" (func $f (param i32) (result i32)))
  (tag $e (param i32))
  (func (param i32) (result i32) (local i32)
    (loop $l
      (block $none
        (block $caught (result i32)
          (try_table (catch $e $caught) (catch_all $none)
            (local.set 1 (call $f (local.get 0)))
            (br_if $l (local.tee 0 (i32.sub (local.get 0) (i32.const 1)))))
          (br $none))
        (local.set 1))
      (br_if $l (local.get 0)))
    (local.get 1)))
)");
    auto& ir = *function->function;
    auto const edgesBefore =
        std::ranges::count_if(sitesOf(ir), [](Site const& site) { return site.safepoint.edgeCount != 0; });
    REQUIRE(edgesBefore >= 1);
    auto const config = isoline::compiler::CompileConfig { isoline::compiler::machine::TargetDescription {},
                                                           isoline::runtime::ExecutionMode::Production };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
    auto context = isoline::compiler::optimization::PassContext {
        .module = *function->module,
        .config = config,
        .interruption = interruption,
        .memory = function->memory,
        .verification = isoline::compiler::optimization::Verification::AfterEachPass,
    };
    auto const ran = isoline::compiler::optimization::runPasses(ir, context);
    INFO((ran ? std::string {} : isoline::compiler::describe(ran.error())) << "\n" << print(ir));
    REQUIRE(ran.has_value());
    auto const sites = sitesOf(ir);
    auto const edgesAfter =
        std::ranges::count_if(sites, [](Site const& site) { return site.safepoint.edgeCount != 0; });
    CHECK(edgesAfter == edgesBefore);
    for (auto const& site: sites)
        if (site.safepoint.edgeCount != 0)
            CHECK(ir.edgeCall(blockOf(ir, site.index)) == std::optional { site.index });
}

TEST_CASE("Optimization.throwKeepsItsOwnLandingPad")
{
    // A catch_all pad emptied to a lone jump is no forwarding block for jump threading: a throw's exception
    // edge stays on a pad of its own (D15: each site and clause gets its own split edge block), not on the
    // label block, which other edges enter too. The verifier holds every exception edge's target to one
    // predecessor.
    auto const function = translated(R"((module
  (tag $e)
  (func (param i32)
    (block $b
      (br_if $b (local.get 0))
      (try_table (catch_all $b)
        (throw $e)))))
)");
    auto& ir = *function->function;
    auto const config = isoline::compiler::CompileConfig { isoline::compiler::machine::TargetDescription {},
                                                           isoline::runtime::ExecutionMode::Production };
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
    auto context = isoline::compiler::optimization::PassContext {
        .module = *function->module,
        .config = config,
        .interruption = interruption,
        .memory = function->memory,
        .verification = isoline::compiler::optimization::Verification::AfterEachPass,
    };
    auto const ran = isoline::compiler::optimization::runPasses(ir, context);
    INFO((ran ? std::string {} : isoline::compiler::describe(ran.error())) << "\n" << print(ir));
    REQUIRE(ran.has_value());
    auto predecessors = std::vector<uint32_t>(ir.blockCount(), 0);
    for (auto const block: std::views::iota(uint32_t { 0 }, ir.blockCount()))
        for (auto const successor: ir.successors(BlockId { block }))
            ++predecessors[std::to_underlying(successor)];
    auto pads = 0;
    for (auto const& site: sitesOf(ir))
        for (auto const& target: ir.targets(ir.instruction(site.index)))
        {
            ++pads;
            CHECK(predecessors[std::to_underlying(target.block)] == 1);
        }
    CHECK(pads == 1);
}
