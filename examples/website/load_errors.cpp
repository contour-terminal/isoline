// SPDX-License-Identifier: Apache-2.0
//
// The website's example of a guest that does not load: loading checks everything before any of it runs, and a
// failure says why, as a value.

#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <span>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace api = isoline::api;

int main()
{
    auto const wasm =
        isoline::text::compileText(R"((module (func (export "nothing"))))", isoline::text::TextLimits {});
    if (!wasm)
        website::fail(isoline::text::specMessage(wasm.error()));
    auto const bytes = std::span<std::byte const> { *wasm };

    // --8<-- [start:truncated]
    // A module cut short, as a broken download would leave it.
    auto const engine = api::Engine { api::EngineConfig {} };
    if (auto const module = engine.load(bytes.first(bytes.size() - 1)); !module)
        std::cout << "cut short: " << api::describe(module.error()) << '\n';
    // --8<-- [end:truncated]

    // --8<-- [start:limit]
    // A module over a limit of loading: here, a size cap far below this module's.
    auto config = api::EngineConfig {};
    config.load.maxModuleBytes = 8;
    auto const capped = api::Engine { config };
    if (auto const module = capped.load(bytes); !module)
        std::cout << "too large: " << api::describe(module.error()) << '\n';
    // --8<-- [end:limit]

    if (!engine.load(bytes))
        website::fail("the whole module should load");
    return EXIT_SUCCESS;
}
