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
    Truncated,            ///< It ends inside a field, or inside the bytes a length states.
    BadVarint,            ///< A LEB128 integer is overlong or too large for its field.
    SectionOrder,         ///< A section's id is not past the one before it: out of order, or repeated.
    UnknownSection,       ///< A section's id names no row of PayloadSections.
    MissingSection,       ///< A row of PayloadSections has no section.
    SectionLength,        ///< A section's rows end before its stated length does.
    CountExceedsBytes,    ///< A row count exceeds the rows the section's remaining bytes could hold.
    LimitExceeded,        ///< The payload, or a section's row count, is past its PayloadLimits value.
    BadEnumerator,        ///< An enumerator field holds a value past its enumeration's last.
    TrailingBytes,        ///< Bytes follow the last section.
    OffsetOutOfCode,      ///< An offset into the code lies past its end.
    NotAscending,         ///< Rows that must ascend do not.
    CountMismatch,        ///< Two sections that hold a row per function disagree on how many.
    TableOutsideCode,     ///< The unwind table does not lie within the code.
    CallTargetNotAnEntry, ///< A call target is not the trampoline's entry.
    FrameMismatch,        ///< The frame descriptions do not cover the code as it is laid out.
    RecordOutOfRange,     ///< A frame's unwind records lie past the record table.
    RegisterOutOfRange,   ///< A register number lies past its register file.
    UnwindEntryInvalid,   ///< An entry of the unwind table is malformed.
};

/// The last PayloadError enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastPayloadError = PayloadError::UnwindEntryInvalid;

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
});

static_assert(meta::firstMisplacedRow<LastPayloadError>(PayloadErrorTable, &PayloadErrorRow::error)
                  == meta::NoMisplacedRow,
              "PayloadErrorTable must hold one row per PayloadError, at the index of its enumerator");

/// The name of @p error, for diagnostics.
/// @param error The error.
/// @return Its PayloadErrorTable name.
[[nodiscard]] std::string_view toString(PayloadError error) noexcept;

} // namespace isoline::object
