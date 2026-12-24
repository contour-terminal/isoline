// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/symbols/SymbolSource.hpp>

namespace isoline::symbols::testing
{

/// A value as a comment of a debug guest writes it (guests.txt).
struct StatedValue
{
    std::string name {}; ///< What it is called in the value it is a child of.
    std::string text {}; ///< What a debugger shows; empty for a structure, which has children alone.
    std::vector<StatedValue> children {};
};

/// A comment `shows:` or `may show:`.
struct StatedVariable
{
    uint32_t line = 0;     ///< Where the comment begins.
    uint32_t codeLine = 0; ///< The next line of code, which declares the variable if it is no argument.
    std::string stop {};   ///< The stop it holds at; empty for every one.
    bool isSure = true;    ///< false for `may show:`: the value may be not available.
    std::string name {};   ///< The variable.
    StatedValue value {};  ///< Its value.
    /// The lines of the block it stands in, the last one included; those of the file for a comment outside of
    /// functions.
    uint32_t firstLine = 0;
    uint32_t lastLine = 0;
    uint32_t depth = 0; ///< How many blocks it stands in; 0 outside of functions.
};

/// A comment `stop:`.
struct StatedStop
{
    std::string name;
    uint32_t line = 0;
};

/// The comments of a source of the debug guests.
class SourceComments
{
  public:
    /// Reads @p file (REQUIRE: its comments follow the grammar).
    explicit SourceComments(std::string_view file);

    /// The stops, in the order of the lines.
    [[nodiscard]] std::vector<StatedStop> const& stops() const noexcept { return _stops; }

    /// What is stated, in the order of the lines.
    [[nodiscard]] std::vector<StatedVariable> const& variables() const noexcept { return _variables; }

    /// What is stated for a variable where a function stands.
    /// @param name The variable.
    /// @param line The line that the function stands on.
    /// @param stop The stop of the guest.
    /// @return The statements that hold there: those of the innermost block first, and in one block those for
    ///         the stop alone; those outside of functions last.
    [[nodiscard]] std::vector<StatedVariable> statedAt(std::string_view name,
                                                       uint32_t line,
                                                       std::string_view stop) const;

    /// The names that are stated for a function that stands on @p line, but not those outside of functions.
    [[nodiscard]] std::vector<std::string> namesAt(uint32_t line, std::string_view stop) const;

  private:
    std::vector<StatedStop> _stops;
    std::vector<StatedVariable> _variables;
};

/// How a value differs from what is stated; empty if it does not. A child that is not stated is no
/// difference if it is a pointer to virtual functions, which guests.txt leaves out. An address, `&NAME`, is
/// any that is not null; it is added to @p addresses with its name.
[[nodiscard]] std::string differenceOf(Value const& value,
                                       StatedValue const& stated,
                                       std::vector<std::pair<std::string, std::string>>& addresses);

} // namespace isoline::symbols::testing
