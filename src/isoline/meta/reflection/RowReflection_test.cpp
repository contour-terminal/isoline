// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <meta>
#include <optional>
#include <string_view>
#include <variant>

#include <isoline/meta/reflection/RowReflection.hpp>

// Every case is a STATIC_REQUIRE: what it checks is what the check translation units assert, at
// compile time, of Isoline's own layout tables. The fixtures are this file's.

namespace
{

using isoline::meta::reflection::layoutProblem;
using isoline::meta::reflection::variantTableProblem;

/// A field of Pair, in declaration order.
enum class PairField : uint8_t
{
    First,
    Second,
    Tag,
};

/// Where a field of a fixture record lies, as compiler::ContextLayoutRow has it.
template <typename Field>
struct LayoutRow
{
    Field field {};            ///< The field; equal to the row's index.
    std::string_view name;     ///< Its member's name.
    std::size_t offset = 0;    ///< offsetof its member.
    std::size_t size = 0;      ///< sizeof its member's type.
    std::size_t alignment = 0; ///< alignof its member's type.
};

/// A record of two same-size members and a smaller one.
struct Pair
{
    uint64_t first = 0;  ///< The first word.
    uint64_t second = 0; ///< The second word.
    uint8_t tag = 0;     ///< A byte.
};

/// The row of @p member, a member of Pair, as its field @p field.
#define PAIR_ROW(field_, member)                                                             \
    LayoutRow<PairField>                                                                     \
    {                                                                                        \
        .field = PairField::field_, .name = #member, .offset = offsetof(Pair, member),       \
        .size = sizeof(decltype(Pair::member)), .alignment = alignof(decltype(Pair::member)) \
    }

/// Pair's rows, member by member.
constexpr auto PairLayout =
    std::to_array({ PAIR_ROW(First, first), PAIR_ROW(Second, second), PAIR_ROW(Tag, tag) });

/// A field of Swapped, in declaration order, its first two swapped with their members' names: what a
/// rows-only reorder looks like to C++23, which sees offsets that still tile the record.
enum class SwappedField : uint8_t
{
    Second,
    First,
    Tag,
};

/// Pair's rows as a swap of the first two enumerators and names, the offsets left in place, describes them.
constexpr auto SwappedLayout = std::to_array<LayoutRow<SwappedField>>({
    { .field = SwappedField::Second,
      .name = "second",
      .offset = offsetof(Pair, first),
      .size = sizeof(uint64_t),
      .alignment = alignof(uint64_t) },
    { .field = SwappedField::First,
      .name = "first",
      .offset = offsetof(Pair, second),
      .size = sizeof(uint64_t),
      .alignment = alignof(uint64_t) },
    { .field = SwappedField::Tag,
      .name = "tag",
      .offset = offsetof(Pair, tag),
      .size = sizeof(uint8_t),
      .alignment = alignof(uint8_t) },
});

/// Pair's rows without its last member's.
constexpr auto ShortLayout = std::to_array({ PAIR_ROW(First, first), PAIR_ROW(Second, second) });

/// Pair's rows, the second one misnamed.
constexpr auto MisnamedLayout = std::to_array({
    PAIR_ROW(First, first),
    LayoutRow<PairField> { .field = PairField::Second,
                           .name = "other",
                           .offset = offsetof(Pair, second),
                           .size = sizeof(uint64_t),
                           .alignment = alignof(uint64_t) },
    PAIR_ROW(Tag, tag),
});

/// Pair's rows, the last one a word wide.
constexpr auto WideTagLayout = std::to_array({
    PAIR_ROW(First, first),
    PAIR_ROW(Second, second),
    LayoutRow<PairField> { .field = PairField::Tag,
                           .name = "tag",
                           .offset = offsetof(Pair, tag),
                           .size = sizeof(uint64_t),
                           .alignment = alignof(uint8_t) },
});

#undef PAIR_ROW

/// A field of Hidden, in declaration order.
enum class HiddenField : uint8_t
{
    Word,
};

/// A record whose one member is private, as runtime::RefSlot's are.
class Hidden
{
  public:
    /// The word.
    /// @return It.
    [[nodiscard]] constexpr uint64_t word() const noexcept { return _word; }

  private:
    uint64_t _word = 0; ///< The word.
};

/// Hidden's row, named without the member's underscore.
constexpr auto HiddenLayout = std::to_array<LayoutRow<HiddenField>>({
    { .field = HiddenField::Word,
      .name = "word",
      .offset = 0,
      .size = sizeof(uint64_t),
      .alignment = alignof(uint64_t) },
});

/// A variant's alternatives.
struct Alpha
{
};
/// @copydoc Alpha
struct Beta
{
};
/// @copydoc Alpha
struct Gamma
{
};

/// A variant whose rows name its alternatives.
using Greek = std::variant<Alpha, Beta, Gamma>;

/// One row of a table a Greek alternative indexes.
struct GreekRow
{
    uint8_t byte;                 ///< What the row says.
    std::string_view alternative; ///< Its alternative, named.
};

/// Greek's rows, in alternative order.
constexpr auto GreekRows = std::to_array<GreekRow>({
    { .byte = 0, .alternative = "Alpha" },
    { .byte = 1, .alternative = "Beta" },
    { .byte = 2, .alternative = "Gamma" },
});

/// Greek's rows with the first two swapped, names and all: the counts still agree.
constexpr auto SwappedGreekRows = std::to_array<GreekRow>({
    { .byte = 1, .alternative = "Beta" },
    { .byte = 0, .alternative = "Alpha" },
    { .byte = 2, .alternative = "Gamma" },
});

/// Greek's rows from its second alternative on, as DefinedValueTypeTable's start past the primitive.
constexpr auto TailGreekRows = std::to_array<GreekRow>({
    { .byte = 1, .alternative = "Beta" },
    { .byte = 2, .alternative = "Gamma" },
});

} // namespace

TEST_CASE("RowReflection.variantRowsInOrderPass")
{
    STATIC_REQUIRE(variantTableProblem<Greek, GreekRows, &GreekRow::alternative, 0>().empty());
    STATIC_REQUIRE(variantTableProblem<Greek, TailGreekRows, &GreekRow::alternative, 1>().empty());
}

TEST_CASE("RowReflection.swappedVariantRowsAreNamed")
{
    constexpr auto problem = std::string_view { std::define_static_string(
        variantTableProblem<Greek, SwappedGreekRows, &GreekRow::alternative, 0>()) };
    STATIC_REQUIRE(problem.starts_with("row 0 names Beta, where alternative 0 is "));
    STATIC_REQUIRE(problem.ends_with("Alpha"));
}

TEST_CASE("RowReflection.variantRowCountIsChecked")
{
    STATIC_REQUIRE(variantTableProblem<Greek, TailGreekRows, &GreekRow::alternative, 0>()
                   == "it has 2 rows for the 3 alternatives from 0 on");
}

TEST_CASE("RowReflection.layoutInDeclarationOrderPasses")
{
    STATIC_REQUIRE(layoutProblem<Pair, PairLayout>(3).empty());
    STATIC_REQUIRE(layoutProblem<Pair, PairLayout>(std::nullopt).empty());
}

TEST_CASE("RowReflection.swappedSameSizeMembersAreNamed")
{
    STATIC_REQUIRE(layoutProblem<Pair, SwappedLayout>(3)
                   == "row 0 (SwappedField::Second) stands where Pair::first is declared, whose field is "
                      "SwappedField::First");
}

TEST_CASE("RowReflection.missingRowIsNamed")
{
    STATIC_REQUIRE(layoutProblem<Pair, ShortLayout>(3) == "Pair has 3 members, and the table 2 rows");
}

TEST_CASE("RowReflection.aggregateCountIsCrossChecked")
{
    STATIC_REQUIRE(layoutProblem<Pair, PairLayout>(2) == "Pair has 3 members, but its aggregate count is 2");
}

TEST_CASE("RowReflection.wrongNameIsNamed")
{
    STATIC_REQUIRE(layoutProblem<Pair, MisnamedLayout>(3)
                   == "row 1 (PairField::Second) is named \"other\", but its member is Pair::second");
}

TEST_CASE("RowReflection.wrongSizeIsNamed")
{
    STATIC_REQUIRE(layoutProblem<Pair, WideTagLayout>(3)
                   == "row 2 (PairField::Tag): its size 8 is not Pair::tag's, 1");
}

TEST_CASE("RowReflection.privateMemberDropsItsUnderscore")
{
    STATIC_REQUIRE(layoutProblem<Hidden, HiddenLayout>(std::nullopt).empty());
}
