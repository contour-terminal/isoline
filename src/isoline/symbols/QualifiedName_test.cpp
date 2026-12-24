// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/symbols/detail/QualifiedName.hpp>

using isoline::symbols::detail::Parameters;
using isoline::symbols::detail::QualifiedName;
using isoline::symbols::detail::withoutArguments;

namespace
{

using Parts = std::vector<std::string>;

/// Whether @p wanted means the function named @p function.
[[nodiscard]] bool fits(std::string_view wanted, std::string_view function)
{
    return QualifiedName { wanted }.fits(QualifiedName { function });
}

} // namespace

TEST_CASE("QualifiedName.takesANameApart")
{
    CHECK(QualifiedName { "main" }.parts() == Parts { "main" });
    CHECK(QualifiedName { "::main" }.parts() == Parts { "main" });
    CHECK(QualifiedName { " geometry :: Point::length " }.parts() == Parts { "geometry", "Point", "length" });
    CHECK(QualifiedName { "a::Map<std::pair<int, b::C>>::find<x::Y>" }.parts()
          == Parts { "a", "Map<std::pair<int,b::C>>", "find<x::Y>" });
    CHECK(QualifiedName { "(anonymous namespace)::f" }.parts() == Parts { "(anonymous namespace)", "f" });
    CHECK(QualifiedName { "scaled< long  long >" }.parts() == Parts { "scaled<long long>" });
    CHECK(QualifiedName { "Point::~Point" }.parts() == Parts { "Point", "~Point" });
}

TEST_CASE("QualifiedName.isNoneForATextThatIsNoName")
{
    for (auto const* const text: { "", " ", "::", "a::", "a::::b", "::::a" })
    {
        INFO(text);
        CHECK(QualifiedName { text }.parts().empty());
        CHECK_FALSE(fits(text, "a"));
        CHECK_FALSE(fits("a", text));
    }
}

TEST_CASE("QualifiedName.knowsOperators")
{
    for (auto const* const name: { "operator<",
                                   "operator<<",
                                   "operator<=",
                                   "operator<=>",
                                   "operator<<=",
                                   "operator>",
                                   "operator>>",
                                   "operator->",
                                   "operator->*",
                                   "operator()",
                                   "operator[]",
                                   "operator-",
                                   "operator,",
                                   "operator>=",
                                   "operator>>=" })
    {
        INFO(name);
        CHECK(withoutArguments(name) == name);
        CHECK(QualifiedName { std::string { "A::" } + name }.parts() == Parts { "A", name });
        auto const instance = std::string { name } + "<b::C>";
        CHECK(withoutArguments(instance) == name);
        CHECK(QualifiedName { "A::" + instance }.parts() == Parts { "A", instance });
    }
    CHECK(QualifiedName { "A::operator std::vector<int>" }.parts()
          == Parts { "A", "operator std::vector<int>" });
    CHECK(withoutArguments("operator std::vector<int>") == "operator std::vector<int>");
    CHECK(withoutArguments("operators<int>") == "operators");
    CHECK(withoutArguments("twice<int>") == "twice");
    CHECK(withoutArguments("twice") == "twice");
}

TEST_CASE("QualifiedName.fitsWithLessThanTheWholeName")
{
    constexpr auto Length = std::string_view { "geometry::Point::length" };
    CHECK(fits("length", Length));
    CHECK(fits("Point::length", Length));
    CHECK(fits("geometry::Point::length", Length));
    CHECK(fits("::geometry::Point::length", Length));
    CHECK_FALSE(fits("::Point::length", Length));
    CHECK_FALSE(fits("geometry::length", Length));
    CHECK_FALSE(fits("ngth", Length));
    CHECK_FALSE(fits("Circle::length", Length));
    CHECK_FALSE(fits("other::geometry::Point::length", Length));
    CHECK_FALSE(fits("Point", Length));
}

TEST_CASE("QualifiedName.fitsWithoutTemplateArguments")
{
    constexpr auto Find = std::string_view { "Map<int, char>::find<long long>" };
    CHECK(fits("find", Find));
    CHECK(fits("Map::find", Find));
    CHECK(fits("Map<int,char>::find", Find));
    CHECK(fits("Map::find<long long>", Find));
    CHECK_FALSE(fits("find<int>", Find));
    CHECK_FALSE(fits("Map<int>::find", Find));
    // One that has none is not an instance.
    CHECK_FALSE(fits("find<int>", "find"));
}

TEST_CASE("QualifiedName.fitsWithoutANamespaceThatHasNoName")
{
    constexpr auto Hidden = std::string_view { "a::(anonymous namespace)::B::f" };
    CHECK(fits("a::B::f", Hidden));
    CHECK(fits("::a::B::f", Hidden));
    CHECK(fits("(anonymous namespace)::B::f", Hidden));
    CHECK(fits("::f", "(anonymous namespace)::f"));
    CHECK_FALSE(fits("a::f", Hidden));
}

TEST_CASE("QualifiedName.takesParametersOff")
{
    for (auto const& [text, parts]: { std::pair { "run()", Parts { "run" } },
                                      { "len(int)", Parts { "len" } },
                                      { "P::len( std::vector<int> const& ) const", Parts { "P", "len" } },
                                      { "twice<int>(int)", Parts { "twice<int>" } },
                                      { "A::operator()(int)", Parts { "A", "operator()" } },
                                      { "operator<<(std::ostream&, A const&)", Parts { "operator<<" } },
                                      { "operator<(A, A)", Parts { "operator<" } },
                                      { "operator<<int>(A)", Parts { "operator<<int>" } },
                                      { "A::operator bool() const", Parts { "A", "operator bool" } } })
    {
        INFO(text);
        auto const name = QualifiedName { text };
        CHECK(name.parts() == parts);
        CHECK(name.parameters() == Parameters::Given);
    }
    for (auto const* const text: { "run", "A::operator()", "(anonymous class)::operator()", "f<void (int)>" })
    {
        INFO(text);
        CHECK(QualifiedName { text }.parameters() == Parameters::None);
    }
}
