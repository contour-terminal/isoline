// SPDX-License-Identifier: Apache-2.0
// x86-64's entry code: the module's entry trampoline with its trap exit, and the entry adapters (P5 Decisions
// "Calling conventions are rows" and "Traps never skip a C++ frame"). Both are data over the convention rows:
// the trampoline saves what the host convention's row preserves, the adapter places what assignCall() places
// under the internal one, so that a new host ABI is a row, not new code here.

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/HostBoundary.hpp>
#include <isoline/compiler/machine/ShadowStack.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/compiler/x86_64/Registers.hpp>
#include <isoline/compiler/x86_64/Target.hpp>
#include <isoline/runtime/RawValue.hpp>

namespace isoline::compiler::x86_64
{

namespace
{
    using intermediate::Type;
    using machine::MachineOperand;
    using machine::PhysicalRegister;
    using machine::RegisterClass;

    /// Where the trampoline puts each of EntryTrampoline's parameters, in their order: the execution state
    /// and the instance context in their pinned registers, the adapter in rax (called at once), the function
    /// in r11 and the cells in r10 (the adapter's two inputs). None is an argument register of either host
    /// convention, so the moves cannot overwrite a parameter not yet read.
    constexpr auto EntryParameterTargets =
        std::to_array<Gpr>({ Gpr::R15, Gpr::R14, Gpr::Rax, Gpr::R11, Gpr::R10 });

    /// The register the adapter finds the function's code in (EntryParameterTargets' fourth).
    constexpr auto AdapterFunction = Gpr::R11;

    /// The register the adapter finds the RawValue cells in (EntryParameterTargets' fifth).
    constexpr auto AdapterValues = Gpr::R10;

    /// A RawValue cell's bytes, and a word's.
    constexpr auto CellBytes = static_cast<int64_t>(sizeof(runtime::RawValue));
    constexpr auto WordBytes = int64_t { 8 };

    /// The bytes an XMM register's save takes, whole: Microsoft x64 preserves all 128 bits of xmm6–15.
    constexpr auto FloatSaveBytes = int64_t { 16 };

    /// The stack's alignment at every call.
    constexpr auto Alignment = static_cast<int64_t>(X64StackRule.alignment);

    /// x86-64's shadow-stack row: the save, the unwind, and the reach of one incsspq.
    constexpr auto const& ShadowStack = machine::shadowStackRow(machine::Architecture::X64);

    /// The saved shadow-stack pointer's slot: the frame's lowest word, at entryStackPointer.
    constexpr auto SlotBytes = static_cast<int64_t>(machine::SavedShadowStackPointerBytes);
    static_assert(machine::SavedShadowStackPointerOffset == 0,
                  "the trampoline keeps the saved shadow-stack pointer in its frame's lowest word");

    [[nodiscard]] constexpr MachineOperand gpr(Gpr reg) noexcept
    {
        return physicalOperand(reg);
    }

    [[nodiscard]] constexpr MachineOperand xmm(Xmm reg) noexcept
    {
        return physicalOperand(reg);
    }

    [[nodiscard]] constexpr MachineOperand operandOf(PhysicalRegister reg) noexcept
    {
        return machine::RegisterOperand { .name = machine::RegisterName::of(reg),
                                          .role = machine::OperandRole::Use };
    }

    [[nodiscard]] constexpr int64_t roundUp(int64_t bytes) noexcept
    {
        return (bytes + Alignment - 1) / Alignment * Alignment;
    }

    /// What the trampoline saves of the host's registers, from its convention row: every General register
    /// it preserves but rbp (pushed first, as the frame pointer), in register order; and every Float one.
    struct HostSaves
    {
        std::pmr::vector<Gpr> general;
        std::pmr::vector<Xmm> floats;

        /// Where the Float saves start above rsp: past the saved shadow-stack pointer's slot at rsp itself,
        /// on the 16-byte boundary movaps needs.
        [[nodiscard]] int64_t floatSavesOffset() const noexcept
        {
            return floats.empty() ? SlotBytes : roundUp(SlotBytes);
        }

        /// The bytes below the pushes: the shadow-stack slot, the Float saves, then what keeps rsp 16-aligned
        /// at the adapter's call (the call into the trampoline pushed 8 bytes, rbp 8 more, each General save
        /// 8).
        [[nodiscard]] int64_t floatAreaBytes() const noexcept
        {
            auto const pushed = WordBytes * static_cast<int64_t>(general.size());
            return roundUp(pushed + floatSavesOffset()
                           + (FloatSaveBytes * static_cast<int64_t>(floats.size())))
                   - pushed;
        }

        /// The XMM save of the @p index th Float register: its offset above rsp.
        [[nodiscard]] int64_t floatSaveOffset(std::size_t index) const noexcept
        {
            return floatSavesOffset() + (FloatSaveBytes * static_cast<int64_t>(index));
        }
    };

    /// The trap exit's shadow-stack unwind (ShadowStack's unwind sequence), once rsp is entryStackPointer
    /// again: nothing for a 0 slot (shadow stacks off, where incsspq would fault), a 0 current pointer
    /// (shadow stacks turned off since the save, as glibc's permissive mode does on a dlopen of an unmarked
    /// object inside a host call: rdsspq is then a no-op, so rcx is cleared first) or a balanced shadow
    /// stack; otherwise the entries above the saved pointer, (saved − current) / entryBytes, popped at most
    /// mostPopsPerInstruction at a time. rax counts, rcx is the chunk.
    void emitShadowStackUnwind(Assembler& assembler)
    {
        auto const rax = gpr(Gpr::Rax);
        auto const rcx = gpr(Gpr::Rcx);
        auto const done = assembler.label();
        auto const loop = assembler.label();
        auto const last = assembler.label();
        assembler.emit(Mnemonic::Mov64RM,
                       { rax, at(Gpr::Rsp, static_cast<int64_t>(machine::SavedShadowStackPointerOffset)) });
        assembler.emit(Mnemonic::Test64RR, { rax, rax });
        assembler.jumpTo(done, ConditionCode::Equal);
        assembler.emit(Mnemonic::Xor32RR, { rcx, rcx });
        assembler.emit(Mnemonic::Rdsspq, { rcx });
        assembler.emit(Mnemonic::Test64RR, { rcx, rcx });
        assembler.jumpTo(done, ConditionCode::Equal);
        assembler.emit(Mnemonic::Sub64RR, { rax, rcx });
        assembler.emit(Mnemonic::Shr64RI8, { rax, immediate(std::countr_zero(ShadowStack.entryBytes)) });
        assembler.jumpTo(done, ConditionCode::Equal);
        assembler.emit(Mnemonic::Mov32RI, { rcx, immediate(ShadowStack.mostPopsPerInstruction) });
        assembler.bind(loop);
        assembler.emit(Mnemonic::Cmp64RR, { rax, rcx });
        assembler.jumpTo(last, ConditionCode::BelowOrEqual);
        assembler.emit(Mnemonic::Incsspq, { rcx });
        assembler.emit(Mnemonic::Sub64RR, { rax, rcx });
        assembler.jumpTo(loop);
        assembler.bind(last);
        assembler.emit(Mnemonic::Incsspq, { rax });
        assembler.bind(done);
    }

    [[nodiscard]] HostSaves hostSavesOf(machine::ConventionRow const& host, std::pmr::memory_resource& memory)
    {
        auto saves = HostSaves { .general = std::pmr::vector<Gpr> { &memory },
                                 .floats = std::pmr::vector<Xmm> { &memory } };
        for (auto const number: std::views::iota(std::size_t { 0 }, RegistersPerFile))
        {
            auto const general = static_cast<Gpr>(number);
            if (general != Gpr::Rbp && host.calleeSaved.contains(physical(general)))
                saves.general.push_back(general);
            auto const floating = static_cast<Xmm>(number);
            if (host.calleeSaved.contains(physical(floating)))
                saves.floats.push_back(floating);
        }
        return saves;
    }

    /// Where an entry adapter keeps what it passes and receives, from rsp up: the stack arguments, the result
    /// area, the cells' address, the function's code.
    struct AdapterLayout
    {
        machine::CallAssignment assignment; ///< The internal convention's placement of the type.
        std::pmr::vector<Type> parameters;  ///< The parameters' types.
        std::pmr::vector<Type> results;     ///< The results' types.
        int64_t resultArea = 0;             ///< Where the result area begins: past the stack arguments.
        int64_t valuesSlot = 0;             ///< The cells' address's slot.
        int64_t functionSlot = 0;           ///< The function's code's slot.
        int64_t frameBytes = 0;             ///< The whole frame, aligned.

        /// The stack arguments and the result area, aligned: what the frame takes beyond its two slots.
        [[nodiscard]] int64_t areaBytes() const noexcept { return roundUp(resultArea + resultBytes()); }

        /// The result area's bytes.
        [[nodiscard]] int64_t resultBytes() const noexcept
        {
            return static_cast<int64_t>(assignment.results.memoryBytes);
        }
    };

    [[nodiscard]] AdapterLayout adapterLayoutOf(binary::FuncType const& type,
                                                std::pmr::memory_resource& memory)
    {
        auto parameters = std::pmr::vector<Type> { &memory };
        for (auto const& parameter: type.params)
            parameters.push_back(typeOf(parameter));
        auto results = std::pmr::vector<Type> { &memory };
        for (auto const& result: type.results)
            results.push_back(typeOf(result));
        auto assignment = machine::assignCall(WasmInternalConvention, parameters, results, memory);
        auto const resultArea = static_cast<int64_t>(assignment.arguments.memoryBytes);
        auto const valuesSlot = resultArea + static_cast<int64_t>(assignment.results.memoryBytes);
        auto const functionSlot = valuesSlot + WordBytes;
        return AdapterLayout { .assignment = std::move(assignment),
                               .parameters = std::move(parameters),
                               .results = std::move(results),
                               .resultArea = resultArea,
                               .valuesSlot = valuesSlot,
                               .functionSlot = functionSlot,
                               .frameBytes = roundUp(functionSlot + WordBytes) };
    }

    /// Who reads the shadow-stack pointer into a frame buildTrampolineFrame() built.
    enum class SlotSave : uint8_t
    {
        Deferred, ///< The typed entry, once its execution state says whether to (saveShadowStackPointer()).
        Now,      ///< The frame itself, unconditionally: the entry trampoline's.
    };

    /// Builds the entry trampoline's frame, which a typed entry's is too, so that one trap exit leaves both:
    /// the host's registers of @p saves, and, where @p save says Now, the shadow-stack pointer in the lowest
    /// word, where entryStackPointer will point. Writes no argument register of either host convention.
    void buildTrampolineFrame(Assembler& assembler,
                              machine::CodeBuffer& buffer,
                              HostSaves const& saves,
                              SlotSave save)
    {
        auto const floatArea = saves.floatAreaBytes();
        auto const pushed = WordBytes * static_cast<int64_t>(saves.general.size());
        // rbp first: the trampoline is a frame like any other, for profilers and the unwind information. Each
        // instruction that builds it is recorded as it is emitted (FrameDescription.hpp). The frame pointer
        // is established once the fixed allocation is made, as the saved rbp's address (so the rbp chain
        // holds), `pushed + floatArea` above rsp (a multiple of 16: the float area aligns it); the XMM saves
        // follow, above rsp, which is where Windows' unwinder reads them from: the frame pointer less that
        // offset.
        buffer.recordFrame(ReturnAddressSigning::None);
        // The landing pad of an indirect call: the host calls the trampoline through a pointer.
        assembler.emit(Mnemonic::Endbr64, {});
        assembler.emit(Mnemonic::Push64R, { gpr(Gpr::Rbp) });
        buffer.recordUnwind(UnwindOperation::PushNonvolatile, std::to_underlying(Gpr::Rbp), 0);
        for (auto const reg: saves.general)
        {
            assembler.emit(Mnemonic::Push64R, { gpr(reg) });
            buffer.recordUnwind(UnwindOperation::PushNonvolatile, std::to_underlying(reg), 0);
        }
        // Never empty: it holds the shadow-stack slot at least.
        assembler.emit(Mnemonic::Sub64RI, { gpr(Gpr::Rsp), immediate(floatArea) });
        buffer.recordUnwind(
            x86AllocationOf(static_cast<uint64_t>(floatArea)), 0, static_cast<uint32_t>(floatArea));
        assembler.emit(Mnemonic::Lea64RM, { gpr(Gpr::Rbp), at(Gpr::Rsp, pushed + floatArea) });
        buffer.recordUnwind(UnwindOperation::SetFramePointer,
                            std::to_underlying(Gpr::Rbp),
                            static_cast<uint32_t>(pushed + floatArea));
        for (auto const [index, reg]: core::views::enumerate(saves.floats))
        {
            auto const offset = saves.floatSaveOffset(static_cast<std::size_t>(index));
            assembler.emit(Mnemonic::MovapsMR, { at(Gpr::Rsp, offset), xmm(reg) });
            buffer.recordUnwind(
                UnwindOperation::SaveXmm128, std::to_underlying(reg), static_cast<uint32_t>(offset));
        }
        if (save == SlotSave::Deferred)
            return;
        // The shadow-stack pointer, read once into the frame's slot, which entryStackPointer will point at
        // (no push or allocation follows): 0 where shadow stacks are off, where rdsspq is a NOP
        // (ShadowStack.hpp). Its store goes through rsp, never through r15, which is still the caller's. rax
        // is no argument register of either host convention, so no parameter is lost.
        assembler.emit(Mnemonic::Xor32RR, { gpr(Gpr::Rax), gpr(Gpr::Rax) });
        assembler.emit(Mnemonic::Rdsspq, { gpr(Gpr::Rax) });
        assembler.emit(
            Mnemonic::Mov64MR,
            { at(Gpr::Rsp, static_cast<int64_t>(machine::SavedShadowStackPointerOffset)), gpr(Gpr::Rax) });
    }

    /// A typed entry's read of the shadow-stack pointer into the slot buildTrampolineFrame() left it
    /// (SlotSave::Deferred), once r15 holds the execution state: the trampoline's save, its rdsspq skipped
    /// where the state says the process runs on no shadow stack (compiler::ShadowStackSave::Skipped), whose
    /// slot then holds the 0 rdsspq would have read. rdsspq is microcoded on Zen 5 even where shadow stacks
    /// are off, about two cycles of every typed call; the compare is one load of a line the entry's caller
    /// just wrote. rax is no argument register of either host convention, so no parameter is lost.
    void saveShadowStackPointer(Assembler& assembler)
    {
        static_assert(std::to_underlying(ShadowStackSave::Skipped) == 0 && sizeof(ShadowStackSave) == 1,
                      "the entry compares the save's byte with 0");
        auto const rax = gpr(Gpr::Rax);
        auto const skipped = assembler.label();
        assembler.emit(Mnemonic::Xor32RR, { rax, rax });
        assembler.emit(
            Mnemonic::Cmp8MI,
            { at(Gpr::R15, static_cast<int64_t>(layoutOf(ExecutionStateField::ShadowStackSave).offset)),
              immediate(0) });
        assembler.jumpTo(skipped, ConditionCode::Equal);
        assembler.emit(Mnemonic::Rdsspq, { rax });
        assembler.bind(skipped);
        assembler.emit(Mnemonic::Mov64MR,
                       { at(Gpr::Rsp, static_cast<int64_t>(machine::SavedShadowStackPointerOffset)), rax });
    }

    /// Records where a fault resumes, @p resume, and where the trap exit resets rsp to, the frame's bottom,
    /// in the execution state r15 points at, through @p scratch.
    void recordEntry(Assembler& assembler, machine::CodeLabel resume, Gpr scratch)
    {
        auto const resumeLabels = std::array { resume };
        auto const resumeAddress =
            std::array { gpr(scratch), MachineOperand { machine::ConstantOperand { .slot = 0 } } };
        assembler.emit(Mnemonic::Lea64RM, resumeAddress, resumeLabels);
        assembler.emit(
            Mnemonic::Mov64MR,
            { at(Gpr::R15, static_cast<int64_t>(layoutOf(ExecutionStateField::FaultResume).offset)),
              gpr(scratch) });
        assembler.emit(
            Mnemonic::Mov64MR,
            { at(Gpr::R15, static_cast<int64_t>(layoutOf(ExecutionStateField::EntryStackPointer).offset)),
              gpr(Gpr::Rsp) });
    }

    /// Leaves through @p trapExit where a trap is pending: at the return site of the call into generated
    /// code, on a normal return or where a fault resumed.
    void leaveOnPending(Assembler& assembler, machine::CodeLabel trapExit)
    {
        assembler.emit(Mnemonic::Cmp8MI,
                       { at(Gpr::R15,
                            static_cast<int64_t>(layoutOf(ExecutionStateField::Pending).offset)
                                + static_cast<int64_t>(layoutOf(PendingAbruptField::Kind).offset)),
                         immediate(std::to_underlying(PendingKind::None)) });
        assembler.jumpTo(trapExit, ConditionCode::NotEqual);
    }
} // namespace

void X64Target::emitEntryTrampoline(machine::CodeBuffer& buffer, machine::CodeLabel trapExit) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto assembler = Assembler { buffer, {}, nullptr };
    auto const& host = x86_64::conventionRow(_host);
    auto const saves = hostSavesOf(host, memory);
    auto const floatArea = saves.floatAreaBytes();
    auto const pushed = WordBytes * static_cast<int64_t>(saves.general.size());
    buildTrampolineFrame(assembler, buffer, saves, SlotSave::Now);
    // The parameters, where the host convention passed them: a register, or the caller's stack above the
    // return address and the saved rbp.
    auto const parameters = std::pmr::vector<Type>(EntryParameterTargets.size(), Type::Pointer, &memory);
    auto const result = std::array { Type::I32 };
    auto const assignment = machine::assignCall(host, parameters, result, memory);
    Require(!assignment.resultPointer.has_value());
    for (auto const [index, target]: core::views::enumerate(EntryParameterTargets))
    {
        auto const& location = assignment.arguments.locations[static_cast<std::size_t>(index)];
        if (auto const* reg = std::get_if<PhysicalRegister>(&location))
        {
            Require(!std::ranges::contains(host.integerArguments, physical(target)));
            assembler.emit(Mnemonic::Mov64RR, { gpr(target), operandOf(*reg) });
        }
        else
        {
            auto const above = static_cast<int64_t>(X64StackRule.returnAddressBytes)
                               + static_cast<int64_t>(X64StackRule.framePointerBytes);
            auto const offset = above + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes);
            assembler.emit(Mnemonic::Mov64RM, { gpr(target), at(Gpr::Rbp, offset) });
        }
    }
    // Where a fault at a site resumes (ExecutionState::faultResume): the call's return site, which the
    // shadow stack holds while generated code runs, so that Windows admits the continuation under enforced
    // CET (its context-IP validation admits a target found on the shadow stack, and pops past it; a jump
    // target in generated code it refuses with a fail-fast). rcx is none of EntryParameterTargets, and the
    // parameters are read.
    // And where the trap exit resets rsp to: below every save, so that both ways out restore from one layout;
    // the shadow-stack slot lies there.
    auto const resume = assembler.label();
    recordEntry(assembler, resume, Gpr::Rcx);
    assembler.emit(Mnemonic::Call64R, { gpr(Gpr::Rax) });
    // The return site: a normal return, or a fault resumed here with a trap pending (the fault handler wrote
    // it before resuming; nothing else is pending on a return, which every entry begins with none), which
    // leaves through the trap exit. r15 is pinned, so it still points at the state either way.
    assembler.bind(resume);
    leaveOnPending(assembler, trapExit);
    auto const status = operandOf(host.integerResults[0]);
    assembler.emit(Mnemonic::Xor32RR, { status, status });
    auto const restore = assembler.label();
    assembler.bind(restore);
    for (auto const [index, reg]: core::views::enumerate(saves.floats))
        assembler.emit(Mnemonic::MovapsRM,
                       { xmm(reg), at(Gpr::Rsp, saves.floatSaveOffset(static_cast<std::size_t>(index))) });
    // The canonical epilogue: rsp back to the pushes over the float area (the trap exit resumes here with rsp
    // at entryStackPointer, the frame's bottom, too); the pops; ret.
    releaseStack(assembler, static_cast<uint64_t>(floatArea), pushed);
    for (auto const reg: saves.general | std::views::reverse)
        assembler.emit(Mnemonic::Pop64R, { gpr(reg) });
    assembler.emit(Mnemonic::Pop64R, { gpr(Gpr::Rbp) });
    assembler.emit(Mnemonic::Ret, {});
    // The trap exit: only generated frames lie between it and the trampoline, so resetting rsp skips no C++
    // frame (P5 Decision "Traps never skip a C++ frame"). r15 is pinned, so it still points at the state.
    // rbp first, which the generated frames left as theirs (the unwinder finds the frame through it), then
    // rsp: rbp never points below rsp, so a signal or an exception taken in between pushes its frame below
    // every frame a walker may still follow from rbp, and from the trampoline's frame pointer on the
    // unwinder recovers its caller. r11, rax and rcx are volatile in both host conventions and hold nothing
    // here. A landing pad first, so that an indirect jump may enter it as well as the generated direct ones
    // (a fault resumes at the return site above, not here).
    for (auto const scratch: { Gpr::R11, Gpr::Rax, Gpr::Rcx })
        Require(!host.calleeSaved.contains(physical(scratch)));
    assembler.bind(trapExit);
    assembler.emit(Mnemonic::Endbr64, {});
    assembler.emit(
        Mnemonic::Mov64RM,
        { gpr(Gpr::R11),
          at(Gpr::R15, static_cast<int64_t>(layoutOf(ExecutionStateField::EntryStackPointer).offset)) });
    assembler.emit(Mnemonic::Lea64RM, { gpr(Gpr::Rbp), at(Gpr::R11, pushed + floatArea) });
    assembler.emit(Mnemonic::Mov64RR, { gpr(Gpr::Rsp), gpr(Gpr::R11) });
    emitShadowStackUnwind(assembler);
    assembler.emit(Mnemonic::Mov32RI, { status, immediate(std::to_underlying(EntryStatus::Pending)) });
    assembler.jumpTo(restore);
    buffer.closeFrame();
    Require(!assembler.failure().has_value());
}

std::expected<void, CompileError> X64Target::emitEntryAdapter(binary::FuncType const& type,
                                                              machine::CodeBuffer& buffer) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto assembler = Assembler { buffer, {}, nullptr };
    auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
        assembler.emit(mnemonic, operands);
    };
    auto const layout = adapterLayoutOf(type, memory);
    auto const& assignment = layout.assignment;
    auto const& parameters = layout.parameters;
    auto const& results = layout.results;
    auto const hidden = assignment.resultPointer.has_value() ? std::size_t { 1 } : 0;
    auto const resultArea = layout.resultArea;
    auto const valuesSlot = layout.valuesSlot;
    auto const functionSlot = layout.functionSlot;
    auto const frameBytes = layout.frameBytes;
    buffer.recordFrame(ReturnAddressSigning::None);
    // The landing pad of an indirect call: the trampoline calls the adapter through a register.
    emit(Mnemonic::Endbr64, {});
    emit(Mnemonic::Push64R, { gpr(Gpr::Rbp) });
    buffer.recordUnwind(UnwindOperation::PushNonvolatile, std::to_underlying(Gpr::Rbp), 0);
    emit(Mnemonic::Mov64RR, { gpr(Gpr::Rbp), gpr(Gpr::Rsp) });
    buffer.recordUnwind(UnwindOperation::SetFramePointer, std::to_underlying(Gpr::Rbp), 0);
    // Neither rax nor rcx is an input of the adapter's (rcx's argument is loaded after), so they may count
    // and walk the probe loop of a frame past a page. Below the frame: the return address of the call into
    // the function.
    allocateStack(assembler,
                  StackAllocation { .bytes = static_cast<uint64_t>(frameBytes),
                                    .below = X64StackRule.returnAddressBytes },
                  Gpr::Rax,
                  Gpr::Rcx);
    buffer.recordUnwind(
        x86AllocationOf(static_cast<uint64_t>(frameBytes)), 0, static_cast<uint32_t>(frameBytes));
    emit(Mnemonic::Mov64MR, { at(Gpr::Rsp, valuesSlot), gpr(AdapterValues) });
    emit(Mnemonic::Mov64MR, { at(Gpr::Rsp, functionSlot), gpr(AdapterFunction) });
    // The arguments, each from its cell. rax and r11 are no argument register of the internal convention,
    // nor is xmm15, so they carry what goes to the stack.
    for (auto const [index, parameter]: core::views::enumerate(parameters))
    {
        auto const cell = CellBytes * static_cast<int64_t>(index);
        auto const& location = assignment.arguments.locations[hidden + static_cast<std::size_t>(index)];
        auto const* reg = std::get_if<PhysicalRegister>(&location);
        if (parameter == Type::Ref)
        {
            auto const word = reg != nullptr ? *reg : physical(Gpr::Rax);
            refWordFromCell(
                emit,
                [&](RefRegister which, machine::OperandRole /*role*/) {
                    return which == RefRegister::Word ? operandOf(word) : gpr(Gpr::R11);
                },
                at(AdapterValues, cell),
                at(AdapterValues, cell + WordBytes));
            if (reg == nullptr)
                emit(Mnemonic::Mov64MR,
                     { at(Gpr::Rsp, static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)),
                       gpr(Gpr::Rax) });
        }
        else if (reg != nullptr)
            emit(valueFormOf(parameter).load, { operandOf(*reg), at(AdapterValues, cell) });
        else if (machine::hostCellFormOf(parameter) == machine::HostCellForm::TwoWords)
        {
            // A vector's cell is its 16 bytes: copied whole, through xmm15.
            emit(valueFormOf(parameter).load, { xmm(Xmm::Xmm15), at(AdapterValues, cell) });
            emit(valueFormOf(parameter).store,
                 { at(Gpr::Rsp, static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)),
                   xmm(Xmm::Xmm15) });
        }
        else
        {
            // A cell's first word holds every other value's bits, zero-extended: copied whole.
            emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), at(AdapterValues, cell) });
            emit(Mnemonic::Mov64MR,
                 { at(Gpr::Rsp, static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)),
                   gpr(Gpr::Rax) });
        }
    }
    if (hidden != 0)
    {
        // The internal convention passes the result area's pointer first, in its first argument register.
        auto const* pointer = std::get_if<PhysicalRegister>(&*assignment.resultPointer);
        Require(pointer != nullptr);
        emit(Mnemonic::Lea64RM, { operandOf(*pointer), at(Gpr::Rsp, resultArea) });
    }
    emit(Mnemonic::Call64M, { at(Gpr::Rsp, functionSlot) });
    // The callee popped its stack arguments (callee-pop, P5b Decision D7): the frame's bottom again, where
    // the slots below are read from.
    if (auto const popped = poppedBytesOf(WasmInternalConvention, parameters, results, memory); popped != 0)
        emit(Mnemonic::Sub64RI, { gpr(Gpr::Rsp), immediate(popped) });
    // The results, each into its cell as it is read, so that a register it came in is free once written.
    // r9 and r11 return no result of the internal convention, nor does xmm15.
    emit(Mnemonic::Mov64RM, { gpr(AdapterValues), at(Gpr::Rsp, valuesSlot) });
    for (auto const [index, location]: core::views::enumerate(assignment.results.locations))
    {
        auto const result = results[static_cast<std::size_t>(index)];
        auto const cell = CellBytes * static_cast<int64_t>(index);
        auto const* reg = std::get_if<PhysicalRegister>(&location);
        auto const scratch = machine::registerClassOf(result) == RegisterClass::Float ? physical(Xmm::Xmm15)
                                                                                      : physical(Gpr::R11);
        auto const source = reg != nullptr ? *reg : scratch;
        if (reg == nullptr)
            emit(valueFormOf(result).load,
                 { operandOf(source),
                   at(Gpr::Rsp,
                      resultArea + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)) });
        if (result == Type::Ref)
        {
            refWordToCell(
                emit,
                [&](RefRegister which, machine::OperandRole /*role*/) {
                    return which == RefRegister::Word ? operandOf(source) : gpr(Gpr::R9);
                },
                at(AdapterValues, cell),
                at(AdapterValues, cell + WordBytes));
            continue;
        }
        emit(Mnemonic::Mov64MI32, { at(AdapterValues, cell), immediate(0) });
        emit(Mnemonic::Mov64MI32, { at(AdapterValues, cell + WordBytes), immediate(0) });
        emit(valueFormOf(result).store, { at(AdapterValues, cell), operandOf(source) });
    }
    // The canonical epilogue: rsp back over the frame (at its bottom again, above), the pop, ret.
    releaseStack(assembler, static_cast<uint64_t>(frameBytes), 0);
    emit(Mnemonic::Pop64R, { gpr(Gpr::Rbp) });
    emit(Mnemonic::Ret, {});
    buffer.closeFrame();
    Require(!assembler.failure().has_value());
    return {};
}

uint64_t X64Target::entryAdapterAreaBytes(binary::FuncType const& type) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    return static_cast<uint64_t>(adapterLayoutOf(type, memory).areaBytes());
}

namespace
{
    [[nodiscard]] std::optional<TypedEntryLayout> typedLayoutOf(binary::FuncType const& type,
                                                                machine::ConventionRow const& host,
                                                                std::pmr::memory_resource& memory)
    {
        auto const typesOf = [&](std::span<binary::ValueType const> values) {
            auto types = std::pmr::vector<Type> { &memory };
            for (auto const& value: values)
                types.push_back(typeOf(value));
            return types;
        };
        return typedEntryLayoutOf(
            typesOf(type.params), typesOf(type.results), WasmInternalConvention, host, memory);
    }

    /// The record's register while a typed entry runs its own code, and the function's: argument registers of
    /// neither host convention, nor of the internal one.
    constexpr auto EntryRecord = Gpr::R10;
    constexpr auto EntryFunction = Gpr::R11;

    [[nodiscard]] MachineOperand recordAt(std::size_t offset) noexcept
    {
        return at(EntryRecord, static_cast<int64_t>(offset));
    }

    /// A typed entry's area, reached from the frame pointer, which the function's pop of its stack arguments
    /// does not move.
    struct TypedEntryArea
    {
        TypedEntryLayout const* layout = nullptr; ///< The entry's layout.
        int64_t below = 0;                        ///< How far below the frame pointer the area's bottom lies.

        /// The operand at @p offset from the area's bottom.
        [[nodiscard]] MachineOperand at(int64_t offset) const noexcept
        {
            return x86_64::at(Gpr::Rbp, offset - below);
        }

        /// The word the host's argument @p index is kept in, the record's first.
        [[nodiscard]] MachineOperand wordAt(std::size_t index) const noexcept
        {
            return at(static_cast<int64_t>(layout->wordsAt) + (WordBytes * static_cast<int64_t>(index)));
        }
    };

    /// Where a typed entry that moves its arguments in registers keeps the record across the call, when its
    /// results come back in cells: a register the host's conventions and the internal one both preserve,
    /// which the entry's frame saves and restores.
    constexpr auto KeptRecord = Gpr::Rbx;

    /// Whether every argument of @p layout moves straight from the host's register to the function's, as
    /// movesInRegisters() asks and wider: a v128, which the host passes by pointer, is loaded from it before
    /// any other move, so onto no register a host argument is in; and results in cells are stored from the
    /// function's registers through the record kept in KeptRecord. Only a function argument or result in
    /// memory takes the area.
    [[nodiscard]] bool x64MovesInRegisters(TypedEntryLayout const& layout) noexcept
    {
        if (layout.internal.arguments.memoryBytes != 0
            || layout.internal.arguments.locations.size() != layout.parameters.size()
            || !std::ranges::all_of(layout.internal.results.locations, [](auto const& location) {
                   return std::holds_alternative<PhysicalRegister>(location);
               }))
            return false;
        for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
        {
            auto const position = static_cast<std::size_t>(index);
            auto const& target = layout.internal.arguments.locations[position];
            if (!std::holds_alternative<PhysicalRegister>(layout.host.locations[position + 1])
                || !std::holds_alternative<PhysicalRegister>(target))
                return false;
            auto const later = parameter == Type::V128
                                   ? std::span { layout.host.locations }
                                   : std::span { layout.host.locations }.subspan(position + 2);
            if (std::ranges::contains(later, target))
                return false;
        }
        return true;
    }

    /// Moves every argument of @p layout straight to the function's register for it (x64MovesInRegisters()):
    /// the v128s first, each loaded from the pointer the host passed, then the others in order.
    void moveArgumentsInRegisters(Assembler& assembler, TypedEntryLayout const& layout)
    {
        for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
        {
            if (parameter != Type::V128)
                continue;
            auto const position = static_cast<std::size_t>(index);
            auto const from = std::get<PhysicalRegister>(layout.host.locations[position + 1]);
            auto const to = std::get<PhysicalRegister>(layout.internal.arguments.locations[position]);
            assembler.emit(valueFormOf(Type::V128).load,
                           { operandOf(to), at(static_cast<Gpr>(from.number)) });
        }
        for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
        {
            auto const position = static_cast<std::size_t>(index);
            if (parameter == Type::V128)
                continue;
            auto const from = std::get<PhysicalRegister>(layout.host.locations[position + 1]);
            auto const to = std::get<PhysicalRegister>(layout.internal.arguments.locations[position]);
            if (from != to)
                assembler.emit(machine::registerClassOf(parameter) == RegisterClass::Float
                                   ? Mnemonic::MovapsRR
                                   : Mnemonic::Mov64RR,
                               { operandOf(to), operandOf(from) });
        }
    }

    /// Passes every argument through @p area: its word first, then from there to the function's place for
    /// it, so that there is no order of moves to find, whatever the two conventions share.
    void passArgumentsThroughArea(Assembler& assembler, TypedEntryArea const& area)
    {
        auto const& layout = *area.layout;
        auto const hidden = layout.internal.arguments.locations.size() - layout.parameters.size();
        for (auto const [index, location]: core::views::enumerate(layout.host.locations))
        {
            auto const position = static_cast<std::size_t>(index);
            if (position == 0)
                assembler.emit(Mnemonic::Mov64MR, { area.wordAt(0), gpr(EntryRecord) });
            else if (auto const* reg = std::get_if<PhysicalRegister>(&location))
                assembler.emit(valueFormOf(layout.hostParameters[position]).store,
                               { area.wordAt(position), operandOf(*reg) });
            else
            {
                auto const above = static_cast<int64_t>(X64StackRule.returnAddressBytes)
                                   + static_cast<int64_t>(X64StackRule.framePointerBytes);
                assembler.emit(
                    Mnemonic::Mov64RM,
                    { gpr(Gpr::Rax),
                      at(Gpr::Rbp,
                         above + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)) });
                assembler.emit(Mnemonic::Mov64MR, { area.wordAt(position), gpr(Gpr::Rax) });
            }
        }
        for (auto const [index, parameter]: core::views::enumerate(layout.parameters))
        {
            auto const position = static_cast<std::size_t>(index);
            auto const& location = layout.internal.arguments.locations[hidden + position];
            auto const* reg = std::get_if<PhysicalRegister>(&location);
            auto const vector = parameter == Type::V128;
            if (vector)
                assembler.emit(Mnemonic::Mov64RM, { gpr(Gpr::Rax), area.wordAt(position + 1) });
            auto const source = vector ? at(Gpr::Rax) : area.wordAt(position + 1);
            if (reg != nullptr)
            {
                assembler.emit(valueFormOf(parameter).load, { operandOf(*reg), source });
                continue;
            }
            auto const target = area.at(static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes));
            auto const form = valueFormOf(vector ? Type::V128 : Type::I64);
            auto const through = vector ? xmm(Xmm::Xmm15) : gpr(Gpr::Rax);
            assembler.emit(form.load, { through, source });
            assembler.emit(form.store, { target, through });
        }
        if (hidden != 0)
        {
            auto const* pointer = std::get_if<PhysicalRegister>(&*layout.internal.resultPointer);
            Require(pointer != nullptr);
            assembler.emit(Mnemonic::Lea64RM,
                           { operandOf(*pointer), area.at(static_cast<int64_t>(layout.resultArea)) });
        }
    }

    /// Stores every result of the function into its cell of the record's, whose pointer @p kept holds: the
    /// area's first word, or KeptRecord. A cell gets its value's bytes alone, which is all TypedCall reads of
    /// it.
    void storeResultCells(Assembler& assembler, TypedEntryArea const& area, MachineOperand const& kept)
    {
        auto const& layout = *area.layout;
        // Each result into its cell as it is read. r10 and r11 return no result of the internal convention,
        // nor does xmm15.
        assembler.emit(std::holds_alternative<machine::RegisterOperand>(kept) ? Mnemonic::Mov64RR
                                                                              : Mnemonic::Mov64RM,
                       { gpr(EntryRecord), kept });
        assembler.emit(Mnemonic::Mov64RM,
                       { gpr(EntryRecord), recordAt(offsetof(TypedEntryRecord, results)) });
        for (auto const [index, location]: core::views::enumerate(layout.internal.results.locations))
        {
            auto const result = layout.results[static_cast<std::size_t>(index)];
            auto const cell = CellBytes * static_cast<int64_t>(index);
            auto const* reg = std::get_if<PhysicalRegister>(&location);
            auto const isFloat = machine::registerClassOf(result) == RegisterClass::Float;
            auto const scratch = isFloat ? physical(Xmm::Xmm15) : physical(Gpr::R11);
            auto const source = reg != nullptr ? *reg : scratch;
            if (reg == nullptr)
                assembler.emit(
                    valueFormOf(result).load,
                    { operandOf(source),
                      area.at(static_cast<int64_t>(layout.resultArea)
                              + static_cast<int64_t>(std::get<machine::StackOffset>(location).bytes)) });
            assembler.emit(valueFormOf(result).store,
                           { recordAt(static_cast<std::size_t>(cell)), operandOf(source) });
        }
    }
} // namespace

bool X64Target::hasTypedEntry(binary::FuncType const& type) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    return typedLayoutOf(type, x86_64::conventionRow(_host), memory).has_value();
}

void X64Target::emitHostAdapter(std::span<intermediate::Type const> parameters,
                                std::span<intermediate::Type const> results,
                                machine::CodeBuffer& buffer,
                                machine::CodeLabel label) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    buffer.recordFrame(ReturnAddressSigning::None);
    auto assembler = Assembler { buffer, {}, nullptr };
    x86_64::emitHostAdapter(assembler, buffer, conventions(), parameters, results, label, memory);
}

void X64Target::emitTypedEntry(binary::FuncType const& type,
                               machine::CodeBuffer& buffer,
                               machine::CodeLabel trapExit) const
{
    auto memory = std::pmr::unsynchronized_pool_resource {};
    auto const& host = x86_64::conventionRow(_host);
    auto const layout = typedLayoutOf(type, host, memory);
    Require(layout.has_value()); // hasTypedEntry()
    auto assembler = Assembler { buffer, {}, nullptr };
    auto const emit = [&](Mnemonic mnemonic, std::initializer_list<MachineOperand> operands) {
        assembler.emit(mnemonic, operands);
    };
    auto const saves = hostSavesOf(host, memory);
    auto const floatArea = saves.floatAreaBytes();
    auto const pushed = WordBytes * static_cast<int64_t>(saves.general.size());
    auto const direct = x64MovesInRegisters(*layout);
    // Where the record is kept in KeptRecord across the call, the entry's exit gives the host its own back.
    auto const keepsRecord = direct && layout->result == TypedEntryResult::Cells;
    auto const area = direct ? int64_t { 0 } : static_cast<int64_t>(layout->areaBytes);
    buildTrampolineFrame(assembler, buffer, saves, SlotSave::Deferred);
    // The record out of the argument registers, then the pinned registers from it, then the shadow-stack
    // pointer as the state says, before anything can leave through the trap exit.
    auto const* record = std::get_if<PhysicalRegister>(layout->host.locations.data());
    Require(record != nullptr);
    emit(Mnemonic::Mov64RR, { gpr(EntryRecord), operandOf(*record) });
    emit(Mnemonic::Mov64RM, { gpr(Gpr::R15), recordAt(offsetof(TypedEntryRecord, state)) });
    emit(Mnemonic::Mov64RM, { gpr(Gpr::R14), recordAt(offsetof(TypedEntryRecord, context)) });
    saveShadowStackPointer(assembler);
    auto const resume = assembler.label();
    recordEntry(assembler, resume, EntryFunction);
    auto const frame = TypedEntryArea { .layout = &*layout, .below = pushed + floatArea + area };
    if (direct)
    {
        moveArgumentsInRegisters(assembler, *layout);
        if (keepsRecord)
        {
            Require(std::ranges::contains(saves.general, KeptRecord)
                    && WasmInternalConvention.calleeSaved.contains(physical(KeptRecord)));
            emit(Mnemonic::Mov64RR, { gpr(KeptRecord), gpr(EntryRecord) });
        }
    }
    else
    {
        allocateStack(assembler,
                      StackAllocation { .bytes = static_cast<uint64_t>(area),
                                        .below = X64StackRule.returnAddressBytes },
                      Gpr::Rax,
                      Gpr::R11);
        buffer.recordUnwind(x86AllocationOf(static_cast<uint64_t>(area)), 0, static_cast<uint32_t>(area));
        passArgumentsThroughArea(assembler, frame);
    }
    emit(Mnemonic::Mov64RM, { gpr(EntryFunction), recordAt(offsetof(TypedEntryRecord, function)) });
    emit(Mnemonic::Call64R, { gpr(EntryFunction) });
    assembler.bind(resume);
    leaveOnPending(assembler, trapExit);
    if (layout->result == TypedEntryResult::Cells)
    {
        storeResultCells(assembler, frame, direct ? gpr(KeptRecord) : frame.wordAt(0));
    }
    // What the function's return did not give back: the pinned registers, which this entry set, and those the
    // host's convention preserves and the internal one does not. Each from its save, by the frame pointer.
    for (auto const [index, reg]: core::views::enumerate(saves.general))
        if (reg == Gpr::R14 || reg == Gpr::R15 || !WasmInternalConvention.calleeSaved.contains(physical(reg))
            || (keepsRecord && reg == KeptRecord))
            emit(Mnemonic::Mov64RM,
                 { gpr(reg), at(Gpr::Rbp, -(WordBytes * (static_cast<int64_t>(index) + 1))) });
    for (auto const [index, reg]: core::views::enumerate(saves.floats))
        if (!WasmInternalConvention.calleeSaved.contains(physical(reg)))
            emit(Mnemonic::MovapsRM,
                 { xmm(reg),
                   at(Gpr::Rbp,
                      saves.floatSaveOffset(static_cast<std::size_t>(index)) - (pushed + floatArea)) });
    emit(Mnemonic::Lea64RM, { gpr(Gpr::Rsp), at(Gpr::Rbp) });
    emit(Mnemonic::Pop64R, { gpr(Gpr::Rbp) });
    emit(Mnemonic::Ret, {});
    buffer.closeFrame();
    Require(!assembler.failure().has_value());
}

} // namespace isoline::compiler::x86_64
