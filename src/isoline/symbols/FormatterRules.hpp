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
    class FormatContext;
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
/// Value::explanation() tells why a value is not shown as its rule was meant to.
///
/// **Which rule.** `type` is a pattern, or an array of them, for the name of a type without typedefs,
/// `const`, `struct` and inline namespaces, but with all template arguments. `*` stands for any one argument,
/// `**` at the end for any number of further ones, also none; `char[*]` is an array of any size,
/// and `*[*]` one of any elements, which may be arrays: of `int[2][3]` there are two of `int[3]`. Rust's
/// `&str`, `&mut str`, `&[*]` and `&mut [*]` are structures with a pointer and a length, for which there may
/// be rules, but none for a plain reference or pointer; `[*]` is a slice within `alloc::boxed::Box<[*], **>`.
/// With `language`, `c` (which C++ is, too) or `rust`, a rule is for types in that language alone. Of several
/// rules the one of the more important source is taken (Formatters), then the one whose pattern has more
/// names in it (`A<B<*, *>>` before `A<*>`), then with fewer `**`, then with fewer `*`, then the later one.
/// Its first variant whose members all exist and whose conditions hold says what is shown; if there is none,
/// the value is shown as the language has it. A rule without variants asks for just that.
///
/// **Paths** are names of members joined by `.`, `.` alone being the value itself. A member of a base or of
/// an unnamed member is found by its name alone, and a pointer on the way is followed; a `*` before the path
/// follows the pointer at its end, too. Where a number is wanted, a path, a number, `true`, `false` or `$N`
/// may stand: what the Nth `*` of the pattern stands for.
///
/// **Conditions** (`when`, `valid`) are texts, or arrays of texts that must all hold: two numbers with `==`,
/// `!=`, `<`, `<=`, `>`, `>=` or `&` (a bit in common) between them; `PATH is PATTERN` for the type of a
/// member; or `exists PATTERN`, for whether the program names such an instance of a template. `when` tells
/// variants apart, such as the versions of a library. `valid` is what is true of every value the program has
/// finished making: where it is not, the value says that it is damaged and has its plain members as children.
/// So what may be true of another library belongs into `when`.
///
/// **Summaries** (`summary`, of a variant or, for all of its variants without one, of the rule) are the text
/// of the value: `{PATH}` is the text of a member, `{$N}` an argument, and
/// `{size}` the number of children; `{{` and `}}` are braces.
///
/// **Kinds**, one a variant:
/// - `items`: `data`, a pointer or an array, with `size`, or with `end`, a pointer; or `array`, all of one.
///   `text` (`utf8`, `utf16` or `utf32`) makes it a text, with `"textEnd": "zero"` up to its first zero.
///   With `data` there may be `element`, the name of the elements' type, which may hold `$N`: for a buffer
///   of plain bytes, or whose pointer has another type. It is one of the template arguments of the value's
///   type, or a type of the program, and where nothing describes it the rule does not fit. A type within a
///   function is meant only by values whose type is made in that function, too; so it is for `node`. And
///   `capacity`, how many elements there is room for: with more the value is damaged, but for elements of 0
///   bytes, which need no room.
/// - `list`: `first` and `next`, pointers; `node`, the name of the nodes' type, which may hold `$N`; `value`,
///   from a node. Optional are `size`; `end`, a member whose address ends the list; `previous`, a node's
///   pointer back; and `key` and `mapped`, from the value.
/// - `tree`: `root`, `left`, `right`, `node`, `value`; optional `size`, `key`, `mapped`, `parent`, a node's
///   pointer up, and `header`, a member whose address the root has as its parent.
/// - `segments`: `blocks`, a pointer to pointers to blocks; `start`, `size`; `blockBytes` and `blockLeast`: a
///   block has as many elements as fit in those bytes, but at least so many. Optional is `end` of the
///   pointers.
/// - `fields`: `members`, an array of `{ "name", "path" }`; or `basesOf`, a member, and `value`, a member of
///   each of its bases. A base without it is shown by its own base, or by itself.
/// - `choice`: `value`; or `index`, `first`, `next` and `value`, for as many `next` as `index` says; or
///   `pointer`; or `text`, a word.
/// - `adapter`: `member`, which is shown instead.
///
/// With `"readOnly": true` the children of a variant cannot be changed, as the elements of an ordered set
/// must not be. A key of a `list` or a `tree` cannot be changed either way. `comment` is allowed in the file,
/// in a rule and in a variant.
///
/// **What cannot be described** in this version of the format: a list whose pointers lead to a member within
/// the next node instead of to its start; a size with a flag in one of its bits; a ring buffer. Such a rule
/// would read the wrong bytes: write none, or one without variants. Later keys for these leave the version
/// at 1. No rule applies to a program compiled with
/// `-gsimple-template-names`, whose types are named without their arguments.
class FormatterRules
{
  public:
    /// No rules.
    FormatterRules();

    /// Reads a file of rules.
    /// @param json The text of the file.
    /// @return The rules, or the first thing that is wrong with them.
    [[nodiscard]] static std::expected<FormatterRules, RuleError> read(std::string_view json);

    /// The rules for the C++ standard library (libc++) of the wasi-sdk that Isoline is tested with, and for
    /// strings, vectors, slices, cells and counted pointers of Rust's. With another library, or another
    /// version whose types differ, values are shown as the language has them.
    /// @return The rules.
    [[nodiscard]] static FormatterRules const& builtIn();

    /// The file that builtIn() was read from: an example of every kind of rule, and a start for the rules of
    /// another library.
    /// @return The text, as read() takes it, which lives as long as the program.
    [[nodiscard]] static std::string_view builtInText() noexcept;

    /// How many rules there are.
    /// @return Their count.
    [[nodiscard]] std::size_t size() const noexcept;

  private:
    /// It looks for the rule of a type.
    friend class detail::FormatContext;

    explicit FormatterRules(std::shared_ptr<detail::RuleSet const> rules) noexcept;

    std::shared_ptr<detail::RuleSet const> _rules; ///< Never null.
};

/// Whether the built-in rules are used.
enum class BuiltInRules : uint8_t
{
    Ignored, ///< They are not: for a guest with another library whose types have the same names and members.
    Used,    ///< They are, behind all others.
};

/// The rules a source shows values by. Those of the user come first, then the
/// embedder's, then the built-in ones; of one kind, the later file first.
struct Formatters
{
    std::vector<FormatterRules> user {};       ///< From the files of the person who debugs.
    std::vector<FormatterRules> embedder {};   ///< From the program that hosts the guest, for its own types.
    BuiltInRules builtIn = BuiltInRules::Used; ///< Whether FormatterRules::builtIn() counts, too.
};

} // namespace isoline::symbols
