// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <cstddef>

#include <isoline/runtime/testing/SmallStackThread.hpp>

using isoline::runtime::testing::runOnSmallStack;
using isoline::runtime::testing::wholePages;

TEST_CASE("SmallStackThread.roundsToWholePages")
{
    // Linux's and Windows' 4 KiB pages and Apple arm64's 16 KiB ones: a size on the grid stays, one past it
    // rounds up to the next page, and a system that names no page size takes the size as asked.
    struct Row
    {
        std::size_t bytes;
        std::size_t pageBytes;
        std::size_t rounded;
    };
    for (auto const& [bytes, page, rounded]: { Row { 4'096, 4'096, 4'096 },
                                               Row { 4'097, 4'096, 8'192 },
                                               Row { 1, 4'096, 4'096 },
                                               Row { 0, 4'096, 0 },
                                               Row { 16'384, 16'384, 16'384 },
                                               Row { 16'385, 16'384, 32'768 },
                                               Row { (512 * 1'024) + 1, 16'384, (512 * 1'024) + 16'384 },
                                               Row { 1'234'567, 16'384, 1'245'184 },
                                               Row { 1'234'567, 0, 1'234'567 } })
    {
        CAPTURE(bytes, page);
        CHECK(wholePages(bytes, page) == rounded);
    }
}

TEST_CASE("SmallStackThread.runsOnAStackOffThePageGrid")
{
    // What the spec runner asks for (an engine's nesting bytes and a MiB besides) is rarely a whole number of
    // pages, which macOS refuses unless it is rounded up first.
    for (auto const stackBytes:
         { (std::size_t { 512 } * 1024) + 1, std::size_t { 1 } << 20U, std::size_t { 1'234'567 } })
    {
        auto ran = false;
        auto const outcome = runOnSmallStack(stackBytes, [&] { ran = true; });
        CHECK(outcome.has_value());
        CHECK(ran);
    }
}
