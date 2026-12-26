// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <isoline/api/Module.hpp>
#include <isoline/debug/CodeLocation.hpp>
#include <isoline/debug/PausedGuest.hpp>
#include <isoline/symbols/PausedGuestStack.hpp>
#include <isoline/symbols/StepDriver.hpp>
#include <isoline/symbols/SymbolSource.hpp>
#include <isoline/symbols/Target.hpp>

namespace isoline::symbols
{

/// A module of a program, and its source.
struct ModuleSymbols
{
    api::Module module;                           ///< As its engine loaded it; a copy will do.
    std::reference_wrapper<ISymbolSource> source; ///< Its source.
};

/// A guest that a debugger paused, over all modules that have a source: one PausedGuestStack for each, and
/// the stacks of their sources made one.
///
/// Its lifetime and threads are those of PausedGuestStack: it refers to the PausedGuest and ends before
/// onStop() returns.
class PausedProgram final: public IPausedProgram
{
  public:
    /// @param guest The paused guest, which must outlive this.
    /// @param modules The modules that have a source, whose sources must outlive this. Those left out have
    ///                none: their frames are there without a position.
    PausedProgram(debug::PausedGuest& guest, std::span<ModuleSymbols const> modules);

    /// The stack of a thread that waits meanwhile, to be read and not written, as PausedGuestStack says. It
    /// is for frames() and what they hold: a StepDriver steps the thread that stopped.
    /// @param guest The paused guest, which must outlive this.
    /// @param waiting The stack, which must outlive this, too.
    /// @param modules As above.
    PausedProgram(debug::PausedGuest& guest,
                  debug::SuspendedStack const& waiting,
                  std::span<ModuleSymbols const> modules);

    /// The stack of a thread between two turns of a component store's loop: its frames alone, of which
    /// nothing is read, as PausedGuestStack says.
    /// @param waiting The stack, which must outlive this.
    /// @param modules As above.
    PausedProgram(debug::SuspendedStack const& waiting, std::span<ModuleSymbols const> modules);

    PausedProgram(PausedProgram const&) = delete;
    PausedProgram& operator=(PausedProgram const&) = delete;
    PausedProgram(PausedProgram&&) = delete;
    PausedProgram& operator=(PausedProgram&&) = delete;
    ~PausedProgram() override;

    [[nodiscard]] InnermostCode innermost() override;
    [[nodiscard]] bool answersPauseRequest() override
    {
        return _guest != nullptr && _guest->answersPauseRequest();
    }
    [[nodiscard]] debug::OffsetRange innermostBody() override;
    [[nodiscard]] std::size_t depth() override { return _guest->frames().size(); }
    [[nodiscard]] std::vector<LogicalFrame> frames() override;

    /// The source that a frame came from: the one to ask for its scopes and variables.
    /// @param physicalFrame The frame (LogicalFrame::physicalFrame).
    /// @return The source; null for a host function's, for one of a module without a source, and from the
    ///         number of frames on.
    [[nodiscard]] ISymbolSource* sourceOf(uint32_t physicalFrame) const;

    /// What a frame's variables are read through.
    ///
    /// Precondition (checked): sourceOf() gives a source for the frame.
    /// @param physicalFrame The frame (LogicalFrame::physicalFrame).
    /// @return The guest as that frame sees it, as long as this object lives.
    [[nodiscard]] IGuest& guest(uint32_t physicalFrame);

  private:
    /// A module, and the guest as its source reads it.
    struct Part
    {
        ISymbolSource* source; ///< Never null.
        std::unique_ptr<PausedGuestStack> stack;
    };

    /// The part that a frame belongs to; nothing for a frame without a source.
    [[nodiscard]] std::optional<std::size_t> partOf(uint32_t physicalFrame) const;

    /// All frames of the stack.
    [[nodiscard]] std::span<debug::FrameInfo const> physicalFrames() const noexcept;

    debug::PausedGuest* _guest;                      ///< Null between two turns.
    debug::SuspendedStack const* _waiting = nullptr; ///< Whose frames they are; null for the guest's own.
    std::vector<Part> _parts;                        ///< In the order of the modules given.
};

} // namespace isoline::symbols
