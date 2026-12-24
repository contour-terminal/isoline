// SPDX-License-Identifier: Apache-2.0
//
// The website's example of an interrupt: a guest that would loop forever is stopped from another thread. The
// program gives itself a deadline of its own, so that if the interrupt ever failed it would end with status 2
// rather than hang.

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>

#include "Guest.hpp"
#include <isoline/api/Engine.hpp>
#include <isoline/api/Store.hpp>
#include <isoline/api/TypedCall.hpp>

namespace api = isoline::api;

namespace
{

/// Ends the program with status 2 unless finish() is called within its deadline.
class Deadline
{
  public:
    explicit Deadline(std::chrono::seconds limit):
        _watch { [this, limit] {
            auto lock = std::unique_lock { _mutex };
            if (!_finished.wait_for(lock, limit, [this] { return _done; }))
            {
                std::cerr << "the guest was not interrupted in time\n";
                std::_Exit(2);
            }
        } }
    {
    }

    Deadline(Deadline const&) = delete;
    Deadline& operator=(Deadline const&) = delete;
    Deadline(Deadline&&) = delete;
    Deadline& operator=(Deadline&&) = delete;

    ~Deadline()
    {
        {
            auto const lock = std::lock_guard { _mutex };
            _done = true;
        }
        _finished.notify_one();
        _watch.join();
    }

  private:
    std::mutex _mutex;
    std::condition_variable _finished;
    bool _done = false;
    std::thread _watch;
};

} // namespace

int main()
{
    auto const deadline = Deadline { std::chrono::seconds { 5 } };
    auto const engine = api::Engine { api::EngineConfig {} };
    auto memory = api::HeapMemoryAllocator {};
    auto const module = website::load(engine, R"(
        (module
          (func (export "spin")
            (loop $forever (br $forever))))
    )");
    auto const store = website::makeStore(engine, memory);
    auto const instance = website::start(*store, module);
    auto const spin = instance.typed<void()>("spin");
    if (!spin)
        website::fail("the guest has no function spin()");

    // --8<-- [start:interrupt]
    // The interrupter is the one part of a store another thread may use while the store runs.
    auto watchdog = std::thread { [interrupter = store->interrupter()] {
        std::this_thread::sleep_for(std::chrono::milliseconds { 50 });
        interrupter->interrupt();
    } };
    auto const called = spin->call(*store); // Would run forever.
    watchdog.join();
    // --8<-- [end:interrupt]

    // --8<-- [start:ended]
    if (!called && called.error().failure() == api::CallFailure::Interrupted)
        std::cout << "spin() was interrupted\n";
    // An interrupt is final for its store: every later call ends the same way.
    if (auto const again = spin->call(*store);
        !again && again.error().failure() == api::CallFailure::Interrupted)
        std::cout << "and so is every later call\n";
    // --8<-- [end:ended]
    return EXIT_SUCCESS;
}
