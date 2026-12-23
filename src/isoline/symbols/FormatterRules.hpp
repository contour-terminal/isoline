// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace isoline::symbols
{

namespace detail
{
    class RuleSet;
} // namespace detail

/// What is wrong with a file of formatter rules.
struct RuleError
{
    uint32_t line = 1;      ///< The line, counted from 1.
    uint32_t column = 1;    ///< The byte in the line, counted from 1.
    std::string message {}; ///< What is wrong there and what was expected, for a person.

    /// Compares two errors.
    [[nodiscard]] bool operator==(RuleError const&) const = default;
};

/// Rules for how a debugger shows values of library types: a `std::vector` as its elements, a `std::string`
/// as its text. They are data, never code, and what following them reads of a guest is bounded.
///
/// A file of rules is JSON:
///
///     { "version": 1,
///       "rules": [
///         { "type": "app::Stack<*>",
///           "variants": [
///             { "when": "data_ != 0", "valid": "used_ <= room_",
///               "summary": "{size} on the stack",
///               "items": { "data": "data_", "size": "used_" } },
///             { "choice": { "text": "empty" } } ] } ] }
///
/// **Which rule.** `type` is a pattern, or an array of them, for the name of a type without typedefs, `const`
/// and inline namespaces, but with all template arguments. `*` stands for any one argument, `**` at the end
/// for any number of further ones, also none; `char[*]` is an array of any size. Of several rules the one of
/// the more important source is taken (Formatters), then the one with fewer `**`, then with fewer `*`, then
/// the later one. Its first variant whose members all exist and whose conditions hold says what is shown; if
/// there is none, the value is shown as the language has it. A rule without variants asks for just that.
///
/// **Paths** are names of members joined by `.`, `.` alone being the value itself. A member of a base or of
/// an unnamed member is found by its name alone, and a pointer on the way is followed; a `*` before the path
/// follows the pointer at its end, too. Where a number is wanted, a path, a number or `$N` may stand: what
/// the Nth `*` of the pattern stands for.
///
/// **Conditions** (`when`, `valid`) are texts, or arrays of texts that must all hold: two numbers with `==`,
/// `!=`, `<`, `<=`, `>`, `>=` or `&` (a bit in common) between them, or `PATH is PATTERN` for the type of a
/// member. `when` tells variants apart, such as the versions of a library. `valid` is what is true of every
/// value the program has finished making: where it is not, the value says that it is damaged and has its
/// plain members as children.
///
/// **Summaries** are the text of the value: `{PATH}` is the text of a member, `{$N}` an argument, and
/// `{size}` the number of children; `{{` and `}}` are braces.
///
/// **Kinds**, one a variant:
/// - `items`: `data`, a pointer or an array, with `size`, or with `end`, a pointer; or `array`, all of one.
///   `text` (`utf8`, `utf16` or `utf32`) makes it a text, with `"textEnd": "zero"` up to its first zero.
/// - `list`: `first` and `next`, pointers; `node`, the name of the nodes' type, which may hold `$N`; `value`,
///   from a node. Optional are `size`; `end`, a member whose address ends the list; `previous`, a node's
///   pointer back; and `key` and `mapped`, from the value.
/// - `tree`: `root`, `left`, `right`, `node`, `value`; optional `size`, `key`, `mapped`, `parent`, a node's
///   pointer up, and `header`, a member whose address the root has as its parent.
/// - `segments`: `blocks`, a pointer to pointers to blocks; `start`, `size`; `blockBytes` and `blockLeast`: a
///   block has as many elements as fit in those bytes, but at least so many. Optional is `end` of the
///   pointers.
/// - `fields`: `members`, an array of `{ "name", "path" }`; or `basesOf`, a member, and `value`, a member of
///   each of its bases.
/// - `choice`: `value`; or `index`, `first`, `next` and `value`, for as many `next` as `index` says; or
///   `pointer`; or `text`, a word.
/// - `adapter`: `member`, which is shown instead.
///
/// `comment` is allowed in the file, in a rule and in a variant.
class FormatterRules
{
  public:
    /// No rules.
    FormatterRules();

    /// Reads a file of rules.
    /// @param json The text of the file.
    /// @return The rules, or the first thing that is wrong with them.
    [[nodiscard]] static std::expected<FormatterRules, RuleError> read(std::string_view json);

    /// The rules for the C++ standard library (libc++) of the wasi-sdk that Isoline is tested with. With
    /// another library, or another version whose types differ, values are shown as the language has them.
    /// @return The rules.
    [[nodiscard]] static FormatterRules const& builtIn();

    /// How many rules there are.
    /// @return Their count.
    [[nodiscard]] std::size_t size() const noexcept;

    /// The rules, for Isoline's own use.
    /// @return Them, as long as this object or a copy of it lives.
    [[nodiscard]] detail::RuleSet const& rules() const noexcept { return *_rules; }

  private:
    explicit FormatterRules(std::shared_ptr<detail::RuleSet const> rules) noexcept;

    std::shared_ptr<detail::RuleSet const> _rules; ///< Never null.
};

/// The rules a source shows values by, beside the built-in ones. Those of the user come first, then the
/// embedder's, then the built-in ones; of one kind, the later file first.
struct Formatters
{
    std::vector<FormatterRules> user {};     ///< From the files of the person who debugs.
    std::vector<FormatterRules> embedder {}; ///< From the program that hosts the guest, for its own types.
};

} // namespace isoline::symbols
