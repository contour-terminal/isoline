// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/compiler/machine/TargetTable.hpp>
#include <isoline/compiler/machine/testing/FakeTarget.hpp>

using isoline::compiler::intermediate::Type;
using isoline::compiler::machine::Architecture;
using isoline::compiler::machine::ArgumentSlots;
using isoline::compiler::machine::assignArguments;
using isoline::compiler::machine::assignCall;
using isoline::compiler::machine::assignResults;
using isoline::compiler::machine::calleeSavedFor;
using isoline::compiler::machine::Convention;
using isoline::compiler::machine::ConventionRow;
using isoline::compiler::machine::CpuFeatures;
using isoline::compiler::machine::hasHostConvention;
using isoline::compiler::machine::hostConvention;
using isoline::compiler::machine::OperatingSystemAbi;
using isoline::compiler::machine::PhysicalRegister;
using isoline::compiler::machine::PointerReturned;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::ResultArea;
using isoline::compiler::machine::StackOffset;
using isoline::compiler::machine::TargetDescription;
using isoline::compiler::machine::ValueLocation;
using isoline::compiler::machine::testing::FakeConvention;

namespace
{

/// General register @p number.
constexpr ValueLocation g(uint8_t number)
{
    return PhysicalRegister { .registerClass = RegisterClass::General, .number = number };
}

/// Float register @p number.
constexpr ValueLocation f(uint8_t number)
{
    return PhysicalRegister { .registerClass = RegisterClass::Float, .number = number };
}

/// The stack slot at @p bytes.
constexpr ValueLocation stack(uint32_t bytes)
{
    return StackOffset { .bytes = bytes };
}

/// The locations of an assignment, as a plain vector.
std::vector<ValueLocation> locationsOf(isoline::compiler::machine::Assignment const& assignment)
{
    return { assignment.locations.begin(), assignment.locations.end() };
}

} // namespace

TEST_CASE("CallingConvention.assignsInOrder")
{
    // FakeTarget's row: two argument registers per class, counted per class (R6: the x86-64 SystemV case
    // moves to Task 11, beside its rows). A Ref is integer class; the rest go to the stack in 8-byte slots,
    // and the area rounds up to the 16-byte stack alignment.
    std::pmr::monotonic_buffer_resource memory;
    auto const types =
        std::to_array({ Type::I32, Type::F64, Type::Ref, Type::F32, Type::I64, Type::F64, Type::I32 });
    auto const assignment = assignArguments(FakeConvention, types, memory);
    CHECK(locationsOf(assignment)
          == std::vector<ValueLocation> { g(0), f(0), g(1), f(1), stack(0), stack(8), stack(16) });
    CHECK(assignment.memoryBytes == 32);

    // Nothing on the stack: no area.
    auto const small = assignArguments(FakeConvention, std::to_array({ Type::Pointer, Type::F32 }), memory);
    CHECK(locationsOf(small) == std::vector<ValueLocation> { g(0), f(0) });
    CHECK(small.memoryBytes == 0);
}

TEST_CASE("CallingConvention.sharedSlotsCountPositions")
{
    // A Microsoft x64-shaped row (two registers per class, shared positions, 16 bytes of shadow space):
    // the n-th argument takes the n-th register of its class, and past them the stack above the shadow space.
    auto row = FakeConvention;
    row.slots = ArgumentSlots::Shared;
    row.shadowSpaceBytes = 16;
    std::pmr::monotonic_buffer_resource memory;
    auto const assignment = assignArguments(
        row, std::to_array({ Type::I32, Type::F64, Type::I64, Type::F32, Type::Ref }), memory);
    CHECK(locationsOf(assignment)
          == std::vector<ValueLocation> { g(0), f(1), stack(16), stack(24), stack(32) });
    CHECK(assignment.memoryBytes == 48);

    // Shadow space is reserved even when every argument is in a register.
    auto const registersOnly = assignArguments(row, std::to_array({ Type::F32 }), memory);
    CHECK(locationsOf(registersOnly) == std::vector<ValueLocation> { f(0) });
    CHECK(registersOnly.memoryBytes == 16);
}

TEST_CASE("CallingConvention.resultsSpillIntoTheResultArea")
{
    // FakeTarget returns one value per class in registers, the rest in the caller's result area.
    std::pmr::monotonic_buffer_resource memory;
    auto const assignment = assignResults(
        FakeConvention, std::to_array({ Type::I32, Type::I64, Type::F64, Type::F32, Type::Ref }), memory);
    CHECK(locationsOf(assignment)
          == std::vector<ValueLocation> { g(0), stack(0), f(0), stack(8), stack(16) });
    CHECK(assignment.memoryBytes == 24);

    auto const none = assignResults(FakeConvention, {}, memory);
    CHECK(none.locations.empty());
    CHECK(none.memoryBytes == 0);
}

TEST_CASE("CallingConvention.hostConventionFollowsTheAbiRow")
{
    // (amended for P6, 2026-11-26: F2) A row lookup per (architecture, ABI), whatever the building host is.
    auto const x64 = [](OperatingSystemAbi abi) {
        return TargetDescription { .architecture = Architecture::X64,
                                   .abi = abi,
                                   .features = CpuFeatures {} };
    };
    CHECK(hostConvention(x64(OperatingSystemAbi::SystemV)) == Convention::SystemV);
    CHECK(hostConvention(x64(OperatingSystemAbi::Windows)) == Convention::Windows64);
    CHECK(hostConvention(x64(OperatingSystemAbi::Apple)) == Convention::SystemV);
    // CPU features choose no convention.
    auto withFeatures = x64(OperatingSystemAbi::Windows);
    withFeatures.features = CpuFeatures {}.with(isoline::compiler::machine::CpuFeature::Avx2);
    CHECK(hostConvention(withFeatures) == Convention::Windows64);
    CHECK(hasHostConvention(x64(OperatingSystemAbi::Apple)));
}

TEST_CASE("CallingConvention.anAbiWithoutARowHasNoHostConvention")
{
    // Every (architecture, ABI) enumerated has a row; a description naming an ABI past them (an artifact's
    // key from a newer build) has none, which hasHostConvention() reports instead of guessing.
    constexpr auto Unknown =
        static_cast<OperatingSystemAbi>(static_cast<uint8_t>(OperatingSystemAbi::Apple) + 1);
    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
        CHECK_FALSE(hasHostConvention(
            TargetDescription { .architecture = architecture, .abi = Unknown, .features = {} }));
}

TEST_CASE("CallingConvention.arm64HostConventionIsAapcs64ForEveryAbi")
{
    // One host row for arm64: Linux, macOS and Windows differ in nothing the host-call boundary uses (x18 is
    // reserved everywhere, no stub takes stack, variadic or narrow arguments; P6 Decision "Calling
    // conventions are rows").
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows, OperatingSystemAbi::Apple })
    {
        auto const target =
            TargetDescription { .architecture = Architecture::Arm64, .abi = abi, .features = {} };
        INFO("abi " << static_cast<int>(abi));
        REQUIRE(hasHostConvention(target));
        CHECK(hostConvention(target) == Convention::Aapcs64);
        // CPU features choose no convention.
        auto withFeatures = target;
        withFeatures.features = CpuFeatures {}.with(isoline::compiler::machine::CpuFeature::Cssc);
        CHECK(hostConvention(withFeatures) == Convention::Aapcs64);
    }
}

namespace
{

/// A Microsoft x64-shaped row over FakeTarget's registers: shared slots, 16 bytes of shadow space, one word
/// of results in registers, more through a hidden pointer passed first and given back.
ConventionRow windowsShaped()
{
    auto row = isoline::compiler::machine::testing::FakeHostConvention;
    row.convention = Convention::Windows64;
    row.slots = ArgumentSlots::Shared;
    row.shadowSpaceBytes = 16;
    row.integerResults = std::span { isoline::compiler::machine::testing::FakeGeneralRegisters }.first(1);
    row.floatResults = std::span { isoline::compiler::machine::testing::FakeFloatRegisters }.first(1);
    row.aggregateRegisterBytes = 8;
    return row;
}

} // namespace

TEST_CASE("CallingConvention.aggregateResultsFollowTheRow")
{
    std::pmr::monotonic_buffer_resource memory;
    auto const& systemV = isoline::compiler::machine::testing::FakeHostConvention;

    SECTION("WasmInternal splits across registers, the rest in the caller's area")
    {
        auto const results = assignResults(FakeConvention, std::to_array({ Type::I64, Type::I64 }), memory);
        CHECK(locationsOf(results) == std::vector<ValueLocation> { g(0), stack(0) });
        CHECK(results.area == ResultArea::CallerArea);
    }
    SECTION("System V returns two words in registers")
    {
        auto const twoWords = assignResults(systemV, std::to_array({ Type::I64, Type::I64 }), memory);
        CHECK(locationsOf(twoWords) == std::vector<ValueLocation> { g(0), g(1) });
        CHECK(twoWords.area == ResultArea::None);
        auto const mixed = assignResults(systemV, std::to_array({ Type::I64, Type::F64 }), memory);
        CHECK(locationsOf(mixed) == std::vector<ValueLocation> { g(0), f(0) });
    }
    SECTION("System V returns three words through a hidden pointer in the first integer argument")
    {
        auto const call = assignCall(systemV,
                                     std::to_array({ Type::I32, Type::F64 }),
                                     std::to_array({ Type::I64, Type::I64, Type::I64 }),
                                     memory);
        CHECK(call.results.area == ResultArea::HiddenPointer);
        CHECK(locationsOf(call.results) == std::vector<ValueLocation> { stack(0), stack(8), stack(16) });
        CHECK(call.results.memoryBytes == 24);
        CHECK(locationsOf(call.arguments) == std::vector<ValueLocation> { g(0), g(1), f(0) });
        CHECK(call.resultPointer == g(0));
        CHECK(call.returnedPointer == std::get<PhysicalRegister>(g(0)));
    }
    SECTION("Microsoft x64 returns anything past one word through a hidden pointer, shifting the arguments")
    {
        auto const row = windowsShaped();
        auto const oneWord =
            assignCall(row, std::to_array({ Type::F64 }), std::to_array({ Type::I64 }), memory);
        CHECK(oneWord.results.area == ResultArea::None);
        CHECK(locationsOf(oneWord.arguments) == std::vector<ValueLocation> { f(0) });
        CHECK(oneWord.resultPointer == std::nullopt);
        auto const twoWords = assignCall(
            row, std::to_array({ Type::F64, Type::I32 }), std::to_array({ Type::I64, Type::I64 }), memory);
        CHECK(twoWords.results.area == ResultArea::HiddenPointer);
        // The pointer takes position 0, so the f64 moves to the second float register and the i32 to the
        // stack.
        CHECK(locationsOf(twoWords.arguments) == std::vector<ValueLocation> { g(0), f(1), stack(16) });
        CHECK(twoWords.returnedPointer == std::get<PhysicalRegister>(g(0)));
    }
    SECTION("an AAPCS64-shaped row passes the pointer in its own register and shifts nothing")
    {
        auto row = systemV;
        row.resultAreaPointer = PhysicalRegister { .registerClass = RegisterClass::General, .number = 1 };
        row.pointerReturned = PointerReturned::No;
        auto const call = assignCall(
            row, std::to_array({ Type::I32 }), std::to_array({ Type::I64, Type::I64, Type::I64 }), memory);
        CHECK(locationsOf(call.arguments) == std::vector<ValueLocation> { g(0) });
        CHECK(call.resultPointer == g(1));
        CHECK(call.returnedPointer == std::nullopt);
    }
}

namespace
{

/// The bytes of a v128 value (P5b Decision D4).
constexpr auto V128Bytes = uint32_t { 16 };

/// The convention @p convention of the target @p architecture under @p abi (Require: there is a backend).
ConventionRow const& conventionOf(Architecture architecture, OperatingSystemAbi abi, Convention convention)
{
    auto const target = isoline::compiler::machine::createTarget(
        TargetDescription { .architecture = architecture, .abi = abi });
    REQUIRE(target.has_value());
    // The rows are the backend's constants, which outlive the target.
    return (*target)->conventionRow(convention);
}

/// Whether @p saved holds any of the Float registers @p first to @p last.
bool holdsAnyFloat(isoline::compiler::machine::RegisterSet const& saved, uint8_t first, uint8_t last)
{
    return std::ranges::any_of(std::views::iota(first, static_cast<uint8_t>(last + 1)), [&](uint8_t number) {
        return saved.contains(PhysicalRegister { .registerClass = RegisterClass::Float, .number = number });
    });
}

/// Whether @p saved holds every Float register @p first to @p last.
bool holdsEveryFloat(isoline::compiler::machine::RegisterSet const& saved, uint8_t first, uint8_t last)
{
    return std::ranges::all_of(std::views::iota(first, static_cast<uint8_t>(last + 1)), [&](uint8_t number) {
        return saved.contains(PhysicalRegister { .registerClass = RegisterClass::Float, .number = number });
    });
}

} // namespace

TEST_CASE("CallingConvention.aapcs64PreservesOnlyLowHalves")
{
    // AAPCS64 preserves the low 64 bits of v8–v15: a double lives across a call in them, a v128 never.
    for (auto const abi:
         { OperatingSystemAbi::SystemV, OperatingSystemAbi::Apple, OperatingSystemAbi::Windows })
    {
        auto const& row = conventionOf(Architecture::Arm64, abi, Convention::Aapcs64);
        CHECK(row.preservedWidth == isoline::compiler::machine::PreservedWidth::Low64);
        CHECK_FALSE(holdsAnyFloat(calleeSavedFor(row, RegisterClass::Float, V128Bytes), 8, 15));
        CHECK(calleeSavedFor(row, RegisterClass::Float, V128Bytes).countIn(RegisterClass::Float) == 0);
        CHECK(holdsEveryFloat(calleeSavedFor(row, Type::F64), 8, 15));
        CHECK(holdsEveryFloat(calleeSavedFor(row, Type::F32), 8, 15));
        // A General value keeps x19–x28, and no Float register.
        CHECK(calleeSavedFor(row, Type::I64) == row.calleeSaved.onlyIn(RegisterClass::General));
        CHECK(calleeSavedFor(row, Type::Ref).countIn(RegisterClass::Float) == 0);
    }
}

TEST_CASE("CallingConvention.wasmInternalPreservesNoV128")
{
    // Between compiled functions no v128 survives a call in a register, on either target; arm64 still keeps
    // F32 and F64 in d8–d15, as in P6.
    for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
        for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        {
            auto const& row = conventionOf(architecture, abi, Convention::WasmInternal);
            CHECK(calleeSavedFor(row, RegisterClass::Float, V128Bytes).countIn(RegisterClass::Float) == 0);
        }
    auto const& arm64 =
        conventionOf(Architecture::Arm64, OperatingSystemAbi::SystemV, Convention::WasmInternal);
    CHECK(holdsEveryFloat(calleeSavedFor(arm64, Type::F64), 8, 15));
    // Microsoft x64 preserves xmm6–15 whole: a v128 survives a host call there.
    auto const& windows = conventionOf(Architecture::X64, OperatingSystemAbi::Windows, Convention::Windows64);
    CHECK(windows.preservedWidth == isoline::compiler::machine::PreservedWidth::Full);
    CHECK(holdsEveryFloat(calleeSavedFor(windows, RegisterClass::Float, V128Bytes), 6, 15));
    // System V preserves no Float register at all.
    auto const& systemV = conventionOf(Architecture::X64, OperatingSystemAbi::SystemV, Convention::SystemV);
    CHECK(calleeSavedFor(systemV, Type::F64).countIn(RegisterClass::Float) == 0);
}

TEST_CASE("CallingConvention.wasmInternalCalleePops")
{
    // P5b Decision D7: between compiled functions the callee takes its stack arguments off the stack, so that
    // a tail call may hand its own callee an area of another size. x86-64's six integer argument registers
    // leave two of eight integer arguments to the stack, 16 bytes; arm64's eight hold eight, and leave two of
    // ten. Every host row, and a poll's, stays caller-pop: the host's code pops nothing it did not push.
    using isoline::compiler::machine::StackArgumentCleanup;
    auto memory = std::pmr::monotonic_buffer_resource {};
    struct Row
    {
        Architecture architecture;
        std::size_t integers; ///< Integer arguments past the registers by two.
    };
    for (auto const& [architecture, integers]:
         { Row { .architecture = Architecture::X64, .integers = 8 },
           Row { .architecture = Architecture::Arm64, .integers = 10 } })
        for (auto const abi: { OperatingSystemAbi::SystemV, OperatingSystemAbi::Windows })
        {
            INFO(static_cast<int>(architecture) << ", " << static_cast<int>(abi));
            auto const& internal = conventionOf(architecture, abi, Convention::WasmInternal);
            CHECK(internal.stackArgumentCleanup == StackArgumentCleanup::Callee);
            auto const types = std::vector<Type>(integers, Type::I64);
            auto const assigned = assignArguments(internal, types, memory);
            CHECK(assigned.memoryBytes == 16);
            CHECK(std::ranges::count_if(assigned.locations,
                                        [](ValueLocation const& location) {
                                            return std::holds_alternative<StackOffset>(location);
                                        })
                  == 2);
            auto const target = isoline::compiler::machine::createTarget(
                TargetDescription { .architecture = architecture, .abi = abi });
            REQUIRE(target.has_value());
            for (auto const convention: { hostConvention((*target)->description()), Convention::Safepoint })
                CHECK((*target)->conventionRow(convention).stackArgumentCleanup
                      == StackArgumentCleanup::Caller);
        }
}

TEST_CASE("CallingConvention.referenceTakesOneIntegerRegister")
{
    // A reference is one word (P5b Decision D3): (funcref, i32) goes to rdi, rsi on x86-64 and to x0, x1 on
    // arm64, as in P5, and a stack argument arises only past the integer registers.
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const general = [](uint8_t number) {
        return ValueLocation { PhysicalRegister { .registerClass = RegisterClass::General,
                                                  .number = number } };
    };
    auto const types = std::to_array({ Type::Ref, Type::I32 });
    constexpr auto Rdi = uint8_t { 7 };
    constexpr auto Rsi = uint8_t { 6 };
    auto const x64 = assignArguments(
        conventionOf(Architecture::X64, OperatingSystemAbi::SystemV, Convention::WasmInternal),
        types,
        memory);
    CHECK(x64.locations == std::pmr::vector<ValueLocation> { general(Rdi), general(Rsi) });
    CHECK(x64.memoryBytes == 0);
    auto const arm64 = assignArguments(
        conventionOf(Architecture::Arm64, OperatingSystemAbi::SystemV, Convention::WasmInternal),
        types,
        memory);
    CHECK(arm64.locations == std::pmr::vector<ValueLocation> { general(0), general(1) });
    CHECK(arm64.memoryBytes == 0);
}

TEST_CASE("CallingConvention.vectorArgumentsInFloatRegisters")
{
    // A v128 is Float class (P5b Decision D4): it takes the next float argument or result register, as an f64
    // does, and past them a 16-byte stack slot at a 16-byte offset of the area, so that two words never share
    // one with a scalar.
    std::pmr::monotonic_buffer_resource memory;
    CHECK(isoline::compiler::machine::registerClassOf(Type::V128) == RegisterClass::Float);
    SECTION("FakeTarget's two registers per class, then the stack")
    {
        auto const arguments = assignArguments(
            FakeConvention,
            std::to_array({ Type::V128, Type::I32, Type::F64, Type::V128, Type::V128, Type::I64, Type::F32 }),
            memory);
        CHECK(locationsOf(arguments)
              == std::vector<ValueLocation> { f(0), g(0), f(1), stack(0), stack(16), g(1), stack(32) });
        CHECK(arguments.memoryBytes == 48);
        // A v128 after an 8-byte stack value takes the next 16-byte offset.
        auto const aligned = assignArguments(
            FakeConvention, std::to_array({ Type::F64, Type::F64, Type::F32, Type::V128 }), memory);
        CHECK(locationsOf(aligned) == std::vector<ValueLocation> { f(0), f(1), stack(0), stack(16) });
        CHECK(aligned.memoryBytes == 32);
        auto const results =
            assignResults(FakeConvention, std::to_array({ Type::V128, Type::F32, Type::V128 }), memory);
        CHECK(locationsOf(results) == std::vector<ValueLocation> { f(0), stack(0), stack(16) });
        CHECK(results.memoryBytes == 32);
    }
    SECTION("the targets' internal conventions: xmm0 and xmm1, v0 and v1")
    {
        for (auto const architecture: { Architecture::X64, Architecture::Arm64 })
        {
            auto const& row =
                conventionOf(architecture, OperatingSystemAbi::SystemV, Convention::WasmInternal);
            auto const arguments =
                assignArguments(row, std::to_array({ Type::V128, Type::I32, Type::V128 }), memory);
            REQUIRE(arguments.locations.size() == 3);
            CHECK(arguments.locations[0] == ValueLocation { row.floatArguments[0] });
            CHECK(arguments.locations[2] == ValueLocation { row.floatArguments[1] });
            CHECK(arguments.memoryBytes == 0);
            auto const results = assignResults(row, std::to_array({ Type::V128 }), memory);
            CHECK(results.locations[0] == ValueLocation { row.floatResults[0] });
        }
    }
}
