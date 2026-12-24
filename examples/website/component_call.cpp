// SPDX-License-Identifier: Apache-2.0
//
// A first component (website/components.md): load a component that exports add(u32, u32) -> u32, instantiate
// it in a store of its own, and call its export as a C++ function, its type checked once when it is bound.

#include <cstdint>
#include <cstdlib>
#include <print>
#include <string_view>

#include <isoline/api/Engine.hpp>
#include <isoline/component/api/Component.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Linker.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/text/Forms.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/text/TopLevel.hpp>

using namespace isoline::component::api;
using namespace isoline::component::api::typed;

namespace
{

// --8<-- [start:guest]
// A component: a core module's add, lifted to the component type add(a: u32, b: u32) -> u32.
constexpr auto Adder = R"(
    (component
      (core module $code
        (func (export "add") (param i32 i32) (result i32) (i32.add (local.get 0) (local.get 1))))
      (core instance $instance (instantiate $code))
      (func (export "add") (param "a" u32) (param "b" u32) (result u32)
        (canon lift (core func $instance "add"))))
)";
// --8<-- [end:guest]

/// Reports @p message.
/// @param message What went wrong.
/// @return The program's exit status.
int fail(std::string_view message)
{
    std::println(stderr, "{}", message);
    return EXIT_FAILURE;
}

/// Loads the adder and calls its add(2, 3).
/// @return The program's exit status.
int run()
{
    auto const bytes =
        isoline::text::compileText(Adder, isoline::text::TextLimits {}, isoline::component::text::Forms);
    if (!bytes)
        return fail(isoline::text::specMessage(bytes.error()));

    // --8<-- [start:load]
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} }; // runs the core modules
    auto loader = EngineCoreModuleLoader { engine };
    auto validator = EngineCoreModuleValidator { engine };
    auto const component = Component::load(engine, *bytes, ComponentConfig {}, loader, validator);
    if (!component)
        return fail("cannot load the component");
    // --8<-- [end:load]

    // --8<-- [start:instantiate]
    auto const linker = Linker { ComponentConfig {} }; // what the host gives: nothing, here
    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto store = ComponentStore { engine, allocator, ComponentConfig {} };
    auto instance = store.instantiate(*component, linker);
    if (!instance)
        return fail("cannot instantiate the component");
    // --8<-- [end:instantiate]

    // --8<-- [start:call]
    auto add = TypedFunction<uint32_t(uint32_t, uint32_t)>::bind(*instance, "add");
    if (!add)
        return fail("the component exports no add(u32, u32) -> u32"); // no such export, or another type
    auto const sum = (*add)(2, 3); // std::expected<uint32_t, ComponentCallError>
    if (!sum)
        return fail("add(2, 3) failed");
    std::println("add(2, 3) = {}", *sum);
    // --8<-- [end:call]
    return EXIT_SUCCESS;
}

} // namespace

int main()
{
    return run();
}
