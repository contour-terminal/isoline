// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileLimits.hpp>
#include <isoline/compiler/Compiler.hpp>
#include <isoline/compiler/FrameDescription.hpp>
#include <isoline/compiler/arm64/ExpansionRows.hpp>
#include <isoline/compiler/arm64/Instructions.hpp>
#include <isoline/compiler/arm64/Target.hpp>
#include <isoline/compiler/machine/CodeBuffer.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/Contracts.hpp>
#include <isoline/compiler/machine/ExpansionSteps.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>
#include <isoline/compiler/machine/VectorConstantPool.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/registerallocation/LinearScan.hpp>
#include <isoline/compiler/testing/AllocationArena.hpp>
#include <isoline/compiler/translation/TailCalls.hpp>
#include <isoline/compiler/translation/Translator.hpp>
#include <isoline/compiler/x86_64/ExpansionRows.hpp>
#include <isoline/compiler/x86_64/Instructions.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/execution/testing/CompileOne.hpp>
#include <isoline/runtime/MemoryLayoutTable.hpp>

namespace
{
namespace machine = isoline::compiler::machine;
namespace x64 = isoline::compiler::x86_64;
namespace arm64 = isoline::compiler::arm64;
using isoline::compiler::CompileConfig;
using machine::ContractRecord;

// Contracts.everyPseudoHasAContract: one row per Pseudo of each target, in its order, each well formed.
static_assert(machine::namesEveryEnumeratorInOrder(x64::PseudoContractNames, x64::PseudoCount));
static_assert(machine::namesEveryEnumeratorInOrder(arm64::PseudoContractNames, arm64::PseudoCount));
static_assert(x64::PseudoContractTable.size() == x64::PseudoCount);
static_assert(arm64::PseudoContractTable.size() == arm64::PseudoCount);

/// How many ContractRecords there are.
constexpr auto RecordCount = std::size_t { std::to_underlying(machine::LastContractRecord) + 1U };

/// A module whose functions make every record a pseudo-instruction's expansion makes, but a fault site's:
/// calls direct and through a row, a loop's poll, a throw caught, GC allocations and bulk array operations,
/// tail calls (of stack arguments more than the caller's, whose frame link moves), and memory.copy and
/// memory.fill.
constexpr auto RecordsModule = std::string_view { R"((module
  (type $s (struct (field i32)))
  (type $a (array (mut i32)))
  (type $f (func (param i32) (result i32)))
  (tag $e (param i32))
  (table 1 funcref)
  (memory 1)
  (func $callee (param i32) (result i32) (local.get 0))
  (func (param i32) (result i32)
    (block $caught (result i32)
      (try_table (result i32) (catch $e $caught)
        (drop (call $callee (local.get 0)))
        (drop (call_indirect (type $f) (local.get 0) (i32.const 0)))
        (loop $again (br_if $again (i32.eqz (local.get 0))))
        (throw $e (local.get 0)))))
  (func (param i32) (result i32) (local $r (ref null $a))
    (drop (struct.new $s (local.get 0)))
    (local.set $r (array.new_default $a (i32.const 4)))
    (array.fill $a (local.get $r) (i32.const 0) (i32.const 1) (i32.const 2))
    (array.copy $a $a (local.get $r) (i32.const 0) (local.get $r) (i32.const 1) (i32.const 2))
    (i32.const 0))
  (func (param i32) (result i32) (return_call $callee (local.get 0)))
  (func (param i32) (result i32) (return_call_indirect (type $f) (local.get 0) (i32.const 0)))
  (func (param i32)
    (memory.copy (local.get 0) (i32.const 0) (i32.const 4))
    (memory.fill (local.get 0) (i32.const 0) (i32.const 4)))
  (type $w (func (param i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64 i64) (result i64)))
  (func $wide (type $w) (local.get 0))
  (func (param i64) (result i64)
    (return_call $wide (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)))
  (func (param i64 (ref $w)) (result i64)
    (return_call_ref $w (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0)
      (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 0) (local.get 1)))
))" };

/// A module of guard-page code whose functions' accesses of memory are atomic read-modify-writes, which each
/// target expands from a pseudo-instruction where its CPU has no single instruction for them (x86-64's and
/// whose result is read, arm64's without FEAT_LSE): the fault sites past those of the encoding rows are its.
constexpr auto FaultSiteModule = std::string_view { R"((module (memory 1 1 shared)
  (func (param i32 i32) (result i32) (i32.atomic.rmw.and (local.get 0) (local.get 1)))
  (func (param i32 i32) (result i32) (i32.atomic.rmw.cmpxchg (local.get 0) (local.get 1) (i32.const 0)))
))" };

/// Wasmtime's layout, which guard-page code may rely on.
constexpr auto GuardLayout = isoline::runtime::MemoryLayout { .reservationBytes = uint64_t { 4 } << 30,
                                                              .guardBytes = uint64_t { 32 } << 20 };

/// What one target's encodings were seen to record, per pseudo-instruction: which record kinds each made, and
/// which pseudo-instructions the encodings had at all.
struct Observations
{
    std::vector<std::array<bool, RecordCount>> made; ///< Per pseudo, per ContractRecord.
    std::vector<bool> seen;                          ///< Per pseudo: whether an encoded function had one.
};

/// One target's pieces the observation reads: its pseudo-instructions by opcode, and the Entry one.
struct TargetPieces
{
    std::size_t pseudoCount = 0; ///< How many pseudo-instructions it has.
    std::optional<std::size_t> (*pseudoOf)(uint16_t opcode) = nullptr; ///< An opcode's pseudo, by index.
    std::size_t entry = 0;                                             ///< Its Entry pseudo's index.
    std::array<std::size_t, 2> tailCalls {};                           ///< Its tail call pseudos' indices.
    /// How many frames each function has but the link-only range its tail calls move their frame links in
    /// (x86-64's, #541's L5), whose records their expansion makes; none where they make none of their own.
    std::optional<std::size_t> ownFrames {};
};

/// Records into @p observed what @p target records encoding each function of @p wat under @p config.
void observe(Observations& observed,
             machine::ITarget const& target,
             TargetPieces const& pieces,
             std::string_view wat,
             CompileConfig const& config)
{
    auto const module = isoline::execution::testing::moduleOf(wat);
    auto memory = std::pmr::monotonic_buffer_resource {};
    auto const index = isoline::compiler::translation::ModuleIndex { module->module(), memory };
    auto const minimums = isoline::compiler::optimization::memoryMinimumBytesOf(*module, memory);
    auto const pageSizes = isoline::compiler::optimization::memoryPageSizeLog2sOf(*module, memory);
    auto const cancellation = isoline::compiler::CompileCancellation {};
    auto const interruption = isoline::compiler::CancellationInterruption { cancellation };
    auto const functions = static_cast<uint32_t>(module->module().code.size());
    // The module's context reload, as the Compiler decides it (P5b Decision D7).
    auto const reload = isoline::compiler::translation::contextReloadOf(*module);
    auto const onReturn = reload == machine::ContextReload::AfterEveryCall
                              ? isoline::compiler::translation::contextOnReturnOf(*module)
                              : std::vector<machine::ContextOnReturn> {};
    for (auto const codeIndex: std::views::iota(uint32_t { 0 }, functions))
    {
        INFO("function " << codeIndex);
        auto const input = isoline::compiler::FunctionInput {
            .module = *module,
            .index = index,
            .config = config,
            .target = target,
            .cancellation = cancellation,
            .memoryMinimumBytes = minimums,
            .memoryPageSizeLog2s = pageSizes,
            .verification = isoline::compiler::optimization::Verification::AtEnd,
            .importedFunctions = 0,
            .codeIndex = codeIndex,
            .contextReload = reload,
            .contextOnReturn = onReturn,
        };
        auto selected = isoline::compiler::selectFunction(input, memory);
        REQUIRE(selected.has_value());
        auto& function = selected->function;
        auto allocationArena = isoline::compiler::testing::AllocationArena { memory };
        auto const allocator = isoline::compiler::registerallocation::LinearScanAllocator {
            isoline::compiler::CompileLimits {}
        };
        auto const frame = allocator.allocate(
            function, target, module->frameCost(codeIndex), interruption, *allocationArena);
        REQUIRE(frame.has_value());
        auto buffer = machine::CodeBuffer { memory };
        auto labels = std::vector<machine::CodeLabel> {};
        for ([[maybe_unused]] auto const label: std::views::iota(uint32_t { 0 }, functions))
            labels.push_back(buffer.createLabel());
        auto constants = machine::VectorConstantPool { buffer, memory };
        auto const moduleLabels = machine::ModuleLabels { .functions = labels,
                                                          .trapExit = buffer.createLabel(),
                                                          .contextOnReturn = onReturn,
                                                          .vectorConstants = &constants };
        REQUIRE(target.encode(function, *frame, moduleLabels, buffer, interruption).has_value());
        auto const pseudoAt = [&](uint32_t instruction) {
            return pieces.pseudoOf(function.instruction(instruction).opcode);
        };
        auto const mark = [&](uint32_t instruction, ContractRecord record) {
            auto const pseudo = pseudoAt(instruction);
            REQUIRE(pseudo.has_value()); // only a pseudo-instruction's expansion makes these records
            observed.made[*pseudo][std::to_underlying(record)] = true;
        };
        // The guard-page accesses of the encoding rows, each one fault site, and the pseudo-instructions that
        // have one, whose expansion makes the rest.
        auto rowAccesses = std::size_t { 0 };
        auto accessingPseudos = std::vector<uint32_t> {};
        for (auto const instruction: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            auto const pseudo = pseudoAt(instruction);
            auto const accesses =
                std::ranges::count_if(function.operands(instruction), [](auto const& operand) {
                    auto const* address = std::get_if<machine::MemoryOperand>(&operand);
                    return address != nullptr && address->faultMode == isoline::compiler::FaultMode::MayFault;
                });
            if (pseudo)
                observed.seen[*pseudo] = true;
            if (pseudo && accesses > 0)
                accessingPseudos.push_back(instruction);
            else if (!pseudo)
                rowAccesses += static_cast<std::size_t>(accesses);
        }
        for (auto const& returnAddress: buffer.returnAddresses())
            mark(returnAddress.instruction, ContractRecord::ReturnAddress);
        for (auto const& pad: buffer.landingPads())
            mark(pad.instruction, ContractRecord::ExceptionSite);
        for (auto const& safepoint: function.safepoints())
            mark(safepoint.instruction, ContractRecord::Safepoint);
        // A tail call's branch lies in a range that says the frame is gone, the only one without a record.
        if (std::ranges::contains(buffer.frames(), 0U, &isoline::compiler::FrameDescription::recordCount))
            for (auto const instruction: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                if (auto const pseudo = pseudoAt(instruction);
                    pseudo && std::ranges::contains(pieces.tailCalls, *pseudo))
                    mark(instruction, ContractRecord::UnwindStep);
        // A tail call's frame link's move lies in a link-only range past the function's own frames, which the
        // first of the function records.
        if (pieces.ownFrames && buffer.frames().size() > *pieces.ownFrames)
            for (auto const instruction: std::views::iota(uint32_t { 0 }, function.instructionCount()))
                if (auto const pseudo = pseudoAt(instruction);
                    pseudo && std::ranges::contains(pieces.tailCalls, *pseudo))
                    mark(instruction, ContractRecord::UnwindStep);
        // The prologue, Entry's expansion, describes the frame; the encoding rows make no unwind record.
        if (!buffer.unwindRecords().empty())
            observed.made[pieces.entry][std::to_underlying(ContractRecord::UnwindStep)] = true;
        // Fault sites past the encoding rows' are the one accessing pseudo-instruction's.
        if (buffer.faultSites().size() > rowAccesses && accessingPseudos.size() == 1)
            mark(accessingPseudos.front(), ContractRecord::FaultSite);
    }
}

/// Holds @p contracts to what @p target's encodings of the record modules made: every record a pseudo's
/// expansion made, its contract names; every record a contract names, its pseudo's expansion made.
template <std::size_t N>
void checkRecords(machine::ITarget const& target,
                  TargetPieces const& pieces,
                  std::array<machine::PseudoContract, N> const& contracts,
                  std::span<std::string_view const> names,
                  CompileConfig config)
{
    auto observed = Observations { .made = std::vector<std::array<bool, RecordCount>>(pieces.pseudoCount),
                                   .seen = std::vector<bool>(pieces.pseudoCount, false) };
    observe(observed, target, pieces, RecordsModule, config);
    config.boundsMode = isoline::compiler::BoundsMode::GuardPages;
    config.layout = GuardLayout;
    observe(observed, target, pieces, FaultSiteModule, config);
    for (auto const pseudo: std::views::iota(std::size_t { 0 }, pieces.pseudoCount))
        for (auto const record: std::views::iota(std::size_t { 0 }, RecordCount))
        {
            INFO(names[pseudo] << ", record " << record);
            auto const named = contracts[pseudo].records.contains(static_cast<ContractRecord>(record));
            if (observed.made[pseudo][record])
                CHECK(named);
            else if (named)
            {
                CHECK(observed.seen[pseudo]); // the modules cover every pseudo whose contract names a record
                CHECK_FALSE(named);
            }
        }
}

/// x86-64's pseudo of @p opcode, by index.
std::optional<std::size_t> x64PseudoOf(uint16_t opcode)
{
    return x64::pseudoOf(opcode).transform(
        [](x64::Pseudo pseudo) { return std::size_t { std::to_underlying(pseudo) }; });
}

/// arm64's pseudo of @p opcode, by index.
std::optional<std::size_t> arm64PseudoOf(uint16_t opcode)
{
    return arm64::pseudoOf(opcode).transform(
        [](arm64::Pseudo pseudo) { return std::size_t { std::to_underlying(pseudo) }; });
}
} // namespace

TEST_CASE("Contracts.everyPseudoHasAContract")
{
    // Each target's PseudoContracts.def has one row per Pseudo, in its order, each well formed
    // (static_asserts above and in Instructions.hpp); every contract that names clobbers has its clobber
    // position.
    for (auto const& contract: x64::PseudoContractTable)
        CHECK(machine::isWellFormed(contract));
    for (auto const& contract: arm64::PseudoContractTable)
        CHECK(machine::isWellFormed(contract));
    STATIC_CHECK(x64::PseudoContractNames[std::to_underlying(x64::Pseudo::LoadVectorConstant)]
                 == x64::Pseudo::LoadVectorConstant);
    STATIC_CHECK(arm64::PseudoContractNames[std::to_underlying(arm64::Pseudo::ThrowExit)]
                 == arm64::Pseudo::ThrowExit);
}

TEST_CASE("Contracts.recordsMatchTheEmitter")
{
    // Each record kind a contract names is one its pseudo-instruction's expansion makes, and its expansion
    // makes none its contract does not name: return addresses and landing pads, which the encoders record by
    // the instruction they expand; safepoints, which selection records by their instruction; the unwind steps
    // of the prologue, Entry's; and the fault sites of a function whose only guest accesses a pseudo makes.
    auto x64Names = std::vector<std::string_view> {};
    for (auto const index: std::views::iota(std::size_t { 0 }, x64::PseudoCount))
        x64Names.push_back(x64::nameOf(static_cast<x64::Pseudo>(index)));
    auto arm64Names = std::vector<std::string_view> {};
    for (auto const& row: arm64::PseudoTable)
        arm64Names.push_back(row.name);
    {
        INFO("x86-64");
        auto const config = isoline::execution::testing::configFor(
            machine::Architecture::X64, isoline::runtime::ExecutionMode::Production, {});
        auto const target = x64::X64Target::create(config.target);
        REQUIRE(target.has_value());
        checkRecords(*target,
                     TargetPieces { .pseudoCount = x64::PseudoCount,
                                    .pseudoOf = &x64PseudoOf,
                                    .entry = std::to_underlying(x64::Pseudo::Entry),
                                    .tailCalls = { std::to_underlying(x64::Pseudo::TailCallDirect),
                                                   std::to_underlying(x64::Pseudo::TailCallDispatched) },
                                    .ownFrames = 2 },
                     x64::PseudoContractTable,
                     x64Names,
                     config);
    }
    {
        INFO("arm64");
        auto const config = isoline::execution::testing::configFor(
            machine::Architecture::Arm64, isoline::runtime::ExecutionMode::Production, {});
        auto const target = arm64::Arm64Target::create(config.target);
        REQUIRE(target.has_value());
        checkRecords(*target,
                     TargetPieces { .pseudoCount = arm64::PseudoCount,
                                    .pseudoOf = &arm64PseudoOf,
                                    .entry = std::to_underlying(arm64::Pseudo::Entry),
                                    .tailCalls = { std::to_underlying(arm64::Pseudo::TailCallDirect),
                                                   std::to_underlying(arm64::Pseudo::TailCallDispatched) } },
                     arm64::PseudoContractTable,
                     arm64Names,
                     config);
    }
}

namespace
{
/// The contract record a step's record is (a frame's description an unwind step, as recordFrame() opens it).
constexpr ContractRecord contractRecordOf(machine::ExpansionRecord record) noexcept
{
    switch (record)
    {
        case machine::ExpansionRecord::ReturnAddress: return ContractRecord::ReturnAddress;
        case machine::ExpansionRecord::FaultSite: return ContractRecord::FaultSite;
        case machine::ExpansionRecord::Safepoint: return ContractRecord::Safepoint;
        case machine::ExpansionRecord::ExceptionSite: return ContractRecord::ExceptionSite;
        case machine::ExpansionRecord::UnwindStep:
        case machine::ExpansionRecord::FrameRecord: return ContractRecord::UnwindStep;
    }
    return ContractRecord::UnwindStep;
}

/// Whether every record a step of each row of @p rows makes, its pseudo's contract of @p contracts names.
template <typename Rows, typename Contracts>
constexpr bool stepRecordsAreNamed(Rows const& rows, Contracts const& contracts)
{
    return std::ranges::all_of(rows, [&](auto const& row) {
        return std::ranges::all_of(row.used(), [&](machine::ExpansionStep const& step) {
            return step.kind != machine::ExpansionStepKind::Record
                   || contracts[std::to_underlying(row.pseudo)].records.contains(
                       contractRecordOf(static_cast<machine::ExpansionRecord>(step.form)));
        });
    });
}
} // namespace

TEST_CASE("Contracts.stepRecordsAreContractRecords")
{
    // Where an expansion is steps, the records it makes are its Record steps: each one its pseudo's contract
    // names (the encoders' records, Contracts.recordsMatchTheEmitter, hold the rest).
    STATIC_CHECK(stepRecordsAreNamed(x64::ExpansionRowTable, x64::PseudoContractTable));
    STATIC_CHECK(stepRecordsAreNamed(arm64::ExpansionRowTable, arm64::PseudoContractTable));
    // A row whose step makes a record its contract does not name is caught.
    constexpr auto Unnamed = std::to_array({ x64::ExpansionRow {
        .pseudo = x64::Pseudo::TrapIfSubject,
        .steps = { machine::expansion::record(machine::ExpansionRecord::ReturnAddress) },
        .count = 1 } });
    STATIC_CHECK_FALSE(stepRecordsAreNamed(Unnamed, x64::PseudoContractTable));
}

TEST_CASE("Contracts.constraintsOfDeriveEachEntry")
{
    // A run of a convention's registers derives one fixed operand per register, in order (General, then
    // Float); a host run takes the host convention constraintsOf() is given; a contract names clobbers
    // exactly where it has its clobber position.
    using namespace machine::contract;
    using enum machine::OperandRole;
    auto const host = x64::SystemVConvention;
    // Constants, for MSVC 19.44: it takes an immediate function's call in an aggregate's initializer in a
    // constant initializer or an immediate function only.
    constexpr auto Contract = machine::PseudoContract {
        .operands = { notRead(),
                      arguments(machine::HostConvention, machine::RegisterFiles::Integer),
                      clobber(),
                      results(conventionOf(x64::WasmInternalConvention),
                              machine::RegisterFiles::IntegerThenFloat) },
        .clobbers = clobbersOf(machine::HostConvention)
    };
    CHECK(machine::isWellFormed(Contract));
    auto const derived = machine::constraintsOf(Contract, host);
    auto const internal = x64::WasmInternalConvention;
    REQUIRE(derived.count
            == 1 + host.integerArguments.size() + 1 + internal.integerResults.size()
                   + internal.floatResults.size());
    CHECK(derived.rows[1].fixed == host.integerArguments[0].number);
    CHECK(derived.rows[1].role == Use);
    auto const clobberAt = 1 + host.integerArguments.size();
    CHECK(derived.rows[clobberAt].role == Clobber);
    CHECK(derived.rows[clobberAt + 1].fixed == internal.integerResults[0].number);
    CHECK(derived.rows[clobberAt + 1].role == Def);
    CHECK(derived.rows[derived.count - 1].registerClass == machine::RegisterClass::Float);
    auto const windows = machine::constraintsOf(Contract, x64::Windows64Convention);
    CHECK(windows.rows[1].fixed == x64::Windows64Convention.integerArguments[0].number);
    // Without its clobber position, or with a stub operand past a run, it is no contract.
    constexpr auto WithoutClobber =
        machine::PseudoContract { .operands = { notRead() },
                                  .clobbers = clobbersOf(machine::HostConvention) };
    CHECK_FALSE(machine::isWellFormed(WithoutClobber));
    constexpr auto StubPastARun = machine::PseudoContract {
        .operands = { arguments(machine::HostConvention, machine::RegisterFiles::Integer), notRead() },
        .stubs = stubOperand(1)
    };
    CHECK_FALSE(machine::isWellFormed(StubPastARun));
    CHECK(
        calls({ isoline::compiler::RuntimeStub::PollSlow }).calls(isoline::compiler::RuntimeStub::PollSlow));
    CHECK_FALSE(noStubs().calls(isoline::compiler::RuntimeStub::PollSlow));
    CHECK(machine::ContractRecords { ContractRecord::Safepoint }.contains(ContractRecord::Safepoint));
    CHECK(machine::ContractRecords {}.empty());
}

TEST_CASE("Contracts.anOperandListKeepsItsEntriesInOrder")
{
    // The tables' lists are constants. This one is made at run time, for the coverage report too: it counts a
    // constructor that only constants use as uncovered, even a consteval one.
    using namespace machine::contract;
    using enum machine::OperandRole;
    for (auto const role: { Use, Def })
    {
        auto const operands = machine::ContractOperands { general(role), lowFloat(role) };
        REQUIRE(operands.view().size() == 2);
        CHECK(operands.view()[0].constraint == general(role).constraint);
        CHECK(operands.view()[1].constraint == lowFloat(role).constraint);
    }
}

TEST_CASE("Contracts.namesAreEveryEnumeratorInOrder")
{
    // A table of names is one row per enumerator, each at its index: a row swapped, or one missing, is not.
    auto names = arm64::PseudoContractNames;
    CHECK(machine::namesEveryEnumeratorInOrder(names, arm64::PseudoCount));
    CHECK_FALSE(machine::namesEveryEnumeratorInOrder(names, arm64::PseudoCount + 1));
    std::swap(names[0], names[1]);
    CHECK_FALSE(machine::namesEveryEnumeratorInOrder(names, arm64::PseudoCount));
}
