// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include <isoline/meta/EnumRows.hpp>

namespace isoline::object
{

/// Why the payload of an object is no compiled code this engine may load: the codec's refusals (decoding the
/// section table and each section's rows), then the structure's (what the decoded code claims, checked
/// against itself). Adding a defect is appending an enumerator and its PayloadErrorTable row.
enum class PayloadError : uint8_t
{
    Truncated,         ///< It ends inside a field, or inside the bytes a length states.
    BadVarint,         ///< A LEB128 integer is overlong or too large for its field.
    SectionOrder,      ///< A section's id is not past the one before it: out of order, or repeated.
    UnknownSection,    ///< A section's id names no row of PayloadSections.
    MissingSection,    ///< A row of PayloadSections has no section.
    SectionLength,     ///< A section's rows end before its stated length does.
    CountExceedsBytes, ///< A row count exceeds the rows the section's remaining bytes could hold.
    LimitExceeded,     ///< The payload, or a section's row count, is past its PayloadLimits value.
    BadEnumerator,     ///< An enumerator field holds a value past its enumeration's last.
    TrailingBytes,     ///< Bytes follow the last section.
    OffsetOutOfCode,   ///< An offset or a run lies outside the code: past its end, or in its pad.
    NotAscending,      ///< Rows that must ascend do not.
    /// Two sections that hold a row per function disagree on how many; or the landing pads or the slots of
    /// the exception records are not one run per site or map, in order, as many as its handler chain says.
    CountMismatch,
    TableOutsideCode,     ///< The unwind table is not the code's last bytes, or overlaps a frame's range.
    CallTargetNotAnEntry, ///< The call targets are not the trampoline's entry alone.
    FrameMismatch,        ///< The frame descriptions do not cover the code as it is laid out.
    /// A frame's unwind records lie past the record table, name another frame, or lie past its prologue.
    RecordOutOfRange,
    RegisterOutOfRange, ///< A register number lies past its register file.
    UnwindEntryInvalid, ///< An entry of the unwind table is malformed.
    MemoryOutOfRange,   ///< A fault site names a memory past the module's.
    /// A fault site's frame slot, or a frame's spill range, lies outside the frame of its function; or a
    /// spill range is on a frame of no function.
    SlotOutOfFrame,
    SigningNotAllowed, ///< A frame signs its return address as the target's ABI does not.
    /// An unwind table is present where the target's ABI registers none, or absent where it registers one.
    UnwindTableUnexpected,
    /// A value the module or the target derives (a frame cost, host scratch, an adapter's area, the landing
    /// pads) differs from what they derive; or a context slot import is no function import of its access's
    /// type.
    ValueMismatch,
    /// An index of an exception record lies past what it indexes: a site's function, handler, landing pad or
    /// stack map, a handler's clauses, a map's slots, a clause's tag past the module's; a label depth past
    /// the labels open where the unwinder reads it, or past what its function's body can open; or a stack
    /// map's items past its function's frame cost (P5b D19).
    IndexOutOfRange,
    /// A handler's parent is not an index below its own, so that the handler chains might not be acyclic
    /// (P5b D19).
    ParentNotBeforeIndex,
    /// A site's landing pad lies outside the body of the site's function: before the end of its prologue, or
    /// past its frame (P5b D19).
    LandingPadOutsideFunction,
    /// A site or a stack map (a safepoint) lies outside the frame of its function (P5b D19).
    SafepointOutsideFrame,
    /// A stack-map slot lies outside the spill range of its safepoint's frame (P5b D16, D19).
    SlotOutsideSpillRange,
    /// A function's prologue records describe no frame body the unwinder may resume in: not exactly one frame
    /// pointer, the frame larger than its function's frame cost allows, or a save outside the frame
    /// (compiler::frameBodyBytes(), P5b D15).
    FrameBodyInvalid,
    /// A landing pad does not start with the instruction its target row begins every pad with: endbr64 on
    /// x86-64; on arm64, word-aligned, bti j where the row pads and the context reload where it does not
    /// (P5b D15).
    LandingPadEntryMismatch,
    /// The vector constants are not 16-byte aligned, not a whole number of 16-byte constants, or not inside
    /// one of the code's data ranges (P5b D11, D19).
    PoolOutsideDataRange,
};

/// The last PayloadError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastPayloadError = PayloadError::PoolOutsideDataRange;

/// One row of PayloadErrorTable: an error and what it is called in diagnostics.
struct PayloadErrorRow
{
    PayloadError error;    ///< The error this row describes; equal to the row's index.
    std::string_view name; ///< Its name, as the enumerator spells it.
};

/// One row per PayloadError, at the index of its enumerator.
inline constexpr auto PayloadErrorTable = std::to_array<PayloadErrorRow>({
    { .error = PayloadError::Truncated, .name = "Truncated" },
    { .error = PayloadError::BadVarint, .name = "BadVarint" },
    { .error = PayloadError::SectionOrder, .name = "SectionOrder" },
    { .error = PayloadError::UnknownSection, .name = "UnknownSection" },
    { .error = PayloadError::MissingSection, .name = "MissingSection" },
    { .error = PayloadError::SectionLength, .name = "SectionLength" },
    { .error = PayloadError::CountExceedsBytes, .name = "CountExceedsBytes" },
    { .error = PayloadError::LimitExceeded, .name = "LimitExceeded" },
    { .error = PayloadError::BadEnumerator, .name = "BadEnumerator" },
    { .error = PayloadError::TrailingBytes, .name = "TrailingBytes" },
    { .error = PayloadError::OffsetOutOfCode, .name = "OffsetOutOfCode" },
    { .error = PayloadError::NotAscending, .name = "NotAscending" },
    { .error = PayloadError::CountMismatch, .name = "CountMismatch" },
    { .error = PayloadError::TableOutsideCode, .name = "TableOutsideCode" },
    { .error = PayloadError::CallTargetNotAnEntry, .name = "CallTargetNotAnEntry" },
    { .error = PayloadError::FrameMismatch, .name = "FrameMismatch" },
    { .error = PayloadError::RecordOutOfRange, .name = "RecordOutOfRange" },
    { .error = PayloadError::RegisterOutOfRange, .name = "RegisterOutOfRange" },
    { .error = PayloadError::UnwindEntryInvalid, .name = "UnwindEntryInvalid" },
    { .error = PayloadError::MemoryOutOfRange, .name = "MemoryOutOfRange" },
    { .error = PayloadError::SlotOutOfFrame, .name = "SlotOutOfFrame" },
    { .error = PayloadError::SigningNotAllowed, .name = "SigningNotAllowed" },
    { .error = PayloadError::UnwindTableUnexpected, .name = "UnwindTableUnexpected" },
    { .error = PayloadError::ValueMismatch, .name = "ValueMismatch" },
    { .error = PayloadError::IndexOutOfRange, .name = "IndexOutOfRange" },
    { .error = PayloadError::ParentNotBeforeIndex, .name = "ParentNotBeforeIndex" },
    { .error = PayloadError::LandingPadOutsideFunction, .name = "LandingPadOutsideFunction" },
    { .error = PayloadError::SafepointOutsideFrame, .name = "SafepointOutsideFrame" },
    { .error = PayloadError::SlotOutsideSpillRange, .name = "SlotOutsideSpillRange" },
    { .error = PayloadError::FrameBodyInvalid, .name = "FrameBodyInvalid" },
    { .error = PayloadError::LandingPadEntryMismatch, .name = "LandingPadEntryMismatch" },
    { .error = PayloadError::PoolOutsideDataRange, .name = "PoolOutsideDataRange" },
});

static_assert(meta::firstMisplacedRow<LastPayloadError>(PayloadErrorTable, &PayloadErrorRow::error)
                  == meta::NoMisplacedRow,
              "PayloadErrorTable must hold one row per PayloadError, at the index of its enumerator");

/// The name of @p error, for diagnostics.
/// @param error The error.
/// @return Its PayloadErrorTable name.
[[nodiscard]] std::string_view toString(PayloadError error) noexcept;

} // namespace isoline::object
