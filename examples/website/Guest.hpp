// SPDX-License-Identifier: Apache-2.0
#pragma once

// What the website's later examples share, so that each shows only what it is about: first_call.cpp has the
// same steps written out.

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

namespace website
{

/// Ends the program with @p message.
/// @param message What went wrong.
[[noreturn]] inline void fail(std::string_view message)
{
    std::cerr << message << '\n';
    std::exit(EXIT_FAILURE);
}

/// Compiles and loads a guest written as text.
/// @param engine The engine to load it with.
/// @param text The guest.
/// @return The module; the program ends when it does not load.
[[nodiscard]] inline isoline::api::Module load(isoline::api::Engine const& engine, std::string_view text)
{
    auto const wasm = isoline::text::compileText(text, isoline::text::TextLimits {});
    if (!wasm)
        fail(isoline::text::specMessage(wasm.error()));
    auto module = engine.load(*wasm);
    if (!module)
        fail(isoline::api::describe(module.error()));
    return *std::move(module);
}

/// Makes a store whose limits fit this thread's stack.
/// @param engine The engine.
/// @param memory Where its guests' memories come from.
/// @param limits What its guests may use.
/// @return The store; the program ends when it cannot be made.
[[nodiscard]] inline std::unique_ptr<isoline::api::Store> makeStore(
    isoline::api::Engine const& engine,
    isoline::api::IMemoryAllocator& memory,
    isoline::api::StoreLimits const& limits = {})
{
    auto options = isoline::api::StoreOptions {};
    options.limits = limits;
    options.stackFit = isoline::api::StackFit::FitToThisThread;
    auto store = isoline::api::Store::create(engine, memory, options);
    if (!store)
        fail("cannot make a store");
    return *std::move(store);
}

/// Instantiates @p module.
/// @param store The store it lives in.
/// @param module The module.
/// @param imports What the host gives it.
/// @return The instance; the program ends when it cannot start.
[[nodiscard]] inline isoline::api::Instance start(isoline::api::Store& store,
                                                  isoline::api::Module const& module,
                                                  isoline::api::Imports const& imports = {})
{
    auto instance = store.instantiate(module, imports);
    if (!instance)
        fail("cannot start the guest");
    return *std::move(instance);
}

} // namespace website
