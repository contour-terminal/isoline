// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <fstream>
#include <future>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <pthread.h>

#include <isoline/runtime/AtomicAccess.hpp>
#include <isoline/runtime/Interrupt.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/WaiterTable.hpp>
#include <isoline/runtime/Waiting.hpp>
#include <isoline/runtime/testing/ManualWaitEnvironment.hpp>

using isoline::runtime::ExpectedValue;
using isoline::runtime::Interrupter;
using isoline::runtime::ParkWakeTable;
using isoline::runtime::Trap;
using isoline::runtime::TrapCode;
using isoline::runtime::WaitContext;
using isoline::runtime::WaiterTable;
using isoline::runtime::testing::SeamWaitEnvironment;

namespace
{

/// The interrupter the signal handler interrupts: a raw pointer, taken before, as an embedder's handler does.
std::atomic<Interrupter*> signalledInterrupter { nullptr };

/// What the handler runs: the interrupt, and so the row's wake, on the signalled thread.
void interruptFromSignal(int /*signal*/)
{
    signalledInterrupter.load(std::memory_order_relaxed)->interrupt();
}

/// The text of @p file under src/isoline/runtime/, read line by line: slurped through an istreambuf_iterator
/// instead, GCC 14's release build reports a potential null dereference of the stream buffer.
std::string runtimeSource(std::string_view file)
{
    auto stream =
        std::ifstream { std::string { ISOLINE_SOURCE_DIR } + "/src/isoline/runtime/" + std::string { file } };
    auto text = std::string {};
    auto line = std::string {};
    while (std::getline(stream, line))
        text.append(line).push_back('\n');
    return text;
}

/// The bodies of the wakes in @p text.
std::vector<std::string> wakeBodies(std::string const& text)
{
    auto const wakeBody = std::regex { R"(// async-signal-safe: begin([^]*?)// async-signal-safe: end)" };
    auto bodies = std::vector<std::string> {};
    for (auto const& match: std::ranges::subrange {
             std::sregex_iterator { text.begin(), text.end(), wakeBody }, std::sregex_iterator {} })
        bodies.push_back(match[1].str());
    return bodies;
}

/// The names in @p body that a wake may not use: a call (a name before `(`, `<` or `{`, in either spelling of
/// an initialization) outside the allow-list, or any name holding a word of a lock or an allocation, whether
/// called, constructed or a keyword (`new T {}` calls nothing by name), or one that allocates without a call:
/// a string, a stream or a vector, copy-initialized (`std::string s = "…";`) or grown by an operator (`+=`,
/// `<<`).
std::set<std::string> refusedNames(std::string const& body)
{
    static auto const allowed = std::set<std::string> {
        "exchange", "fetch_add", "syscall", "write", "static_cast", "if", "uint64_t",
    };
    static constexpr auto Denied = std::to_array<std::string_view>(
        { "lock", "mutex", "new", "malloc", "make_shared", "make_unique", "string", "stream", "vector" });
    auto const call = std::regex { R"(([A-Za-z_][A-Za-z_0-9]*)\s*[(<{])" };
    auto const name = std::regex { R"([A-Za-z_][A-Za-z_0-9]*)" };
    auto refused = std::set<std::string> {};
    for (auto const& match: std::ranges::subrange { std::sregex_iterator { body.begin(), body.end(), call },
                                                    std::sregex_iterator {} })
        if (!allowed.contains(match[1].str()))
            refused.insert(match[1].str());
    for (auto const& match: std::ranges::subrange { std::sregex_iterator { body.begin(), body.end(), name },
                                                    std::sregex_iterator {} })
    {
        auto lowered = match.str();
        std::ranges::transform(
            lowered, lowered.begin(), [](char c) { return static_cast<char>(std::tolower(c)); });
        if (std::ranges::any_of(Denied, [&](std::string_view word) { return lowered.contains(word); }))
            refused.insert(match.str());
    }
    return refused;
}

} // namespace

TEST_CASE("Interrupter.wakeBodyScanRefusesLocksAndAllocations")
{
    // The scan behind Interrupter.wakeIsAsyncSignalSafe refuses a lock or an allocation in any spelling,
    // brace initialization among them.
    auto const scanned = [](std::string_view statement) {
        return refusedNames("// async-signal-safe: begin\n" + std::string { statement }
                            + "\n// async-signal-safe: end");
    };
    CHECK_FALSE(scanned("auto const lock = std::lock_guard { _mutex };").empty());
    CHECK_FALSE(scanned("auto const lock = std::lock_guard(_mutex);").empty());
    CHECK_FALSE(scanned("auto* const node = new Node {};").empty());
    CHECK_FALSE(scanned("auto* const bytes = malloc(16);").empty());
    CHECK_FALSE(scanned("auto const node = std::make_shared<Node>();").empty());
    CHECK_FALSE(scanned("auto const node = std::make_unique<Node>();").empty());
    CHECK_FALSE(scanned("_wakes.push_back(1);").empty());
    // Allocations that call nothing by name: a copy-initialized string, a stream's operator, a vector's copy.
    CHECK(scanned("std::string message = \"woken\";") == std::set<std::string> { "string" });
    CHECK(scanned("messageString += suffix;") == std::set<std::string> { "messageString" });
    CHECK(scanned("logStream << 1;") == std::set<std::string> { "logStream" });
    CHECK(scanned("auto copy = wakeVector;") == std::set<std::string> { "wakeVector" });
    CHECK(scanned("_word.fetch_add(1, std::memory_order_acq_rel);").empty());
    CHECK(wakeBodies("// async-signal-safe: begin\nx\n// async-signal-safe: end").size() == 1);
}

TEST_CASE("Interrupter.wakeIsAsyncSignalSafe", "[threading]")
{
    // Each row's wake, called from a signal handler while another thread is parked on it, ends that wait.
    alignas(8) auto bytes = std::array<std::byte, 64> {};
    auto table = WaiterTable { bytes.data() };
    for (auto const& factory: isoline::runtime::hostParkWakeFactories())
    {
        DYNAMIC_SECTION(ParkWakeTable[static_cast<std::size_t>(factory.wake)].name)
        {
            auto environment = SeamWaitEnvironment::create(factory.wake);
            REQUIRE(environment.has_value());
            auto interrupter = Interrupter { (*environment)->interruptWake() };
            auto const context = WaitContext { .waiter = (*environment)->waiter(),
                                               .clock = (*environment)->clock(),
                                               .interrupter = interrupter,
                                               .maxWaiters = 1 };
            auto result = std::async(std::launch::async, [&] {
                return table.wait(0, ExpectedValue { .value = 0, .widthBytes = 4 }, -1, context);
            });
            auto const end = std::chrono::steady_clock::now() + std::chrono::seconds { 30 };
            while (table.waiters() == 0 && std::chrono::steady_clock::now() < end)
                std::this_thread::yield();
            REQUIRE(table.waiters() == 1);
            std::this_thread::sleep_for(std::chrono::milliseconds { 10 });

            signalledInterrupter.store(&interrupter, std::memory_order_relaxed);
            struct sigaction action {};
            struct sigaction previous {};
            action.sa_handler = &interruptFromSignal;
            sigemptyset(&action.sa_mask);
            REQUIRE(sigaction(SIGUSR1, &action, &previous) == 0);
            REQUIRE(pthread_kill(pthread_self(), SIGUSR1) == 0);
            REQUIRE(sigaction(SIGUSR1, &previous, nullptr) == 0);

            REQUIRE(result.wait_for(std::chrono::seconds { 30 }) == std::future_status::ready);
            CHECK(result.get() == std::unexpected { Trap { TrapCode::Interrupted } });
            CHECK(table.waiters() == 0);
        }
    }

    // And the wakes' bodies call nothing but an atomic read-modify-write, futex(FUTEX_WAKE) through
    // syscall(), and write(): no lock, no allocation, nothing outside POSIX's async-signal-safe list. Each
    // saves and restores errno, as a signal handler's callee must.
    auto bodies = std::size_t { 0 };
    for (auto const file: { "WaitingLinux.cpp", "WaitingPosix.cpp" })
    {
        for (auto const& body: wakeBodies(runtimeSource(file)))
        {
            ++bodies;
            INFO(file << "'s wake: " << body);
            CHECK(refusedNames(body).empty());
            CHECK(body.contains("errno"));
        }
    }
    CHECK(bodies == 2);
    for (auto const& row: ParkWakeTable)
        CHECK((row.wakeCalls.contains("write") || row.wakeCalls.contains("futex(FUTEX_WAKE)")));
}
