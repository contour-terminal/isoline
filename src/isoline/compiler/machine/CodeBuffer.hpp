// SPDX-License-Identifier: Apache-2.0
#pragma once

// The bytes an encoder emits, with labels and the fixups that refer to them. A fixup is a field of the
// emitted bytes that holds the displacement from an anchor to a label, filled in by resolve() once every
// label is bound. How a kind of fixup lays the displacement into its field is a row of FixupKindTable: the
// field's parts (each a run of bits of the displacement, placed at a bit offset of the field), whether the
// displacement is signed, and what it is relative to. Each row's range follows from its parts, and
// resolve() refuses a displacement outside it with BranchOutOfRange, never truncating it. x86-64's rows come
// first, then arm64's branch rows (amended for P6, 2026-11-26: F3), each a field of one instruction word.
// Resolution depends on nothing but the emitted bytes and fixups, in their order: the same emission gives the
// same bytes.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <vector>

#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/FaultSite.hpp>
#include <isoline/compiler/FrameDescription.hpp>

namespace isoline::compiler::machine
{

/// A kind of fixup: how a displacement is laid into its field.
enum class FixupKind : uint8_t
{
    /// x86-64's rel32: a signed 32-bit displacement from the fixup site (the encoder's addend makes it
    /// relative to the instruction's end), as jmp, jcc, call and rip-relative operands take it.
    Rel32,
    /// A jump table's entry: a signed 32-bit displacement from the table's own label to a target.
    TableEntry32,
    /// arm64's b and bl: imm26 at bits 0..25, the displacement from the instruction over 4 (±128 MiB).
    Branch26,
    /// arm64's b.cond, cbz and cbnz: imm19 at bits 5..23, the displacement over 4 (−1 MiB .. 1 MiB − 4).
    Branch19,
    /// arm64's tbz and tbnz: imm14 at bits 5..18, the displacement over 4 (±32 KiB).
    Branch14,
    /// arm64's adrp: immhi:immlo at bits 5..23 and 29..30, the 4 KiB pages from the fixup site's page to the
    /// target's (±4 GiB): how a function reaches its module's constant pool (P5b Decision D11).
    Page21,
    /// arm64's ldr q of a 16-byte aligned target's offset within its 4 KiB page: imm12 at bits 10..21, the
    /// offset over 16, after the adrp of its page (D11's `ldr q, [xN, #:lo12:]`).
    PageOffset16,
};

/// The last FixupKind enumerator.
inline constexpr auto LastFixupKind = FixupKind::PageOffset16;

/// Whether a fixup's displacement is signed.
enum class Signedness : uint8_t
{
    Unsigned, ///< From 0 up.
    Signed,   ///< Two's complement, around 0.
};

/// What a fixup's displacement is relative to.
enum class Anchor : uint8_t
{
    FixupSite, ///< The fixup's own offset: the start of its field.
    Label,     ///< A label the fixup names (a jump table's).
    /// The fixup site's 4 KiB page: the displacement is the target's page less the site's (adrp). Offsets
    /// count from the buffer's start, which the code memory maps at a page's start (ICodeMemory::seal()).
    Page,
    /// None: the displacement is the target's offset within its 4 KiB page (the lo12 after an adrp).
    PageOffset,
};

/// Where a fixup's field lies: within an instruction, or as data of its own between instructions.
enum class FieldPlacement : uint8_t
{
    Instruction, ///< A field of an instruction (a branch's rel32): disassembled with it.
    Data,        ///< Data in the code (a jump table's entry): no instruction, which a disassembler skips.
};

/// One run of a fixup field: @c width bits of the displacement, from its bit @c sourceShift, placed at
/// bit @c bitOffset of the field (little-endian, bit 0 the first byte's lowest).
struct FixupPart
{
    uint8_t bitOffset = 0;   ///< Where the run starts in the field.
    uint8_t width = 0;       ///< How many bits it takes.
    uint8_t sourceShift = 0; ///< The displacement's bit the run starts with.
};

/// The most parts a fixup field may have (arm64's adr splits its displacement in two).
inline constexpr std::size_t MaximumFixupParts = 2;

/// How one kind of fixup lays its displacement into its field.
struct FixupKindRow
{
    FixupKind kind = FixupKind::Rel32;                 ///< The kind; equal to the row's index.
    std::string_view name;                             ///< Its name, for diagnostics.
    std::array<FixupPart, MaximumFixupParts> parts {}; ///< The field's parts; the first partCount used.
    uint8_t partCount = 0;                             ///< How many parts the field has.
    Signedness signedness = Signedness::Signed;        ///< Whether the displacement is signed.
    Anchor anchor = Anchor::FixupSite;                 ///< What the displacement is relative to.
    /// Whether the field is data in the code.
    FieldPlacement placement = FieldPlacement::Instruction;
};

/// Every FixupKind's row, in enumerator order. An arm64 row's field is the instruction word itself (the
/// fixup site is the instruction, which its displacement counts from), of which it patches only its bits.
inline constexpr auto FixupKindTable = std::to_array<FixupKindRow>({
    { .kind = FixupKind::Rel32,
      .name = "rel32",
      .parts = { { { .bitOffset = 0, .width = 32, .sourceShift = 0 } } },
      .partCount = 1,
      .signedness = Signedness::Signed,
      .anchor = Anchor::FixupSite },
    { .kind = FixupKind::TableEntry32,
      .name = "table-entry32",
      .parts = { { { .bitOffset = 0, .width = 32, .sourceShift = 0 } } },
      .partCount = 1,
      .signedness = Signedness::Signed,
      .anchor = Anchor::Label,
      .placement = FieldPlacement::Data },
    { .kind = FixupKind::Branch26,
      .name = "branch26",
      .parts = { { { .bitOffset = 0, .width = 26, .sourceShift = 2 } } },
      .partCount = 1,
      .signedness = Signedness::Signed,
      .anchor = Anchor::FixupSite },
    { .kind = FixupKind::Branch19,
      .name = "branch19",
      .parts = { { { .bitOffset = 5, .width = 19, .sourceShift = 2 } } },
      .partCount = 1,
      .signedness = Signedness::Signed,
      .anchor = Anchor::FixupSite },
    { .kind = FixupKind::Branch14,
      .name = "branch14",
      .parts = { { { .bitOffset = 5, .width = 14, .sourceShift = 2 } } },
      .partCount = 1,
      .signedness = Signedness::Signed,
      .anchor = Anchor::FixupSite },
    { .kind = FixupKind::Page21,
      .name = "page21",
      .parts = { { { .bitOffset = 29, .width = 2, .sourceShift = 12 },
                   { .bitOffset = 5, .width = 19, .sourceShift = 14 } } },
      .partCount = 2,
      .signedness = Signedness::Signed,
      .anchor = Anchor::Page },
    { .kind = FixupKind::PageOffset16,
      .name = "page-offset16",
      .parts = { { { .bitOffset = 10, .width = 8, .sourceShift = 4 } } },
      .partCount = 1,
      .signedness = Signedness::Unsigned,
      .anchor = Anchor::PageOffset },
});

/// The 4 KiB page arm64's adrp counts in (Anchor::Page).
inline constexpr auto PageBytes = uint64_t { 4096 };

/// The parts of @p row in use.
[[nodiscard]] constexpr std::span<FixupPart const> partsOf(FixupKindRow const& row) noexcept
{
    return std::span { row.parts }.first(row.partCount);
}

/// The displacement bits @p row represents: one past its parts' highest source bit.
[[nodiscard]] constexpr uint32_t displacementBits(FixupKindRow const& row) noexcept
{
    auto bits = uint32_t { 0 };
    for (auto const& part: partsOf(row))
        bits = std::max(bits, uint32_t { part.sourceShift } + part.width);
    return bits;
}

/// The lowest displacement bit @p row represents; the bits below it must be zero (an alignment).
[[nodiscard]] constexpr uint32_t lowestDisplacementBit(FixupKindRow const& row) noexcept
{
    auto lowest = displacementBits(row);
    for (auto const& part: partsOf(row))
        lowest = std::min(lowest, uint32_t { part.sourceShift });
    return lowest;
}

/// The bytes @p row's field spans: enough for its parts' highest bit.
[[nodiscard]] constexpr uint32_t fieldBytes(FixupKindRow const& row) noexcept
{
    auto bits = uint32_t { 0 };
    for (auto const& part: partsOf(row))
        bits = std::max(bits, uint32_t { part.bitOffset } + part.width);
    return (bits + 7) / 8;
}

/// The smallest displacement @p row takes: −2^(n−1) signed, 0 unsigned, for n displacementBits() (0 for a
/// row without parts, which isWellFormed() refuses).
[[nodiscard]] constexpr int64_t minimumDisplacement(FixupKindRow const& row) noexcept
{
    auto const bits = displacementBits(row);
    if (row.signedness == Signedness::Unsigned || bits == 0 || bits > 63)
        return 0;
    return -(int64_t { 1 } << (bits - 1));
}

/// The largest displacement @p row takes: 2^(n−1) − 2^l signed, 2^n − 2^l unsigned, for n
/// displacementBits() and l lowestDisplacementBit(): the largest one whose bits below l are zero.
[[nodiscard]] constexpr int64_t maximumDisplacement(FixupKindRow const& row) noexcept
{
    auto const all = displacementBits(row);
    auto const bits = row.signedness == Signedness::Signed && all != 0 ? all - 1 : all;
    if (bits == 0 || bits > 62)
        return 0;
    return (int64_t { 1 } << bits) - (int64_t { 1 } << lowestDisplacementBit(row));
}

/// Whether @p row is well-formed: one or two parts, each non-empty; the parts cover the displacement bits
/// from lowestDisplacementBit() to displacementBits() once each, and the field's bits at most once; the
/// field fits 8 bytes and the displacement 62 bits.
[[nodiscard]] constexpr bool isWellFormed(FixupKindRow const& row) noexcept
{
    if (row.partCount == 0 || row.partCount > MaximumFixupParts)
        return false;
    auto sourceBits = uint64_t { 0 };
    auto fieldBits = uint64_t { 0 };
    for (auto const& part: partsOf(row))
    {
        if (part.width == 0 || uint32_t { part.sourceShift } + part.width > 62
            || uint32_t { part.bitOffset } + part.width > 64)
            return false;
        auto const mask = (part.width == 64 ? ~uint64_t { 0 } : (uint64_t { 1 } << part.width) - 1);
        if ((sourceBits & (mask << part.sourceShift)) != 0 || (fieldBits & (mask << part.bitOffset)) != 0)
            return false;
        sourceBits |= mask << part.sourceShift;
        fieldBits |= mask << part.bitOffset;
    }
    auto const low = lowestDisplacementBit(row);
    auto const covered = ((uint64_t { 1 } << displacementBits(row)) - 1) & ~((uint64_t { 1 } << low) - 1);
    return sourceBits == covered && fieldBytes(row) <= 8;
}

static_assert(
    [] {
        auto index = std::size_t { 0 };
        for (auto const& row: FixupKindTable)
        {
            if (static_cast<std::size_t>(row.kind) != index || !isWellFormed(row))
                return false;
            ++index;
        }
        return index == static_cast<std::size_t>(LastFixupKind) + 1;
    }(),
    "FixupKindTable must hold one well-formed row per FixupKind, at the index of its enumerator");

/// The row of @p kind.
[[nodiscard]] constexpr FixupKindRow const& fixupKindRow(FixupKind kind) noexcept
{
    return FixupKindTable[static_cast<std::size_t>(kind)];
}

/// A position in a CodeBuffer a fixup may refer to, bound once.
enum class CodeLabel : uint32_t
{
};

/// A fixup to record: its kind, the label its displacement reaches, the anchor label of a kind anchored at
/// one, and a constant added to the displacement.
struct FixupRequest
{
    FixupKind kind = FixupKind::Rel32;  ///< How the field holds the displacement.
    CodeLabel target {};                ///< The label reached.
    std::optional<CodeLabel> anchor {}; ///< The anchor, for a kind of Anchor::Label; none otherwise.
    /// Added to target − anchor: x86-64's rel32 counts from the instruction's end, which is the field's end
    /// plus any immediate after it, so its addend is −(4 + those bytes).
    int64_t addend = 0;
};

/// Whether a fault site may be recorded at an offset, after the sites recorded so far.
enum class FaultSiteAdmission : uint8_t
{
    Admitted,            ///< It may: the sites stay sorted and unique, and the offset fits a site.
    NotAfterThePrevious, ///< The last site recorded is at or after it: two memory operands at one
                         ///< instruction.
    PastThirtyTwoBits,   ///< The offset does not fit FaultSite::codeOffset.
};

/// Whether a fault site may be recorded at @p offset after @p recorded: code is emitted in order, one memory
/// operand per instruction, so the sites are sorted and unique, and each offset fits 32 bits.
/// @param offset The offset the site would record.
/// @param recorded The sites recorded so far, in order.
/// @return Admitted, or the rule it breaks.
[[nodiscard]] FaultSiteAdmission faultSiteAdmissionOf(uint64_t offset,
                                                      std::span<FaultSite const> recorded) noexcept;

/// A call's return address as its encoder emitted it (CodeBuffer::recordReturnAddress()).
struct ReturnAddress
{
    uint32_t instruction = 0; ///< The machine instruction whose call it returns from, in its function.
    uint64_t offset = 0;      ///< Its offset into the buffer: the byte right after the call.

    /// Whether both are the same return address.
    [[nodiscard]] constexpr bool operator==(ReturnAddress const&) const noexcept = default;
};

/// A landing pad as its encoder placed it (CodeBuffer::recordLandingPad()).
struct LandingPadOffset
{
    uint32_t instruction = 0; ///< The safepoint whose exception edge leads to it: its call, in its function.
    uint64_t offset = 0;      ///< The pad's offset into the buffer: its block's first byte.

    /// Whether both are the same pad.
    [[nodiscard]] constexpr bool operator==(LandingPadOffset const&) const noexcept = default;
};

/// A run of a CodeBuffer's bytes that is data, not instructions (CodeBuffer::dataRanges()).
struct DataRange
{
    uint64_t offset = 0; ///< Where it starts.
    uint64_t size = 0;   ///< How many bytes it spans.

    /// Whether both are the same run.
    [[nodiscard]] constexpr bool operator==(DataRange const&) const noexcept = default;
};

/// The bytes an encoder emits, its labels and its fixups. Movable, not copyable: its containers allocate
/// from the compile's arena.
class CodeBuffer
{
  public:
    /// An empty buffer, every container of which allocates from @p memory.
    explicit CodeBuffer(std::pmr::memory_resource& memory);

    /// A new label, not bound yet.
    [[nodiscard]] CodeLabel createLabel();

    /// Binds @p label to the current offset (Require: it is one of the buffer's, not bound yet).
    void bind(CodeLabel label);

    /// The offset @p label is bound to.
    /// @return It; none while it is not bound.
    [[nodiscard]] std::optional<uint64_t> labelOffset(CodeLabel label) const noexcept;

    /// Where the fixup whose field starts at @p site lands, before resolve() writes it into the bytes.
    /// @return The offset of the label it names; none where no fixup starts there or its label is not bound.
    [[nodiscard]] std::optional<uint64_t> fixupTarget(uint64_t site) const noexcept;

    /// The label the fixup whose field starts at @p site names, bound or not: what a check of which labels a
    /// branch may reach tests by label, without the offsets of every candidate label.
    /// @return The label; none where no fixup starts there.
    [[nodiscard]] std::optional<CodeLabel> fixupLabel(uint64_t site) const noexcept;

    /// Appends @p bytes.
    void emit(std::span<uint8_t const> bytes);

    /// Appends the @p count low bytes of @p value, least significant first (Require: @p count ≤ 8).
    void emitLittleEndian(uint64_t value, uint32_t count);

    /// Appends the @p count low bytes of @p value, least significant first, as data rather than instructions:
    /// dataRanges() lists them (Require: @p count ≤ 8).
    void emitData(uint64_t value, uint32_t count);

    /// Records a fixup whose field starts at the current offset. The caller emits the field's bytes next
    /// (fieldBytes() of its row, or the instruction word that holds them), with the field's bits zero;
    /// resolve() fills them in.
    /// @param request The fixup (Require: its anchor is given exactly when its row is anchored at a label).
    void emitFixup(FixupRequest const& request);

    /// Fills in every fixup, in the order they were recorded (Require: every label they name is bound,
    /// every field lies within the bytes, and every displacement has its row's alignment).
    /// @return Nothing; or BranchOutOfRange, the first fixup whose displacement lies outside its row's range,
    ///         with |displacement| requested and the largest |displacement| of that sign the row takes as
    ///         its limit. The buffer is then partly resolved and is not to be used.
    [[nodiscard]] std::expected<void, CompileError> resolve();

    /// Records a fault site at the current offset: the next instruction's first byte, prefixes included,
    /// where the native context's instruction pointer stands when its memory operand faults (Require:
    /// faultSiteAdmissionOf() admits it).
    /// @param memory The memory the instruction accesses.
    /// @param trap The trap a fault there is.
    /// @param countdown Where the step countdown is there.
    void recordFaultSite(uint32_t memory, runtime::TrapCode trap, FaultSiteLocation countdown);

    /// The fault sites recorded, in the order of their offsets.
    [[nodiscard]] std::span<FaultSite const> faultSites() const noexcept { return _faultSites; }

    /// Opens a frame description at the current offset (FrameDescription.hpp), closing the open one, if
    /// any, there: the range of code that unwinds alike starts here, and recordUnwind() describes its
    /// prologue.
    /// @param signing Whether the frame signs its return address.
    void recordFrame(ReturnAddressSigning signing);

    /// Records one prologue instruction of the open frame, just emitted: its effect ends at the current
    /// offset (Require: a frame is open, the offset lies within UnwindRecord::prologueOffset's range of the
    /// frame's start, and at or after the frame's previous record). Recorded at the frame's start, before
    /// any instruction, a record describes the frame the range is entered with.
    /// @param operation What the instruction does.
    /// @param registerNumber The register it saves or establishes (0 for an allocation).
    /// @param size Its bytes: the allocation, the frame pointer's offset or the save's.
    void recordUnwind(UnwindOperation operation, uint8_t registerNumber, uint32_t size);

    /// Closes the open frame at the current offset (Require: one is open).
    void closeFrame();

    /// Gives frame @p frame its spill range (FrameDescription::spillOffset and spillBytes, frame-pointer
    /// relative): where its root cells lie, which the stack maps' slots and P8's loader check against (P5b
    /// Decision D16). Set only for a function with safepoints, so every other frame stays P5's.
    /// @param frame A frame recorded so far, by index.
    /// @param spillOffset The spill area's start, from the frame pointer.
    /// @param spillBytes Its bytes.
    void setSpillRange(uint32_t frame, int32_t spillOffset, uint32_t spillBytes);

    /// Records the return address of the call just emitted, the current offset, as machine instruction
    /// @p instruction's of the function being encoded: what that safepoint's stack map is keyed by (P5b
    /// Decision D16). The encoders record a Wasm call's (CallDirect, CallDispatched), never a stub's or the
    /// host-call path's inner CallHost; only for a function with safepoints.
    void recordReturnAddress(uint32_t instruction);

    /// The return addresses recorded, in the order they were.
    [[nodiscard]] std::span<ReturnAddress const> returnAddresses() const noexcept { return _returnAddresses; }

    /// Records that the landing pad of an exception edge of the safepoint at machine instruction
    /// @p instruction (its call or throw's stub call) starts at @p offset (P5b Decision D15): the encoder
    /// records each safepoint's pads in its edges' order, which is its clauses' unwind order.
    void recordLandingPad(uint32_t instruction, uint64_t offset);

    /// The landing pads recorded, in the order they were.
    [[nodiscard]] std::span<LandingPadOffset const> landingPads() const noexcept { return _landingPads; }

    /// The frames recorded, in code order; the last one may still be open (its functionBytes 0).
    [[nodiscard]] std::span<FrameDescription const> frames() const noexcept { return _frames; }

    /// The unwind records of every frame, frame by frame, each frame's in prologue order.
    [[nodiscard]] std::span<UnwindRecord const> unwindRecords() const noexcept { return _unwindRecords; }

    /// The current offset: how many bytes were emitted.
    [[nodiscard]] uint64_t offset() const noexcept { return _bytes.size(); }

    /// The bytes emitted.
    [[nodiscard]] std::span<uint8_t const> bytes() const noexcept { return _bytes; }

    /// The runs of bytes that are data rather than instructions: the fields of the fixups whose kind's row
    /// places them as Data (FieldPlacement) and what emitData() appended, adjacent ones joined, in offset
    /// order. What a disassembler of
    /// the code skips (compiler::CompiledCode::dataRanges).
    [[nodiscard]] std::vector<DataRange> dataRanges() const;

  private:
    /// A recorded fixup.
    struct Fixup
    {
        FixupRequest request {};
        uint64_t site = 0;
    };

    /// What a label's offset is while it is not bound.
    static constexpr auto Unbound = ~uint64_t { 0 };

    std::pmr::vector<uint8_t> _bytes;
    std::pmr::vector<uint64_t> _labels; ///< Per label, its offset, or Unbound.
    std::pmr::vector<Fixup> _fixups;
    std::pmr::vector<DataRange> _data; ///< What emitData() appended, adjacent runs joined, in offset order.
    std::pmr::vector<FaultSite> _faultSites;
    std::pmr::vector<FrameDescription> _frames;
    std::pmr::vector<UnwindRecord> _unwindRecords;
    std::pmr::vector<ReturnAddress> _returnAddresses;
    std::pmr::vector<LandingPadOffset> _landingPads;
    std::optional<uint32_t> _openFrame {}; ///< The index of the open frame; none while none is.
};

} // namespace isoline::compiler::machine
