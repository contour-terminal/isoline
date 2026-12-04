// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/testing/UnwindProbeCode.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/WindowsUnwind.hpp>
#include <isoline/execution/testing/SystemCodeMemory.hpp>
#include <isoline/platform/Platform.hpp>

namespace isoline::execution::testing
{

namespace
{
    using compiler::UnwindOperation;
    using compiler::UnwindRecord;

    /// Where outer starts: off the mapping's first bytes (UBSan reads before an indirect call's target), and
    /// a call target Control Flow Guard can mark.
    constexpr auto OuterOffset = uint32_t { 16 };

    /// The stack pointer, and the zero register, in a register field.
    constexpr auto Sp = uint32_t { 31 };
    constexpr auto Fp = uint32_t { 29 };
    constexpr auto Lr = uint32_t { 30 };

    /// The scratch register a d<n> sentinel is built in: caller-saved, and not an argument.
    constexpr auto Scratch = uint32_t { 9 };

    /// One callee-saved pair a function stores: its file, its first register, its offset from the stack
    /// pointer after the frame record's push.
    struct SavedPair
    {
        ProbeRegisterFile file = ProbeRegisterFile::General; ///< x or d.
        uint32_t first = 0;                                  ///< Its first register.
        uint32_t offset = 0;                                 ///< Where it lies above sp.
    };

    /// What outer saves: every callee-saved pair, above its frame record.
    constexpr auto OuterPairs = std::to_array<SavedPair>({
        { .file = ProbeRegisterFile::General, .first = 19, .offset = 16 },
        { .file = ProbeRegisterFile::General, .first = 21, .offset = 32 },
        { .file = ProbeRegisterFile::General, .first = 23, .offset = 48 },
        { .file = ProbeRegisterFile::General, .first = 25, .offset = 64 },
        { .file = ProbeRegisterFile::General, .first = 27, .offset = 80 },
        { .file = ProbeRegisterFile::Float, .first = 8, .offset = 96 },
        { .file = ProbeRegisterFile::Float, .first = 10, .offset = 112 },
        { .file = ProbeRegisterFile::Float, .first = 12, .offset = 128 },
        { .file = ProbeRegisterFile::Float, .first = 14, .offset = 144 },
    });

    /// outer's frame: its record and its pairs.
    constexpr auto OuterSaveBytes = uint32_t { 160 };

    /// What probe saves: one pair of each file.
    constexpr auto ProbePairs = std::to_array<SavedPair>({
        { .file = ProbeRegisterFile::General, .first = 19, .offset = 16 },
        { .file = ProbeRegisterFile::Float, .first = 8, .offset = 32 },
    });

    /// arm64 instruction words (the Arm ARM's encodings).
    namespace a64
    {
        /// imm7 of a pair's scaled offset.
        [[nodiscard]] constexpr uint32_t pairOffset(int32_t offset) noexcept
        {
            return (static_cast<uint32_t>(offset / 8) & 0x7fU) << 15;
        }

        /// stp/ldp x<first>, x<second>, [sp, ...] or d<first>, d<second>: @p base the form's opcode bits.
        [[nodiscard]] constexpr uint32_t pair(uint32_t base,
                                              uint32_t first,
                                              uint32_t second,
                                              int32_t offset) noexcept
        {
            return base | pairOffset(offset) | (second << 10) | (Sp << 5) | first;
        }

        constexpr auto StpPreIndex = uint32_t { 0xa980'0000 };  ///< stp x, x, [sp, #imm]!
        constexpr auto StpOffset = uint32_t { 0xa900'0000 };    ///< stp x, x, [sp, #imm]
        constexpr auto LdpPostIndex = uint32_t { 0xa8c0'0000 }; ///< ldp x, x, [sp], #imm
        constexpr auto LdpOffset = uint32_t { 0xa940'0000 };    ///< ldp x, x, [sp, #imm]
        constexpr auto StpDOffset = uint32_t { 0x6d00'0000 };   ///< stp d, d, [sp, #imm]
        constexpr auto LdpDOffset = uint32_t { 0x6d40'0000 };   ///< ldp d, d, [sp, #imm]
        constexpr auto MovX29Sp = uint32_t { 0x9100'03fd };     ///< mov x29, sp
        constexpr auto MovX0X29 = uint32_t { 0xaa1d'03e0 };     ///< mov x0, x29
        constexpr auto Ret = uint32_t { 0xd65f'03c0 };          ///< ret
        constexpr auto Xpaclri = uint32_t { 0xd503'20ff };      ///< xpaclri (HINT #7)
        constexpr auto MovX16X30 = uint32_t { 0xaa1e'03f0 };    ///< mov x16, x30
        constexpr auto MovX30X0 = uint32_t { 0xaa00'03fe };     ///< mov x30, x0
        constexpr auto MovX0X30 = uint32_t { 0xaa1e'03e0 };     ///< mov x0, x30
        constexpr auto MovX30X16 = uint32_t { 0xaa10'03fe };    ///< mov x30, x16
        constexpr auto LslX16X15By4 = uint32_t { 0xd37c'edf0 }; ///< lsl x16, x15, #4
        constexpr auto MovX17Sp = uint32_t { 0x9100'03f1 };     ///< mov x17, sp
        constexpr auto SubX17Page = uint32_t { 0xd140'0631 };   ///< sub x17, x17, #1, lsl #12
        constexpr auto SubsX16Page = uint32_t { 0xf140'0610 };  ///< subs x16, x16, #1, lsl #12
        constexpr auto LdrXzrX17 = uint32_t { 0xf940'023f };    ///< ldr xzr, [x17]
        constexpr auto BgtBack3 = uint32_t { 0x54ff'ffac };     ///< b.gt .-12

        /// bl .+@p distance (a multiple of 4, within ±128 MiB).
        [[nodiscard]] constexpr uint32_t bl(int64_t distance) noexcept
        {
            return 0x9400'0000 | (static_cast<uint32_t>(distance / 4) & 0x03ff'ffffU);
        }

        /// blr x<target>.
        [[nodiscard]] constexpr uint32_t blr(uint32_t target) noexcept
        {
            return 0xd63f'0000 | (target << 5);
        }

        /// sub sp, sp, #bytes, or add (@p base): imm12, shifted by 12 past 4095 (Require: one of them holds
        /// it).
        [[nodiscard]] uint32_t adjustSp(uint32_t base, uint32_t bytes)
        {
            if (bytes < 0x1000)
                return base | (bytes << 10) | (Sp << 5) | Sp;
            Require(bytes % 0x1000 == 0 && bytes / 0x1000 < 0x1000);
            return base | (1U << 22) | ((bytes / 0x1000) << 10) | (Sp << 5) | Sp;
        }

        constexpr auto SubSp = uint32_t { 0xd100'0000 }; ///< sub (immediate), 64-bit.
        constexpr auto AddSp = uint32_t { 0x9100'0000 }; ///< add (immediate), 64-bit.

        /// movz x<rd>, #imm16, lsl #(16·hw).
        [[nodiscard]] constexpr uint32_t movz(uint32_t rd, uint32_t imm16, uint32_t hw) noexcept
        {
            return 0xd280'0000 | (hw << 21) | (imm16 << 5) | rd;
        }

        /// movk x<rd>, #imm16, lsl #(16·hw).
        [[nodiscard]] constexpr uint32_t movk(uint32_t rd, uint32_t imm16, uint32_t hw) noexcept
        {
            return 0xf280'0000 | (hw << 21) | (imm16 << 5) | rd;
        }

        /// fmov d<rd>, x<rn>.
        [[nodiscard]] constexpr uint32_t fmovDX(uint32_t rd, uint32_t rn) noexcept
        {
            return 0x9e67'0000 | (rn << 5) | rd;
        }
    } // namespace a64

    /// The instructions of one function, and the records of its prologue.
    class Function
    {
      public:
        Function(std::vector<std::byte>& code, std::vector<UnwindRecord>& records, uint32_t frame) noexcept:
            _code { &code },
            _records { &records },
            _frame { frame },
            _start { static_cast<uint32_t>(code.size()) }
        {
        }

        /// Appends @p word.
        void emit(uint32_t word)
        {
            for (auto const shift: { 0U, 8U, 16U, 24U })
                _code->push_back(static_cast<std::byte>((word >> shift) & 0xffU));
        }

        /// Appends @p word, a prologue instruction, and its record.
        void prologue(uint32_t word, UnwindOperation operation, uint32_t registerNumber, uint32_t size)
        {
            emit(word);
            _records->push_back(UnwindRecord { .function = _frame,
                                               .prologueOffset = static_cast<uint8_t>(offset()),
                                               .operation = operation,
                                               .registerNumber = static_cast<uint8_t>(registerNumber),
                                               .size = size });
        }

        /// Sets @p file's register @p number to @p value (x9 is d<n>'s scratch).
        void set(ProbeRegisterFile file, uint32_t number, uint64_t value)
        {
            auto const target = file == ProbeRegisterFile::General ? number : Scratch;
            emit(a64::movz(target, static_cast<uint32_t>(value & 0xffffU), 0));
            emit(a64::movk(target, static_cast<uint32_t>(value >> 48), 3));
            if (file == ProbeRegisterFile::Float)
                emit(a64::fmovDX(number, Scratch));
        }

        /// Where the next instruction lies from the function's start.
        [[nodiscard]] uint32_t offset() const noexcept
        {
            return static_cast<uint32_t>(_code->size()) - _start;
        }

        /// Where the function starts in the code.
        [[nodiscard]] uint32_t start() const noexcept { return _start; }

      private:
        std::vector<std::byte>* _code;       ///< The code it appends to.
        std::vector<UnwindRecord>* _records; ///< The records it appends to.
        uint32_t _frame;                     ///< Its frame's index.
        uint32_t _start;                     ///< Where it starts.
    };

    /// The store of @p pair.
    [[nodiscard]] constexpr uint32_t storeOf(SavedPair const& pair) noexcept
    {
        auto const base = pair.file == ProbeRegisterFile::General ? a64::StpOffset : a64::StpDOffset;
        return a64::pair(base, pair.first, pair.first + 1, static_cast<int32_t>(pair.offset));
    }

    /// The load of @p pair.
    [[nodiscard]] constexpr uint32_t loadOf(SavedPair const& pair) noexcept
    {
        auto const base = pair.file == ProbeRegisterFile::General ? a64::LdpOffset : a64::LdpDOffset;
        return a64::pair(base, pair.first, pair.first + 1, static_cast<int32_t>(pair.offset));
    }

    /// The operation that describes saving @p pair.
    [[nodiscard]] constexpr UnwindOperation saveOf(SavedPair const& pair) noexcept
    {
        return pair.file == ProbeRegisterFile::General ? UnwindOperation::SaveRegisterPair
                                                       : UnwindOperation::SaveFloatPair;
    }

    /// Appends the frame-chained prologue of @p pairs below a @p saveBytes record push, then the frame
    /// pointer, the records with it.
    void emitPrologue(Function& function, uint32_t saveBytes, std::span<SavedPair const> pairs)
    {
        function.prologue(a64::pair(a64::StpPreIndex, Fp, Lr, -static_cast<int32_t>(saveBytes)),
                          UnwindOperation::SaveFramePointerPair,
                          Fp,
                          saveBytes);
        for (auto const& pair: pairs)
            function.prologue(storeOf(pair), saveOf(pair), pair.first, pair.offset);
        // x29 after the saves, as the arm64 backend's prologues set it: Windows undoes the codes in reverse,
        // so set_fp moves sp back to x29 before it reads a save.
        function.prologue(a64::MovX29Sp, UnwindOperation::SetFramePointer, Fp, 0);
    }

    /// Appends the epilogue that undoes emitPrologue().
    void emitEpilogue(Function& function, uint32_t saveBytes, std::span<SavedPair const> pairs)
    {
        for (auto const& pair: pairs | std::views::reverse)
            function.emit(loadOf(pair));
        function.emit(a64::pair(a64::LdpPostIndex, Fp, Lr, static_cast<int32_t>(saveBytes)));
    }

    /// The frame description of @p function, its prologue ending at its last record.
    [[nodiscard]] compiler::FrameDescription frameOf(Function const& function,
                                                     std::span<UnwindRecord const> records,
                                                     uint32_t firstRecord,
                                                     compiler::ReturnAddressSigning signing)
    {
        auto const own = records.subspan(firstRecord);
        return compiler::FrameDescription { .functionOffset = function.start(),
                                            .functionBytes = function.offset(),
                                            .prologueBytes = own.back().prologueOffset,
                                            .firstRecord = firstRecord,
                                            .recordCount = static_cast<uint32_t>(own.size()),
                                            .signing = signing };
    }

    /// The frame of a leaf: no prologue and no records. The return address is in lr, except in strip, where
    /// lr holds x0 while xpaclri strips it and x16 holds the return address.
    [[nodiscard]] compiler::FrameDescription leafFrameOf(Function const& function, uint32_t firstRecord)
    {
        return compiler::FrameDescription { .functionOffset = function.start(),
                                            .functionBytes = function.offset(),
                                            .prologueBytes = 0,
                                            .firstRecord = firstRecord,
                                            .recordCount = 0,
                                            .signing = compiler::ReturnAddressSigning::None };
    }

    /// The register a stack probe takes its allocation in, in 16-byte units (Windows' __chkstk convention).
    constexpr auto ProbeSizeRegister = uint32_t { 15 };

    /// Overwrites the instruction at @p offset of @p code with @p word, little-endian.
    void patch(std::vector<std::byte>& code, uint32_t offset, uint32_t word)
    {
        for (auto const [index, shift]: core::views::enumerate(std::array { 0U, 8U, 16U, 24U }))
            code[offset + static_cast<std::size_t>(index)] = static_cast<std::byte>((word >> shift) & 0xffU);
    }

    /// Pads @p code with zeros to a multiple of @p alignment.
    void align(std::vector<std::byte>& code, std::size_t alignment)
    {
        while (code.size() % alignment != 0)
            code.push_back(std::byte { 0 });
    }
} // namespace

UnwindProbeCode unwindProbeCodeOf(UnwindProbeRow const& row)
{
    Require(row.allocation % 16 == 0);
    auto probe = UnwindProbeCode {};
    probe.code.resize(OuterOffset);
    // outer(x0 context, x1 capture, x2 probe).
    auto outer = Function { probe.code, probe.records, 0 };
    emitPrologue(outer, OuterSaveBytes, OuterPairs);
    for (auto const& pair: OuterPairs)
        for (auto const number: { pair.first, pair.first + 1 })
            outer.set(pair.file, number, outerSentinelOf(pair.file, number));
    outer.emit(a64::blr(2));
    probe.outerReturnOffset = outer.start() + outer.offset();
    emitEpilogue(outer, OuterSaveBytes, OuterPairs);
    outer.emit(a64::Ret);
    probe.frames.push_back(frameOf(outer, probe.records, 0, compiler::ReturnAddressSigning::None));
    probe.outerOffset = outer.start();
    align(probe.code, 16);
    // probe(x0 context, x1 capture).
    auto const probeRecords = static_cast<uint32_t>(probe.records.size());
    auto callee = Function { probe.code, probe.records, 1 };
    auto const& signing = compiler::returnAddressSigningRow(row.signing);
    auto const signs = row.signing != compiler::ReturnAddressSigning::None;
    if (signs)
        callee.prologue(signing.signInstruction, UnwindOperation::SignReturnAddress, 0, 0);
    emitPrologue(callee, ProbeSaveBytes, ProbePairs);
    // A frame of a page or more touches each page first, top down, through a call (Windows arm64 prologues
    // probe only through one): no store below sp skips the guard page. Its two instructions are nop codes.
    auto stackProbeCall = std::optional<uint32_t> {};
    if (probesTheStack(row.allocation))
    {
        Require(row.allocation % StackProbePageBytes == 0 && row.allocation / 16 <= 0xffffU);
        callee.emit(a64::movz(ProbeSizeRegister, row.allocation / 16, 0));
        stackProbeCall = callee.start() + callee.offset();
        callee.emit(0); // bl stackProbe, patched once it is placed.
        probe.stackProbeCallReturnOffset = callee.start() + callee.offset();
    }
    callee.prologue(
        a64::adjustSp(a64::SubSp, row.allocation), UnwindOperation::AllocateStack, Sp, row.allocation);
    for (auto const& pair: ProbePairs)
        for (auto const number: { pair.first, pair.first + 1 })
            callee.set(pair.file, number, probeSentinelOf(pair.file, number));
    callee.emit(a64::MovX0X29);
    callee.emit(a64::blr(1));
    probe.probeReturnOffset = callee.start() + callee.offset();
    callee.emit(a64::adjustSp(a64::AddSp, row.allocation));
    emitEpilogue(callee, ProbeSaveBytes, ProbePairs);
    if (signs)
        callee.emit(signing.authenticateInstruction);
    callee.emit(a64::Ret);
    probe.frames.push_back(frameOf(callee, probe.records, probeRecords, row.signing));
    probe.probeOffset = callee.start();
    align(probe.code, 16);
    // stackProbe(x15 allocation / 16): touches sp − 4096, sp − 8192, … down to sp − allocation; a leaf.
    auto const leafRecords = static_cast<uint32_t>(probe.records.size());
    auto stackProbe = Function { probe.code, probe.records, 2 };
    for (auto const word: { a64::LslX16X15By4,
                            a64::MovX17Sp,
                            a64::SubX17Page,
                            a64::SubsX16Page,
                            a64::LdrXzrX17,
                            a64::BgtBack3 })
        stackProbe.emit(word);
    probe.stackProbeReturnOffset = stackProbe.start() + stackProbe.offset();
    stackProbe.emit(a64::Ret);
    probe.frames.push_back(leafFrameOf(stackProbe, leafRecords));
    probe.stackProbeOffset = stackProbe.start();
    if (stackProbeCall)
    {
        patch(probe.code,
              *stackProbeCall,
              a64::bl(int64_t { probe.stackProbeOffset } - int64_t { *stackProbeCall }));
    }
    align(probe.code, 16);
    // strip(x0 address): x0 with its pointer authentication code removed, by xpaclri on lr; a leaf.
    auto strip = Function { probe.code, probe.records, 3 };
    for (auto const word:
         { a64::MovX16X30, a64::MovX30X0, a64::Xpaclri, a64::MovX0X30, a64::MovX30X16, a64::Ret })
        strip.emit(word);
    probe.frames.push_back(leafFrameOf(strip, leafRecords));
    probe.stripOffset = strip.start();
    // The Windows arm64 unwind table, after the code: data elsewhere, which nothing reads.
    align(probe.code, compiler::UnwindTableAlignment);
    probe.unwindTableOffset = static_cast<uint32_t>(probe.code.size());
    auto const table = compiler::encodeWindowsUnwindInfo(
        platform::Architecture::Arm64, probe.frames, probe.records, probe.unwindTableOffset);
    probe.code.insert(probe.code.end(), table.begin(), table.end());
    return probe;
}

UnwindProbeCode breakingInStackProbe(UnwindProbeCode code)
{
    patch(code.code, code.stackProbeReturnOffset, Arm64Breakpoint);
    return code;
}

SealedUnwindProbe::SealedUnwindProbe(UnwindProbeCode code): _code { std::move(code) }
{
    auto const bytes = std::span<std::byte const> { _code.code };
    auto const callTargets = std::array { _code.outerOffset, _code.stripOffset };
    auto sealed = systemCodeMemory().seal(SealRequest {
        .code = bytes, .callTargets = callTargets, .unwindTable = bytes.subspan(_code.unwindTableOffset) });
    Require(sealed.has_value());
    _sealed = std::move(*sealed);
}

uint64_t SealedUnwindProbe::addressOf(uint32_t offset) const noexcept
{
    return reinterpret_cast<std::uintptr_t>(_sealed->code().data()) + offset;
}

void SealedUnwindProbe::run(void (*capture)(void* framePointer), void* context) const
{
    auto const outer = reinterpret_cast<UnwindProbeOuter>(addressOf(_code.outerOffset));
    outer(context, capture, reinterpret_cast<void const*>(addressOf(_code.probeOffset)));
}

uint64_t SealedUnwindProbe::strippedReturnAddress(uint64_t address) const
{
    auto const strip = reinterpret_cast<UnwindProbeStrip>(addressOf(_code.stripOffset));
    return strip(address);
}

} // namespace isoline::execution::testing
