// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/symbols/detail/TypePattern.hpp>

using isoline::symbols::detail::TypePattern;

namespace
{

using Arguments = std::optional<std::vector<std::string>>;

/// What each `*` of a pattern stands for in a name.
[[nodiscard]] Arguments match(std::string_view pattern, std::string_view name)
{
    auto const read = TypePattern::parse(pattern);
    REQUIRE(read.has_value());
    // Rules are looked up by the key first, so it must agree with the match.
    auto found = read->match(name);
    if (found.has_value() && !read->key().empty())
        CHECK(read->key() == TypePattern::keyOf(name));
    return found;
}

/// What is wrong with a pattern.
[[nodiscard]] std::string faultOf(std::string_view pattern)
{
    auto const read = TypePattern::parse(pattern);
    REQUIRE_FALSE(read.has_value());
    return read.error();
}

} // namespace

TEST_CASE("TypePattern.match", "[symbols]")
{
    struct Row
    {
        std::string_view pattern;
        std::string_view name;
        Arguments found;
    };
    auto const rows = std::to_array<Row>({
        // Names without wildcards.
        { "app::Point", "app::Point", Arguments { std::in_place } },
        { "app::Point", "app::Points", std::nullopt },
        { "app::Point", "app::Point<int>", std::nullopt },
        { "std::tuple<>", "std::tuple<>", Arguments { std::in_place } },
        { "std::tuple<>", "std::tuple<int>", std::nullopt },
        { "std::vector< int >", "std::vector<int>", Arguments { std::in_place } },
        { "Box<int *>", "Box<int*>", Arguments { std::in_place } },
        // `*` is one argument, `**` any number.
        { "Pair<*, *>", "Pair<int, char>", Arguments { { "int", "char" } } },
        { "Pair<*,*>", "Pair<int, char>", Arguments { { "int", "char" } } },
        { "Pair<*, *>", "Pair<int>", std::nullopt },
        { "Pair<*, *>", "Pair<int, char, long>", std::nullopt },
        { "Pair<*, *>", "Couple<int, char>", std::nullopt },
        { "List<*, **>", "List<int>", Arguments { { "int" } } },
        { "List<*, **>", "List<int, A<int>, 3>", Arguments { { "int" } } },
        { "List<*, **>", "List<>", std::nullopt },
        { "List<**>", "List<>", Arguments { std::in_place } },
        { "List<**>", "List", std::nullopt },
        { "*", "int", Arguments { { "int" } } },
        // Operators have brackets that are no pairs.
        { "app::operator<", "app::operator<", Arguments { std::in_place } },
        { "app::operator<", "app::operator>", std::nullopt },
        // Arguments with commas, brackets and quotes in them.
        { "Map<*, *>",
          "Map<Pair<int, char>, Map<int, int>>",
          Arguments { { "Pair<int, char>", "Map<int, int>" } } },
        { "F<*, *>", "F<void (int, char), int>", Arguments { { "void (int, char)", "int" } } },
        { "F<*, *>", "F<'<', ','>", Arguments { { "'<'", "','" } } },
        { "F<*, *>",
          "F<(lambda at /a,b/<x>:792:9), (E)1>",
          Arguments { { "(lambda at /a,b/<x>:792:9)", "(E)1" } } },
        // Wildcards within an argument.
        { "Map<int, List<*, **>>", "Map<int, List<char, long>>", Arguments { { "char" } } },
        { "Map<int, List<*, **>>", "Map<int, Pile<char, long>>", std::nullopt },
        // Arrays.
        { "char[*]", "char[16]", Arguments { { "16" } } },
        { "char[*]", "int[16]", std::nullopt },
        { "char[*]", "char[2][3]", std::nullopt },
        { "char const[*]", "char const[6]", Arguments { { "6" } } },
        // The first bound is the array's own, the others are those of its elements.
        { "*[*]", "int[2][3]", Arguments { { "int[3]", "2" } } },
        { "*[*]", "int[2][3][4]", Arguments { { "int[3][4]", "2" } } },
        { "*[]", "int[][3]", Arguments { { "int[3]" } } },
        { "*[*][3]", "int[2][3]", Arguments { { "int", "2" } } },
        { "*[*][3]", "int[2][4]", std::nullopt },
        { "int[2][3]", "int[2][3]", Arguments { std::in_place } },
        { "int[2][3]", "int[3][2]", std::nullopt },
        { "Ptr<*[*]>", "Ptr<List<int[5]>[2][3]>", Arguments { { "List<int[5]>[3]", "2" } } },
        { "*[*]", "(lambda at /a.cpp:1:2)[3]", Arguments { { "(lambda at /a.cpp:1:2)", "3" } } },
        // Pointers to arrays, which are none.
        { "Ptr<*[*]>", "Ptr<int (*)[3]>", std::nullopt },
        { "Ptr<*[*]>", "Ptr<int (&)[2][3]>", std::nullopt },
        { "Ptr<*[*]>", "Ptr<int (Point::*)[3]>", std::nullopt },
        { "Ptr<*[]>", "Ptr<int[]>", Arguments { { "int" } } },
        { "Ptr<*[]>", "Ptr<int[4]>", std::nullopt },
        { "Ptr<*[]>", "Ptr<int>", std::nullopt },
        // The slices of Rust are no arrays, and a reference to an array is no slice.
        { "&str", "&str", Arguments { std::in_place } },
        { "&str", "&mut str", std::nullopt },
        { "&[*]", "&[i32]", Arguments { { "i32" } } },
        { "&[*]", "&[&[i32]]", Arguments { { "&[i32]" } } },
        { "&[*]", "&[[u8; 2]]", Arguments { { "[u8; 2]" } } },
        { "&[*]", "&[(i32, [u8; 2])]", Arguments { { "(i32, [u8; 2])" } } },
        { "&[*]", "&mut [i32]", std::nullopt },
        { "&[*]", "&[]", std::nullopt },
        { "&mut [*]", "&mut [i32]", Arguments { { "i32" } } },
        { "&[*]", "&[i32; 2]", std::nullopt },
        { "&[*]", "&[i32][2]", std::nullopt },
        { "&[Vec<*>]", "&[Vec<i32>]", Arguments { { "i32" } } },
        { "*[*]", "&[i32]", std::nullopt },
        { "*[*]", "&[i32][2]", Arguments { { "&[i32]", "2" } } },
        { "*[*]", "&[i32][2][3]", Arguments { { "&[i32][3]", "2" } } },
        { "*[*]", "&i32[2]", Arguments { { "&i32", "2" } } },
        { "Box<[*], **>", "Box<[i32], Global>", Arguments { { "i32" } } },
        { "Box<[*], **>", "Box<[i32; 2], Global>", std::nullopt },
        { "Box<[*], **>", "Box<i32[2], Global>", std::nullopt },
        // The versions of a library.
        { "std::__2::vector<*, **>", "std::vector<int, std::allocator<int>>", Arguments { { "int" } } },
        { "std::__1::string", "std::string", Arguments { std::in_place } },
    });
    for (auto const& row: rows)
    {
        CAPTURE(row.pattern, row.name);
        CHECK(match(row.pattern, row.name) == row.found);
    }
}

TEST_CASE("TypePattern.exactness", "[symbols]")
{
    auto const exactness = [](std::string_view text) {
        return TypePattern::parse(text)->exactness();
    };
    CHECK(exactness("A<int>") > exactness("A<*>"));
    CHECK(exactness("A<*, *>") > exactness("A<**>"));
    CHECK(exactness("A<int, **>") > exactness("A<*, **>"));
    CHECK(exactness("A<*>") > exactness("A<*, *>"));
    // A name within an argument counts more than any number of `*` and `**`.
    CHECK(exactness("A<B<*, *>>") > exactness("A<*>"));
    CHECK(exactness("A<B<*, *, **>, **>") > exactness("A<*>"));
    CHECK(exactness("A<*[*]>") > exactness("A<*>"));
    CHECK(exactness("A<B<*>, *>") == exactness("A<*, B<*>>"));
}

TEST_CASE("TypePattern.faults", "[symbols]")
{
    CHECK(faultOf("") == "a type's name is empty");
    CHECK(faultOf("  ") == "a type's name is empty");
    CHECK(faultOf("**").contains("expected a type's name"));
    CHECK(faultOf("A<**, *>") == "`**` must be the last argument in `A<**, *>`");
    for (auto const* const name: { "A]", "]", "A[", "A<int]>", "&[i32", "&mut [" })
        CHECK(faultOf(name).contains("`[` and `]` are not in pairs"));
    CHECK(faultOf("A<*") == "`<` and `>` are not in pairs in `A<*`");
    CHECK(faultOf("*[*][*]").contains("only the first bound"));
    CHECK(faultOf("A<*[2][*][3]>").contains("only the first bound"));
    CHECK(faultOf("A<*>::Node").contains("not as in `A<*>::Node`"));
    CHECK(faultOf("A<*>::Node<*>").contains("`*` stands for a whole template argument"));
    CHECK(faultOf("A<*> const").contains("`*` stands for a whole template argument"));

    auto deep = std::string { "int" };
    for ([[maybe_unused]] auto const level: std::array<int, 40> {})
        deep = std::format("A<{}>", deep);
    CHECK(faultOf(deep) == "template arguments are nested too deeply");
}
