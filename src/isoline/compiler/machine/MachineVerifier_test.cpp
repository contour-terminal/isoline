// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <functional>
#include <memory_resource>
#include <tuple>
#include <utility>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/machine/testing/FakeTarget.hpp>

using isoline::compiler::CompileErrorCode;
using isoline::compiler::machine::ClobberOperand;
using isoline::compiler::machine::Convention;
using isoline::compiler::machine::EdgeTo;
using isoline::compiler::machine::Hotness;
using isoline::compiler::machine::Immediate;
using isoline::compiler::machine::IndexExtension;
using isoline::compiler::machine::MachineFunction;
using isoline::compiler::machine::MachineOperand;
using isoline::compiler::machine::MemoryOperand;
using isoline::compiler::machine::OperandRole;
using isoline::compiler::machine::PhysicalRegister;
using isoline::compiler::machine::RegisterClass;
using isoline::compiler::machine::RegisterName;
using isoline::compiler::machine::RegisterOperand;
using isoline::compiler::machine::verifyMachineFunction;
using isoline::compiler::machine::testing::def;
using isoline::compiler::machine::testing::FakeOpcode;
using isoline::compiler::machine::testing::FakeTarget;
using isoline::compiler::machine::testing::opcodeOf;
using isoline::compiler::machine::testing::terminate;
using isoline::compiler::machine::testing::use;

namespace
{

/// Whether the verifier refuses the function @p build makes in its entry block, before a return.
bool refuses(std::function<void(MachineFunction&, isoline::compiler::machine::BlockId)> const& build)
{
    std::pmr::monotonic_buffer_resource memory;
    auto function = MachineFunction { memory };
    auto const entry = function.createBlock(Hotness::Normal);
    build(function, entry);
    auto const verified = verifyMachineFunction(function, FakeTarget {});
    if (verified)
        return false;
    CHECK(verified.error().code == CompileErrorCode::InternalVerificationFailed);
    CHECK(verified.error().pass == "machine-verifier");
    return true;
}

} // namespace

TEST_CASE("MachineVerifier.acceptsWellFormedFunctions")
{
    CHECK_FALSE(refuses([](MachineFunction& function, auto entry) {
        auto const base = function.createVirtualRegister(RegisterClass::General);
        auto const loaded = function.createVirtualRegister(RegisterClass::General);
        auto const next = function.createBlock(Hotness::Normal);
        auto const parameter = function.createVirtualRegister(RegisterClass::General);
        std::ignore =
            function.append(entry,
                            opcodeOf(FakeOpcode::Constant),
                            std::to_array<MachineOperand>({ def(function, base), Immediate { 1 } }));
        std::ignore = function.append(
            entry,
            opcodeOf(FakeOpcode::Load),
            std::to_array<MachineOperand>({ def(function, loaded),
                                            MemoryOperand { .base = function.name(base),
                                                            .index = function.name(base),
                                                            .scale = 4,
                                                            .extension = IndexExtension::ZeroExtend32,
                                                            .displacement = 0 } }));
        auto const arguments = std::array { loaded };
        terminate(function, entry, std::array { EdgeTo { .target = next, .arguments = arguments } });
        function.setParameters(next, std::array { parameter });
        // A physical register at a fixed position, the fixed one.
        auto const g0 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 0 };
        // The selector's copy into it, in the block that reads it.
        std::ignore =
            function.append(next,
                            opcodeOf(FakeOpcode::Copy),
                            std::to_array<MachineOperand>(
                                { RegisterOperand { .name = RegisterName::of(g0), .role = OperandRole::Def },
                                  use(function, parameter) }));
        std::ignore = function.append(next,
                                      opcodeOf(FakeOpcode::Return),
                                      std::to_array<MachineOperand>({ RegisterOperand {
                                          .name = RegisterName::of(g0), .role = OperandRole::Use } }));
        function.setEdges(next, {});
    }));
}

TEST_CASE("MachineVerifier.refusesOperandsAgainstTheirRows")
{
    // A role the row does not give.
    CHECK(refuses([](MachineFunction& function, auto entry) {
        auto const v = function.createVirtualRegister(RegisterClass::General);
        std::ignore = function.append(entry,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ use(function, v), Immediate { 1 } }));
    }));
    // A class the row does not give.
    CHECK(refuses([](MachineFunction& function, auto entry) {
        auto const x = function.createVirtualRegister(RegisterClass::Float);
        std::ignore = function.append(entry,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ def(function, x), Immediate { 1 } }));
    }));
    // A physical register other than the fixed one.
    CHECK(refuses([](MachineFunction& function, auto entry) {
        auto const g1 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 1 };
        std::ignore = function.append(entry,
                                      opcodeOf(FakeOpcode::Return),
                                      std::to_array<MachineOperand>({ RegisterOperand {
                                          .name = RegisterName::of(g1), .role = OperandRole::Use } }));
    }));
    // A memory operand where the row takes none.
    CHECK(refuses([](MachineFunction& function, auto entry) {
        auto const v = function.createVirtualRegister(RegisterClass::General);
        auto const w = function.createVirtualRegister(RegisterClass::General);
        std::ignore = function.append(
            entry,
            opcodeOf(FakeOpcode::Copy),
            std::to_array<MachineOperand>({ def(function, w), MemoryOperand { .base = function.name(v) } }));
    }));
    // A call whose clobber set is dropped: its clobber row takes nothing but a clobber set.
    CHECK(refuses([](MachineFunction& function, auto entry) {
        std::ignore = function.append(
            entry, opcodeOf(FakeOpcode::Call), std::to_array<MachineOperand>({ Immediate { 0 } }));
    }));
    // A clobber set where the row takes a register.
    CHECK(refuses([](MachineFunction& function, auto entry) {
        auto const v = function.createVirtualRegister(RegisterClass::General);
        std::ignore =
            function.append(entry,
                            opcodeOf(FakeOpcode::Copy),
                            std::to_array<MachineOperand>(
                                { def(function, v), ClobberOperand { .convention = Convention::SystemV } }));
    }));
}

TEST_CASE("MachineVerifier.allocatedMovesStayInTheFile")
{
    // An allocated function's moves name registers of the target's file only: a Float register FakeTarget
    // does not allocate, as either end of a move, is refused; one it allocates is kept.
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::verifyAllocatedMachineFunction;
    auto const verified = [](PhysicalRegister from, PhysicalRegister to) {
        std::pmr::monotonic_buffer_resource memory;
        auto function = MachineFunction { memory };
        auto const block = function.createBlock(Hotness::Normal);
        auto const ret = function.append(block, opcodeOf(FakeOpcode::Return), {});
        function.setEdges(block, {});
        function.setMovesBefore(ret,
                                std::array { Move { .from = Location::of(from), .to = Location::of(to) } });
        return verifyAllocatedMachineFunction(function, FakeTarget {});
    };
    auto const kept = isoline::compiler::machine::testing::FakeFloatRegisters[0];
    auto const outside = PhysicalRegister { .registerClass = RegisterClass::Float, .number = 31 };
    REQUIRE_FALSE(std::ranges::contains(FakeTarget {}.allocatable(RegisterClass::Float), outside));
    CHECK(verified(kept, kept).has_value());
    for (auto const& [from, to]: { std::pair { outside, kept }, std::pair { kept, outside } })
    {
        auto const refused = verified(from, to);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == CompileErrorCode::InternalVerificationFailed);
        CHECK(refused.error().pass == "machine-verifier");
    }
}

TEST_CASE("MachineVerifier.allocatedMovesReadConstantsTheFunctionHas")
{
    // A constant is a move's source only, a General word the function has noted.
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::ValueWidth;
    auto const verified = [](Location const& from, Location const& to) {
        std::pmr::monotonic_buffer_resource memory;
        auto function = MachineFunction { memory };
        auto const block = function.createBlock(Hotness::Normal);
        function.noteRegisterConstant(function.createVirtualRegister(RegisterClass::General), 42);
        auto const ret = function.append(block, opcodeOf(FakeOpcode::Return), {});
        function.setEdges(block, {});
        function.setMovesBefore(ret, std::array { Move { .from = from, .to = to } });
        return isoline::compiler::machine::verifyAllocatedMachineFunction(function, FakeTarget {})
            .has_value();
    };
    auto const reg = Location::of(FakeTarget {}.allocatable(RegisterClass::General).front());
    CHECK(verified(Location::constant(0, ValueWidth::Word), reg));
    CHECK_FALSE(verified(Location::constant(1, ValueWidth::Word), reg));
    CHECK_FALSE(verified(Location::constant(0, ValueWidth::Vector), reg));
    auto ofAnotherClass = Location::constant(0, ValueWidth::Word);
    ofAnotherClass.registerClass = RegisterClass::Float;
    CHECK_FALSE(verified(ofAnotherClass, reg));
    CHECK_FALSE(verified(reg, Location::constant(0, ValueWidth::Word)));
}

TEST_CASE("MachineVerifier.aClobberSetDefinesItsRegisters")
{
    // A call's clobber set writes every register its convention does not preserve, so g0 read after it in
    // the same block outside the entry block follows a definition there; read before it, it does not.
    auto const g0 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 0 };
    auto const call = [](MachineFunction& function, isoline::compiler::machine::BlockId block) {
        std::ignore = function.append(
            block,
            opcodeOf(FakeOpcode::Call),
            std::to_array<MachineOperand>({ ClobberOperand { .convention = Convention::WasmInternal } }));
    };
    auto const read = [&](MachineFunction& function, isoline::compiler::machine::BlockId block) {
        std::ignore = function.append(block,
                                      opcodeOf(FakeOpcode::Return),
                                      std::to_array<MachineOperand>({ RegisterOperand {
                                          .name = RegisterName::of(g0), .role = OperandRole::Use } }));
    };
    CHECK_FALSE(refuses([&](MachineFunction& function, auto entry) {
        auto const next = function.createBlock(Hotness::Normal);
        terminate(function, entry, std::array { EdgeTo { .target = next } });
        call(function, next);
        read(function, next);
        function.setEdges(next, {});
    }));
    CHECK(refuses([&](MachineFunction& function, auto entry) {
        auto const next = function.createBlock(Hotness::Normal);
        terminate(function, entry, std::array { EdgeTo { .target = next } });
        read(function, next);
        call(function, next);
        function.setEdges(next, {});
    }));
}

TEST_CASE("MachineVerifier.refusesEdgesAgainstTheirTargets")
{
    // One argument too few.
    CHECK(refuses([](MachineFunction& function, auto entry) {
        auto const next = function.createBlock(Hotness::Normal);
        function.setParameters(next, std::array { function.createVirtualRegister(RegisterClass::General) });
        terminate(function, entry, std::array { EdgeTo { .target = next, .arguments = {} } });
        terminate(function, next, {});
    }));
    // An argument of the wrong class.
    CHECK(refuses([](MachineFunction& function, auto entry) {
        auto const next = function.createBlock(Hotness::Normal);
        auto const x = function.createVirtualRegister(RegisterClass::Float);
        function.setParameters(next, std::array { function.createVirtualRegister(RegisterClass::General) });
        auto const arguments = std::array { x };
        terminate(function, entry, std::array { EdgeTo { .target = next, .arguments = arguments } });
        terminate(function, next, {});
    }));
}

TEST_CASE("MachineVerifier.refusesARedefinitionInAnotherBlock")
{
    CHECK(refuses([](MachineFunction& function, auto entry) {
        auto const next = function.createBlock(Hotness::Normal);
        auto const v = function.createVirtualRegister(RegisterClass::General);
        std::ignore = function.append(entry,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ def(function, v), Immediate { 1 } }));
        terminate(function, entry, std::array { EdgeTo { .target = next, .arguments = {} } });
        std::ignore = function.append(next,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ def(function, v), Immediate { 2 } }));
        terminate(function, next, {});
    }));
}

TEST_CASE("MachineVerifier.refusesAPhysicalRegisterAcrossBlocks")
{
    auto const g0 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 0 };
    auto const physical = [&](OperandRole role) {
        return MachineOperand { RegisterOperand { .name = RegisterName::of(g0), .role = role } };
    };
    // g0 written in the entry block and read in the next: no layer below selection carries it across the
    // edge.
    CHECK(refuses([&](MachineFunction& function, auto entry) {
        auto const v = function.createVirtualRegister(RegisterClass::General);
        auto const next = function.createBlock(Hotness::Normal);
        std::ignore = function.append(entry,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ def(function, v), Immediate { 1 } }));
        std::ignore =
            function.append(entry,
                            opcodeOf(FakeOpcode::Copy),
                            std::to_array<MachineOperand>({ physical(OperandRole::Def), use(function, v) }));
        terminate(function, entry, std::array { EdgeTo { .target = next } });
        std::ignore = function.append(next,
                                      opcodeOf(FakeOpcode::Return),
                                      std::to_array<MachineOperand>({ physical(OperandRole::Use) }));
        function.setEdges(next, {});
    }));
    // So is a memory operand's physical base.
    CHECK(refuses([&](MachineFunction& function, auto entry) {
        auto const v = function.createVirtualRegister(RegisterClass::General);
        auto const next = function.createBlock(Hotness::Normal);
        terminate(function, entry, std::array { EdgeTo { .target = next } });
        std::ignore =
            function.append(next,
                            opcodeOf(FakeOpcode::Load),
                            std::to_array<MachineOperand>(
                                { def(function, v), MemoryOperand { .base = RegisterName::of(g0) } }));
        terminate(function, next, {}, v);
    }));
    // A register the target never allocates (x86-64's pinned r15 and r14, the stack pointer) holds one value
    // throughout, so a memory operand may name it as its base in any block.
    auto const pinned = PhysicalRegister { .registerClass = RegisterClass::General, .number = 15 };
    CHECK_FALSE(refuses([&](MachineFunction& function, auto entry) {
        auto const v = function.createVirtualRegister(RegisterClass::General);
        auto const next = function.createBlock(Hotness::Normal);
        terminate(function, entry, std::array { EdgeTo { .target = next } });
        std::ignore =
            function.append(next,
                            opcodeOf(FakeOpcode::Load),
                            std::to_array<MachineOperand>(
                                { def(function, v), MemoryOperand { .base = RegisterName::of(pinned) } }));
        terminate(function, next, {}, v);
    }));
}

TEST_CASE("MachineVerifier.localStoredAtLocalSet")
{
    // P5b Decision D16: a root's cell is written by the store right after its definition (a local's at its
    // local.set or local.tee, an operand's where it is made), and no safepoint adds a store of its own. The
    // allocator's moves are checked before its rewrite: x defined, y defined, a call whose root is x.
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::MachineSafepoint;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::verifyRootCells;
    enum class Store : uint8_t
    {
        AtDefinition, ///< In the gap after x's definition.
        AtSafepoint,  ///< In the gap before the call.
        Twice,        ///< In both: after x's definition, and again before the call.
        Missing,      ///< Nowhere.
    };
    enum class Cell : uint8_t
    {
        Given,   ///< x has its cell.
        Missing, ///< It has none.
    };
    auto const verified = [](Store store, Cell cell) {
        std::pmr::monotonic_buffer_resource memory;
        auto function = MachineFunction { memory };
        auto const block = function.createBlock(Hotness::Normal);
        auto const x = function.createVirtualRegister(RegisterClass::General);
        auto const y = function.createVirtualRegister(RegisterClass::General);
        std::ignore = function.append(block,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ def(function, x), Immediate { 1 } }));
        auto const afterX =
            function.append(block,
                            opcodeOf(FakeOpcode::Constant),
                            std::to_array<MachineOperand>({ def(function, y), Immediate { 2 } }));
        auto const call = function.append(
            block, opcodeOf(FakeOpcode::Call), std::to_array<MachineOperand>({ ClobberOperand {} }));
        terminate(function, block, {}, y);
        function.addSafepoint(MachineSafepoint { .instruction = call }, std::array { x });
        constexpr auto Offset = uint32_t { 16 };
        if (cell == Cell::Given)
            function.setRootCell(x, Offset);
        auto const g0 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 0 };
        auto const moves = std::array { Move { .from = Location::of(g0),
                                               .to = Location::slot(RegisterClass::General, Offset) } };
        if (store == Store::AtDefinition || store == Store::Twice)
            function.setMovesBefore(afterX, moves);
        if (store == Store::AtSafepoint || store == Store::Twice)
            function.setMovesBefore(call, moves);
        return verifyRootCells(function);
    };
    CHECK(verified(Store::AtDefinition, Cell::Given).has_value());
    for (auto const& [store, cell]: { std::pair { Store::AtSafepoint, Cell::Given },
                                      std::pair { Store::Twice, Cell::Given },
                                      std::pair { Store::Missing, Cell::Given },
                                      std::pair { Store::AtDefinition, Cell::Missing } })
    {
        auto const refused = verified(store, cell);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == CompileErrorCode::InternalVerificationFailed);
        CHECK(refused.error().pass == "machine-verifier");
    }
}

TEST_CASE("MachineVerifier.parameterRootCellIsWritten")
{
    // A root that is a block's parameter has its cell written too: by the store at the block's first gap, or
    // by the moves of every edge into the block. A cell that exists but nothing writes is refused.
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::MachineSafepoint;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::verifyRootCells;
    enum class Store : uint8_t
    {
        AtFirstGap, ///< Before the block's first instruction.
        OnTheEdge,  ///< Before the predecessor's terminator.
        Missing,    ///< Nowhere.
    };
    auto const verified = [](Store store) {
        std::pmr::monotonic_buffer_resource memory;
        auto function = MachineFunction { memory };
        auto const entry = function.createBlock(Hotness::Normal);
        auto const next = function.createBlock(Hotness::Normal);
        auto const x = function.createVirtualRegister(RegisterClass::General);
        auto const p = function.createVirtualRegister(RegisterClass::General);
        std::ignore = function.append(entry,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ def(function, x), Immediate { 1 } }));
        auto const arguments = std::array { x };
        terminate(function, entry, std::array { EdgeTo { .target = next, .arguments = arguments } });
        function.setParameters(next, std::array { p });
        auto const call = function.append(
            next, opcodeOf(FakeOpcode::Call), std::to_array<MachineOperand>({ ClobberOperand {} }));
        terminate(function, next, {}, p);
        function.addSafepoint(MachineSafepoint { .instruction = call }, std::array { p });
        constexpr auto Offset = uint32_t { 24 };
        function.setRootCell(p, Offset);
        auto const g0 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 0 };
        auto const moves = std::array { Move { .from = Location::of(g0),
                                               .to = Location::slot(RegisterClass::General, Offset) } };
        if (store == Store::AtFirstGap)
            function.setMovesBefore(call, moves);
        if (store == Store::OnTheEdge)
            function.setMovesBefore(function.instructions(entry).back(), moves);
        return verifyRootCells(function);
    };
    // The first gap of the block is the call's own: the parameter's store, not one the safepoint adds.
    CHECK(verified(Store::AtFirstGap).has_value());
    CHECK(verified(Store::OnTheEdge).has_value());
    auto const refused = verified(Store::Missing);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::InternalVerificationFailed);
}

TEST_CASE("MachineVerifier.parameterRootPassedToItselfKeepsItsCell")
{
    // A loop header's parameter that a back edge passes on unchanged (a local the loop body does not set) is
    // already in its cell there: the cell is its own, written by the edge that entered the loop, so the back
    // edge moves nothing into it. Another value passed on that edge with no move into the cell is refused.
    // (The differential fuzzer's finding of issue #89: a loop-carried exnref local, refused in lowering.)
    using isoline::compiler::machine::Location;
    using isoline::compiler::machine::MachineSafepoint;
    using isoline::compiler::machine::Move;
    using isoline::compiler::machine::verifyRootCells;
    enum class BackEdge : uint8_t
    {
        PassesTheParameter, ///< The back edge passes p to p.
        PassesAnother,      ///< It passes y to p, and moves nothing into p's cell.
    };
    auto const verified = [](BackEdge backEdge) {
        std::pmr::monotonic_buffer_resource memory;
        auto function = MachineFunction { memory };
        auto const entry = function.createBlock(Hotness::Normal);
        auto const header = function.createBlock(Hotness::Normal);
        auto const latch = function.createBlock(Hotness::Normal);
        auto const x = function.createVirtualRegister(RegisterClass::General);
        auto const p = function.createVirtualRegister(RegisterClass::General);
        auto const y = function.createVirtualRegister(RegisterClass::General);
        std::ignore = function.append(entry,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ def(function, x), Immediate { 1 } }));
        auto const entered = std::array { x };
        terminate(function, entry, std::array { EdgeTo { .target = header, .arguments = entered } });
        function.setParameters(header, std::array { p });
        auto const call = function.append(
            header, opcodeOf(FakeOpcode::Call), std::to_array<MachineOperand>({ ClobberOperand {} }));
        terminate(function, header, std::array { EdgeTo { .target = latch } });
        std::ignore = function.append(latch,
                                      opcodeOf(FakeOpcode::Constant),
                                      std::to_array<MachineOperand>({ def(function, y), Immediate { 2 } }));
        auto const carried = std::array { backEdge == BackEdge::PassesTheParameter ? p : y };
        terminate(function, latch, std::array { EdgeTo { .target = header, .arguments = carried } });
        function.addSafepoint(MachineSafepoint { .instruction = call }, std::array { p });
        constexpr auto Offset = uint32_t { 16 };
        function.setRootCell(p, Offset);
        auto const g0 = PhysicalRegister { .registerClass = RegisterClass::General, .number = 0 };
        auto const moves = std::array { Move { .from = Location::of(g0),
                                               .to = Location::slot(RegisterClass::General, Offset) } };
        function.setMovesBefore(function.instructions(entry).back(), moves);
        return verifyRootCells(function);
    };
    CHECK(verified(BackEdge::PassesTheParameter).has_value());
    auto const refused = verified(BackEdge::PassesAnother);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == CompileErrorCode::InternalVerificationFailed);
}

TEST_CASE("MachineVerifier.rootCellRefusesWhatNoStoreReaches")
{
    // Each shape leaves a root's cell unwritten, or its definition ambiguous, and is refused: a parameter of
    // a block without instructions or edges into it, a parameter no edge passes an argument for, a root
    // defined twice, and one defined by its block's last instruction, with no gap after it for the store.
    using isoline::compiler::machine::BlockId;
    using isoline::compiler::machine::MachineSafepoint;
    using isoline::compiler::machine::verifyRootCells;
    using isoline::compiler::machine::VirtualRegister;
    enum class Shape : uint8_t
    {
        ParameterOfAnEmptyBlock,  ///< The root is the parameter of a block that holds nothing.
        ParameterWithoutArgument, ///< The edge into the root's block passes no argument for it.
        DefinedTwice,             ///< Two instructions define the root.
        DefinedLast,              ///< The root's definition ends its block.
    };
    auto const verified = [](Shape shape) {
        std::pmr::monotonic_buffer_resource memory;
        auto function = MachineFunction { memory };
        auto const entry = function.createBlock(Hotness::Normal);
        auto const root = function.createVirtualRegister(RegisterClass::General);
        auto const constant = [&](BlockId block, VirtualRegister reg) {
            return function.append(block,
                                   opcodeOf(FakeOpcode::Constant),
                                   std::to_array<MachineOperand>({ def(function, reg), Immediate { 1 } }));
        };
        auto const call = [&](BlockId block) {
            auto const instruction = function.append(
                block, opcodeOf(FakeOpcode::Call), std::to_array<MachineOperand>({ ClobberOperand {} }));
            function.addSafepoint(MachineSafepoint { .instruction = instruction }, std::array { root });
        };
        switch (shape)
        {
            case Shape::ParameterOfAnEmptyBlock: {
                call(entry);
                terminate(function, entry, {});
                function.setParameters(function.createBlock(Hotness::Normal), std::array { root });
                break;
            }
            case Shape::ParameterWithoutArgument: {
                auto const next = function.createBlock(Hotness::Normal);
                terminate(function, entry, std::array { EdgeTo { .target = next } });
                function.setParameters(next, std::array { root });
                call(next);
                terminate(function, next, {});
                break;
            }
            case Shape::DefinedTwice:
                std::ignore = constant(entry, root);
                std::ignore = constant(entry, root);
                call(entry);
                terminate(function, entry, {});
                break;
            case Shape::DefinedLast:
                call(entry);
                std::ignore = constant(entry, root);
                break;
        }
        function.setRootCell(root, uint32_t { 16 });
        return verifyRootCells(function);
    };
    for (auto const shape: { Shape::ParameterOfAnEmptyBlock,
                             Shape::ParameterWithoutArgument,
                             Shape::DefinedTwice,
                             Shape::DefinedLast })
    {
        INFO("shape " << static_cast<int>(shape));
        auto const refused = verified(shape);
        REQUIRE_FALSE(refused.has_value());
        CHECK(refused.error().code == CompileErrorCode::InternalVerificationFailed);
    }
}
