// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>

#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols
{

/// The call stack of a guest that a debugger paused, as the symbol source for one of its modules reads and
/// writes it.
///
/// A client makes one in its debug::IDebugHandler::onStop(), and gives it to its source:
///
///     auto physical = PausedGuestStack { guest, module };
///     for (auto const& frame: symbols.stack(physical))
///         for (auto const& scope: symbols.scopes(frame))
///             show(symbols.variables(frame, scope, physical.guest(frame.physicalFrame), 0, 100));
///
/// Only frames that have a location have scopes, so guest() is asked for no other.
///
/// **Several modules.** The frames of modules other than @c module are there without a location, as those of
/// host functions are. For a client that has a source for each module, PausedProgram makes one stack of all
/// of them. All instances of a module are the module's: each frame reads the memory and the globals of its
/// own.
///
/// **No frame, or none of the module.** locationOf(0) gives nothing where the newest frame is another
/// module's or a host function's. It does so too where there is no frame at all, as at a trap whose call has
/// lost its last one (debug::PausedGuest::frames()): count() is 0 then, the source's stack is empty, and
/// there is nothing to show but the trap.
///
/// **Lifetime.** It refers to the PausedGuest, and ends before onStop() returns, together with every IGuest
/// and Value that came from it: nothing refuses them later. What is plain data stays good: a LogicalFrame, a
/// Scope and texts. But a frame of one stop is not looked up in the stack of the next, where the same number
/// is another frame; the client asks the source for the stack again. Two stacks of one stop show the same
/// guest, and a write through one is seen through the other.
///
/// It keeps no value of the guest, so it stays good after the client called the guest
/// (debug::PausedGuest::call()) and reads what that changed. A Value may keep where it lies, and is read
/// again from its frame, as it says.
///
/// **A thread that waits.** Of a component store's threads one stopped, and others may wait, each with a
/// stack of its own (debug::PausedGuest::suspended()). One is given to the second constructor: the frames,
/// the locals and the operands are that stack's, and the memory, the globals and the tables the paused
/// guest's, as they are at the stop, whichever thread changed them last. It is only read: every write is
/// refused (WriteError::NotWritable), one of the memory too, as the thread goes on from a wait and not from
/// where a person looks at it. Its newest frame is the host function's it waits in, as a rule, and has no
/// location. Once the stack is no longer good (debug::SuspendedStack), no value is there.
///
/// **Between two turns** of a component store's loop nothing is paused, and debug::Debugger::suspended() has
/// the stacks. The third constructor takes one alone: then the frames have their locations, and nothing is
/// read through them, as nobody reads the guest's memory meanwhile.
///
/// **Threads.** As debug::PausedGuest: the thread that runs the guest, or any other while that one waits in
/// onStop(), one at a time.
///
/// **What is read.** The memory and the globals are those of the frame's instance, and the memory is the
/// module's first one, which is all that C and C++ use. A local or global that holds a reference is none, as
/// no language's value lies in one that way. Operands are not given: a compiler goes on describing a
/// variable by an operand that the code has used up, where another value may lie by then, and a value that
/// is not available is better than a wrong one. IGuest::wasmValues() gives both, for a source that shows the
/// machine; but no operands of the newest frame at a trap, whose instruction may have used them. A pointer to
/// a function is looked up in the module's table, if it has only one: of several nothing says which one
/// indirect calls go through.
class PausedGuestStack final: public IStack
{
  public:
    /// @param guest The paused guest, which must outlive this.
    /// @param module The module of the source, as its engine loaded it; a copy will do.
    PausedGuestStack(debug::PausedGuest& guest, api::Module const& module);

    /// @param guest The paused guest, which must outlive this.
    /// @param waiting The stack of a thread of it that waits, which must outlive this, too.
    /// @param module The module of the source.
    PausedGuestStack(debug::PausedGuest& guest,
                     debug::SuspendedStack const& waiting,
                     api::Module const& module);

    /// @param waiting The stack of a thread between two turns, which must outlive this.
    /// @param module The module of the source.
    PausedGuestStack(debug::SuspendedStack const& waiting, api::Module const& module);

    PausedGuestStack(PausedGuestStack const&) = delete;
    PausedGuestStack& operator=(PausedGuestStack const&) = delete;
    PausedGuestStack(PausedGuestStack&&) = delete;
    PausedGuestStack& operator=(PausedGuestStack&&) = delete;
    ~PausedGuestStack() override;

    [[nodiscard]] uint32_t count() const override;
    [[nodiscard]] std::optional<debug::CodeLocation> locationOf(uint32_t frame) const override;

    /// What a frame's variables are read through.
    ///
    /// Precondition (checked): locationOf() gives a location for the frame.
    /// @param frame The frame.
    /// @return The guest as that frame sees it, as long as this object lives; the same one each time.
    [[nodiscard]] IGuest& guest(uint32_t frame) override;

  private:
    class Frame;
    class Functions;

    /// All frames of the stack.
    [[nodiscard]] std::span<debug::FrameInfo const> frames() const noexcept;

    /// Whether a frame is of the module.
    [[nodiscard]] bool isOfModule(debug::FrameInfo const& frame) const;

    debug::PausedGuest* _guest;                      ///< Null between two turns.
    debug::SuspendedStack const* _waiting = nullptr; ///< Whose frames they are; null for the guest's own.
    api::Module _module;
    std::unique_ptr<Functions> _functions; ///< Finds functions, and stays where it is; null without a guest.
    std::map<uint32_t, std::unique_ptr<Frame>> _frames; ///< Those asked for, by their number.
};

} // namespace isoline::symbols
