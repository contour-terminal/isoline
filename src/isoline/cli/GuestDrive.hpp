// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/net/StandardStreams.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>

#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/cli/Verbs.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/debug/Debugger.hpp>
#include <isoline/wasi/DriveHook.hpp>

// What driving a guest has in common for a core module (ModuleRun.hpp) and a component (ComponentRun.hpp):
// how it ends, and who is asked between its turns.
namespace isoline::cli
{

/// What a hook answers, and how a drive asks it: the WASI library's, which drives a component's call.
using wasi::askBetweenTurns;
using wasi::Turn;

/// The store a guest runs in, for whoever drives it.
struct GuestStore
{
    std::shared_ptr<api::Interrupter> interrupter;             ///< Ends the call that runs, from any thread.
    component::api::ComponentStore const* component = nullptr; ///< A component's store; null for a module's.
};

/// Asked wherever a drive runs no guest code: before the guest's first instruction, its start functions
/// included, before its call, and between two turns of a component's store. A store that waits for the host
/// is asked about every millisecond. Told of the guest's store beside that.
class ITurnHook: public wasi::IDriveHook
{
  public:
    ITurnHook() = default;
    ITurnHook(ITurnHook const&) = delete;
    ITurnHook(ITurnHook&&) = delete;
    ITurnHook& operator=(ITurnHook const&) = delete;
    ITurnHook& operator=(ITurnHook&&) = delete;
    ~ITurnHook() override;

    /// The guest's store was made, and no guest code ran in it yet. For most hooks that is nothing.
    /// @param store It; what it names lives until storeEnds().
    virtual void storeBegins(GuestStore const& store);

    /// The store is destroyed next, on this thread.
    virtual void storeEnds() noexcept;

    /// The guest ended and its store is gone, but its streams were not done within the time they have for it:
    /// the drive waits no more, and what they still hold is lost. For most hooks that is nothing.
    virtual void streamsGivenUp();
};

/// Tells a hook of a store, from its making to the end of its own scope, which lies within the store's.
class StoreNotice
{
  public:
    /// @param hook The hook; null: nobody is told.
    /// @param store The store.
    StoreNotice(ITurnHook* hook, GuestStore const& store): _hook { hook }
    {
        if (_hook != nullptr)
            _hook->storeBegins(store);
    }
    StoreNotice(StoreNotice const&) = delete;
    StoreNotice(StoreNotice&&) = delete;
    StoreNotice& operator=(StoreNotice const&) = delete;
    StoreNotice& operator=(StoreNotice&&) = delete;
    ~StoreNotice()
    {
        if (_hook != nullptr)
            _hook->storeEnds();
    }

  private:
    ITurnHook* _hook;
};

/// What a guest that is debugged is prepared with beside its command line, which names the interpreter then.
struct DebugSetup
{
    debug::Debugger* debugger = nullptr;              ///< For its one store, which it outlives.
    std::optional<interpreter::Dispatch> dispatch {}; ///< The interpreter's dispatch, where it was asked for.
    std::optional<uint64_t> maxSteps {};              ///< The steps of a call, likewise.
    std::optional<uint64_t> maxCompileBytes {};       ///< The bytes a module's lowering may take, likewise.
};

/// Makes the configuration `run` chooses one that debugs.
/// @param setup What to change; null, as for `run`: nothing.
/// @param config The interpreter's configuration, where @p setup is given.
void applyDebugSetup(DebugSetup const* setup, api::EngineConfig& config);

/// How a guest that did not fail came to its end.
enum class GuestEndKind : uint8_t
{
    Finished, ///< By itself: GuestEnd::status is its own.
    Stopped,  ///< Its hook answered Turn::End, or its store was interrupted. One that trapped before is none.
};

/// The end of a guest that did not fail.
struct GuestEnd
{
    GuestEndKind kind = GuestEndKind::Finished; ///< How it ended.
    ExitCode status = ExitCode::Success;        ///< What it exits with; a core module's is Success.
};

/// What driving a guest gives: its end, or why it failed.
using GuestOutcome = std::expected<GuestEnd, Failure>;

} // namespace isoline::cli
