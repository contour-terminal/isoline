// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include <isoline/api/StackId.hpp>
#include <isoline/meta/EnumRows.hpp>

// The threads of a component store's guests as a debugger's client lists them (ComponentStore::threads()).

namespace isoline::component::runtime
{

/// Names a thread of a store's guests for as long as the store lives: never used again for another.
struct GuestThreadId
{
    uint64_t value = 0; ///< A number; 0 names no thread.

    /// Ids compare by their number.
    auto operator<=>(GuestThreadId const&) const = default;
};

/// The guest code that runs on the host's stack, which is a thread too: that of a function which may not
/// wait, of a component instance none of whose functions may, called by the host.
inline constexpr auto HostStackThread = GuestThreadId { .value = 1 };

/// The first thread a store makes, which is the one of the first call into its guests that may wait.
inline constexpr auto FirstStoreThread = GuestThreadId { .value = HostStackThread.value + 1 };

/// What a thread of the guest does.
enum class GuestThreadState : uint8_t
{
    Waiting,   ///< It waits for the host, or for a call or an event another thread may bring.
    Ready,     ///< It waits for its turn alone: the store's loop resumes it.
    Running,   ///< Its code runs, or is stopped at: one thread's at most.
    Suspended, ///< It waits for another thread to resume it, or was never resumed.
};

/// What a thread of the guest waits for.
enum class GuestWait : uint8_t
{
    Nothing,    ///< It runs.
    Turn,       ///< Its turn: it is ready.
    Resumption, ///< Another thread, to resume it.
    Entry,      ///< To enter its component instance: until another call there ends or waits, or the instance
                ///< holds no calls back (backpressure).
    Event,      ///< An event: of a call it made, or of a stream or a future.
    Call,       ///< The end of a call it made.
    Notify,     ///< A notification at a shared memory's address, or its deadline, by `memory.atomic.wait`.
};

/// The last of them.
inline constexpr auto LastGuestWait = GuestWait::Notify;

/// How a client may say what a thread waits for.
struct GuestWaitRow
{
    GuestWait wait;        ///< The wait this row describes; equal to the row's index.
    std::string_view text; ///< After "waits for"; empty where it waits for nothing.
};

/// A row for each GuestWait.
inline constexpr auto GuestWaitTable = std::to_array<GuestWaitRow>({
    { .wait = GuestWait::Nothing, .text = "" },
    { .wait = GuestWait::Turn, .text = "its turn" },
    { .wait = GuestWait::Resumption, .text = "another thread to resume it" },
    { .wait = GuestWait::Entry, .text = "its component to let it in" },
    { .wait = GuestWait::Event, .text = "an event" },
    { .wait = GuestWait::Call, .text = "the end of a call" },
    { .wait = GuestWait::Notify, .text = "a notification" },
});

static_assert(meta::rowsAtEnumeratorIndex<LastGuestWait>(GuestWaitTable, &GuestWaitRow::wait),
              "GuestWaitTable must hold one row per GuestWait, at the index of its enumerator");

/// A thread of a component store's guests.
struct GuestThread
{
    GuestThreadId id {};                                ///< Which one it is.
    GuestThreadState state = GuestThreadState::Waiting; ///< What it does.
    GuestWait waitsFor = GuestWait::Nothing;            ///< What it waits for.
    /// The export whose call it belongs to, by the name the outermost component has for it that has any.
    /// Empty where the call is of no export, and for HostStackThread, whose frames tell.
    std::string function {};
    /// Its index in its component instance, which the guest names it by; none before it entered that.
    std::optional<uint32_t> index {};
    /// The stack it has now; none before a call that waits for its turn began, and between two calls of a
    /// callback.
    std::optional<isoline::api::StackId> stack {};
};

} // namespace isoline::component::runtime
