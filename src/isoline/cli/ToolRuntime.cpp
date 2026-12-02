// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ToolRuntime.hpp>

#include <cstddef>

namespace isoline::cli
{

namespace
{
    /// How many threads blocking calls run on: one, as a verb makes them one at a time (D13).
    constexpr auto BlockingThreads = std::size_t { 1 };
} // namespace

ToolRuntime::ToolRuntime(): _blocking { BlockingThreads }
{
}

} // namespace isoline::cli
