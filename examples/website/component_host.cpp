// SPDX-License-Identifier: Apache-2.0
//
// Hosting an extension, a component (docs/embedding.md, "Hosting an extension"): the world's types as C++
// types, a host resource and a host function on a Linker, a store of the extension's own, and a typed call of
// its export. The guest opens a surface through the host, drops it, and renders `[x]`.

#include <cstdint>
#include <cstdlib>
#include <expected>
#include <memory>
#include <print>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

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
namespace typed = isoline::component::api::typed;

namespace
{

// --8<-- [start:types]
struct Size
{
    uint32_t cols = 0;
    uint32_t rows = 0;
};
using Event =
    std::variant<Case<"title", std::string>, Case<"timer", Unit>, Case<"reply", std::vector<uint8_t>>>;
struct Surface // host.surface
{
};
// --8<-- [end:types]

} // namespace

// --8<-- [start:record]
template <>
struct typed::Record<Size>
{
    static constexpr auto Fields = std::tuple { field("cols", &Size::cols), field("rows", &Size::rows) };
};
// --8<-- [end:record]

namespace
{

/// The extension: it imports host.surface and host.open-surface, and exports render(cols, rows), which opens
/// a surface, drops it, and returns the bytes `[x]`.
constexpr auto Extension = R"(
    (component
      (import "isoline-test:extension/host@0.1.0" (instance $host
        (export "surface" (type (sub resource)))
        (export "open-surface" (func (result (own 0))))))
      (alias export $host "surface" (type $surface))
      (alias export $host "open-surface" (func $open-surface))
      (core func $surface-drop (canon resource.drop $surface))
      (core func $open-surface-core (canon lower (func $open-surface)))
      (core module $code
        (import "host" "open-surface" (func $open (result i32)))
        (import "host" "[resource-drop]surface" (func $drop (param i32)))
        (memory (export "memory") 1)
        (data (i32.const 16) "[x]")
        (func (export "render") (param i32 i32) (result i32)
          (call $drop (call $open))
          (i32.store (i32.const 0) (i32.const 16))
          (i32.store (i32.const 4) (i32.const 3))
          (i32.const 0)))
      (core instance $host-core
        (export "open-surface" (func $open-surface-core))
        (export "[resource-drop]surface" (func $surface-drop)))
      (core instance $instance (instantiate $code (with "host" (instance $host-core))))
      (alias core export $instance "memory" (core memory $memory))
      (func (export "render") (param "cols" u32) (param "rows" u32) (result (list u8))
        (canon lift (core func $instance "render") (memory $memory))))
)";

/// A surface's state on the host's side.
struct SurfaceObject
{
    std::vector<uint8_t> bytes {}; ///< What was drawn on it.
};

/// Why a host body failed: its HostFailure's code.
enum class HostError : uint8_t
{
    SurfaceTableFull = 1, ///< The host's table of surfaces is full.
    OwnRefused,           ///< The store refused the own (maxHostOwns or maxLiveValueBytes).
};

/// Erases a surface's object once the guest drops the last handle to it.
class SurfaceDestructor final: public isoline::component::runtime::IHostResourceDestructor
{
  public:
    /// @param surfaces The host's surfaces.
    /// @param destroyed Where each destroyed surface's rep is recorded.
    SurfaceDestructor(HostResourceTable<SurfaceObject>& surfaces, std::vector<uint32_t>& destroyed) noexcept:
        _surfaces { &surfaces }, _destroyed { &destroyed }
    {
    }

    void destroy(uint32_t rep) noexcept override
    {
        _destroyed->push_back(rep);
        _surfaces->erase(rep);
    }

  private:
    HostResourceTable<SurfaceObject>* _surfaces;
    std::vector<uint32_t>* _destroyed;
};

/// Reports @p message.
/// @param message What went wrong.
/// @return The program's exit status.
int fail(std::string_view message)
{
    std::println(stderr, "{}", message);
    return EXIT_FAILURE;
}

/// Hosts the extension and renders it once.
/// @return The program's exit status.
int run()
{
    auto const engine = isoline::api::Engine { isoline::api::EngineConfig {} };
    auto linker = Linker { ComponentConfig {} };
    auto surfaces = HostResourceTable<SurfaceObject> { 64 };
    auto destroyed = std::vector<uint32_t> {};

    // --8<-- [start:host]
    auto surface = HostResourceType { "surface", std::make_shared<SurfaceDestructor>(surfaces, destroyed) };
    auto resources = ResourceTypes<Surface> { surface };
    if (auto defined = linker.defineResource("isoline-test:extension/host@0.1.0#surface", surface); !defined)
        return fail(defined.error().message()); // a LinkerError: the linker is unchanged
    // A host body fails with a HostFailure whose code says which failure it was.
    auto const failure = [](HostError error) {
        return isoline::api::HostFailure { .kind = isoline::api::HostFailureKind::Embedder,
                                           .code = static_cast<uint32_t>(error),
                                           .mismatch = {} };
    };
    auto spec = functionType<Own<Surface>()>(linker, resources);
    if (!spec)
        return fail(spec.error().message());
    spec->maxCallBytes = 64 * 1024; // Contour's maxHostCallBytes
    auto const opened = linker.defineFunction(
        "isoline-test:extension/host@0.1.0#open-surface",
        *spec,
        makeTypedHostFunction<Own<Surface>()>([&](HostComponentContext& context) noexcept
                                                  -> std::expected<Own<Surface>, isoline::api::HostFailure> {
            auto const rep = surfaces.insert(SurfaceObject {});
            if (!rep)
                return std::unexpected { failure(HostError::SurfaceTableFull) };
            auto own = hostOwn<Surface>(context.store(), resources, *rep); // the guest's own, once returned
            if (!own)
            {
                surfaces.erase(*rep);                                      // the store holds no own of it
                return std::unexpected { failure(HostError::OwnRefused) }; // maxHostOwns or maxLiveValueBytes
            }
            return std::move(*own);
        }));
    if (!opened)
        return fail(opened.error().message());
    // --8<-- [end:host]

    // The world's other types are WIT types too: a function of them has a type in the linker.
    if (!functionType<void(Size, Event)>(linker))
        return fail("Size and Event have no WIT type");

    auto const bytes =
        isoline::text::compileText(Extension, isoline::text::TextLimits {}, isoline::component::text::Forms);
    if (!bytes)
        return fail(isoline::text::specMessage(bytes.error()));
    auto loader = EngineCoreModuleLoader { engine };
    auto validator = EngineCoreModuleValidator { engine };
    auto const component = Component::load(engine, *bytes, ComponentConfig {}, loader, validator);
    if (!component)
        return fail("cannot load the extension");

    auto allocator = isoline::api::HeapMemoryAllocator {};
    auto const limits = isoline::component::ComponentLimits {};
    // --8<-- [start:instantiate]
    auto store = ComponentStore { engine, allocator, ComponentConfig { .limits = limits } };
    auto instance = store.instantiate(*component, linker);
    // --8<-- [end:instantiate]
    if (!instance)
        return fail("cannot instantiate the extension");

    // --8<-- [start:call]
    auto render = TypedFunction<std::vector<uint8_t>(uint32_t, uint32_t)>::bind(*instance, "render");
    if (!render)
        return fail("the extension has no render(u32, u32) -> list<u8>");
    auto const rendered = (*render)(80, 1); // std::expected<std::vector<uint8_t>, ComponentCallError>
    // --8<-- [end:call]
    if (!rendered)
        return fail("render(80, 1) failed");
    std::println("render(80, 1) = {}", std::string(rendered->begin(), rendered->end()));
    std::println("surfaces destroyed: {}", destroyed.size());
    return EXIT_SUCCESS;
}

} // namespace

int main()
{
    return run();
}
