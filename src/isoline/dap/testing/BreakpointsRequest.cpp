// SPDX-License-Identifier: Apache-2.0
#include <isoline/dap/testing/BreakpointsRequest.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <string_view>
#include <utility>
#include <vector>

#include <isoline/dap/testing/Editor.hpp>
#include <isoline/json/Value.hpp>
#include <isoline/symbols/testing/TestModule.hpp>

namespace isoline::dap::testing
{

using symbols::testing::lineWith;

BreakpointsRequest atFunctions(std::vector<std::string_view> const& names)
{
    auto list = json::Array {};
    for (auto const name: names)
        list.emplace_back(json::Object { { "name", name } });
    return { .command = "setFunctionBreakpoints", .arguments = { { "breakpoints", std::move(list) } } };
}

BreakpointsRequest atLine(std::string_view source, std::string_view text)
{
    auto list = json::Array {};
    if (!text.empty())
        list.emplace_back(json::Object { { "line", int64_t { lineWith(source, text) } } });
    return { .command = "setBreakpoints",
             .arguments = { { "source", json::Object { { "path", std::format("/guest/{}", source) } } },
                            { "breakpoints", std::move(list) } } };
}

void stopAt(Editor& editor, std::string_view program, BreakpointsRequest const& request)
{
    editor.launch(program);
    CHECK(isSuccess(editor.ask(request.command, request.arguments)));
    CHECK(isSuccess(editor.ask("configurationDone")));
    CHECK(textAt(editor.event("stopped"), { "reason" }).ends_with("breakpoint"));
}

} // namespace isoline::dap::testing
