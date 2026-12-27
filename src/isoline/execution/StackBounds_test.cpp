// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <thread>
#include <tuple>
#include <vector>

#include <isoline/HostTarget.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/binary/Types.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/execution/CompiledExecutor.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/StackBoundsThread.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/garbagecollection/ObjectLayout.hpp>
#include <isoline/runtime/ExecutionMode.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Limits.hpp>
#include <isoline/runtime/RawValue.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Value.hpp>
#include <isoline/runtime/testing/SmallStackThread.hpp>
#include <isoline/runtime/testing/StackAddress.hpp>

using isoline::compiler::FloatRoundOperation;
using isoline::compiler::RuntimeStub;
using isoline::compiler::machine::FrameRule;
using isoline::execution::nativeStackFloorOf;
using isoline::execution::nativeStackLimitOf;
using isoline::execution::requiredNativeStack;
using isoline::execution::rowOf;
using isoline::execution::StubReserve;
using isoline::execution::ThreadStackBounds;
using isoline::execution::testing::callStub;
using isoline::execution::testing::CompiledInstance;
using isoline::execution::testing::hostConfig;
using isoline::execution::testing::hostRunsCompiledCode;
using isoline::execution::testing::moduleOf;
using isoline::runtime::StoreLimits;
using isoline::runtime::testing::stackAddress;

namespace
{

/// The bytes a stack painting covers below where it starts.
constexpr auto PaintBytes = std::size_t { 64 } * 1024;

/// The bytes left unpainted below the measuring frame: what the painting's own calls may take there.
constexpr auto PaintMargin = std::uintptr_t { 1024 };

/// How deep the work that calibrates the painting recurses: 8 KiB at CalibrationBytesPerLevel, far past
/// PaintMargin wherever its first frame starts.
constexpr auto CalibrationLevels = std::uint32_t { 512 };

/// The bytes a calibration level takes at the least: a return address and the level it keeps across the call
/// (on arm64 the frame record). Measured for the 512 levels: gcc-release 8'200 bytes (the floor itself),
/// clang-asan 33'076, cl.exe (msvc-wine, debug) 33'000.
constexpr auto CalibrationBytesPerLevel = std::size_t { 16 };

/// The pattern a painting fills the stack with.
constexpr auto Paint = std::byte { 0xa5 };

/// The calibration's recursion. Each level calls the next through a volatile pointer, which no compiler can
/// turn into a loop, and keeps its level across the call; calibrationLevel() is never inlined
/// (ISOLINE_TEST_NOINLINE), which GCC otherwise does into itself after devirtualizing the call speculatively,
/// two levels a frame. So every level is a frame on the real stack (it holds no addressable local, which ASan
/// would move to its fake stack).
struct Calibration
{
    std::uint32_t (*volatile level)(Calibration const&, std::uint32_t); ///< The next level.
};

/// One level of @p calibration, with @p levels more below it.
ISOLINE_TEST_NOINLINE std::uint32_t calibrationLevel(Calibration const& calibration, std::uint32_t levels)
{
    if (levels == 0)
        return 0;
    return calibration.level(calibration, levels - 1) ^ levels;
}

/// The stack @p work takes below the caller of this function, measured by painting: PaintBytes below this
/// frame are filled with Paint, top down (so that every guard page is met in order), @p work runs, and the
/// lowest byte it changed tells how deep it went. Frames of std::function and of this function's calls count
/// as the work's, and so does the unpainted margin, so the measure errs high, never low.
/// @return The bytes.
std::size_t stackDepthOf(std::function<void()> const& work)
{
    auto const top = stackAddress() - PaintMargin;
    auto const bottom = top - PaintBytes;
    // Below the stack pointer, written through an address no object of the program's has: the painting
    // touches nothing a frame holds, and no instrumentation tracks it.
    auto* const stack = reinterpret_cast<std::byte volatile*>(bottom);
    for (auto const offset: std::views::iota(std::size_t { 0 }, PaintBytes) | std::views::reverse)
        stack[offset] = Paint;
    work();
    auto lowest = PaintBytes;
    for (auto const offset: std::views::iota(std::size_t { 0 }, PaintBytes))
        if (stack[offset] != Paint)
        {
            lowest = offset;
            break;
        }
    // The margin is not painted, so the work may have used all of it: counted in, the measure is a bound.
    return PaintBytes - lowest + PaintMargin;
}

/// What a measured stub call finds in the exception arena.
enum class ArenaBefore : uint8_t
{
    AsLeft,  ///< What the calls before it left.
    Escaped, ///< Its exceptions escaped: a collection reaches each, and reclaims none.
};

/// One stub call measured: the stub and its operand words.
struct PaintedStub
{
    RuntimeStub stub;
    std::vector<uint64_t> operands;
    /// How it ends: a throw leaves its exception or its trap pending.
    isoline::execution::StubStatus status = isoline::execution::StubStatus::Continue;
    ArenaBefore arena = ArenaBefore::AsLeft; ///< What the exception arena holds when it runs.
};

/// A store with a memory of 2 pages, a table of 4 slots, a passive data and a passive element segment: what
/// every stub but CallHost works on.
constexpr auto StubModule = std::string_view { R"((module
  (memory 2)
  (table 4 funcref)
  (data "abcdefgh")
  (elem func $f)
  (type $array (array (mut i32)))
  (type $wide (struct (field i32) (field i32) (field i32) (field i32) (field i32) (field i32)))
  (func $f)
  ;; array.new_default, array.fill and a struct.new of six fields: what makes the executor cover the GC
  ;; stubs' operands (compiler::aggregateScratchCellsOf()).
  (func (param i32)
    (array.fill $array (array.new_default $array (local.get 0)) (i32.const 0) (i32.const 7) (local.get 0))
    (drop (struct.new $wide (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
                            (local.get 0)))))
)" };

} // namespace

TEST_CASE("StackBounds.reportsTheThreadsStack")
{
    constexpr auto SmallStack = std::size_t { 512 } * 1024;
    auto const bounds = ThreadStackBounds {};
    SECTION("a small thread: lowest below the stack in use and within the thread's stack")
    {
        auto reported = std::expected<std::uintptr_t, isoline::execution::StackBoundsError> {};
        auto here = std::uintptr_t { 0 };
        auto const ran = isoline::runtime::testing::runOnSmallStack(SmallStack, [&] {
            reported = bounds.lowestUsableAddress();
            here = stackAddress();
        });
        REQUIRE(ran.has_value());
        REQUIRE(reported.has_value());
        auto const lowest = *reported;
        CHECK(lowest < here);
        // A system may reserve more than asked: Windows (under Wine, at least) reserves a thread's stack in
        // whole MiB, its smallest reservation.
        CHECK(here - lowest < std::max(SmallStack, std::size_t { 1 } << 20U));
    }
    SECTION("the test's own thread: lowest below the stack in use")
    {
        auto const lowest = bounds.lowestUsableAddress();
        REQUIRE(lowest.has_value());
        CHECK(*lowest < stackAddress());
    }
}

TEST_CASE("StackBounds.theMainStackReachesDownToItsLimit")
{
    using isoline::execution::detail::mainStackLowest;
    using isoline::execution::detail::MostMainStackBytes;
    constexpr auto Top = std::uintptr_t { 1 } << 30U;
    CHECK(mainStackLowest(Top, 8192) == Top - 8192);
    CHECK(mainStackLowest(Top, MostMainStackBytes) == Top - MostMainStackBytes);
    CHECK(mainStackLowest(Top, std::numeric_limits<uint64_t>::max()) == Top - MostMainStackBytes);
}

#ifdef __linux__
TEST_CASE("StackBounds.theMainStackIsWhereTheSystemReportsIt")
{
    auto const bounds = ThreadStackBounds {};
    if (bounds.threadKey() != isoline::execution::detail::MainThreadKey)
        SKIP("the test does not run on the main thread");
    auto const top = isoline::execution::detail::mainStackTop();
    REQUIRE(top.has_value());
    CHECK(*top > stackAddress());
    auto const lowest = bounds.lowestUsableAddress();
    REQUIRE(lowest.has_value());
    auto const limit = bounds.answerKey();
    REQUIRE(limit.has_value());
    // glibc rounds a limit that is no whole number of pages, and knows of no cap.
    if (*limit > isoline::execution::detail::MostMainStackBytes || *limit % 65536 != 0)
        SKIP("the limit of the stack is not a usual one");
    CHECK(*lowest == isoline::execution::detail::mainStackLowest(*top, *limit));
}
#endif

TEST_CASE("StackBounds.nativeStackFollowsTheLimits")
{
    constexpr auto Rule = FrameRule { .bytesPerStackValue = 32, .frameOverhead = 256 };
    SECTION("what an invocation needs: every term of the published sum")
    {
        auto const limits =
            StoreLimits { .maxCallDepth = 100, .maxStackValues = 1'000, .maxNestedInvocations = 2 };
        CHECK(requiredNativeStack(Rule, limits, isoline::compiler::machine::WideValues::No)
              == (32 * 1'000) + (256 * 100) + (2 * isoline::execution::NestedInvocationBytes) + StubReserve
                     + isoline::execution::EntryOverheadBytes);
        CHECK(requiredNativeStack(Rule,
                                  StoreLimits { .maxStackValues = std::numeric_limits<uint64_t>::max() },
                                  isoline::compiler::machine::WideValues::No)
              == std::numeric_limits<uint64_t>::max());
    }
    SECTION("the limit: the grant below the entry, but never past the thread's end")
    {
        constexpr auto Entry = std::uintptr_t { 0x10'0000 };
        CHECK(nativeStackLimitOf(Entry, 0x1000, 0) == Entry - 0x1000);
        CHECK(nativeStackLimitOf(Entry, 0x8'0000, 0x9'0000) == 0x9'0000 + StubReserve);
        CHECK(nativeStackLimitOf(Entry, std::numeric_limits<uint64_t>::max(), 0) == StubReserve);
    }
    SECTION("the floor: the limit with the stub reserve folded in, which every prologue compares against")
    {
        constexpr auto Entry = std::uintptr_t { 0x10'0000 };
        CHECK(nativeStackFloorOf(Entry, 0x1000, 0) == Entry - 0x1000 + StubReserve);
        CHECK(nativeStackFloorOf(Entry, 0x8'0000, 0x9'0000) == 0x9'0000 + (2 * StubReserve));
        CHECK(nativeStackFloorOf(Entry, std::numeric_limits<uint64_t>::max(), 0) == 2 * StubReserve);
    }
    SECTION("the reserve holds every stub's budget")
    {
        for (auto const& row: isoline::compiler::machine::StubStackBudgetTable)
        {
            CHECK(row.bytes <= StubReserve);
            CHECK(isoline::compiler::machine::stubStackBudgetBytes(row.architecture) == row.bytes);
            CHECK(row.bytes <= isoline::compiler::machine::LargestStubStackBudgetBytes);
        }
    }
}

TEST_CASE("StackBounds.stubReserveCoversEveryStub")
{
    // Every stub but CallHost (a host function gets whatever stack is left) runs on the reserve the
    // prologue's native check keeps free, and so must stay within the host architecture's stub budget on
    // every build flavour (the largest, where the build serves several).
    constexpr auto Budget = isoline::HostArchitecture
                                ? isoline::compiler::machine::stubStackBudgetBytes(*isoline::HostArchitecture)
                                : isoline::compiler::machine::LargestStubStackBudgetBytes;
    // One tag of a payload of two, and room for one exception: the second throw collects the arena first,
    // reclaiming the first throw's exception; the third collects it with that one escaped, which the
    // collection reaches (its worklist) and reclaims not, and so traps.
    auto tag = isoline::runtime::TagAddr { 0 };
    constexpr auto UnthrownBits = uint32_t { 0x5EED };
    auto options = isoline::execution::testing::InstanceOptions {};
    options.limits.maxExceptions = 1;
    options.imports = [&tag](isoline::runtime::Store& store) {
        tag = store
                  .addTag(store.internType(isoline::binary::FuncType {
                      .params = { isoline::binary::I32, isoline::binary::I64 }, .results = {} }))
                  .value();
        return std::vector<isoline::runtime::ExternValue> {};
    };
    auto created = CompiledInstance::create(moduleOf(StubModule),
                                            hostConfig(isoline::runtime::ExecutionMode::Deterministic, {}),
                                            std::move(options));
    REQUIRE(created.has_value());
    auto& instance = **created;
    constexpr auto Pending = isoline::execution::StubStatus::Pending;
    auto const two = std::bit_cast<uint64_t>(2.5);
    auto const painted = std::to_array<PaintedStub>({
        { RuntimeStub::PollSlow, { std::to_underlying(isoline::runtime::PollSite::FunctionEntry) } },
        { RuntimeStub::MemoryGrow, { 0, 1 } },
        { RuntimeStub::MemoryFill, { 0, 0, 7, uint64_t { 3 } * 65'536 } },
        { RuntimeStub::MemoryCopy, { 0, 0, 100, 0, 65'536 } },
        { RuntimeStub::MemoryInit, { 0, 0, 16, 0, 8 } },
        { RuntimeStub::DataDrop, { 0 } },
        { RuntimeStub::TableGrow, { 0, 0, 4 } },
        { RuntimeStub::TableFill, { 0, 0, 0, 8 } },
        { RuntimeStub::TableCopy, { 0, 0, 1, 0, 4 } },
        { RuntimeStub::TableInit, { 0, 0, 2, 0, 1 } },
        { RuntimeStub::ElementDrop, { 0 } },
        { RuntimeStub::TableGet, { 0, 1 } },
        { RuntimeStub::TableSet, { 0, 1, 0 } },
        { RuntimeStub::FloatRound, { std::to_underlying(FloatRoundOperation::F64Nearest), two } },
        { RuntimeStub::VectorFusedMultiplyAdd,
          { std::to_underlying(isoline::compiler::FusedMultiplyAddOperation::F64x2Madd), two, two, two } },
        { RuntimeStub::VectorSwizzle,
          { 0x0706'0504'0302'0100, 0x0F0E'0D0C'0B0A'0908, 0x1000'0F0E'0102'0304 } },
        { RuntimeStub::AtomicNotify, { 0, 0, 0, 1 } },
        { RuntimeStub::Throw, { 0 }, Pending },
        { RuntimeStub::Throw, { 0 }, Pending },
        { RuntimeStub::Throw, { 0 }, Pending, ArenaBefore::Escaped },
        { RuntimeStub::ThrowReference, { 0 }, Pending },
        { RuntimeStub::TypedHostFailed, {}, Pending },
    });
    // The stubs that reach a shared memory's bytes or park on it: a compile refuses a shared memory while
    // CompilerFeatureTable defers Threads, so no compiled instance has one to measure them on yet; P21b's
    // backend tasks measure them once it does.
    auto const unmeasured = std::to_array<RuntimeStub>({
        RuntimeStub::AtomicWait32,
        RuntimeStub::AtomicWait64,
        RuntimeStub::SharedMemoryFill,
        RuntimeStub::SharedMemoryCopy,
        RuntimeStub::SharedMemoryInit,
    });
    auto measured = std::vector<RuntimeStub> {};
    auto deepest = std::size_t { 0 };
    for (auto const& [stub, operands, expected, arena]: painted)
    {
        auto status = uint64_t { 0 };
        auto depth = std::size_t { 0 };
        if (arena == ArenaBefore::Escaped)
            instance.store().markEscaped(isoline::runtime::Ref {
                .kind = isoline::runtime::RefKind::Exn, .heap = isoline::binary::ExnRef.heap, .address = 0 });
        instance.lent([&](isoline::compiler::ExecutionState& state,
                          isoline::compiler::InstanceContext const& context) {
            // The instance's tag index space, which the module itself cannot declare (it compiles no tag).
            auto withTag = context;
            withTag.tags = &tag;
            // A typed leaf's abrupt end, which its thunk left in the frame before TypedHostFailed runs.
            // A payload no throw before it carried: the escaped exception keeps its own once the throw traps.
            if (arena == ArenaBefore::Escaped)
                state.hostScratch[0] = isoline::runtime::encodeValue(isoline::runtime::I32 { UnthrownBits });
            if (stub == RuntimeStub::TypedHostFailed)
                *state.typedHostFrame.abrupt = isoline::runtime::Abrupt { isoline::runtime::Trap {
                    isoline::runtime::TrapCode::HostTrap } };
            depth =
                stackDepthOf([&] { status = callStub(rowOf(stub).entry, state, withTag, operands).status; });
        });
        INFO(rowOf(stub).name << " took " << depth << " bytes");
        CHECK(status == std::to_underlying(expected));
        // The collection reached the escaped exception and kept it: the throw found no room, and trapped.
        if (arena == ArenaBefore::Escaped)
            CHECK(instance.store().exception(0).payload.front()
                  != isoline::runtime::Value { isoline::runtime::I32 { UnthrownBits } });
        deepest = std::max(deepest, depth);
        CHECK(depth <= Budget);
        measured.push_back(stub);
    }
    // The helpers generated code calls through fields of their own run on the same reserve, every row of
    // theirs: copyBytes and sharedCopyBytes copy a page, copyStored and sharedCopyStored a page of the
    // instance's memory through the operands they read from the state; fillBytes and sharedFillBytes fill a
    // page, fillStored and sharedFillStored a page of the instance's memory alike.
    for (auto const& row: isoline::execution::RuntimeHelperTable)
    {
        auto status = uint64_t { 0 };
        auto depth = std::size_t { 0 };
        auto from = std::vector<std::byte>(65'536, std::byte { 7 });
        auto to = std::vector<std::byte>(65'536);
        instance.lent(
            [&](isoline::compiler::ExecutionState& state, isoline::compiler::InstanceContext const& context) {
                state.stubOperands = { 0, 0, 100, 0, 65'536 };
                depth = stackDepthOf([&] {
                    switch (row.helper)
                    {
                        case isoline::execution::RuntimeHelper::CopyBytes:
                            std::ignore = std::get<0>(row.entry)(to.data(), from.data(), from.size());
                            break;
                        case isoline::execution::RuntimeHelper::CopyStored:
                            status = std::get<1>(row.entry)(&state, &context);
                            break;
                        case isoline::execution::RuntimeHelper::SharedCopyStored:
                            status = std::get<2>(row.entry)(&state, &context);
                            break;
                        case isoline::execution::RuntimeHelper::SharedCopyBytes:
                            std::get<3>(row.entry)(to.data(), from.data(), from.size());
                            break;
                        case isoline::execution::RuntimeHelper::FillStored:
                            state.stubOperands = { 0, 0, 0x5A, 65'536, 0 };
                            status = std::get<4>(row.entry)(&state, &context);
                            break;
                        case isoline::execution::RuntimeHelper::SharedFillStored:
                            state.stubOperands = { 0, 0, 0x5A, 65'536, 0 };
                            status = std::get<5>(row.entry)(&state, &context);
                            break;
                        case isoline::execution::RuntimeHelper::FillBytes:
                            std::get<6>(row.entry)(to.data(), 0x5A, to.size());
                            break;
                        case isoline::execution::RuntimeHelper::SharedFillBytes:
                            std::get<7>(row.entry)(to.data(), 0x5A, to.size());
                            break;
                    }
                });
            });
        INFO(row.name << " took " << depth << " bytes");
        CHECK(status == isoline::compiler::StubSucceeded);
        deepest = std::max(deepest, depth);
        CHECK(depth <= Budget);
    }
    // The GC stubs (P20b Task 26), whose operands are host scratch cells: AllocateObject's array.new_default
    // of 64 elements, BulkArray's array.fill of them, and CastSlow's subtype check of the array's type
    // against itself, and CopyElements' memmove of four bytes within the array. Each runs the reference
    // interpreter's executeAggregate(), the store's display or the memmove.
    // A call of the GC function first, which covers the host scratch for its instructions
    // (coverHostScratch()). It is the one place here that runs generated code: a host without a backend of
    // its own (s390x), which the code is not for, leaves these four unmeasured.
    constexpr auto GcStubs = std::array {
        RuntimeStub::AllocateObject, RuntimeStub::BulkArray, RuntimeStub::CastSlow, RuntimeStub::CopyElements
    };
    auto const hasBackend = isoline::execution::hostFrameRule().has_value();
    auto const length = std::array<isoline::runtime::Value, 1> { isoline::runtime::I32 { 4 } };
    if (hasBackend)
        REQUIRE(instance.call(1, length).has_value());
    auto array = uint64_t { 0 };
    for (auto const stub: std::span { GcStubs }.first(hasBackend ? GcStubs.size() : 0))
    {
        auto result = isoline::compiler::StubResult {};
        auto depth = std::size_t { 0 };
        instance.lent(
            [&](isoline::compiler::ExecutionState& state, isoline::compiler::InstanceContext const& context) {
                auto const cell = [&](std::size_t index, isoline::runtime::Value const& value) {
                    REQUIRE(index < state.hostScratchCapacity);
                    state.hostScratch[index] = isoline::runtime::encodeValue(value);
                };
                auto operands = std::vector<uint64_t> {};
                switch (stub)
                {
                    case RuntimeStub::AllocateObject:
                        cell(0, isoline::runtime::I32 { 64 });
                        operands = { std::to_underlying(isoline::binary::Opcode::ArrayNewDefault), 0, 0 };
                        break;
                    case RuntimeStub::BulkArray:
                        cell(0, isoline::execution::decodeReferenceWord(array));
                        cell(1, isoline::runtime::I32 { 0 });
                        cell(2, isoline::runtime::I32 { 7 });
                        cell(3, isoline::runtime::I32 { 64 });
                        operands = { std::to_underlying(isoline::binary::Opcode::ArrayFill), 0, 0 };
                        break;
                    case RuntimeStub::CopyElements: {
                        // The array's first element's four bytes onto its second's: heap offsets.
                        auto const first = (array >> isoline::runtime::RefWordAddressShift)
                                           + isoline::garbagecollection::ArrayHeaderBytes;
                        operands = { first + 4, first, 4 };
                    }
                    break;
                    default: operands = { context.typeIds[0], context.typeIds[0] }; break;
                }
                depth = stackDepthOf([&] { result = callStub(rowOf(stub).entry, state, context, operands); });
            });
        INFO(rowOf(stub).name << " took " << depth << " bytes");
        CHECK(result.status == isoline::compiler::StubSucceeded);
        if (stub == RuntimeStub::AllocateObject)
            array = result.value;
        if (stub == RuntimeStub::CastSlow)
            CHECK(result.value == 1);
        deepest = std::max(deepest, depth);
        CHECK(depth <= Budget);
        measured.push_back(stub);
        std::cout << std::format("stub stack: {} took {} bytes\n", rowOf(stub).name, depth);
    }
    CHECK((array != 0) == hasBackend);
    // The painting sees frames below its margin: a recursion known to take CalibrationBytesPerLevel a level
    // at the least measures at least that, far past the margin. (A stub need not: an optimized arm64 build
    // runs every one within the margin.)
    auto const calibration = Calibration { .level = &calibrationLevel };
    auto result = std::uint32_t { 0 };
    auto const calibrated = stackDepthOf([&] { result = calibration.level(calibration, CalibrationLevels); });
    INFO("the deepest stub took " << deepest << " bytes, " << CalibrationLevels << " levels " << calibrated
                                  << " (" << result << ")");
    CHECK(calibrated >= std::size_t { CalibrationLevels } * CalibrationBytesPerLevel);
    // The measurement, against the budget, for the reports (F7).
    std::cout << std::format(
        "stub stack: the deepest stub took {} bytes, against the budget {}\n", deepest, Budget);
    // Every stub but CallHost, the one a host function's own stack follows, the unmeasured shared ones, and
    // the GC stubs where no backend covers their operands.
    for (auto const& row: isoline::execution::RuntimeStubTable)
        CHECK((row.stub == RuntimeStub::CallHost || std::ranges::contains(measured, row.stub)
               || std::ranges::contains(unmeasured, row.stub)
               || (!hasBackend && std::ranges::contains(GcStubs, row.stub))));
}

TEST_CASE("StackBounds.unknownBoundsRefuseTheEntry")
{
    // A thread whose stack the system does not report (a sandbox without /proc) gets no native limit: the
    // executor is refused on such a thread with an error of its own, and an entry on one (a thread other than
    // the one that created it) is refused before any poll, never an abort, with a trap that tells it from an
    // exhausted stack (the thread may have stack enough: the system did not say).
    class UnknownStack final: public isoline::execution::IStackBounds
    {
      public:
        /// Known for the first @p known queries, unknown after.
        explicit UnknownStack(int known) noexcept: _known { known } {}

        [[nodiscard]] std::expected<std::uintptr_t, isoline::execution::StackBoundsError>
        lowestUsableAddress() const noexcept override
        {
            if (_queries++ < _known)
                return isoline::execution::ThreadStackBounds {}.lowestUsableAddress();
            return std::unexpected { isoline::execution::StackBoundsError::Unavailable };
        }

      private:
        int _known;
        mutable int _queries = 0;
    };
    SECTION("on the creating thread: the executor's own error")
    {
        if (!isoline::execution::hostFrameRule())
            SKIP("no compiled backend runs on this host: create() refuses it first");
        auto const unknown = UnknownStack { 0 };
        auto const created = isoline::execution::CompiledExecutor::create(
            isoline::execution::CompiledExecutorConfig { isoline::runtime::ExecutionMode::Production },
            isoline::execution::testing::HarnessLimits,
            unknown);
        REQUIRE_FALSE(created.has_value());
        CHECK(created.error() == isoline::execution::ExecutorError::StackBoundsUnavailable);
    }
    SECTION("at an entry: refused before any poll, with a reason of its own")
    {
        if (!hostRunsCompiledCode())
            SKIP("the compiled engine runs no code on this host");
        auto const unknown = UnknownStack { 1 };
        auto created =
            CompiledInstance::create(moduleOf("(module (func))"),
                                     hostConfig(isoline::runtime::ExecutionMode::Deterministic, {}),
                                     isoline::execution::testing::InstanceOptions { .bounds = &unknown });
        REQUIRE(created.has_value());
        auto& instance = **created;
        auto const called = instance.call(0, {});
        REQUIRE_FALSE(called.has_value());
        CHECK(called.error()
              == isoline::runtime::Abrupt {
                  isoline::runtime::Trap { isoline::runtime::TrapCode::StackBoundsUnavailable } });
        CHECK(instance.store().used(isoline::runtime::Limit::Steps) == 0);
        CHECK(instance.store().budgetState() == isoline::runtime::BudgetState::Settled);
    }
}

namespace
{

/// Stack bounds a test sets: the answer, the thread and the key it is given under, how far down a thread's
/// stack can be settled, and how often each was asked.
class CountingStackBounds final: public isoline::execution::IStackBounds
{
  public:
    std::expected<std::uintptr_t, isoline::execution::StackBoundsError> answer = std::uintptr_t { 0x1000 };
    std::optional<uint64_t> thread = uint64_t { 1 };
    std::optional<uint64_t> key = uint64_t { 1 };
    /// What settle() gives for an address: nothing, as IStackBounds does, unless a test sets another.
    std::function<std::optional<std::uintptr_t>(std::uintptr_t)> settled = [](std::uintptr_t /*address*/) {
        return std::optional<std::uintptr_t> {};
    };
    mutable uint32_t asked = 0;
    mutable uint32_t keyAsked = 0;

    [[nodiscard]] std::expected<std::uintptr_t, isoline::execution::StackBoundsError> lowestUsableAddress()
        const noexcept override
    {
        ++asked;
        return answer;
    }

    [[nodiscard]] std::optional<uint64_t> threadKey() const noexcept override { return thread; }

    [[nodiscard]] std::optional<uint64_t> answerKey() const noexcept override
    {
        ++keyAsked;
        return key;
    }

    [[nodiscard]] std::optional<std::uintptr_t> settle(std::uintptr_t address,
                                                       std::uintptr_t /*lowest*/) const noexcept override
    {
        return settled(address);
    }
};

/// The grant of the KnownStackBounds cases' entries: small against the stack range they ask from.
constexpr auto TestGrant = uint64_t { 0x1000 };

} // namespace

TEST_CASE("KnownStackBounds.keepsAnAnswerWithinItsThreadRangeAndKey")
{
    // An answer is kept for the thread and the stack range it was asked from, up to the highest address asked
    // from, while its key holds: a deeper entry takes it as it is; a shallower one, another stack's, another
    // thread's (whose stack may lie where a finished one's did, and end elsewhere), or another key asks
    // again.
    struct Row
    {
        std::string_view name;
        std::uintptr_t second; ///< Where the second entry asks from; the first asks from 0x8000.
        uint64_t secondThread; ///< The thread of the second entry; the first's is 1.
        uint64_t secondKey;    ///< The key at the second entry; the first's is 1.
        uint32_t asked;        ///< How often the bounds were asked for the two.
    };
    for (auto const& row: std::to_array<Row>({
             { "deeper on the same stack", 0x4000, 1, 1, 1 },
             { "at the same frame", 0x8000, 1, 1, 1 },
             { "shallower: past the range", 0x9000, 1, 1, 2 },
             { "another stack below the answer", 0x0800, 1, 1, 2 },
             { "at the answer itself", 0x1000, 1, 1, 2 },
             { "another key", 0x4000, 1, 2, 2 },
             { "another thread within the range", 0x4000, 2, 1, 2 },
         }))
    {
        INFO(row.name);
        auto bounds = CountingStackBounds {};
        auto known = isoline::execution::KnownStackBounds { bounds };
        CHECK(known.lowestUsableAddress(0x8000, TestGrant) == std::uintptr_t { 0x1000 });
        bounds.thread = row.secondThread;
        bounds.key = row.secondKey;
        CHECK(known.lowestUsableAddress(row.second, TestGrant) == std::uintptr_t { 0x1000 });
        CHECK(bounds.asked == row.asked);
    }
    SECTION("an answer asked again from a shallower frame widens the range")
    {
        auto bounds = CountingStackBounds {};
        auto known = isoline::execution::KnownStackBounds { bounds };
        for (auto const address: { 0x4000, 0x8000, 0x4000, 0x8000 })
            std::ignore = known.lowestUsableAddress(static_cast<std::uintptr_t>(address), TestGrant);
        CHECK(bounds.asked == 2);
    }
    SECTION("a changed answer starts its range anew")
    {
        auto bounds = CountingStackBounds {};
        auto known = isoline::execution::KnownStackBounds { bounds };
        std::ignore = known.lowestUsableAddress(0x8000, TestGrant);
        bounds.answer = std::uintptr_t { 0x2000 };
        bounds.key = 2;
        CHECK(known.lowestUsableAddress(0x4000, TestGrant) == std::uintptr_t { 0x2000 });
        CHECK(known.lowestUsableAddress(0x6000, TestGrant) == std::uintptr_t { 0x2000 });
        CHECK(bounds.asked == 3);
    }
    SECTION("so does one that changed under the same key")
    {
        // The end of the mapping below the stack bounds it too, and no key follows that.
        auto bounds = CountingStackBounds {};
        auto known = isoline::execution::KnownStackBounds { bounds };
        std::ignore = known.lowestUsableAddress(0x8000, TestGrant);
        bounds.answer = std::uintptr_t { 0x2000 };
        CHECK(known.lowestUsableAddress(0x9000, TestGrant) == std::uintptr_t { 0x2000 });
        CHECK(known.lowestUsableAddress(0x8000, TestGrant) == std::uintptr_t { 0x2000 });
        CHECK(bounds.asked == 2);
    }
}

TEST_CASE("KnownStackBounds.aSettledGrantAsksNoKey")
{
    // Once the stack is settled down to an address, an entry whose whole grant lies above it takes the kept
    // answer without its key, whatever the key is now. One whose grant goes deeper asks the key, and settles
    // the stack further; a thread whose stack cannot be settled asks the key at every entry.
    auto bounds = CountingStackBounds {};
    auto known = isoline::execution::KnownStackBounds { bounds };
    SECTION("settled as far as asked")
    {
        bounds.settled = [](std::uintptr_t address) {
            return std::optional { address };
        };
        std::ignore = known.lowestUsableAddress(0x8000, TestGrant);
        CHECK(bounds.keyAsked == 1);
        std::ignore = known.lowestUsableAddress(0x8000, TestGrant);
        bounds.key = 2;
        CHECK(known.lowestUsableAddress(0x8000, TestGrant) == std::uintptr_t { 0x1000 });
        CHECK(bounds.keyAsked == 1);
        CHECK(bounds.asked == 1);
        bounds.key = 1;
        std::ignore = known.lowestUsableAddress(0x6000, TestGrant);
        CHECK(bounds.keyAsked == 2);
        for (auto const address: { 0x6000, 0x8000, 0x7000 })
            std::ignore = known.lowestUsableAddress(static_cast<std::uintptr_t>(address), TestGrant);
        CHECK(bounds.keyAsked == 2);
        CHECK(bounds.asked == 1);
    }
    SECTION("settled for good: a grant past the stack's end too")
    {
        bounds.settled = [](std::uintptr_t /*address*/) {
            return std::optional { std::uintptr_t { 0 } };
        };
        for (auto const grant: { uint64_t { 0x1000 }, uint64_t { 0x7800 }, uint64_t { 0x10000 } })
            std::ignore = known.lowestUsableAddress(0x8000, grant);
        CHECK(bounds.keyAsked == 1);
        bounds.thread = 2;
        std::ignore = known.lowestUsableAddress(0x8000, TestGrant);
        CHECK(bounds.keyAsked == 2);
        CHECK(bounds.asked == 2);
    }
    SECTION("settled for one grant, not for a deeper one")
    {
        // What was settled stays so when a deeper grant cannot be: the first entry's still asks no key.
        bounds.settled = [](std::uintptr_t address) {
            return address >= 0x6000 ? std::optional { address } : std::nullopt;
        };
        std::ignore = known.lowestUsableAddress(0x8000, TestGrant);
        CHECK(bounds.keyAsked == 1);
        std::ignore = known.lowestUsableAddress(0x8000, uint64_t { 0x4000 });
        CHECK(bounds.keyAsked == 2);
        std::ignore = known.lowestUsableAddress(0x8000, TestGrant);
        CHECK(bounds.keyAsked == 2);
        CHECK(bounds.asked == 1);
    }
    SECTION("never settled")
    {
        for (auto const entry: std::views::iota(1U, 4U))
        {
            std::ignore = known.lowestUsableAddress(0x8000, TestGrant);
            CHECK(bounds.keyAsked == entry);
        }
        CHECK(bounds.asked == 1);
    }
}

TEST_CASE("KnownStackBounds.answersWithoutAKeyAreNotKept")
{
    // A refusal is never kept, so that a sandbox that refuses is asked again; nor is an answer without a key
    // or without a thread (IStackBounds' defaults), nor does one keep what was kept before it.
    auto bounds = CountingStackBounds {};
    auto known = isoline::execution::KnownStackBounds { bounds };
    auto const ask = [&] {
        return known.lowestUsableAddress(0x8000, TestGrant);
    };
    bounds.answer = std::unexpected { isoline::execution::StackBoundsError::Unavailable };
    CHECK_FALSE(ask().has_value());
    CHECK_FALSE(ask().has_value());
    CHECK(bounds.asked == 2);
    bounds.answer = std::uintptr_t { 0x1000 };
    std::ignore = ask();
    bounds.key = std::nullopt;
    std::ignore = ask();
    bounds.key = 1;
    std::ignore = ask();
    CHECK(bounds.asked == 5);
    bounds.thread = std::nullopt;
    std::ignore = ask();
    std::ignore = ask();
    CHECK(bounds.asked == 7);
    bounds.thread = 1;
    std::ignore = ask();
    CHECK(bounds.asked == 8);
}

TEST_CASE("KnownStackBounds.boundsThatOnlyAnswerAreAskedEveryTime")
{
    // An embedder's bounds that say no more than where the stack ends: no key, nothing settled.
    class PlainBounds final: public isoline::execution::IStackBounds
    {
      public:
        mutable uint32_t asked = 0;

        [[nodiscard]] std::expected<std::uintptr_t, isoline::execution::StackBoundsError>
        lowestUsableAddress() const noexcept override
        {
            ++asked;
            return std::uintptr_t { 0x1000 };
        }
    };
    auto const bounds = PlainBounds {};
    CHECK_FALSE(bounds.settle(0x7000, 0x1000).has_value());
    auto known = isoline::execution::KnownStackBounds { bounds };
    for (auto const entry: std::views::iota(1U, 4U))
    {
        CHECK(known.lowestUsableAddress(0x8000, TestGrant) == std::uintptr_t { 0x1000 });
        CHECK(bounds.asked == entry);
    }
}

TEST_CASE("KnownStackBounds.aThreadOfItsOwnIsAskedOnce")
{
    // A thread other than the main one has its stack for life: after its first entry no question reaches the
    // system, even for a grant its stack is too small for.
    class CountingThreadBounds final: public isoline::execution::IStackBounds
    {
      public:
        mutable uint32_t asked = 0;

        [[nodiscard]] std::expected<std::uintptr_t, isoline::execution::StackBoundsError>
        lowestUsableAddress() const noexcept override
        {
            ++asked;
            return _thread.lowestUsableAddress();
        }
        [[nodiscard]] std::optional<uint64_t> threadKey() const noexcept override
        {
            return _thread.threadKey();
        }
        [[nodiscard]] std::optional<uint64_t> answerKey() const noexcept override
        {
            ++asked;
            return _thread.answerKey();
        }
        [[nodiscard]] std::optional<std::uintptr_t> settle(std::uintptr_t address,
                                                           std::uintptr_t lowest) const noexcept override
        {
            return _thread.settle(address, lowest);
        }

      private:
        ThreadStackBounds _thread;
    };
    auto const bounds = CountingThreadBounds {};
    auto askedAfterFirst = uint32_t { 0 };
    auto thread = std::thread { [&] {
        auto known = isoline::execution::KnownStackBounds { bounds };
        auto const here = isoline::runtime::testing::stackAddress();
        std::ignore = known.lowestUsableAddress(here, TestGrant);
        askedAfterFirst = bounds.asked;
        for (auto const grant: { TestGrant, uint64_t { 1 } << 20U, uint64_t { 1 } << 40U })
            std::ignore = known.lowestUsableAddress(here, grant);
    } };
    thread.join();
    CHECK(askedAfterFirst == 2);
    CHECK(bounds.asked == askedAfterFirst);
}

TEST_CASE("StackBounds.theTopLiesAboveEveryFrame")
{
    // The highest address of the stack lies above the caller's frame, and its lowest usable one below, on
    // the main thread and on another; the two are one stack's, less than its size apart.
    auto const check = [] {
        auto const bounds = isoline::execution::ThreadStackBounds {};
        auto const lowest = bounds.lowestUsableAddress();
        auto const top = bounds.highestAddress();
        auto const here = isoline::runtime::testing::stackAddress();
        return lowest.has_value() && top.has_value() && *lowest < here && here < *top
               && *top - *lowest <= (std::uintptr_t { 1 } << 30U);
    };
    CHECK(check());
    auto onAnother = false;
    auto const ran =
        isoline::runtime::testing::runOnSmallStack(std::size_t { 1 } << 20U, [&] { onAnother = check(); });
    REQUIRE(ran.has_value());
    CHECK(onAnother);
}
