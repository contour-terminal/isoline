// SPDX-License-Identifier: Apache-2.0
#pragma once

// A hand-encoded caller of a module's entry trampoline that fills every register the host convention
// preserves with a sentinel first, for the tests that check what the trampoline gives back (Trampoline_test)
// and what an unwinder recovers through it (UnwindExecuted_test). Test support, linked into no shipped
// binary.

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/TargetDescription.hpp>
#include <isoline/execution/CodeMemory.hpp>

namespace isoline::execution::testing
{

/// The registers a SentinelThunk checks, at most: every General and every Float one.
inline constexpr auto SentinelSlots = std::size_t { 32 };

/// What a SentinelThunk sets @p reg to before the trampoline runs: its file and number in the low bits; an
/// XMM register's high quadword holds the complement, so that all 128 bits are checked.
[[nodiscard]] constexpr uint64_t sentinelOf(compiler::machine::PhysicalRegister reg) noexcept
{
    auto const file = reg.registerClass == compiler::machine::RegisterClass::Float ? 0x100U : 0U;
    return 0x5eed'0000'0000'0000ULL | file | reg.number;
}

/// The registers @p host preserves, General then Float, in register order.
[[nodiscard]] std::vector<compiler::machine::PhysicalRegister> preservedOf(
    compiler::machine::ConventionRow const& host);

/// Whether a SentinelThunk single-steps what it calls.
enum class ThunkStepping : uint8_t
{
    Off, ///< It does not.
    /// It sets the trap flag right before its call: the trampoline runs single-stepped from its first
    /// instruction. Only under platform::testing::recordSteps(), whose handler takes the steps.
    TheCall,
};

/// A thunk of EntryTrampoline's signature around a trampoline: it saves what the host convention preserves,
/// sets every such register to its sentinel (an XMM register all 128 bits, loaded from a 16-byte slot),
/// records its stack pointer, calls the trampoline with its own arguments, writes what each register holds
/// after into its 16-byte slot of what it observed (by preservedOf()'s order), restores and returns the
/// trampoline's status. So a trampoline that restored a register wrongly, or half of one, leaves something
/// other than its sentinel there. Its slots' addresses are in its code, so it is neither copied nor moved.
class SentinelThunk
{
  public:
    /// A thunk around @p trampoline, sealed through the system's code memory as a call target.
    explicit SentinelThunk(compiler::EntryTrampoline trampoline);

    /// A thunk around @p trampoline that steps its call as @p stepping says.
    SentinelThunk(compiler::EntryTrampoline trampoline, ThunkStepping stepping);

    SentinelThunk(SentinelThunk const&) = delete;
    SentinelThunk(SentinelThunk&&) = delete;
    SentinelThunk& operator=(SentinelThunk const&) = delete;
    SentinelThunk& operator=(SentinelThunk&&) = delete;
    ~SentinelThunk() = default;

    /// The thunk.
    [[nodiscard]] compiler::EntryTrampoline entry() const noexcept;

    /// Checks that every register it checks held its sentinel after the trampoline, all 128 bits of an XMM
    /// one; and clears what it observed for the next call.
    void checkRestored();

    /// The registers it checks, in the order it writes them.
    [[nodiscard]] std::span<compiler::machine::PhysicalRegister const> preserved() const noexcept
    {
        return _preserved;
    }

    /// The sentinel of @p reg's 64-bit half @p half (1: an XMM register's high quadword).
    [[nodiscard]] uint64_t sentinel(compiler::machine::PhysicalRegister reg, std::size_t half) const noexcept;

    /// Its stack pointer at its call of the trampoline, as the last call recorded it: what the caller of the
    /// trampoline's rsp is once it returns.
    [[nodiscard]] uint64_t stackPointerAtCall() const noexcept { return _slots->stackPointerAtCall[0]; }

    /// The address its call of the trampoline returns to.
    [[nodiscard]] uint64_t returnAddress() const noexcept;

    /// The host's description, as the tests compile for it.
    [[nodiscard]] static compiler::machine::TargetDescription hostDescription() noexcept;

  private:
    compiler::machine::ConventionRow _host;
    std::vector<compiler::machine::PhysicalRegister> _preserved;
    std::unique_ptr<ISealedCode> _sealed;
    /// The words its code reads and writes, at addresses its code holds: 16-aligned for movaps, and a whole
    /// number of 16-byte rows, so that nothing pads it.
    struct Slots
    {
        alignas(16) std::array<uint64_t, 2 * SentinelSlots> sentinels {}; ///< What it sets.
        alignas(16) std::array<uint64_t, 2 * SentinelSlots> observed {};  ///< What it found after.
        alignas(16) std::array<uint64_t, 2> stackPointerAtCall {};        ///< Its rsp at the call, first.
    };

    std::unique_ptr<Slots> _slots = std::make_unique<Slots>();
    uint64_t _returnOffset = 0; ///< Its call's return address, from its entry.
};

} // namespace isoline::execution::testing
