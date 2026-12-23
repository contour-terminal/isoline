// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dwarf/ByteReader.hpp>
#include <isoline/dwarf/Error.hpp>

namespace isoline::dwarf
{

class Unit;

/// What a row of a line table says about its address, as a bitmask.
enum class LineFlags : uint8_t
{
    None = 0b0'0000,
    IsStatement = 0b0'0001,   ///< A good place for a breakpoint: a statement begins here.
    BasicBlock = 0b0'0010,    ///< A basic block begins here.
    PrologueEnd = 0b0'0100,   ///< The function's prologue is done here.
    EpilogueBegin = 0b0'1000, ///< The function's epilogue begins here.
    /// No code: the address behind the last row's code. Such a row may have IsStatement too, which then means
    /// nothing: ask for this flag first.
    EndSequence = 0b1'0000,
};

/// The flags of either operand.
/// @return Their union.
[[nodiscard]] constexpr LineFlags operator|(LineFlags lhs, LineFlags rhs) noexcept
{
    return static_cast<LineFlags>(std::to_underlying(lhs) | std::to_underlying(rhs));
}

/// Whether @p flags has one of the flags in @p wanted.
/// @param flags The flags of a row.
/// @param wanted The flags asked about.
/// @return true when the two share a flag.
[[nodiscard]] constexpr bool holds(LineFlags flags, LineFlags wanted) noexcept
{
    return (std::to_underlying(flags) & std::to_underlying(wanted)) != 0;
}

/// One row of a line table: the code from its address up to that of the next row comes from this place of the
/// source.
struct LineRow
{
    /// The file of a row whose number is beyond any file's.
    static constexpr auto NoFile = std::numeric_limits<uint32_t>::max();

    uint64_t address = 0;              ///< Where the code begins; it may pass 32 bits.
    uint32_t file = 0;                 ///< The number of the file, for LineTable::file().
    uint32_t line = 0;                 ///< The line, from 1; 0 for code of no line.
    uint32_t column = 0;               ///< The column, from 1; 0 if it is not known.
    LineFlags flags = LineFlags::None; ///< What else is said.

    /// Compares two rows.
    [[nodiscard]] bool operator==(LineRow const&) const noexcept = default;
};

/// One file of a line table. The names are views into the sections, of any bytes.
struct LineFile
{
    uint32_t number = 0;        ///< What the rows call it: from 0 in version 5, from 1 in version 4.
    std::string_view name;      ///< Its name, which may be a path of its own.
    std::string_view directory; ///< Its directory; empty for the one the unit was compiled in.
    /// Why the path is not known in full; the rest of the table is as good as ever. The name is empty if it
    /// cannot be read itself: LimitReached beyond Limits::pathLength. Else what the name counts from is
    /// missing (BadOffset for a directory the table does not have) or cannot be read.
    std::optional<Error> problem {};
};

namespace detail
{
    /// How a line program is written, as the header of its table says.
    struct LineEncoding
    {
        std::span<std::byte const> operandCounts; ///< The operands of each standard opcode, from opcode 1 on.
        LineFlags statement = LineFlags::None;    ///< What a sequence begins with: IsStatement or None.
        uint8_t instructionLength = 1;            ///< What an advance of the address is multiplied by.
        int8_t lineBase = 0;                      ///< The least a special opcode adds to the line.
        uint8_t lineRange = 1;                    ///< How many such advances there are; never 0.
        uint8_t opcodeBase = 1;                   ///< The first special opcode; never 0.
        uint8_t addressSize = 4;                  ///< The bytes of an address.
    };
} // namespace detail

/// Reads the rows of a line table one by one, in the order of its program, and keeps none.
///
/// Rows come in sequences, each closed by a row with LineFlags::EndSequence; the code of a row ends where the
/// next row of its sequence begins. Sequences are in no order, and a damaged or unusual one may go backwards
/// inside. To find an address, look for two neighbours in a sequence with the address between them; to find a
/// line, look at every row.
///
/// Left out is the code a linker dropped: a sequence that is given a dead address (isDeadAddress()), or whose
/// address passes 64 bits, before its first row. If that happens behind a row, the sequence ends there, with
/// an EndSequence at the address it had. Addresses are added in 64 bits, never cut to the unit's address
/// size, and are not compared with the module's code: a sequence at address 0, as some tools mark dropped
/// code, is given like any other.
///
/// A cursor is a value. A copy goes on by itself from the same row, so one taken at the start of a sequence
/// is a cheap way back to it. It needs the DebugInfo to live, and not the LineTable.
class LineCursor
{
  public:
    /// The next row. The work of all calls together is bounded by the size of the program.
    /// @return The row; nothing after the last one; or why the program cannot be read further, which every
    ///         later call gives again. Truncated is also a last sequence without its end: its rows up to here
    ///         are good, but how far the code of the last one goes is not known.
    [[nodiscard]] Expected<std::optional<LineRow>> next();

  private:
    friend class LineTable;

    /// A cursor before the first row.
    LineCursor(detail::LineEncoding const& encoding, ByteReader const& program) noexcept:
        _encoding { encoding }, _program { program }, _registers { .statement = encoding.statement }
    {
    }

    /// What a step of the program gives: a row, or nothing.
    using Step = std::optional<LineRow>;

    /// How far the current sequence is.
    enum class Sequence : uint8_t
    {
        Fresh,   ///< No row yet.
        Open,    ///< Rows were given, and an end must follow.
        Dropped, ///< Nothing more is given up to its end.
    };

    /// The registers of the line machine. Numbers are kept in 64 bits, where a line may go below 0 and come
    /// back.
    struct Registers
    {
        uint64_t address = 0;
        uint64_t file = 1;
        uint64_t line = 1;
        uint64_t column = 0;
        LineFlags statement = LineFlags::None; ///< IsStatement or None.
        LineFlags marks = LineFlags::None;     ///< The flags that hold for the next row alone.
    };

    /// Runs the program up to its next row.
    [[nodiscard]] Expected<Step> run();

    /// Runs the opcode @p opcode, which is read already.
    [[nodiscard]] Expected<Step> execute(uint8_t opcode);

    /// Runs what follows the opcode 0.
    [[nodiscard]] Expected<Step> executeExtended();

    /// Steps over the operands of a standard opcode without a meaning here.
    [[nodiscard]] Expected<Step> skipOperands(uint8_t opcode);

    /// The row the registers hold.
    [[nodiscard]] LineRow row(LineFlags flags) const noexcept;

    /// Gives a row, unless the sequence is dropped.
    [[nodiscard]] Step append() noexcept;

    /// Ends the sequence and begins the next.
    [[nodiscard]] Step endSequence() noexcept;

    /// Drops the rest of the sequence, and ends it if it is open.
    [[nodiscard]] Step dropSequence() noexcept;

    /// Adds @p count times @p size to the address.
    [[nodiscard]] Step advance(uint64_t count, uint8_t size) noexcept;

    /// Adds what the special opcode @p opcode does to the address.
    [[nodiscard]] Step advanceSpecial(uint8_t opcode) noexcept;

    detail::LineEncoding _encoding;
    ByteReader _program;
    Registers _registers;
    Sequence _sequence = Sequence::Fresh;
    std::optional<Error> _failure {};
};

/// The line table of a unit, of version 4 or 5: its files, and its rows through a cursor.
///
/// It keeps its list of files, whose names stay in the sections, and nothing of the rows. It lives as long as
/// the DebugInfo of its unit (see there).
class LineTable
{
  public:
    /// Reads the header of a unit's line table.
    /// @param unit The unit.
    /// @return The table; NoSection if the unit names none or .debug_line is missing; UnsupportedVersion;
    ///         UnsupportedUnit for the 64-bit format, for addresses of another size than the unit's, and for
    ///         several operations in one instruction, which Wasm has none of; LimitReached beyond
    ///         Limits::lineFiles; or what is wrong with the header. A name that cannot be read, or a file in
    ///         a directory that is not there, is no failure: LineFile::problem.
    [[nodiscard]] static Expected<LineTable> of(Unit const& unit);

    /// All files, by rising number.
    /// @return The files, as long as the table lives.
    [[nodiscard]] std::span<LineFile const> files() const noexcept { return _files; }

    /// The file a row names. Number 0 is the unit's own source in version 5 and no file in version 4.
    /// @param number LineRow::file.
    /// @return The file, as long as the table lives; nullptr if the table has none of that number.
    [[nodiscard]] LineFile const* file(uint32_t number) const noexcept;

    /// The path of a file: its name, behind its directory and that of the compilation unless they are
    /// absolute (for POSIX or for Windows). Nothing else is changed: `.` and `..` stay.
    /// With a LineFile::problem it is as much of the end of the path as is known, the name at least.
    /// @param file One of files().
    /// @return The path; the problem if the name itself cannot be read; LimitReached beyond
    ///         Limits::pathLength.
    [[nodiscard]] Expected<std::string> pathOf(LineFile const& file) const;

    /// How much memory this table keeps on the heap: its list of files.
    /// @return The bytes.
    [[nodiscard]] uint64_t keptBytes() const noexcept { return _files.capacity() * sizeof(LineFile); }

    /// The rows.
    /// @return A cursor before the first one.
    [[nodiscard]] LineCursor rows() const noexcept { return LineCursor { _encoding, _program }; }

  private:
    LineTable(detail::LineEncoding const& encoding,
              ByteReader const& program,
              std::vector<LineFile> files,
              std::string_view compilationDirectory,
              uint32_t pathLength) noexcept:
        _encoding { encoding },
        _program { program },
        _files { std::move(files) },
        _compilationDirectory { compilationDirectory },
        _pathLength { pathLength }
    {
    }

    detail::LineEncoding _encoding;
    ByteReader _program;
    std::vector<LineFile> _files;
    std::string_view _compilationDirectory;
    uint32_t _pathLength;
};

} // namespace isoline::dwarf
