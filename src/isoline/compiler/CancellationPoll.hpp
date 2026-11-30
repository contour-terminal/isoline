// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <memory_resource>
#include <vector>

#include <isoline/compiler/CompileConfig.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/PolledGrowth.hpp>

namespace isoline::compiler
{

/// The compile's cancellation, as the IR's walks ask it whether to go on (intermediate::IInterruption).
class CancellationInterruption final: public intermediate::IInterruption
{
  public:
    /// The interruption of @p cancellation, which must outlive it.
    explicit CancellationInterruption(CompileCancellation const& cancellation) noexcept:
        _cancellation { &cancellation }
    {
    }

    /// Stop once the compile is cancelled.
    [[nodiscard]] intermediate::WalkControl control() const noexcept override
    {
        return _cancellation->poll() == CancellationState::Cancelled ? intermediate::WalkControl::Stop
                                                                     : intermediate::WalkControl::Continue;
    }

  private:
    CompileCancellation const* _cancellation;
};

/// The compile's cancellation, polled by a phase of a function's compile as it works: the phase counts its
/// units of work (an instruction, each of its operands or targets, a block, an edge, a move: whatever it
/// walks), and every intermediate::InterruptionPoll::Interval of them the cancellation is asked once. The
/// cancellation reaches a phase as an intermediate::IInterruption (the compile's CancellationInterruption),
/// as it reaches the IR's walks, so that a test can stop a phase at any one of its questions. So a
/// phase polls as often over one br_table of 65'520 labels, one block of a million instructions or a million
/// blocks of one, and no work of a phase goes uncounted (P5 Task 18).
class CancellationPoll
{
  public:
    /// A poll of @p interruption, which must outlive it.
    explicit CancellationPoll(intermediate::IInterruption const& interruption) noexcept:
        _interruption { &interruption }, _poll { &interruption }
    {
    }

    CancellationPoll(CancellationPoll const&) = delete;
    CancellationPoll(CancellationPoll&&) = delete;
    CancellationPoll& operator=(CancellationPoll const&) = delete;
    CancellationPoll& operator=(CancellationPoll&&) = delete;
    ~CancellationPoll() = default;

    /// Counts @p units of work done.
    /// @param units The work.
    /// @return Nothing; or Cancelled, once a question asked past an interval was answered so.
    [[nodiscard]] std::expected<void, CompileError> step(uint64_t units) noexcept
    {
        if (_poll.take(units) == intermediate::WalkControl::Continue)
            return {};
        return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
    }

    /// Grows each of @p pools ahead of its appends, the copies and frees counted (intermediate::growAhead()).
    /// @param pools What a phase appends to as it works.
    /// @return Nothing; or Cancelled, once a question asked during a growth was answered so.
    template <typename... Elements>
    [[nodiscard]] std::expected<void, CompileError> growAhead(std::pmr::vector<Elements>&... pools)
    {
        if ((... && (intermediate::growAhead(pools, _poll) == intermediate::WalkControl::Continue)))
            return {};
        return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
    }

    /// The cancellation as an IR walk asks it.
    [[nodiscard]] intermediate::IInterruption const& interruption() const noexcept { return *_interruption; }

  private:
    intermediate::IInterruption const* _interruption;
    intermediate::InterruptionPoll _poll;
};

} // namespace isoline::compiler
