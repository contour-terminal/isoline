// SPDX-License-Identifier: Apache-2.0
#pragma once

// What a pseudo-instruction does, stated once as data (#541's E18): a contract per pseudo, a row of the
// target's PseudoContracts.def. It names the operands the pseudo reads and writes, by position, the registers
// it clobbers, the runtime stubs it calls, how it traps, what it does with the step countdown and the stack,
// and the records its expansion makes. The register allocator's and the machine verifier's operand
// constraints are derived from it (constraintsOf()), per host convention, at build time: a pseudo's
// constraints are no table of their own.
//
// An operand list is a sequence of ContractOperands: a single operand's constraint, or a run a convention
// spells (its argument registers, its result area's pointer, its result registers), or a call's clobber
// position. A run names its convention as a ConventionRef: a target's own row (its internal convention, its
// polls'), or the host convention, which constraintsOf() is given, so that one contract serves every OS ABI.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/Registers.hpp>

/// The entries of a parenthesized list, a PseudoContracts.def row's operands or records: (a, b) is a, b.
#define ISOLINE_CONTRACT_LIST(...) __VA_ARGS__

namespace isoline::compiler::machine
{

/// A record a pseudo-instruction's expansion makes in the code's metadata.
enum class ContractRecord : uint8_t
{
    FaultSite, ///< A guard-page fault site of a memory access (CodeBuffer::recordFaultSite()).
    Safepoint, ///< A safepoint of the machine function (MachineFunction::safepoints()): a stack map's key.
    ExceptionSite, ///< An exception site: the landing pads of its exception edges (recordLandingPad()).
    ReturnAddress, ///< A call's return address (CodeBuffer::recordReturnAddress()).
    UnwindStep,    ///< A step of the frame's unwind description (recordFrame(), recordUnwind()).
};

/// The last ContractRecord enumerator.
inline constexpr auto LastContractRecord = ContractRecord::UnwindStep;

/// A set of ContractRecords.
class ContractRecords
{
  public:
    /// The empty set.
    constexpr ContractRecords() noexcept = default;

    /// The set of @p records.
    constexpr ContractRecords(std::initializer_list<ContractRecord> records) noexcept
    {
        for (auto const record: records)
            _bits = static_cast<uint8_t>(_bits | bitOf(record));
    }

    /// @return Whether it holds @p record.
    [[nodiscard]] constexpr bool contains(ContractRecord record) const noexcept
    {
        return (_bits & bitOf(record)) != 0;
    }

    /// @return Whether it holds none.
    [[nodiscard]] constexpr bool empty() const noexcept { return _bits == 0; }

    /// Whether both hold the same records.
    [[nodiscard]] constexpr bool operator==(ContractRecords const&) const noexcept = default;

  private:
    [[nodiscard]] static constexpr uint8_t bitOf(ContractRecord record) noexcept
    {
        return static_cast<uint8_t>(1U << std::to_underlying(record));
    }

    uint8_t _bits = 0;
};

static_assert(std::to_underlying(LastContractRecord) < 8, "ContractRecords holds one bit per ContractRecord");

/// The convention a contract's run of operands or clobber set names: a target's own row, or the host's.
struct ConventionRef
{
    /// The row; none: the host convention, which constraintsOf() is given.
    ConventionRow const* row = nullptr;
};

/// The host convention, whichever the OS ABI's is.
inline constexpr auto HostConvention = ConventionRef {};

/// @return A reference to the target's own convention @p row.
[[nodiscard]] consteval ConventionRef conventionOf(ConventionRow const& row) noexcept
{
    return ConventionRef { .row = &row };
}

/// Which of a convention's register files a run of operands takes.
enum class RegisterFiles : uint8_t
{
    Integer,          ///< Its integer (General) registers only.
    IntegerThenFloat, ///< Its integer registers, then its Float ones.
};

/// What one entry of a contract's operand list stands for.
enum class ContractOperandKind : uint8_t
{
    Single,            ///< One operand of `constraint`.
    Arguments,         ///< One Use per argument register of `convention`'s `files`, fixed to it, in order.
    ResultAreaPointer, ///< One Use fixed to `convention`'s result area pointer (arm64's x8).
    Clobber,           ///< The clobber position: a ClobberOperand naming the set `clobbers` states.
    Results,           ///< One Def per result register of `convention`'s `files`, fixed to it, in order.
    /// One operand of `constraint.role` fixed to `convention`'s result register `index` of class
    /// `constraint.registerClass` (its integerResults or floatResults).
    Result,
};

/// One entry of a contract's operand list: one operand or a run of them.
struct ContractOperand
{
    ContractOperandKind kind = ContractOperandKind::Single; ///< What it stands for.
    OperandConstraint constraint {};              ///< Single: the operand's; Result: its role, class.
    ConventionRef convention {};                  ///< A run's or a Result's convention.
    RegisterFiles files = RegisterFiles::Integer; ///< Arguments and Results: the files.
    uint8_t index = 0;                            ///< Result: the register's index in its file.
};

/// How a contract's clobbers are named.
enum class ClobberKind : uint8_t
{
    None,       ///< It clobbers no register beyond its operands.
    Convention, ///< Every register `convention` does not preserve (a call's).
};

/// The registers a pseudo-instruction clobbers beyond its operands.
struct ContractClobbers
{
    ClobberKind kind = ClobberKind::None; ///< How they are named.
    ConventionRef convention {};          ///< Convention: whose caller-saved set.
};

/// The runtime stubs a pseudo-instruction calls.
struct ContractStubs
{
    /// The operand whose Immediate names the stub it calls (CallStub's); none.
    std::optional<uint8_t> operand {};
    uint64_t fixed = 0; ///< The stubs it calls of its own (a slow path's): bit k for RuntimeStub k.
    /// The execution state's helpers it calls through their fields, no stub (a bulk memory operation's fast
    /// and slow paths, #541's L7): bit k for ExecutionStateField k.
    uint64_t helpers = 0;

    /// @return Whether it calls @p stub of its own.
    [[nodiscard]] constexpr bool calls(RuntimeStub stub) const noexcept
    {
        return (fixed & (uint64_t { 1 } << std::to_underlying(stub))) != 0;
    }

    /// @return Whether it calls the execution state's helper @p helper.
    [[nodiscard]] constexpr bool callsHelper(ExecutionStateField helper) const noexcept
    {
        return (helpers & (uint64_t { 1 } << std::to_underlying(helper))) != 0;
    }
};

static_assert(std::to_underlying(LastRuntimeStub) < 64, "ContractStubs holds one bit per RuntimeStub");
static_assert(ExecutionStateLayout.size() <= 64, "ContractStubs holds one bit per ExecutionStateField");

/// How a pseudo-instruction traps.
enum class ContractTraps : uint8_t
{
    None,     ///< Never.
    TrapSite, ///< To a trap site of its code (an Immediate operand), out of line.
    TrapExit, ///< Through the trap exit, an Abrupt a stub left pending (a slow path's, a stub status's).
};

/// What a pseudo-instruction does with the step countdown.
enum class ContractCountdown : uint8_t
{
    None,    ///< Nothing.
    Charges, ///< Tests and charges it: a poll, an inline bulk operation's step.
    Stores,  ///< Stores it to the execution state on a way out (a trap site's last Use).
    Settles, ///< Hands it to a callee, which settles the budget (a call's, a stub's).
};

/// What a pseudo-instruction does with the stack.
enum class ContractStack : uint8_t
{
    None,            ///< Nothing.
    ReadsIncoming,   ///< Reads the caller's incoming stack arguments.
    BuildsFrame,     ///< Builds the frame (the prologue).
    AllocatesStack,  ///< Allocates below the stack pointer (a probe loop past a page).
    ReleasesFrame,   ///< Releases the frame and pops its stack arguments (an epilogue, a tail call's).
    PassesArguments, ///< Passes stack arguments to a callee, which pops them.
};

/// The most entries a contract's operand list has: each one operand or a run of them.
inline constexpr auto MaxContractEntries = std::size_t { 12 };

/// A contract's operand list, in position order: a value, so that a table of contracts is one constant.
struct ContractOperands
{
    std::array<ContractOperand, MaxContractEntries> entries {}; ///< The entries; the first `count`.
    std::size_t count = 0;                                      ///< How many it has.

    /// The empty list.
    constexpr ContractOperands() noexcept = default;

    /// The list of @p operands (Require: at most MaxContractEntries).
    constexpr ContractOperands(std::initializer_list<ContractOperand> operands) noexcept
    {
        Require(operands.size() <= MaxContractEntries);
        for (auto const& operand: operands)
            entries[count++] = operand;
    }

    /// @return Its entries, in order.
    [[nodiscard]] constexpr std::span<ContractOperand const> view() const noexcept
    {
        return std::span { entries }.first(count);
    }
};

/// What a pseudo-instruction reads, writes, clobbers, calls, traps with, does to the countdown and the stack,
/// and records (#541's E18). Its operands, in position order, are what it reads and writes: each one's role
/// says which.
struct PseudoContract
{
    ContractOperands operands {};                          ///< Its operands, by position.
    ContractClobbers clobbers {};                          ///< The registers it clobbers.
    ContractStubs stubs {};                                ///< The stubs it calls.
    ContractTraps traps = ContractTraps::None;             ///< How it traps.
    ContractCountdown countdown = ContractCountdown::None; ///< What it does with the countdown.
    ContractStack stack = ContractStack::None;             ///< What it does with the stack.
    ContractRecords records {};                            ///< The records its expansion makes.
};

/// The most operands a contract derives for one host convention.
inline constexpr auto MaxContractOperands = std::size_t { 48 };

/// A contract's operand constraints under one host convention: constraintsOf()'s result.
struct ContractConstraints
{
    std::array<OperandConstraint, MaxContractOperands> rows {}; ///< The constraints; the first `count`.
    std::size_t count = 0;                                      ///< How many it has.

    /// @return The constraints, by position.
    [[nodiscard]] constexpr std::span<OperandConstraint const> view() const noexcept
    {
        return std::span { rows }.first(count);
    }
};

namespace contract
{
    /// An operand not read: an Immediate's, a label's.
    [[nodiscard]] consteval ContractOperand notRead() noexcept
    {
        return ContractOperand {};
    }

    /// One operand of @p constraint.
    [[nodiscard]] constexpr ContractOperand operand(OperandConstraint constraint) noexcept
    {
        return ContractOperand { .constraint = constraint };
    }

    /// A General operand of @p role.
    [[nodiscard]] constexpr ContractOperand general(OperandRole role) noexcept
    {
        return operand(OperandConstraint { .role = role, .registerClass = RegisterClass::General });
    }

    /// An operand of @p role in @p registerClass.
    [[nodiscard]] constexpr ContractOperand ofClass(OperandRole role, RegisterClass registerClass) noexcept
    {
        return operand(OperandConstraint { .role = role, .registerClass = registerClass });
    }

    /// A Float operand of @p role in the first sixteen registers (RegisterSubset::Low16).
    [[nodiscard]] constexpr ContractOperand lowFloat(OperandRole role) noexcept
    {
        return operand(OperandConstraint {
            .role = role, .registerClass = RegisterClass::Float, .subset = RegisterSubset::Low16 });
    }

    /// A memory operand whose registers are read: an access the expansion makes.
    [[nodiscard]] consteval ContractOperand memory() noexcept
    {
        return operand(OperandConstraint {
            .role = OperandRole::Use, .registerClass = RegisterClass::General, .memory = AllowsMemory::Yes });
    }

    /// An operand of @p role fixed to @p reg.
    [[nodiscard]] constexpr ContractOperand fixedTo(OperandRole role, PhysicalRegister reg) noexcept
    {
        return operand(
            OperandConstraint { .role = role, .registerClass = reg.registerClass, .fixed = reg.number });
    }

    /// @p convention's argument registers of @p files, each a fixed Use.
    [[nodiscard]] consteval ContractOperand arguments(ConventionRef convention, RegisterFiles files) noexcept
    {
        return ContractOperand { .kind = ContractOperandKind::Arguments,
                                 .convention = convention,
                                 .files = files };
    }

    /// @p convention's result area pointer, a fixed Use.
    [[nodiscard]] consteval ContractOperand resultAreaPointer(ConventionRef convention) noexcept
    {
        return ContractOperand { .kind = ContractOperandKind::ResultAreaPointer, .convention = convention };
    }

    /// The clobber position.
    [[nodiscard]] consteval ContractOperand clobber() noexcept
    {
        return ContractOperand { .kind = ContractOperandKind::Clobber,
                                 .constraint = OperandConstraint { .role = OperandRole::Clobber } };
    }

    /// @p convention's result registers of @p files, each a fixed Def.
    [[nodiscard]] consteval ContractOperand results(ConventionRef convention, RegisterFiles files) noexcept
    {
        return ContractOperand { .kind = ContractOperandKind::Results,
                                 .convention = convention,
                                 .files = files };
    }

    /// An operand of @p role fixed to @p convention's result register @p index of @p registerClass.
    [[nodiscard]] consteval ContractOperand result(OperandRole role,
                                                   ConventionRef convention,
                                                   RegisterClass registerClass,
                                                   uint8_t index) noexcept
    {
        return ContractOperand { .kind = ContractOperandKind::Result,
                                 .constraint =
                                     OperandConstraint { .role = role, .registerClass = registerClass },
                                 .convention = convention,
                                 .index = index };
    }

    /// Clobbers every register @p convention does not preserve.
    [[nodiscard]] consteval ContractClobbers clobbersOf(ConventionRef convention) noexcept
    {
        return ContractClobbers { .kind = ClobberKind::Convention, .convention = convention };
    }

    /// Clobbers no register beyond its operands.
    [[nodiscard]] consteval ContractClobbers noClobbers() noexcept
    {
        return ContractClobbers {};
    }

    /// Calls no stub.
    [[nodiscard]] constexpr ContractStubs noStubs() noexcept
    {
        return ContractStubs {};
    }

    /// Calls the stub its operand @p position names.
    [[nodiscard]] consteval ContractStubs stubOperand(uint8_t position) noexcept
    {
        return ContractStubs { .operand = position };
    }

    /// Calls @p stubs of its own.
    [[nodiscard]] constexpr ContractStubs calls(std::initializer_list<RuntimeStub> stubs) noexcept
    {
        auto contract = ContractStubs {};
        for (auto const stub: stubs)
            contract.fixed |= uint64_t { 1 } << std::to_underlying(stub);
        return contract;
    }

    /// Calls the execution state's helpers @p helpers through their fields, no stub (#541's L7).
    [[nodiscard]] consteval ContractStubs callsHelpers(
        std::initializer_list<ExecutionStateField> helpers) noexcept
    {
        auto contract = ContractStubs {};
        for (auto const helper: helpers)
            contract.helpers |= uint64_t { 1 } << std::to_underlying(helper);
        return contract;
    }
} // namespace contract

namespace detail
{
    /// Appends @p constraint to @p constraints.
    constexpr void append(ContractConstraints& constraints, OperandConstraint constraint) noexcept
    {
        Require(constraints.count < MaxContractOperands);
        constraints.rows[constraints.count++] = constraint;
    }

    /// Appends a fixed operand of @p role per register of @p registers to @p constraints.
    constexpr void appendFixed(ContractConstraints& constraints,
                               OperandRole role,
                               std::span<PhysicalRegister const> registers) noexcept
    {
        for (auto const reg: registers)
            append(
                constraints,
                OperandConstraint { .role = role, .registerClass = reg.registerClass, .fixed = reg.number });
    }

    /// Appends a fixed operand of @p role per register of @p row's @p files (of its arguments where
    /// @p arguments, else of its results) to @p constraints.
    constexpr void appendFiles(ContractConstraints& constraints,
                               OperandRole role,
                               ConventionRow const& row,
                               RegisterFiles files,
                               ContractOperandKind kind) noexcept
    {
        auto const arguments = kind == ContractOperandKind::Arguments;
        appendFixed(constraints, role, arguments ? row.integerArguments : row.integerResults);
        if (files == RegisterFiles::IntegerThenFloat)
            appendFixed(constraints, role, arguments ? row.floatArguments : row.floatResults);
    }
} // namespace detail

/// The operand constraints @p contract derives under the host convention @p host, by position (the last one
/// serves a variadic tail).
/// @param contract The pseudo-instruction's contract.
/// @param host The host convention, which its HostConvention runs name.
/// @return Its constraints.
[[nodiscard]] constexpr ContractConstraints constraintsOf(PseudoContract const& contract,
                                                          ConventionRow const& host) noexcept
{
    auto constraints = ContractConstraints {};
    for (auto const& entry: contract.operands.view())
    {
        auto const& row = entry.convention.row != nullptr ? *entry.convention.row : host;
        switch (entry.kind)
        {
            case ContractOperandKind::Single:
            case ContractOperandKind::Clobber: detail::append(constraints, entry.constraint); break;
            case ContractOperandKind::Arguments:
                detail::appendFiles(constraints, OperandRole::Use, row, entry.files, entry.kind);
                break;
            case ContractOperandKind::ResultAreaPointer:
                Require(row.resultAreaPointer.has_value());
                detail::appendFixed(constraints, OperandRole::Use, std::span { &*row.resultAreaPointer, 1 });
                break;
            case ContractOperandKind::Results:
                detail::appendFiles(constraints, OperandRole::Def, row, entry.files, entry.kind);
                break;
            case ContractOperandKind::Result: {
                auto const file = entry.constraint.registerClass == RegisterClass::Float ? row.floatResults
                                                                                         : row.integerResults;
                Require(entry.index < file.size());
                detail::appendFixed(constraints, entry.constraint.role, file.subspan(entry.index, 1));
                break;
            }
        }
    }
    return constraints;
}

/// @return Whether @p contract is well formed: one clobber position exactly where it names clobbers, its
///         stub operand one of its single operands, at the position of its entry.
[[nodiscard]] constexpr bool isWellFormed(PseudoContract const& contract) noexcept
{
    auto clobberPositions = std::size_t { 0 };
    for (auto const& entry: contract.operands.view())
        if (entry.kind == ContractOperandKind::Clobber)
            ++clobberPositions;
    auto const clobbers = contract.clobbers.kind != ClobberKind::None;
    if (clobberPositions != (clobbers ? 1U : 0U))
        return false;
    if (!contract.stubs.operand)
        return true;
    // Its stub's operand stands where its entry does: every entry up to it a single operand.
    auto const position = *contract.stubs.operand;
    return position < contract.operands.count
           && std::ranges::all_of(
               contract.operands.view().first(position + 1U),
               [](ContractOperand const& entry) { return entry.kind == ContractOperandKind::Single; });
}

/// @return Whether @p names holds each of @p count enumerators once, in their order: a table of one row per
///         enumerator, at its index.
template <typename Enum, std::size_t N>
[[nodiscard]] constexpr bool namesEveryEnumeratorInOrder(std::array<Enum, N> const& names,
                                                         std::size_t count) noexcept
{
    if (names.size() != count)
        return false;
    for (auto const index: std::views::iota(std::size_t { 0 }, names.size()))
        if (static_cast<std::size_t>(std::to_underlying(names[index])) != index)
            return false;
    return true;
}

/// The most operands a trap site has, the step countdown it may store last among them: what a Writer's
/// emitTrap() holds one in.
/// @param contracts The target's contracts, in Pseudo order.
/// @return Their number.
template <std::size_t N>
[[nodiscard]] consteval std::size_t mostTrapSiteOperandsOf(
    std::array<PseudoContract, N> const& contracts) noexcept
{
    auto most = std::size_t { 0 };
    for (auto const& contract: contracts)
        if (contract.traps == ContractTraps::TrapSite && contract.countdown == ContractCountdown::Stores)
            most = std::max(most, contract.operands.count);
    return most;
}

/// Every pseudo-instruction's constraints under the host convention @p Host, derived from @p Contracts at
/// build time: one span per contract, in their order, into one array of exactly their rows.
/// @tparam Contracts The target's contracts, in Pseudo order.
/// @tparam Host The host convention.
template <auto const& Contracts, ConventionRow const& Host>
struct DerivedConstraints
{
    /// How many rows every contract derives, together.
    static constexpr auto RowCount = [] {
        auto count = std::size_t { 0 };
        for (auto const& contract: Contracts)
            count += constraintsOf(contract, Host).count;
        return count;
    }();

    /// Every contract's rows, one after another.
    static constexpr auto Rows = [] {
        auto rows = std::array<OperandConstraint, RowCount> {};
        auto next = std::size_t { 0 };
        for (auto const& contract: Contracts)
        {
            // Named first: view() points into it, and before C++23's P2718 (GCC 14) a range-for ends a
            // temporary in its range expression before the loop runs.
            auto const constraints = constraintsOf(contract, Host);
            for (auto const& row: constraints.view())
                rows[next++] = row;
        }
        return rows;
    }();

    /// Each contract's rows, in the contracts' order.
    static constexpr auto Table = [] {
        auto table = std::array<std::span<OperandConstraint const>, std::size(Contracts)> {};
        auto next = std::size_t { 0 };
        for (auto const index: std::views::iota(std::size_t { 0 }, table.size()))
        {
            auto const count = constraintsOf(Contracts[index], Host).count;
            table[index] = std::span { Rows }.subspan(next, count);
            next += count;
        }
        return table;
    }();
};

} // namespace isoline::compiler::machine
