// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>

namespace isoline::api
{
class Store;
} // namespace isoline::api

namespace isoline::runtime
{
class IDebugHook;
} // namespace isoline::runtime

/// Guest debugging: a debugger is attached to one store of an engine with debug code
/// (api::EngineConfig::debugCode).
namespace isoline::debug
{

/// The client of a debugger. It is told of nothing yet: no stop is delivered.
class IDebugHandler
{
  public:
    virtual ~IDebugHandler() = default;
};

/// What a debugger does beside what its client asks of it, fixed at its construction. Nothing yet.
struct DebuggerOptions
{
};

/// A debugger, attached to a store by api::StoreOptions::debugger for as long as the store lives, and free
/// for another after it.
///
/// It is used on the thread that uses its store.
class Debugger
{
  public:
    /// A debugger attached to no store.
    /// @param handler Its client; must outlive it.
    /// @param options What it does beside what the client asks.
    explicit Debugger(IDebugHandler& handler, DebuggerOptions const& options = {});

    Debugger(Debugger const&) = delete;
    Debugger(Debugger&&) = delete;
    Debugger& operator=(Debugger const&) = delete;
    Debugger& operator=(Debugger&&) = delete;

    /// Precondition (checked): no live store has it attached.
    ~Debugger();

  private:
    /// A store attaches its debugger as it is made, and detaches it once it is gone.
    friend class api::Store;

    class Hook;

    /// Attaches it to a store, from any thread.
    /// @return What the store's engine tells it, valid until detach(); null where a live store has it.
    [[nodiscard]] runtime::IDebugHook* attach() noexcept;

    /// Detaches it from its store, whose instances are gone.
    void detach() noexcept;

    std::unique_ptr<Hook> _hook; ///< Its side of the engine's interface; never null.
};

} // namespace isoline::debug
