// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <isoline/dap/Debuggee.hpp>
#include <isoline/dap/Limits.hpp>
#include <isoline/dap/detail/Output.hpp>

using namespace isoline::dap;
using namespace isoline::dap::detail;
using enum OutputCategory;

namespace
{
struct CharacterCase
{
    std::string_view text;
    std::size_t end;
};

constexpr auto CharacterCases = std::to_array<CharacterCase>({
    { "", 0 },
    { "abc", 3 },
    { "\xC3\xA4", 2 },         // ä
    { "a\xC3", 1 },            // its first byte
    { "a\xE2\x82", 1 },        // two of three
    { "a\xE2\x82\xAC", 4 },    // €
    { "\xF0\x9F\x98", 0 },     // three of four
    { "\xF0\x9F\x98\x80", 4 }, // an emoji
    { "a\x80\x80", 3 },        // no character at all: passed on as it is
    { "\x80\x80\x80\x80", 4 },
    { "\xFF", 1 },
});
} // namespace

TEST_CASE("dap.Output: text is never cut within a character", "[dap]")
{
    for (auto const& row: CharacterCases)
    {
        INFO(row.end << " of " << row.text.size());
        CHECK(endOfCharacters(row.text) == row.end);
    }
}

TEST_CASE("dap.Output: pieces are joined by category, and a character split over two is sent whole", "[dap]")
{
    auto queue = OutputQueue { Limits {} };
    CHECK(queue.write(Stdout, "a") == Room::More);
    CHECK(queue.write(Stdout, "b\xC3") == Room::More);
    CHECK(queue.write(Stderr, "!") == Room::More);
    CHECK(queue.size() == 3);
    CHECK(queue.takeAll() == std::vector<OutputPart> { { Stdout, "ab" }, { Stderr, "!" } });
    CHECK(queue.write(Stdout, "\xA4") == Room::More);
    CHECK(queue.take() == OutputPart { Stdout, "\xC3\xA4" });
    CHECK(queue.take() == std::nullopt);
    // At the end, what was begun is sent as it is.
    CHECK(queue.write(Stdout, "c\xC3") == Room::More);
    CHECK(queue.takeRest() == std::vector<OutputPart> { { Stdout, "c" }, { Stdout, "\xC3" } });
    CHECK(queue.takeRest().empty());
}

TEST_CASE("dap.Output: a part is no larger than an event may be, and ends with a character", "[dap]")
{
    auto queue = OutputQueue { Limits { .outputEventBytes = 4 } };
    CHECK(queue.write(Stdout, "abc\xC3\xA4xyz.") == Room::More);
    CHECK(queue.take() == OutputPart { Stdout, "abc" });
    CHECK(queue.take() == OutputPart { Stdout, "\xC3\xA4xy" });
    CHECK(queue.size() == 2);
    CHECK(queue.take() == OutputPart { Stdout, "z." });
    CHECK(queue.size() == 0);

    // The default is the design's.
    auto whole = OutputQueue { Limits {} };
    CHECK(whole.write(Stdout, std::string(65'537, 'x')) == Room::More);
    CHECK(whole.take()->text.size() == 65'536);
    CHECK(whole.take()->text.size() == 1);
}

TEST_CASE("dap.Output: a writer is told when as much waits as may, and called once there is room", "[dap]")
{
    auto queue = OutputQueue { Limits { .outputWaiting = 4 } };
    CHECK(queue.write(Stdout, "abc") == Room::More);
    CHECK(!queue.takeOwedCall());
    CHECK(queue.write(Stderr, "d") == Room::Full);
    // All of it was taken, and none was dropped, but there is no room yet.
    CHECK(queue.size() == 4);
    CHECK(!queue.takeOwedCall());
    CHECK(queue.take() == OutputPart { Stdout, "abc" });
    CHECK(queue.takeOwedCall());
    CHECK(!queue.takeOwedCall());

    auto byDefault = OutputQueue { Limits {} };
    CHECK(byDefault.write(Stdout, std::string(1'048'575, 'x')) == Room::More);
    CHECK(byDefault.write(Stdout, "x") == Room::Full);
}

TEST_CASE("dap.Output: once nobody reads it, output is dropped, there is room, and an owed call is made",
          "[dap]")
{
    auto queue = OutputQueue { Limits { .outputWaiting = 1 } };
    CHECK(queue.write(Stdout, "ab\xC3") == Room::Full);
    queue.drop();
    CHECK(queue.takeOwedCall());
    CHECK(queue.write(Stdout, "abcdef") == Room::More);
    CHECK(queue.size() == 0);
    CHECK(queue.takeRest().empty());
}
