// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/arm64/Registers.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/runtime/testing/ContractViolation.hpp>

using isoline::compiler::arm64::AllocatableFloat;
using isoline::compiler::arm64::AllocatableGeneral;
using isoline::compiler::arm64::CalleeSaved;
using isoline::compiler::arm64::conventionRow;
using isoline::compiler::arm64::ConventionRows;
using isoline::compiler::arm64::FloatRegister;
using isoline::compiler::arm64::FloatRegisterTable;
using isoline::compiler::arm64::FrameRuleRow;
using isoline::compiler::arm64::GeneralRegister;
using isoline::compiler::arm64::GeneralRegisterTable;
using isoline::compiler::arm64::MaximumStubFloatArguments;
using isoline::compiler::arm64::MaximumStubIntegerArguments;
using isoline::compiler::arm64::physical;
using isoline::compiler::arm64::RegisterRole;
using isoline::compiler::arm64::RegistersPerFile;
using isoline::compiler::arm64::StackRuleRow;
using isoline::compiler::intermediate::Type;
using isoline::compiler::machine::assignArguments;
using isoline::compiler::machine::assignCall;
using isoline::compiler::machine::Convention;
using isoline::compiler::machine::ConventionRow;
using isoline::compiler::machine::PhysicalRegister;
using isoline::compiler::machine::ResultArea;
using isoline::compiler::machine::StackOffset;
using isoline::compiler::machine::ValueLocation;

namespace
{

ValueLocation at(GeneralRegister reg)
{
    return physical(reg);
}

ValueLocation at(FloatRegister reg)
{
    return physical(reg);
}

ValueLocation stack(uint32_t bytes)
{
    return StackOffset { .bytes = bytes };
}

std::vector<ValueLocation> locationsOf(isoline::compiler::machine::Assignment const& assignment)
{
    return { assignment.locations.begin(), assignment.locations.end() };
}

/// How many parameters a pointer to a host-boundary function takes: what AAPCS64 places in x0–x7.
template <typename Function>
struct ParameterCount;

template <typename Result, typename... Parameters>
struct ParameterCount<Result (*)(Parameters...) noexcept>
{
    static constexpr std::size_t Value = sizeof...(Parameters);
};

/// The integer arguments a stub of @p entry's arity takes: the execution state, the instance context and its
/// operand words.
constexpr std::size_t stubIntegerArguments(isoline::execution::StubEntry const& entry) noexcept
{
    return 2 + isoline::execution::operandCountOf(entry);
}

/// Whether every stub's integer arguments fit AAPCS64's argument registers, so that none takes the stack.
/// The host-call boundary passes no floats (HostBoundaryArgument), so none takes a float register either.
constexpr bool everyStubFitsTheArgumentRegisters() noexcept
{
    return std::ranges::all_of(isoline::execution::RuntimeStubTable, [](auto const& row) {
        return stubIntegerArguments(row.entry) <= MaximumStubIntegerArguments;
    });
}

static_assert(everyStubFitsTheArgumentRegisters(),
              "every runtime stub takes at most MaximumStubIntegerArguments integer arguments on arm64");
static_assert(ParameterCount<isoline::compiler::EntryTrampoline>::Value <= MaximumStubIntegerArguments,
              "the entry trampoline takes its arguments in x0–x7");
static_assert(sizeof(isoline::compiler::StubResult) <= 16, "a stub's result returns in x0:x1");

/// Whether every type StubEntry can hold keeps the host-call boundary's rule and fits x0–x7: each arity's
/// declared parameter and result types, not only the arities RuntimeStubTable uses today.
template <std::size_t... Index>
consteval bool everyStubTypeCrossesTheBoundary(std::index_sequence<Index...> /*indices*/) noexcept
{
    using isoline::compiler::machine::HostBoundaryFunction;
    using isoline::execution::StubEntry;
    return ((HostBoundaryFunction<std::variant_alternative_t<Index, StubEntry>>
             && ParameterCount<std::variant_alternative_t<Index, StubEntry>>::Value
                    <= MaximumStubIntegerArguments)
            && ...);
}

static_assert(everyStubTypeCrossesTheBoundary(
                  std::make_index_sequence<std::variant_size_v<isoline::execution::StubEntry>> {}),
              "every StubEntry alternative takes 32/64-bit integers and pointers in x0–x7 and returns a word "
              "aggregate");

/// Every register a convention row names: its argument and result registers, and its result-area pointer.
std::vector<PhysicalRegister> registersNamedBy(ConventionRow const& row)
{
    auto named = std::vector<PhysicalRegister> {};
    for (auto const list: { row.integerArguments, row.floatArguments, row.integerResults, row.floatResults })
        named.insert(named.end(), list.begin(), list.end());
    if (row.resultAreaPointer)
        named.push_back(*row.resultAreaPointer);
    return named;
}

/// The registers a call under @p row clobbers, as forEachCallerSaved derives them over arm64's allocatable
/// files.
std::vector<PhysicalRegister> clobbersOf(ConventionRow const& row)
{
    auto registers = std::vector<PhysicalRegister> {};
    isoline::compiler::machine::forEachCallerSaved(
        row, AllocatableGeneral, AllocatableFloat, [&](PhysicalRegister reg) { registers.push_back(reg); });
    return registers;
}

} // namespace

TEST_CASE("Arm64Registers.tableIsComplete")
{
    // One row per register, in enumerator order, each named as its number spells it.
    REQUIRE(GeneralRegisterTable.size() == RegistersPerFile);
    REQUIRE(FloatRegisterTable.size() == RegistersPerFile);
    for (auto const index: std::views::iota(std::size_t { 0 }, RegistersPerFile))
    {
        CHECK(static_cast<std::size_t>(GeneralRegisterTable[index].reg) == index);
        CHECK(static_cast<std::size_t>(FloatRegisterTable[index].reg) == index);
        CHECK(FloatRegisterTable[index].name == "v" + std::to_string(index));
        if (index < 31)
            CHECK(GeneralRegisterTable[index].name == "x" + std::to_string(index));
    }
    CHECK(GeneralRegisterTable[31].name == "sp");
    // 24 allocatable General registers: x0–x15 and x19–x26, the call-clobbered ones first; every Float
    // register, the call-clobbered ones first.
    auto expectedGeneral = std::vector<PhysicalRegister> {};
    for (auto const number: std::views::iota(uint8_t { 0 }, uint8_t { 16 }))
        expectedGeneral.push_back(physical(static_cast<GeneralRegister>(number)));
    for (auto const number: std::views::iota(uint8_t { 19 }, uint8_t { 27 }))
        expectedGeneral.push_back(physical(static_cast<GeneralRegister>(number)));
    CHECK(std::vector<PhysicalRegister>(AllocatableGeneral.begin(), AllocatableGeneral.end())
          == expectedGeneral);
    auto expectedFloat = std::vector<PhysicalRegister> {};
    for (auto const range: { std::views::iota(uint8_t { 0 }, uint8_t { 8 }),
                             std::views::iota(uint8_t { 16 }, uint8_t { 32 }),
                             std::views::iota(uint8_t { 8 }, uint8_t { 16 }) })
        for (auto const number: range)
            expectedFloat.push_back(physical(static_cast<FloatRegister>(number)));
    CHECK(std::vector<PhysicalRegister>(AllocatableFloat.begin(), AllocatableFloat.end()) == expectedFloat);
    // The pinned and reserved registers, one role each.
    auto const roleOf = [](GeneralRegister reg) {
        return GeneralRegisterTable[static_cast<std::size_t>(reg)].role;
    };
    CHECK(roleOf(GeneralRegister::X16) == RegisterRole::Scratch);
    CHECK(roleOf(GeneralRegister::X17) == RegisterRole::Scratch);
    CHECK(roleOf(GeneralRegister::X18) == RegisterRole::Reserved);
    CHECK(roleOf(GeneralRegister::X27) == RegisterRole::InstanceContext);
    CHECK(roleOf(GeneralRegister::X28) == RegisterRole::ExecutionState);
    CHECK(roleOf(GeneralRegister::FramePointer) == RegisterRole::FramePointer);
    CHECK(roleOf(GeneralRegister::LinkRegister) == RegisterRole::LinkRegister);
    CHECK(roleOf(GeneralRegister::StackPointer) == RegisterRole::StackPointer);
}

TEST_CASE("Arm64Registers.x18IsNeverAllocatable")
{
    // x18 is the platform register on every arm64 ABI (the TEB on Windows, Apple's, Linux's shadow call
    // stack): generated code never assigns, passes, returns or clobbers it, under either convention.
    auto const x18 = physical(GeneralRegister::X18);
    CHECK(GeneralRegisterTable[static_cast<std::size_t>(GeneralRegister::X18)].role
          == RegisterRole::Reserved);
    CHECK(std::ranges::find(AllocatableGeneral, x18) == AllocatableGeneral.end());
    for (auto const& row: ConventionRows)
    {
        CAPTURE(row.convention);
        auto const named = registersNamedBy(row);
        CHECK(std::ranges::find(named, x18) == named.end());
        auto const clobbered = clobbersOf(row);
        CHECK(std::ranges::find(clobbered, x18) == clobbered.end());
    }
}

TEST_CASE("Arm64Registers.pinnedRegistersAreCalleeSaved")
{
    // AAPCS64 preserves x19–x28 and the frame pointer, and the low 64 bits of v8–v15: so a stub or a host
    // call keeps the pinned x27 (InstanceContext*) and x28 (ExecutionState*). The internal convention
    // preserves the same, so that a callee keeps its caller's context too.
    auto expected = isoline::compiler::machine::RegisterSet {};
    for (auto const number: std::views::iota(uint8_t { 19 }, uint8_t { 30 }))
        expected = expected.with(physical(static_cast<GeneralRegister>(number)));
    for (auto const number: std::views::iota(uint8_t { 8 }, uint8_t { 16 }))
        expected = expected.with(physical(static_cast<FloatRegister>(number)));
    for (auto const convention: { Convention::WasmInternal, Convention::Aapcs64 })
    {
        CAPTURE(convention);
        auto const& row = conventionRow(convention);
        CHECK(row.convention == convention);
        CHECK(row.calleeSaved.contains(physical(GeneralRegister::X27)));
        CHECK(row.calleeSaved.contains(physical(GeneralRegister::X28)));
        CHECK(row.calleeSaved == expected);
    }
    // The link register is the one register of the frame record a call does not preserve: bl writes it.
    CHECK(GeneralRegisterTable[static_cast<std::size_t>(GeneralRegister::FramePointer)].calleeSaved
          == CalleeSaved::Yes);
    CHECK(GeneralRegisterTable[static_cast<std::size_t>(GeneralRegister::LinkRegister)].calleeSaved
          == CalleeSaved::No);
    // What a call clobbers: x0–x15 and v0–v7, v16–v31, derived from the row over the allocatable files.
    auto clobbered =
        std::vector<PhysicalRegister>(AllocatableGeneral.begin(), AllocatableGeneral.begin() + 16);
    clobbered.insert(clobbered.end(), AllocatableFloat.begin(), AllocatableFloat.begin() + 24);
    CHECK(clobbersOf(conventionRow(Convention::Aapcs64)) == clobbered);
}

TEST_CASE("Arm64Registers.pollClobbersNothing")
{
    // A poll's fast path needs x16 and x17 alone, which are never allocated, and its slow path keeps every
    // allocatable register the host call clobbers: the Safepoint convention preserves them all, with the
    // pinned registers and the frame pointer, and passes nothing.
    auto const& row = conventionRow(Convention::Safepoint);
    CHECK(row.convention == Convention::Safepoint);
    CHECK(clobbersOf(row).empty());
    CHECK(registersNamedBy(row).empty());
    for (auto const reg: { GeneralRegister::X27, GeneralRegister::X28, GeneralRegister::FramePointer })
        CHECK(row.calleeSaved.contains(physical(reg)));
    for (auto const reg: { GeneralRegister::X16, GeneralRegister::X17, GeneralRegister::X18 })
        CHECK_FALSE(row.calleeSaved.contains(physical(reg)));
}

TEST_CASE("Arm64Registers.derivationsAtRunTime")
{
    // The derivations the tables' constants are built with, at run time, on a copy of the tables: they agree
    // with the constants, and follow a changed row (x18 made allocatable lands among the call-clobbered
    // ones).
    namespace detail = isoline::compiler::arm64::detail;
    auto general = GeneralRegisterTable;
    auto const floats = FloatRegisterTable;
    CHECK(detail::allocatableCount(general) == AllocatableGeneral.size());
    CHECK(detail::allocatableCount(floats) == AllocatableFloat.size());
    CHECK(detail::allocationOrderOf<AllocatableGeneral.size()>(general) == AllocatableGeneral);
    CHECK(detail::allocationOrderOf<AllocatableFloat.size()>(floats) == AllocatableFloat);
    CHECK(detail::withCalleeSaved(detail::withCalleeSaved({}, general), floats)
          == isoline::compiler::arm64::Aapcs64CalleeSaved);
    general[static_cast<std::size_t>(GeneralRegister::X18)].role = RegisterRole::Allocatable;
    REQUIRE(detail::allocatableCount(general) == AllocatableGeneral.size() + 1);
    auto const changed = detail::allocationOrderOf<AllocatableGeneral.size() + 1>(general);
    CHECK(changed[16] == physical(GeneralRegister::X18));
    general[static_cast<std::size_t>(GeneralRegister::X18)].calleeSaved = CalleeSaved::Yes;
    CHECK(detail::withCalleeSaved({}, general).contains(physical(GeneralRegister::X18)));
    // The pinned and scratch registers, by their roles' rows.
    using isoline::compiler::arm64::registerWithRole;
    CHECK(registerWithRole(RegisterRole::ExecutionState) == GeneralRegister::X28);
    CHECK(registerWithRole(RegisterRole::InstanceContext) == GeneralRegister::X27);
    CHECK(registerWithRole(RegisterRole::Scratch) == GeneralRegister::X16);
}

TEST_CASE("Arm64Conventions.assignsInOrder")
{
    std::pmr::monotonic_buffer_resource memory;
    using enum GeneralRegister;
    // Each class counts on its own: x0, v0, x1, …, x7; past eight, the stack in 8-byte slots, its area
    // rounded to 16 bytes.
    auto types = std::vector<Type> { Type::I32, Type::F64, Type::Ref };
    types.insert(types.end(), 8, Type::I64);
    auto const internal = assignArguments(conventionRow(Convention::WasmInternal), types, memory);
    CHECK(locationsOf(internal)
          == std::vector<ValueLocation> { at(X0),
                                          at(FloatRegister::V0),
                                          at(X1),
                                          at(X2),
                                          at(X3),
                                          at(X4),
                                          at(X5),
                                          at(X6),
                                          at(X7),
                                          stack(0),
                                          stack(8) });
    CHECK(internal.memoryBytes == 16);

    // Two results in x0 and x1 (and v0, v1); more go to the caller's area, whose pointer is in x8, without
    // shifting the arguments.
    auto const twoResults = assignCall(conventionRow(Convention::WasmInternal),
                                       {},
                                       std::to_array({ Type::I64, Type::F32, Type::I32 }),
                                       memory);
    CHECK(locationsOf(twoResults.results)
          == std::vector<ValueLocation> { at(X0), at(FloatRegister::V0), at(X1) });
    CHECK(twoResults.results.area == ResultArea::None);
    auto const threeResults = assignCall(conventionRow(Convention::WasmInternal),
                                         std::to_array({ Type::I64 }),
                                         std::to_array({ Type::I64, Type::I32, Type::Ref }),
                                         memory);
    CHECK(locationsOf(threeResults.results) == std::vector<ValueLocation> { at(X0), at(X1), stack(0) });
    CHECK(threeResults.results.area == ResultArea::CallerArea);
    REQUIRE(threeResults.resultPointer.has_value());
    CHECK(*threeResults.resultPointer == at(X8));
    CHECK(locationsOf(threeResults.arguments) == std::vector<ValueLocation> { at(X0) });

    // The host convention returns a stub's two words in x0:x1; a larger aggregate through x8, not given back.
    auto const stubResult =
        assignCall(conventionRow(Convention::Aapcs64), {}, std::to_array({ Type::I64, Type::I64 }), memory);
    CHECK(locationsOf(stubResult.results) == std::vector<ValueLocation> { at(X0), at(X1) });
    CHECK(stubResult.results.area == ResultArea::None);
    auto const wide = assignCall(conventionRow(Convention::Aapcs64),
                                 std::to_array({ Type::Pointer }),
                                 std::to_array({ Type::I64, Type::I64, Type::I64 }),
                                 memory);
    CHECK(wide.results.area == ResultArea::HiddenPointer);
    REQUIRE(wide.resultPointer.has_value());
    CHECK(*wide.resultPointer == at(X8));
    CHECK_FALSE(wide.returnedPointer.has_value());
    CHECK(locationsOf(wide.arguments) == std::vector<ValueLocation> { at(X0) });
}

TEST_CASE("Arm64Conventions.noStubTakesStackOrNarrowArguments")
{
    // Every stub's arguments fit x0–x7 (the static_asserts above, again at run time), every parameter and
    // result is a 32/64-bit integer or a pointer, and a stub's StubResult returns in x0:x1.
    using isoline::compiler::machine::HostBoundaryFunction;
    CHECK(MaximumStubIntegerArguments == conventionRow(Convention::Aapcs64).integerArguments.size());
    CHECK(MaximumStubFloatArguments == conventionRow(Convention::Aapcs64).floatArguments.size());
    CHECK(everyStubFitsTheArgumentRegisters());
    for (auto const& row: isoline::execution::RuntimeStubTable)
    {
        CAPTURE(row.name);
        CHECK(stubIntegerArguments(row.entry) <= MaximumStubIntegerArguments);
        CHECK(std::visit([](auto function) { return HostBoundaryFunction<decltype(function)>; }, row.entry));
    }
    STATIC_CHECK(HostBoundaryFunction<isoline::compiler::EntryTrampoline>);
    std::pmr::monotonic_buffer_resource memory;
    auto const aapcs64 = conventionRow(Convention::Aapcs64);
    CHECK(sizeof(isoline::compiler::StubResult) <= aapcs64.aggregateRegisterBytes);
    // The widest stub, placed by the row: every argument in a register, no stack area.
    auto const widest =
        assignArguments(aapcs64, std::vector<Type>(MaximumStubIntegerArguments, Type::I64), memory);
    CHECK(widest.memoryBytes == 0);
}

TEST_CASE("Arm64Registers.frameAndStackRules")
{
    // P6 Decision "Frame rule {32, 256}"; the frame record x29/x30 is the frame-pointer row, below the
    // saved registers, and a bl pushes nothing.
    CHECK(FrameRuleRow
          == isoline::compiler::machine::FrameRule { .bytesPerStackValue = 32,
                                                     .bytesPerWideStackValue = 64,
                                                     .frameOverhead = 256,
                                                     .largestFrameBytes = 268'435'440 });
    CHECK(StackRuleRow
          == isoline::compiler::machine::StackRule { .alignment = 16,
                                                     .returnAddressBytes = 0,
                                                     .savedRegisterBytes = { 8, 8 },
                                                     .framePointerBytes = 16,
                                                     .saveAreaAlignment = 16 });
    // An odd number of saved words is padded to 16: the prologue's one stp pre-index keeps sp aligned.
    auto const three = isoline::compiler::machine::RegisterSet {}
                           .with(physical(GeneralRegister::X19))
                           .with(physical(GeneralRegister::X20))
                           .with(physical(FloatRegister::V8));
    CHECK(StackRuleRow.savedBytes(three) == 32);
    CHECK(StackRuleRow.savedBytes(three.with(physical(FloatRegister::V9))) == 32);
    CHECK(StackRuleRow.savedBytes({}) == 0);
    for (auto const& row: ConventionRows)
        CHECK(row.stackAlignment == StackRuleRow.alignment);
}

TEST_CASE("Contract.Arm64Conventions.conventionRowOfAnotherArchitecture", "[.contract]")
{
    // x86-64's conventions have no arm64 row: conventionRow() refuses them rather than hand out another one.
    isoline::runtime::testing::endAtContractViolation();
    std::ignore = conventionRow(Convention::SystemV);
    FAIL("SURVIVED: arm64's row of SystemV");
}

TEST_CASE("Arm64Registers.contextReloadRowLeavesX27ToTheCaller")
{
    // P5b Decision D7: what Tasks 6 and 7 lower. A module that reloads its context after every call is to be
    // called under WasmInternal's row but for x27, which its functions keep in their context slot instead;
    // every other module under P5's.
    using isoline::compiler::arm64::internalConventionRow;
    using isoline::compiler::machine::ContextReload;
    // Each row looked up at run time, as the selectors will with their module's ContextReload once Tasks 6
    // and 7 lower it: no target calls under the context-reload row yet.
    auto rows = std::vector<isoline::compiler::machine::ConventionRow const*> {};
    for (auto const reload: { ContextReload::None, ContextReload::AfterEveryCall })
        rows.push_back(&internalConventionRow(reload));
    auto const& plain = *rows[0];
    auto const& reloading = *rows[1];
    CHECK(&plain == &conventionRow(Convention::WasmInternal));
    CHECK(plain.calleeSaved.contains(physical(GeneralRegister::X27)));
    CHECK_FALSE(reloading.calleeSaved.contains(physical(GeneralRegister::X27)));
    CHECK(reloading.calleeSaved.with(physical(GeneralRegister::X27)) == plain.calleeSaved);
    CHECK(plain.calleeSaved.without(physical(GeneralRegister::X27)) == reloading.calleeSaved);
    CHECK(reloading.calleeSaved.contains(physical(GeneralRegister::X28)));
    CHECK(std::ranges::equal(reloading.integerArguments, plain.integerArguments));
    CHECK(reloading.stackArgumentCleanup == plain.stackArgumentCleanup);
}
