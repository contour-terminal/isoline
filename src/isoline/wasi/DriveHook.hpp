// SPDX-License-Identifier: Apache-2.0
#pragma once
// Who is asked between the turns of a guest's drive (CommandRun.hpp's driveCall(), and the CLI's drive of a
// core module): what a debugger, which this library does not know, stops and ends a guest by.

#include <cstdint>

namespace isoline::wasi
{

/// Whether a guest goes on after a turn.
enum class Turn : uint8_t
{
    GoOn, ///< It does.
    End,  ///< It is ended: its store is released without another turn.
};

/// Asked wherever a drive runs no guest code. A store that waits for the host is asked about every
/// millisecond.
class IDriveHook
{
  public:
    IDriveHook() = default;
    IDriveHook(IDriveHook const&) = delete;
    IDriveHook(IDriveHook&&) = delete;
    IDriveHook& operator=(IDriveHook const&) = delete;
    IDriveHook& operator=(IDriveHook&&) = delete;
    virtual ~IDriveHook() = default;

    /// Called on the thread that drives the guest, outside of any call into it. It may block: the loop has no
    /// turn meanwhile.
    /// @return Whether the guest goes on.
    [[nodiscard]] virtual Turn betweenTurns() = 0;
};

/// Asks @p hook.
/// @param hook The hook; null, where nobody debugs the guest: it goes on.
/// @return Whether the guest goes on.
[[nodiscard]] inline Turn askBetweenTurns(IDriveHook* hook)
{
    return hook == nullptr ? Turn::GoOn : hook->betweenTurns();
}

} // namespace isoline::wasi
