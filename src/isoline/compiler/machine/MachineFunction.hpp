// SPDX-License-Identifier: Apache-2.0
#pragma once

// A function in machine terms, target-independent: blocks of machine instructions, each an opcode of the
// target's selection table over operands in one per-function pool. Values are virtual registers until the
// register allocator (P5 Task 10) rewrites them to physical ones in place. Control flow keeps the SSA shape
// of the intermediate code: a block has parameters, and each edge out of a block passes arguments to its
// target's parameters, so that the allocator places the edge moves. A value that crosses a back edge does
// so as a block parameter; within a block a virtual register may be redefined (a tied UseDef operand), but
// no value defined in one block is redefined in another. The selector (Task 13) splits critical edges while
// it builds the function, so no block is added after selection (R6).

#include <array>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/BoundsMode.hpp>
#include <isoline/compiler/RootPolicy.hpp>
#include <isoline/compiler/RowContextEntry.hpp>
#include <isoline/compiler/SpeculationBarrier.hpp>
#include <isoline/compiler/StackMaps.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/machine/Registers.hpp>
#include <isoline/compiler/machine/WideValues.hpp>

namespace isoline::compiler::machine
{

/// A block of a machine function, numbered densely from 0 in the order they were created; block 0 is
/// the entry. The intermediate code's type, so that one LoopNesting and one DominatorTree serve both.
using intermediate::BlockId;

/// Whether a block is expected to run (linearize() lays a cold one out at the end of its innermost loop).
using intermediate::Hotness;

/// A value of a machine function before register allocation, numbered densely from 0.
enum class VirtualRegister : uint32_t
{
};

/// What kind of register a RegisterName names.
enum class RegisterKind : uint8_t
{
    None,     ///< No register: a memory operand's absent base or index.
    Virtual,  ///< A virtual register, before allocation.
    Physical, ///< A physical register: fixed by the selector, or assigned by the allocator.
};

/// A register an operand names: virtual or physical, with its class.
struct RegisterName
{
    RegisterKind kind = RegisterKind::None;               ///< Which kind it is.
    RegisterClass registerClass = RegisterClass::General; ///< Its class.
    uint32_t number = 0; ///< The VirtualRegister's number, or the PhysicalRegister's number in its class.

    /// The name of @p reg, of @p registerClass.
    [[nodiscard]] static constexpr RegisterName of(VirtualRegister reg, RegisterClass registerClass) noexcept
    {
        return RegisterName { .kind = RegisterKind::Virtual,
                              .registerClass = registerClass,
                              .number = std::to_underlying(reg) };
    }

    /// The name of @p reg.
    [[nodiscard]] static constexpr RegisterName of(PhysicalRegister reg) noexcept
    {
        return RegisterName { .kind = RegisterKind::Physical,
                              .registerClass = reg.registerClass,
                              .number = reg.number };
    }

    /// The virtual register it names (kind Virtual).
    [[nodiscard]] constexpr VirtualRegister virtualRegister() const noexcept
    {
        return VirtualRegister { number };
    }

    /// The physical register it names (kind Physical).
    [[nodiscard]] constexpr PhysicalRegister physicalRegister() const noexcept
    {
        return PhysicalRegister { .registerClass = registerClass, .number = static_cast<uint8_t>(number) };
    }

    /// Whether both name the same register.
    [[nodiscard]] constexpr bool operator==(RegisterName const&) const noexcept = default;
};

/// A register operand, and what the instruction does with it (the role of its target constraint).
struct RegisterOperand
{
    RegisterName name {};                ///< The register.
    OperandRole role = OperandRole::Use; ///< Read, written, both, or written early.

    /// Whether both are the same operand.
    [[nodiscard]] constexpr bool operator==(RegisterOperand const&) const noexcept = default;
};

/// An immediate operand.
struct Immediate
{
    int64_t value = 0; ///< Its value, sign-extended; the encoder checks its width.

    /// Whether both are the same operand.
    [[nodiscard]] constexpr bool operator==(Immediate const&) const noexcept = default;
};

/// How a memory operand's index is widened before it is scaled.
enum class IndexExtension : uint8_t
{
    None,         ///< The register's full width.
    ZeroExtend32, ///< Its low 32 bits, zero-extended (arm64's uxtw; a memory32 index).
    SignExtend32, ///< Its low 32 bits, sign-extended (arm64's sxtw).
};

/// A memory operand: base + extend(index) × scale + displacement. Its registers are read (uses) by the
/// instruction.
struct MemoryOperand
{
    RegisterName base {};                            ///< The base register; kind None for none.
    RegisterName index {};                           ///< The index register; kind None for none.
    uint8_t scale = 1;                               ///< The index's scale: 1, 2, 4 or 8.
    IndexExtension extension = IndexExtension::None; ///< How the index is widened.
    /// Whether an access through it may fault in a guard page (an access the guard pages bound, P7): the
    /// encoder records a FaultSite at its instruction. CannotFault for every other memory operand.
    FaultMode faultMode = FaultMode::CannotFault;
    uint32_t memory = 0; ///< MayFault: the linear memory it accesses.
    /// MayFault: the register holding the live step countdown at the access, where the fault handler reads
    /// it (FaultSiteLocationKind::Register); kind None where the execution state holds it. A use of the
    /// instruction like the base and the index: liveness carries the countdown to the access, the allocator
    /// gives it a register there, and the encoder records that register in the access's fault site.
    RegisterName countdown {};
    /// The displacement. Wide enough for any frame offset; a target refuses one its encoding cannot hold
    /// (x86-64: beyond a signed 32 bits), and the selector adds a larger offset by an instruction of its own.
    int64_t displacement = 0;

    /// The registers it reads: the base, the index and the countdown, each of kind None where absent.
    [[nodiscard]] constexpr std::array<RegisterName, 3> registers() const noexcept
    {
        return { base, index, countdown };
    }

    /// Whether both are the same operand.
    [[nodiscard]] constexpr bool operator==(MemoryOperand const&) const noexcept = default;
};

/// A branch target: a block of the function.
struct LabelOperand
{
    BlockId block {}; ///< The target.

    /// Whether both are the same operand.
    [[nodiscard]] constexpr bool operator==(LabelOperand const&) const noexcept = default;
};

/// A runtime stub a call reaches, by its row of the runtime stub table.
struct StubOperand
{
    uint16_t stub = 0; ///< The stub's row.

    /// Whether both are the same operand.
    [[nodiscard]] constexpr bool operator==(StubOperand const&) const noexcept = default;
};

/// The bytes of one slot of a function's constant pool, and the alignment each slot is proven to have: the
/// target lays the pool out at a multiple of it (x86-64's emitConstants()). It holds scalars only: a V128
/// constant is the module's VectorConstantPool's (P5b D11), 16-byte aligned, so no slot of this pool stands
/// where a 16-byte-aligned operand must (AllowsMemory).
inline constexpr auto ConstantSlotBytes = uint32_t { 8 };

/// The bytes and the alignment of a V128 constant of the module's VectorConstantPool (P5b D11): what a
/// ConstantOperand of ConstantPool::Module is proven to have, so that it may stand where a 16-byte-aligned
/// operand must (a legacy SSE form's memory operand).
inline constexpr auto VectorConstantBytes = uint32_t { 16 };

/// Which pool a ConstantOperand's slot is one of.
enum class ConstantPool : uint8_t
{
    Function, ///< The function's scalars (MachineFunction::addConstant()), ConstantSlotBytes each.
    /// The function's V128 constants (MachineFunction::addVectorConstant()), each an entry of the module's
    /// VectorConstantPool, VectorConstantBytes aligned: a vector instruction's memory operand.
    Module,
};

/// A V128 constant, by its halves.
struct VectorConstant
{
    uint64_t low = 0;  ///< Its low 64 bits.
    uint64_t high = 0; ///< Its high 64 bits.

    /// Whether both are the same constant.
    [[nodiscard]] constexpr bool operator==(VectorConstant const&) const noexcept = default;
};

/// A slot of one of the function's constant pools (MachineFunction::addConstant(), addVectorConstant()).
struct ConstantOperand
{
    uint32_t slot = 0;                          ///< The slot's index in its pool.
    ConstantPool pool = ConstantPool::Function; ///< Its pool.

    /// Whether both are the same operand.
    [[nodiscard]] constexpr bool operator==(ConstantOperand const&) const noexcept = default;
};

/// Which registers a ClobberOperand names.
enum class ClobberScope : uint8_t
{
    /// Every allocatable register its convention's row does not preserve: an ordinary call's.
    Unpreserved,
    /// Every allocatable register, preserved or not (P5b Decision D15): a call or throw with exception edges,
    /// which may resume at a landing pad of its own frame after frames that never restored what they saved.
    /// Cranelift's try_call model; its function's prologue then saves every callee-saved register, which it
    /// writes (the allocator's written set), so the catching frame's callers get theirs back.
    Everything,
};

/// Every register a call under a convention clobbers: what the convention's row does not preserve, among the
/// registers the target allocates (forEachClobbered()), all written by the instruction; or, for a call with
/// exception edges, every allocatable register (ClobberScope::Everything). One operand names the whole set,
/// so that a call costs one operand for its clobbers, not one per register (P5 Task 18). A definition of the
/// same instruction fixed to one of them (a result) writes it after the clobber.
struct ClobberOperand
{
    Convention convention = Convention::WasmInternal; ///< The convention whose row names the set.
    ClobberScope scope = ClobberScope::Unpreserved;   ///< Whether it names the preserved registers too.

    /// Whether both name the same set.
    [[nodiscard]] constexpr bool operator==(ClobberOperand const&) const noexcept = default;
};

/// One operand of a machine instruction.
using MachineOperand = std::variant<RegisterOperand,
                                    Immediate,
                                    MemoryOperand,
                                    LabelOperand,
                                    StubOperand,
                                    ConstantOperand,
                                    ClobberOperand>;

// What a machine function's operand pool costs per operand, which a call's operands multiply and the compile
// memory each function reserves is measured over (Compiler.hpp's CompileWeights).
static_assert(sizeof(MachineOperand) <= 48, "a machine operand outgrew its 48 bytes");

/// A run of one of a MachineFunction's pools.
struct PoolRange
{
    uint32_t begin = 0; ///< The index of its first entry.
    uint32_t count = 0; ///< How many entries.

    /// Whether both name the same run.
    [[nodiscard]] constexpr bool operator==(PoolRange const&) const noexcept = default;
};

/// One machine instruction: an opcode of the target's selection table, and its operands in the pool.
struct MachineInstruction
{
    uint16_t opcode = 0; ///< The target's opcode; ITarget::constraints() describes its operands.
    /// What this instance asks of its encoding beyond its operands, in the target's spelling: 0 for nothing
    /// (x86-64: an EVEX write mask, {z} and a broadcast, P5b D24's per-instance options).
    uint8_t options = 0;
    PoolRange operands {}; ///< Its operands, in the operand pool.
};

/// How control takes an edge (P5b Decision D15).
enum class EdgeKind : uint8_t
{
    /// Through its block's terminator: the edge's moves run at the block's end or the target's entry.
    Normal,
    /// An exception edge: from the call or throw right before its block's terminator, whose ClobberScope is
    /// Everything, to a landing pad, the edge's only predecessor, which the unwinder resumes at once the call
    /// returned elsewhere. Its moves read each value where it was when that call was made, never where the
    /// moves between the call and the terminator left it, and run at the pad's entry.
    Exceptional,
};

/// An edge out of a block: its target, and the arguments it passes to the target's parameters.
struct MachineEdge
{
    BlockId target {};      ///< The block it enters.
    PoolRange arguments {}; ///< Its arguments, in the register pool; one per parameter of the target.
    EdgeKind kind = EdgeKind::Normal; ///< How control takes it.
};

/// What MachineFunction::setEdges() takes for an edge: the target and the values it passes.
struct EdgeTo
{
    BlockId target {};                             ///< The block it enters.
    std::span<VirtualRegister const> arguments {}; ///< Its arguments.
    EdgeKind kind = EdgeKind::Normal;              ///< How control takes it.
};

/// One block: its parameters, its instructions in order (the last its terminator), and its edges out.
struct MachineBlock
{
    PoolRange parameters {};                 ///< The values it defines on entry, in the register pool.
    std::pmr::vector<uint32_t> instructions; ///< Its instructions, as indices into the function's.
    PoolRange edges {};                      ///< Its edges out, in the edge pool; the CFG's successors.
    Hotness hotness = Hotness::Normal;       ///< Whether it is expected to run.
};

/// What kind of place a Location names.
enum class LocationKind : uint8_t
{
    None,     ///< No place: a value the register allocator has not placed.
    Register, ///< A physical register.
    Slot,     ///< A stack slot of the frame: 8 bytes, or a vector's 16 (Location::width).
    /// An integer constant, emitted again wherever it is read (MachineFunction::registerConstants()): a
    /// spilled value an instruction set to a constant, which the register allocator gives no slot. Only ever
    /// a move's source.
    Constant,
};

/// Where a value lives at a point of an allocated function: a physical register, or a stack slot named by its
/// byte offset from the frame's bottom (the stack pointer every call leaves from, FrameLayout). A slot holds
/// one 64-bit word whatever the class (an integer, a pointer, a Ref or a float's bits), or a V128's 16 bytes:
/// its width says which, and what a move of the value moves.
struct Location
{
    LocationKind kind = LocationKind::None;               ///< Which kind of place.
    RegisterClass registerClass = RegisterClass::General; ///< The class of the value it holds.
    /// The register's number in its class, the slot's byte offset, or the constant's index in
    /// MachineFunction::registerConstants().
    uint32_t index = 0;
    ValueWidth width = ValueWidth::Word; ///< How wide the value it holds is.

    /// The location of @p reg, holding a value of @p width.
    [[nodiscard]] static constexpr Location of(PhysicalRegister reg,
                                               ValueWidth width = ValueWidth::Word) noexcept
    {
        return Location { .kind = LocationKind::Register,
                          .registerClass = reg.registerClass,
                          .index = reg.number,
                          .width = width };
    }

    /// The slot at @p offset bytes from the frame's bottom, holding a value of @p registerClass and @p width.
    [[nodiscard]] static constexpr Location slot(RegisterClass registerClass,
                                                 uint32_t offset,
                                                 ValueWidth width = ValueWidth::Word) noexcept
    {
        return Location {
            .kind = LocationKind::Slot, .registerClass = registerClass, .index = offset, .width = width
        };
    }

    /// The integer constant registerConstants()[@p index] of a General value of @p width.
    [[nodiscard]] static constexpr Location constant(uint32_t index,
                                                     ValueWidth width = ValueWidth::Word) noexcept
    {
        return Location { .kind = LocationKind::Constant,
                          .registerClass = RegisterClass::General,
                          .index = index,
                          .width = width };
    }

    /// The physical register it names (kind Register).
    [[nodiscard]] constexpr PhysicalRegister physicalRegister() const noexcept
    {
        return PhysicalRegister { .registerClass = registerClass, .number = static_cast<uint8_t>(index) };
    }

    /// Whether both name the same place. The class is what the place holds, not where it is: a slot is one
    /// place whatever class it holds.
    [[nodiscard]] constexpr bool samePlace(Location const& other) const noexcept
    {
        if (kind != other.kind || index != other.index)
            return false;
        return kind == LocationKind::Slot || registerClass == other.registerClass;
    }

    /// Whether both are the same location, class included.
    [[nodiscard]] constexpr bool operator==(Location const&) const noexcept = default;
};

/// One move the register allocator inserts: the value at @p from copied to @p to. Either may be a slot,
/// both included: the encoder lowers a slot-to-slot move without a register of the function's (x86-64:
/// push and pop of the memory operand).
struct Move
{
    Location from {}; ///< Where the value is.
    Location to {};   ///< Where it goes.

    /// Whether both are the same move.
    [[nodiscard]] constexpr bool operator==(Move const&) const noexcept = default;
};

/// A call site of a function, and the outgoing area it needs: its stack arguments and result area, shadow
/// space included (machine::assignCall()'s arguments.memoryBytes plus its results.memoryBytes), as the
/// selector records it (MachineFunction::addCallSite()). The register allocator sizes the frame's outgoing
/// area to the largest.
struct CallSite
{
    uint32_t instruction = 0;   ///< The call instruction, by index.
    uint32_t outgoingBytes = 0; ///< The bytes of outgoing area it needs at the frame's bottom.

    /// Whether both are the same call site.
    [[nodiscard]] constexpr bool operator==(CallSite const&) const noexcept = default;
};

/// Whether a module's code records an exception site at every call (P5b Decision D16): its translation's
/// decision (translation::ExceptionSites), which its targets lower by (exit frames, unwinding stub calls,
/// host tail calls' Discarded sites).
enum class SiteTables : uint8_t
{
    None,    ///< None: P5's code.
    Present, ///< Every call and throw is a site.
};

/// One safepoint of a machine function (P5b Decision D16): a call or a throw whose return address the stack
/// maps key, and what the unwinder learns there. Its roots are virtual registers whose values the allocator
/// keeps, from their definitions on, in root cells (MachineFunction::rootCell()): a cell two roots share
/// holds only one of them on every way to a safepoint that lists it.
struct MachineSafepoint
{
    uint32_t instruction = 0;       ///< The call or the throw's stub call, by index.
    SiteKind kind = SiteKind::Call; ///< What its frame is to the unwinder.
    PoolRange roots {};             ///< Its exception roots, in the register pool.
    uint32_t opaqueCount = 0;       ///< The items of its root set that hold no exnref.
    uint32_t labelDepth = 0;        ///< The labels open at it.
    uint32_t handler = NoHandler;   ///< Its innermost handler among its function's; NoHandler for none.

    /// Whether both are the same safepoint.
    [[nodiscard]] constexpr bool operator==(MachineSafepoint const&) const noexcept = default;
};

/// No root cell: a virtual register that is no safepoint's root, or one not allocated yet.
inline constexpr auto NoRootCell = std::numeric_limits<uint32_t>::max();

/// No constant noted for a register (MachineFunction::registerConstantOf()).
inline constexpr auto NoRegisterConstant = std::numeric_limits<uint32_t>::max();

/// What a function's frame came to, as the register allocator decides it and the encoder lays it out. From
/// the bottom (the stack pointer every call leaves from) up: the outgoing area (every call's stack arguments,
/// and the host convention's shadow space, which a callee may write), the spill slots, the callee-saved
/// registers, the caller's frame pointer (StackRule::framePointerBytes), and at the top what the call into
/// the function pushed (x86-64's return address). No instruction of the body moves the stack pointer, so
/// every call leaves from the frame's bottom, which checkFrame() relies on. The one exception is no
/// instruction of the body but an allocator move the encoder expands: x86-64 moves a spill slot to another
/// slot as push m64 then pop m64, with no register of the function's free. The pair leaves the stack pointer
/// where it was and is never split by a call; between them it writes the 8 bytes below the frame's bottom,
/// within the StubReserveBytes the prologue's native check kept free (FrameRule.hpp).
struct FrameLayout
{
    /// The frame's size, from the caller's stack pointer at its call down to the frame's bottom: what the
    /// call pushed included. Within the target's FrameRule, and a multiple of its stack alignment
    /// (checkFrame()).
    uint64_t totalBytes = 0;
    RegisterSet calleeSaved {}; ///< The callee-saved registers the function uses, which its prologue saves.
    uint64_t outgoingBytes = 0; ///< The outgoing area at the frame's bottom, shadow space included.
    uint64_t spillOffset = 0;   ///< Where the spill slots begin, from the frame's bottom.
    uint64_t spillBytes = 0;    ///< How many bytes the spill slots take.
    /// The bytes of the InstanceContext slot, which the target lays out at its fixed frame-pointer-relative
    /// offset (contextSlot(), ContextLayout.hpp) beside the saved registers (P5b Decision D7):
    /// ContextSlotBytes in a function that keeps the slot (ContextSlot::Kept: one of a
    /// ContextReload::AfterEveryCall module, or one with exception handlers, whose landing pads reload it,
    /// P5b Decision D15), 0 in every other, whose frame is P5's (MachineFunction::contextSlotBytes()).
    uint64_t contextSlotBytes = 0;

    /// Whether both lay a frame out alike.
    [[nodiscard]] bool operator==(FrameLayout const&) const noexcept = default;
};

/// A function in machine terms. Move-constructible only: every container allocates from its memory, which an
/// assignment could not keep.
class MachineFunction
{
  public:
    /// An empty function, every container of which allocates from @p memory.
    /// @param memory What its containers allocate from.
    /// @param contextReload Whether its module's functions keep their InstanceContext in the frame's context
    ///                      slot and reload it after every call (P5b Decision D7): its frame then has the
    ///                      slot (FrameLayout::contextSlotBytes). None, P5's frame, unless the module says
    ///                      so.
    /// @param speculationBarrier The compile's speculation policy, as its clamps take it (None under
    ///                           SpectreGuard::Disabled): what the target's lowering reads beyond the
    ///                           selected instructions (the entry into a dispatch row's context).
    explicit MachineFunction(std::pmr::memory_resource& memory,
                             ContextReload contextReload = ContextReload::None,
                             SpeculationBarrier speculationBarrier = SpeculationBarrier::None);

    /// An empty function whose frame keeps the context slot as @p contextSlot says, whether or not it reloads
    /// the context after every call: what a function that keeps the slot without the context-reload row is
    /// made with (P5b-b's try_table functions: their landing pads reload the context from the slot, and the
    /// unwinder matches the frame's clauses against its instance through it, P5b Decision D15).
    /// @param memory What its containers allocate from.
    /// @param contextReload Whether it reloads its InstanceContext after every call.
    /// @param contextSlot Whether its frame keeps the context slot.
    /// @param speculationBarrier The compile's speculation policy (as the constructor above takes it).
    /// @param rowContextEntry How the compile asks a call through a dispatch row to enter the row's context
    ///                        (CompileConfig::rowContextEntry), which the lowering resolves with the
    ///                        speculation policy.
    /// @param safepointRoots What its safepoints' roots are to the allocator and the stack maps
    ///                       (safepointRootsFor() of the compile's features and root policy): Fixed, P5b's
    ///                       exnref roots, unless the compile has garbage collection.
    MachineFunction(std::pmr::memory_resource& memory,
                    ContextReload contextReload,
                    ContextSlot contextSlot,
                    SpeculationBarrier speculationBarrier = SpeculationBarrier::None,
                    RowContextEntry rowContextEntry = RowContextEntry::SameInstanceKept,
                    SafepointRoots safepointRoots = SafepointRoots::Fixed);

    MachineFunction(MachineFunction&&) noexcept = default;
    MachineFunction(MachineFunction const&) = delete;
    MachineFunction& operator=(MachineFunction&&) = delete; // its containers may not share an allocator
    MachineFunction& operator=(MachineFunction const&) = delete;
    ~MachineFunction() = default;

    /// A new virtual register of @p registerClass, a word wide.
    [[nodiscard]] VirtualRegister createVirtualRegister(RegisterClass registerClass);

    /// A new virtual register of @p registerClass, of values @p width wide: a V128's is Float and Vector.
    [[nodiscard]] VirtualRegister createVirtualRegister(RegisterClass registerClass, ValueWidth width);

    /// How many virtual registers there are.
    [[nodiscard]] uint32_t virtualRegisterCount() const noexcept
    {
        return static_cast<uint32_t>(_registerClasses.size());
    }

    /// The class of @p reg (Require: one of the function's).
    [[nodiscard]] RegisterClass registerClass(VirtualRegister reg) const noexcept;

    /// The width of @p reg's values (Require: one of the function's).
    [[nodiscard]] ValueWidth width(VirtualRegister reg) const noexcept;

    /// Whether any of its virtual registers holds a vector: whether its frame takes the wide rate (P5b
    /// Decision D5).
    [[nodiscard]] WideValues wideValues() const noexcept;

    /// The name of @p reg, with its class.
    [[nodiscard]] RegisterName name(VirtualRegister reg) const noexcept
    {
        return RegisterName::of(reg, registerClass(reg));
    }

    /// A new, empty block.
    /// @param hotness Whether it is expected to run.
    [[nodiscard]] BlockId createBlock(Hotness hotness);

    /// How many blocks there are.
    [[nodiscard]] uint32_t blockCount() const noexcept { return static_cast<uint32_t>(_blocks.size()); }

    /// @p block's record (Require: one of the function's).
    [[nodiscard]] MachineBlock const& block(BlockId block) const noexcept;

    /// Gives @p block its parameters, once (Require: it has none yet).
    void setParameters(BlockId block, std::span<VirtualRegister const> parameters);

    /// The parameters of @p block.
    [[nodiscard]] std::span<VirtualRegister const> parameters(BlockId block) const noexcept;

    /// Appends an instruction to @p block.
    /// @param block The block.
    /// @param opcode The target's opcode.
    /// @param operands Its operands; each register one of the function's, of its class (Require).
    /// @return Its index.
    uint32_t append(BlockId block, uint16_t opcode, std::span<MachineOperand const> operands);

    /// Appends an instruction to @p block that asks @p options of its encoding (MachineInstruction::options).
    /// @param block The block.
    /// @param opcode The target's opcode.
    /// @param operands Its operands; each register one of the function's, of its class (Require).
    /// @param options The target's encoding options of the instance; 0 for none.
    /// @return Its index.
    uint32_t append(BlockId block,
                    uint16_t opcode,
                    std::span<MachineOperand const> operands,
                    uint8_t options);

    /// Grows the pools append() fills, and @p block's instruction list, ahead of their appends, polled
    /// (intermediate::growAhead()): so that a selection of millions of instructions never copies them, or
    /// frees what they outgrew, in one unpolled stretch.
    /// @param block The block appended to next.
    /// @param poll Counts the growths' copies and frees.
    /// @return Continue; or Stop once a question asked during a growth was answered so.
    [[nodiscard]] intermediate::WalkControl growAhead(BlockId block, intermediate::InterruptionPoll& poll);

    /// The instructions of @p block, in order, as indices.
    [[nodiscard]] std::span<uint32_t const> instructions(BlockId block) const noexcept;

    /// How many instructions there are, in every block.
    [[nodiscard]] uint32_t instructionCount() const noexcept
    {
        return static_cast<uint32_t>(_instructions.size());
    }

    /// The instruction at @p index (Require: below instructionCount()).
    [[nodiscard]] MachineInstruction const& instruction(uint32_t index) const noexcept;

    /// The operands of the instruction at @p index.
    [[nodiscard]] std::span<MachineOperand const> operands(uint32_t index) const noexcept;

    /// The operands of the instruction at @p index, to rewrite in place (the register allocator).
    [[nodiscard]] std::span<MachineOperand> operands(uint32_t index) noexcept;

    /// Gives @p block its edges out, once (Require: it has none yet; every target one of the function's).
    void setEdges(BlockId block, std::span<EdgeTo const> edges);

    /// The edges out of @p block: its successors in the control-flow graph, in order.
    [[nodiscard]] std::span<MachineEdge const> edges(BlockId block) const noexcept;

    /// The arguments @p edge passes.
    [[nodiscard]] std::span<VirtualRegister const> arguments(MachineEdge const& edge) const noexcept;

    /// Adds @p bits to the constant pool.
    /// @return The operand that names its slot.
    [[nodiscard]] ConstantOperand addConstant(uint64_t bits);

    /// The constant pool, by slot.
    [[nodiscard]] std::span<uint64_t const> constants() const noexcept { return _constants; }

    /// Notes that the instruction defining @p reg, a General register, sets all 64 bits of it to @p bits, so
    /// that the register allocator may emit the constant again where the value would be reloaded, rather
    /// than spill it (LocationKind::Constant). The note holds only where that instruction is the register's
    /// one definition, which the allocator checks.
    void noteRegisterConstant(VirtualRegister reg, uint64_t bits);

    /// The index in registerConstants() of the constant @p reg was noted to hold; none for a register
    /// without a note.
    [[nodiscard]] std::optional<uint32_t> registerConstantOf(VirtualRegister reg) const noexcept;

    /// The constants noted for registers (noteRegisterConstant()), by index: what a Constant location names.
    [[nodiscard]] std::span<uint64_t const> registerConstants() const noexcept { return _registerConstants; }

    /// Adds @p constant to the function's V128 constants, once: a constant added before keeps its slot.
    /// @return The operand that names its slot, of ConstantPool::Module: a rip-relative memory operand of the
    ///         constant's entry in the module's VectorConstantPool.
    [[nodiscard]] ConstantOperand addVectorConstant(VectorConstant constant);

    /// The V128 constants, by slot (ConstantPool::Module).
    [[nodiscard]] std::span<VectorConstant const> vectorConstants() const noexcept
    {
        return _vectorConstants;
    }

    /// Records that the instruction at @p instruction is a call needing @p outgoingBytes of outgoing area
    /// (Require: one of the function's instructions).
    void addCallSite(uint32_t instruction, uint32_t outgoingBytes);

    /// The call sites, in the order they were recorded.
    [[nodiscard]] std::span<CallSite const> callSites() const noexcept { return _callSites; }

    /// Gives the instruction at @p instruction the moves that run before it, in order, once (Require: one of
    /// the function's instructions, without moves yet). The register allocator's: its spills, reloads, the
    /// copies into and out of fixed registers, and the edge moves.
    void setMovesBefore(uint32_t instruction, std::span<Move const> moves);

    /// The moves that run before the instruction at @p instruction, in order; none before allocation.
    [[nodiscard]] std::span<Move const> movesBefore(uint32_t instruction) const noexcept;

    /// How many moves the allocator inserted, before every instruction.
    [[nodiscard]] uint32_t moveCount() const noexcept { return static_cast<uint32_t>(_moves.size()); }

    /// What the function allocates from.
    [[nodiscard]] std::pmr::memory_resource& memory() const noexcept { return *_memory; }

    /// Whether the function reloads its InstanceContext from its frame's context slot after every call (its
    /// module's ContextReload, fixed at construction).
    [[nodiscard]] ContextReload contextReload() const noexcept { return _contextReload; }

    /// The compile's speculation policy, None under SpectreGuard::Disabled (fixed at construction).
    [[nodiscard]] SpeculationBarrier speculationBarrier() const noexcept { return _speculationBarrier; }

    /// How the compile asks a call through a dispatch row to enter the row's context (fixed at construction).
    [[nodiscard]] RowContextEntry rowContextEntry() const noexcept { return _rowContextEntry; }

    /// What its safepoints' roots are to the allocator and the stack maps (fixed at construction).
    [[nodiscard]] SafepointRoots safepointRoots() const noexcept { return _safepointRoots; }

    /// The bytes of the function's frame's context slot (FrameLayout::contextSlotBytes): ContextSlotBytes
    /// where it keeps the slot, whether or not it reloads the context (fixed at construction).
    [[nodiscard]] uint64_t contextSlotBytes() const noexcept { return contextSlotBytesOf(_contextSlot); }

    /// Records that the instruction @p safepoint names is a safepoint with @p roots (Require: one of the
    /// function's instructions, a safepoint at most once; each root one of its virtual registers).
    /// @param safepoint Its fields; its roots range is ignored.
    /// @param roots Its exception roots.
    void addSafepoint(MachineSafepoint safepoint, std::span<VirtualRegister const> roots);

    /// The safepoints, in the order they were recorded.
    [[nodiscard]] std::span<MachineSafepoint const> safepoints() const noexcept { return _safepoints; }

    /// The exception roots of @p safepoint.
    [[nodiscard]] std::span<VirtualRegister const> roots(MachineSafepoint const& safepoint) const noexcept;

    /// Narrows the roots of the safepoint at @p index among safepoints() to @p kept, a subsequence of them in
    /// their order (Require), and counts each root it drops as one more opaque item: what the allocator does
    /// with the roots dead past their safepoint under RootPolicy::Live (P20 Decision D6), so that the logical
    /// root count stays the reference's.
    /// @param index The safepoint.
    /// @param kept The roots it keeps.
    void narrowRoots(std::size_t index, std::span<VirtualRegister const> kept) noexcept;

    /// Gives @p reg, a safepoint's root, its root cell: the byte offset of its dedicated slot from the
    /// frame's bottom (the register allocator's).
    void setRootCell(VirtualRegister reg, uint32_t offset);

    /// The root cell of @p reg: NoRootCell before allocation, or for a register that is no root.
    [[nodiscard]] uint32_t rootCell(VirtualRegister reg) const noexcept;

  private:
    [[nodiscard]] PoolRange appendRegisters(std::span<VirtualRegister const> registers);
    void requireRegister(RegisterName const& name) const noexcept;

    std::pmr::memory_resource* _memory;
    ContextReload _contextReload;
    ContextSlot _contextSlot;
    SpeculationBarrier _speculationBarrier;
    RowContextEntry _rowContextEntry; ///< rowContextEntry().
    SafepointRoots _safepointRoots;   ///< safepointRoots().
    std::pmr::vector<MachineSafepoint> _safepoints;
    std::pmr::vector<uint32_t> _rootCells; ///< Per virtual register, its root cell; empty before allocation.
    std::pmr::vector<RegisterClass> _registerClasses;
    std::pmr::vector<ValueWidth> _registerWidths; ///< Per virtual register, its values' width.
    uint32_t _vectorRegisters = 0;                ///< How many of them are Vector wide.
    std::pmr::vector<MachineBlock> _blocks;
    std::pmr::vector<MachineInstruction> _instructions;
    std::pmr::vector<MachineOperand> _operands;
    std::pmr::vector<VirtualRegister> _registers; ///< Block parameters and edge arguments.
    std::pmr::vector<MachineEdge> _edges;
    std::pmr::vector<uint64_t> _constants;
    std::pmr::vector<uint64_t> _registerConstants; ///< registerConstants().
    /// Per virtual register, its index in _registerConstants or NoRegisterConstant; only as long as the last
    /// register noted.
    std::pmr::vector<uint32_t> _registerConstantOf;
    std::pmr::vector<VectorConstant> _vectorConstants;
    std::pmr::vector<CallSite> _callSites;
    std::pmr::vector<PoolRange> _movesBefore; ///< Per instruction, its moves; empty until the allocator ran.
    std::pmr::vector<Move> _moves;
};

/// Where @p block's exception edges leave from (EdgeKind::Exceptional, P5b Decision D15): the position among
/// its instructions of its call or throw's stub call, the one whose ClobberScope is Everything.
/// @param function The function.
/// @param block One of its blocks.
/// @return The position; none for a block without exception edges.
[[nodiscard]] std::optional<std::size_t> exceptionSourceOf(MachineFunction const& function, BlockId block);

/// The control-flow graph of @p function: each block's successors are its edges' targets, in order.
/// @param function The function.
/// @param memory What the graph allocates from.
[[nodiscard]] intermediate::ControlFlowGraph controlFlowGraphOf(MachineFunction const& function,
                                                                std::pmr::memory_resource& memory);

} // namespace isoline::compiler::machine
