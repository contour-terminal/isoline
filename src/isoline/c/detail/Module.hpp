// SPDX-License-Identifier: Apache-2.0
//
// What module.h's and wasm.h's modules are: an api::Module, immutable and shared by every copy, with host
// info of each wasm_module_t object's own (plan P17a, M7).
#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/Engine.hpp>
#include <isoline/c/detail/Handles.hpp>
#include <isoline/c/detail/Object.hpp>
#include <isoline/c/isoline.h>
#include <isoline/runtime/ContextSlot.hpp>

namespace isoline::c::detail
{

/// The @p size bytes at @p bytes as a span; the empty span for a size of 0, whatever @p bytes is. The size is
/// the caller's: a span of it is read only by what checks it first (a module byte limit, an object limit).
[[nodiscard]] auto bytesOf(uint8_t const* bytes, std::size_t size) noexcept -> std::span<std::byte const>;

/// Loads @p bytes, @p size of them, with @p engine: the size is checked against the engine's module byte
/// limit before a byte is read.
/// @param contextSlots Its context slot imports (api::Engine::load()): none for a module loaded alone.
/// @return The module; or why it was refused, owned by the caller, naming the proposal that would admit it
///         (isoline_error_feature()) where one would. Throws std::bad_alloc when the host has no memory.
[[nodiscard]] auto loadModule(api::Engine const& engine,
                              uint8_t const* bytes,
                              std::size_t size,
                              std::span<runtime::ContextSlotImport const> contextSlots = {})
    -> std::expected<api::Module, isoline_error_t*>;

/// A module as the C API holds it: the loaded module, the engine that loaded it, and, on an engine that
/// precompiles, the module's bytes, which serialization needs and api::Module does not keep (D10).
struct LoadedModule
{
    api::Module module;                        ///< The module.
    std::shared_ptr<EngineState const> engine; ///< The engine that loaded it; never null.
    std::vector<std::byte> bytes;              ///< Its binary on the compiled engine; empty elsewhere.
};

/// Whether a module of @p engine keeps its bytes: on the compiled engine, the only one that serializes.
[[nodiscard]] auto keepsModuleBytes(EngineState const& engine) noexcept -> bool;

/// @p module of @p engine, shared, keeping @p bytes where keepsModuleBytes() says so.
/// Throws std::bad_alloc when the host has no memory for it.
[[nodiscard]] auto shareModule(api::Module const& module,
                               std::shared_ptr<EngineState const> engine,
                               std::span<std::byte const> bytes) -> std::shared_ptr<LoadedModule const>;

} // namespace isoline::c::detail

/// A loaded module as the C API shares it: every wasm_module_t and wasm_shared_module_t of one load holds the
/// same one, which is what makes them the same module (wasm_module_same()).
using SharedModule = std::shared_ptr<isoline::c::detail::LoadedModule const>;

/// wasm.h's module: the loaded module, and this object's own host info.
struct wasm_module_t final: wasm_ref_t
{
  public:
    /// @param module The module, never null.
    explicit wasm_module_t(SharedModule module) noexcept: _module { std::move(module) } {}

    /// The module.
    [[nodiscard]] auto module() const noexcept -> isoline::api::Module const& { return _module->module; }

    /// The module, shared.
    [[nodiscard]] auto shared() const noexcept -> SharedModule const& { return _module; }

    /// The module as loaded: its engine and, on the compiled engine, its bytes.
    [[nodiscard]] auto loaded() const noexcept -> isoline::c::detail::LoadedModule const& { return *_module; }

    /// Its host info, this object's own; null when none was set.
    [[nodiscard]] auto hostInfo() const noexcept -> void* override { return _hostInfo; }

    /// Sets its host info, finalized by @p finalizer when replaced or when this object is deleted; the host
    /// info it replaces is finalized now.
    void setHostInfo(void* info, isoline::c::detail::Finalizer finalizer) noexcept override
    {
        _hostInfo = info;
        _finalizer = std::move(finalizer);
    }

    /// Whether @p other is a module of the same load: copies share one loaded module.
    [[nodiscard]] auto isSame(wasm_ref_t const& other) const noexcept -> bool override
    {
        auto const* const module = dynamic_cast<wasm_module_t const*>(&other);
        return module != nullptr && module->_module == _module;
    }

    /// A copy sharing the module, with no host info of its own yet.
    [[nodiscard]] auto clone() const -> std::unique_ptr<isoline::c::detail::Object> override
    {
        return std::make_unique<wasm_module_t>(_module);
    }

  private:
    SharedModule _module;                                          ///< The module, shared by every copy.
    void* _hostInfo = nullptr;                                     ///< This object's host info.
    isoline::c::detail::Finalizer _finalizer { nullptr, nullptr }; ///< Finalizes it.
};

/// wasm.h's shared module: a module to hand to another thread or store.
struct wasm_shared_module_t
{
    SharedModule module; ///< The module, never null.
};
