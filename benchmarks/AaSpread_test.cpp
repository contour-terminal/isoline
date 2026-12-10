// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <chrono>

#include "AaSpread.hpp"

namespace
{

using Milliseconds = std::chrono::duration<double, std::milli>;

} // namespace

TEST_CASE("AaSpread.percentOfPassA", "[benchmark]")
{
    // The distance of B's median from A's, either side, relative to A's, in seven columns.
    CHECK(isoline::benchmarks::formatAaSpread(Milliseconds { 2.0 }, Milliseconds { 2.006 }) == "  0.3 %");
    CHECK(isoline::benchmarks::formatAaSpread(Milliseconds { 2.0 }, Milliseconds { 1.994 }) == "  0.3 %");
    CHECK(isoline::benchmarks::formatAaSpread(Milliseconds { 1.0 }, Milliseconds { 1.0 }) == "  0.0 %");
    CHECK(isoline::benchmarks::formatAaSpread(Milliseconds { 1.0 }, Milliseconds { 3.0 }) == "200.0 %");
}

TEST_CASE("AaSpread.zeroMedianIsNotANumber", "[benchmark]")
{
    // A median of zero (an operation shorter than the clock's tick) has no spread relative to it: never
    // `inf %` (B's median above zero) nor `nan %` (both zero).
    CHECK(isoline::benchmarks::formatAaSpread(Milliseconds { 0.0 }, Milliseconds { 0.001 }) == "    n/a");
    CHECK(isoline::benchmarks::formatAaSpread(Milliseconds { 0.0 }, Milliseconds { 0.0 }) == "    n/a");
}
