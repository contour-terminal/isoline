// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/detail/TypePattern.hpp>

namespace isoline::symbols::detail
{

/// Whether a path ends with what its last member points to.
enum class Follow : uint8_t
{
    No,
    Yes, ///< It was written with a `*` before it.
};

/// The way from a value to one within or behind it: `__layout_.__begin_`. A pointer or a reference on the way
/// is followed.
struct Path
{
    std::vector<std::string> names {}; ///< The members, one in the other; none for the value itself, `.`.
    Follow follow = Follow::No;        ///< Whether to follow the pointer at its end.
};

/// What the Nth `*` of a rule's pattern stands for, `$N`.
struct ArgumentRef
{
    uint32_t index = 0; ///< From 0.
};

/// A whole number of 64 bits, with or without a sign.
struct RuleNumber
{
    uint64_t bits = 0;       ///< The number, of a negative one its two's complement.
    bool isNegative = false; ///< Whether it is less than 0.

    /// Equal when both are the same number.
    [[nodiscard]] bool operator==(RuleNumber const&) const noexcept = default;

    /// By their values, whatever their types were.
    [[nodiscard]] std::strong_ordering operator<=>(RuleNumber const& other) const noexcept
    {
        if (isNegative != other.isNegative)
            return isNegative ? std::strong_ordering::less : std::strong_ordering::greater;
        return bits <=> other.bits;
    }
};

/// Reads a number, all of a text.
/// @param text Digits, with `-` or `0x` before them.
/// @return It; nothing for one beyond 64 bits, and what is no number.
[[nodiscard]] std::optional<RuleNumber> parseNumber(std::string_view text) noexcept;

/// Where a rule wants a number.
using Operand = std::variant<RuleNumber, ArgumentRef, Path>;

/// How a condition compares.
///
/// The enumerators are the rows of ComparisonTable, in the same order.
enum class Comparison : uint8_t
{
    Equal,
    NotEqual,
    LessOrEqual,
    Less,
    GreaterOrEqual,
    Greater,
    AnyBit, ///< Whether they have a bit in common.
    Is,     ///< Whether the left one's type is described by the pattern on the right.
    Exists, ///< Whether the program names a type that is described by the pattern.
};

/// The last Comparison enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastComparison = Comparison::Exists;

/// One row of ComparisonTable: a comparison and how a rule writes it.
struct ComparisonRow
{
    Comparison comparison; ///< The comparison this row describes; equal to the row's index.
    std::string_view text; ///< How it is written.
};

/// Every comparison, one row per enumerator, in enumerator order.
inline constexpr auto ComparisonTable = std::to_array<ComparisonRow>({
    { .comparison = Comparison::Equal, .text = "==" },
    { .comparison = Comparison::NotEqual, .text = "!=" },
    { .comparison = Comparison::LessOrEqual, .text = "<=" },
    { .comparison = Comparison::Less, .text = "<" },
    { .comparison = Comparison::GreaterOrEqual, .text = ">=" },
    { .comparison = Comparison::Greater, .text = ">" },
    { .comparison = Comparison::AnyBit, .text = "&" },
    { .comparison = Comparison::Is, .text = "is" },
    { .comparison = Comparison::Exists, .text = "exists" },
});

// As many rows as enumerators, whose comparisons only rise: each row is at its enumerator's index.
static_assert(ComparisonTable.size() == static_cast<std::size_t>(std::to_underlying(LastComparison)) + 1
                  && std::ranges::adjacent_find(ComparisonTable,
                                                std::ranges::greater_equal {},
                                                &ComparisonRow::comparison)
                         == ComparisonTable.end(),
              "ComparisonTable must hold one row per Comparison, at the index of its enumerator");

/// A condition on a value: `__size_ <= __capacity_`.
struct Condition
{
    Operand left {};                              ///< What is compared.
    Comparison comparison = Comparison::NotEqual; ///< How.
    Operand right {};                             ///< With what; not where a type is compared.
    std::optional<TypePattern> type {};           ///< For Comparison::Is.
    std::string typeName {};                      ///< For Comparison::Exists: a pattern that may hold `$N`.
    std::string text {};                          ///< As the rule has it.
};

/// Where a summary has the number of children, `{size}`.
struct SizeRef
{
};

/// A text with values in it: `size {size}`, `{first} to {last}`.
struct Summary
{
    std::vector<std::variant<std::string, SizeRef, ArgumentRef, Path>> pieces {}; ///< In their order.
};

/// How the characters of a text are encoded.
///
/// The enumerators are the rows of EncodingTable, in the same order.
enum class TextEncoding : uint8_t
{
    Utf8,
    Utf16,
    Utf32,
};

/// The last TextEncoding enumerator; it must name whichever enumerator is listed last above.
inline constexpr auto LastTextEncoding = TextEncoding::Utf32;

/// One row of EncodingTable: an encoding, how a rule writes it, and the size of its units.
struct EncodingRow
{
    TextEncoding encoding; ///< The encoding this row describes; equal to the row's index.
    std::string_view text; ///< How it is written.
    uint32_t unitBytes;    ///< The bytes of a unit.
};

/// Every encoding, one row per enumerator, in enumerator order.
inline constexpr auto EncodingTable = std::to_array<EncodingRow>({
    { .encoding = TextEncoding::Utf8, .text = "utf8", .unitBytes = 1 },
    { .encoding = TextEncoding::Utf16, .text = "utf16", .unitBytes = 2 },
    { .encoding = TextEncoding::Utf32, .text = "utf32", .unitBytes = 4 },
});

// As many rows as enumerators, whose encodings only rise: each row is at its enumerator's index.
static_assert(EncodingTable.size() == static_cast<std::size_t>(std::to_underlying(LastTextEncoding)) + 1
                  && std::ranges::adjacent_find(EncodingTable,
                                                std::ranges::greater_equal {},
                                                &EncodingRow::encoding)
                         == EncodingTable.end(),
              "EncodingTable must hold one row per TextEncoding, at the index of its enumerator");

/// Where a text ends.
enum class TextEnd : uint8_t
{
    Size, ///< Behind as many characters as the size says.
    Zero, ///< At the first zero, which must be among them.
};

/// Elements that lie one behind the other.
struct ItemsKind
{
    std::optional<Path> data {};         ///< A pointer to the first, or the array that holds them.
    std::optional<Path> array {};        ///< An array, all of whose elements count; instead of `data`.
    std::optional<Operand> size {};      ///< How many there are.
    std::optional<Path> end {};          ///< A pointer behind the last; instead of `size`.
    std::optional<TextEncoding> text {}; ///< Set where they are the characters of a text.
    TextEnd textEnd = TextEnd::Size;     ///< Where that text ends.
    std::string element {};              ///< The name of the elements' type, which may hold `$N`; or empty
                                         ///< for what `data` points to.
    std::optional<Operand> capacity {};  ///< How many there is room for; not of elements without bytes.
};

/// What the nodes of a list and of a tree have in common.
struct NodeKind
{
    std::string type {};            ///< The name of a node's type; may hold `$N`.
    std::optional<Operand> size {}; ///< How many nodes there are.
    Path value {};                  ///< The element, from a node.
    std::optional<Path> key {};     ///< From the element: what it is found by.
    std::optional<Path> mapped {};  ///< From the element: what is found; with `key`.
};

/// Nodes, each of which leads to the next.
struct ListKind
{
    NodeKind node {};
    Path first {};                   ///< The pointer to the first node.
    Path next {};                    ///< From a node: the pointer to the next one, null behind the last.
    std::optional<Path> previous {}; ///< From a node: the pointer back, for a check.
    std::optional<Path> end {};      ///< A member whose address stands behind the last, instead of null.
};

/// Nodes with others to their left and right, in order.
struct TreeKind
{
    NodeKind node {};
    Path root {};                  ///< The pointer to the topmost node.
    Path left {};                  ///< From a node: the pointer to those before it.
    Path right {};                 ///< From a node: the pointer to those behind it.
    std::optional<Path> parent {}; ///< From a node: the pointer to the one above, for a check.
    std::optional<Path> header {}; ///< A member whose address the topmost node has as its parent.
};

/// Elements in blocks of one length, which a table of pointers leads to.
struct SegmentsKind
{
    Path blocks {};             ///< The pointer to the first pointer of the table.
    std::optional<Path> end {}; ///< The pointer behind its last, for a check.
    Operand start {};           ///< How many places of the first block come before the first element.
    Operand size {};            ///< How many elements there are.
    uint64_t blockBytes = 0;    ///< A block has as many elements as fit in these bytes…
    uint64_t blockLeast = 1;    ///< …but no fewer than these.
};

/// A child with a name of the rule's choice.
struct NamedPath
{
    std::string name {};
    Path path {};
};

/// Whether the children of a value may be changed.
enum class ChildAccess : uint8_t
{
    ReadWrite,
    ReadOnly, ///< Changing one would leave the container out of order.
};

/// Some members, or members of the bases.
struct FieldsKind
{
    std::vector<NamedPath> members {}; ///< The children.
    std::optional<Path> basesOf {};    ///< Or a member, for each of whose bases there is a child…
    Path value {}; ///< …which is this member of the base, or else its own base, or itself.
};

/// One of several things, or nothing.
struct ChoiceKind
{
    std::optional<Path> value {}; ///< What is shown.
    std::optional<Operand>
        index {};  ///< With it: `value` is looked for in the `next` of the `next` of `first`.
    Path first {}; ///< With `index`.
    Path next {};  ///< With `index`.
    std::optional<Path> pointer {}; ///< Or a pointer, whose target is shown.
    std::string text {};            ///< Or a word.
};

/// A type that is shown as one of its members.
struct AdapterKind
{
    Path member {};
};

/// What a variant shows.
using KindRule =
    std::variant<ItemsKind, ListKind, TreeKind, SegmentsKind, FieldsKind, ChoiceKind, AdapterKind>;

/// One layout, or one state, of a type.
struct VariantRule
{
    std::vector<Condition> when {};                ///< All must hold, or it is passed over.
    std::vector<Condition> valid {};               ///< All must hold, or the value is damaged.
    std::optional<Summary> summary {};             ///< The value's text; else the rule's.
    KindRule kind {};                              ///< The value's children.
    ChildAccess children = ChildAccess::ReadWrite; ///< Whether they may be changed.
    uint32_t line = 0;                             ///< Where it is in its file.
};

/// One row of LanguageTable: a language and how a rule writes it.
struct LanguageRow
{
    SourceLanguage language; ///< The language this row describes.
    std::string_view text;   ///< How it is written.
};

/// The languages that a rule may be for.
inline constexpr auto LanguageTable = std::to_array<LanguageRow>({
    { .language = SourceLanguage::C, .text = "c" },
    { .language = SourceLanguage::Rust, .text = "rust" },
});

/// How values of some types are shown.
struct Rule
{
    std::vector<TypePattern> types {};         ///< Which types.
    std::optional<SourceLanguage> language {}; ///< Of types in this language alone; nothing for any.
    std::optional<Summary> summary {};         ///< The value's text; else the kind's.
    std::vector<VariantRule> variants {}; ///< The first that fits is taken; if none does, the raw view is.
    uint32_t line = 0;                    ///< Where it is in its file.
};

/// The rules of one source.
class RuleSet
{
  public:
    /// A rule that describes a type.
    struct Match
    {
        Rule const* rule = nullptr;            ///< The rule, which lives as long as the set.
        std::vector<std::string> arguments {}; ///< What each `*` of its pattern stands for.
    };

    /// @param rules The rules; of two equally exact ones the later wins.
    explicit RuleSet(std::vector<Rule> rules);

    /// Finds the rule for a type.
    /// @param name The type's name, as ITypedValue::plainTypeName() gives it.
    /// @param language The language that the type was written in.
    /// @return The most exact one; nothing if there is none.
    [[nodiscard]] std::optional<Match> find(std::string_view name, SourceLanguage language) const;

    /// How many rules it has.
    [[nodiscard]] std::size_t size() const noexcept { return _rules.size(); }

  private:
    /// A pattern and its rule.
    struct Entry
    {
        std::size_t rule = 0;
        std::size_t pattern = 0;
    };

    [[nodiscard]] TypePattern const& patternOf(Entry const& entry) const
    {
        return _rules[entry.rule].types[entry.pattern];
    }

    std::vector<Rule> _rules;
    std::map<std::string, std::vector<Entry>, std::less<>> _entries; ///< By key, the best first.
};

} // namespace isoline::symbols::detail
