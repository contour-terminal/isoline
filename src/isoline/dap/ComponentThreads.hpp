// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/dap/Debuggee.hpp>

// What a launcher that runs components gives as IDebuggee::threads(). A header alone: isoline::dap does not
// link isoline::component, who includes this does.

namespace isoline::dap
{

namespace detail
{
    /// The first thread a store makes, which is the one of the call that runs the program.
    inline constexpr auto FirstThread =
        component::api::GuestThreadId { .value = component::api::HostStackThread.value + 1 };

    /// The session's word for a state of the engine's. Without a default, so that the compiler names a state
    /// that is new.
    [[nodiscard]] constexpr ThreadState stateOf(component::api::GuestThreadState state) noexcept
    {
        switch (state)
        {
            case component::api::GuestThreadState::Waiting: return ThreadState::Waits;
            case component::api::GuestThreadState::Ready: return ThreadState::Ready;
            case component::api::GuestThreadState::Running: return ThreadState::Runs;
            case component::api::GuestThreadState::Suspended: break;
        }
        return ThreadState::Suspended;
    }
} // namespace detail

/// The threads of a component's store as a session lists them. Called when IDebuggee::threads() may be.
///
/// A client's number for a thread is the store's, never used again for another. But 1, `main`, is where the
/// program runs: on the host's stack while it is instantiated, or altogether where nothing of it may wait,
/// and else on the first thread the store makes. So a program of one thread looks like a core module. Should
/// there be guest code on both, as where a host function calls the guest, the host's stack is 2 for that
/// long.
/// @param store The store.
/// @return They; none where no call is in progress.
[[nodiscard]] inline std::vector<ThreadEntry> threadsOf(component::api::ComponentStore const& store)
{
    constexpr auto Main = int64_t { 1 };
    auto const threads = store.threads();
    auto const hasFirst =
        std::ranges::contains(threads, detail::FirstThread, &component::api::GuestThread::id);
    auto const numberOf = [&](component::api::GuestThreadId id) {
        if (id == detail::FirstThread || (id == component::api::HostStackThread && !hasFirst))
            return Main;
        return static_cast<int64_t>(id == component::api::HostStackThread ? detail::FirstThread.value
                                                                          : id.value);
    };
    auto const nameOf = [](component::api::GuestThread const& thread, int64_t id) -> std::string {
        if (id == Main)
            return "main";
        return thread.function.empty() ? std::format("thread {}", id)
                                       : std::format("{}, thread {}", thread.function, id);
    };
    auto entries = std::vector<ThreadEntry> {};
    entries.reserve(threads.size());
    for (auto const& thread: threads)
    {
        auto const id = numberOf(thread.id);
        auto const& wait = component::api::GuestWaitTable[static_cast<std::size_t>(thread.waitsFor)];
        entries.push_back({ .id = id,
                            .name = nameOf(thread, id),
                            .state = detail::stateOf(thread.state),
                            .waitsFor = std::string { wait.text },
                            .stack = thread.stack });
    }
    return entries;
}

} // namespace isoline::dap
