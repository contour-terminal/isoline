// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "Oracle.hpp"
#include "Script.hpp"
#include "ScriptRunner.hpp"
#include "WastReader.hpp"
#include <isoline/Features.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/text/TextLimits.hpp>

using isoline::FeatureSet;
using isoline::spectest::Command;
using isoline::spectest::IAgentObserver;
using isoline::spectest::NoAgentObserver;
using isoline::spectest::Oracle;
using isoline::spectest::parseWast;
using isoline::spectest::ScriptOptions;
using isoline::spectest::ScriptRunner;
using isoline::spectest::Verdict;

namespace
{
/// The commands of @p script, which must parse.
std::vector<Command> commandsOf(std::string_view script)
{
    auto commands = parseWast(script, isoline::text::TextLimits {});
    if (!commands)
        FAIL(commands.error().line << ": " << commands.error().message);
    return std::move(*commands);
}

/// What one run of a script gave: each command's verdict, and what it printed.
struct Ran
{
    std::vector<Verdict> verdicts;
    std::string output;
};

/// Runs @p script, under every feature Isoline knows, on the reference engine.
Ran run(std::string_view script,
        IAgentObserver& observer,
        std::chrono::milliseconds waitDeadline = isoline::spectest::DefaultWaitDeadline)
{
    auto const commands = commandsOf(script);
    auto output = std::ostringstream {};
    auto const runner = ScriptRunner {
        ScriptOptions { .features = FeatureSet::all(), .engine = {}, .waitDeadline = waitDeadline },
        output,
        observer
    };
    auto verdicts =
        runner.run(commands, Oracle { .commands = commands.size(), .entries = {} }, "script.wast");
    return Ran { .verdicts = std::move(verdicts), .output = output.str() };
}

Ran run(std::string_view script)
{
    auto observer = NoAgentObserver {};
    return run(script, observer);
}

/// What an agent left in its store when it finished.
struct FinishedAgent
{
    std::optional<std::size_t> thread;
    isoline::runtime::Store const* store;
    std::size_t moduleInstances;
};

/// Records every agent that finishes, from whichever thread.
class RecordingObserver final: public IAgentObserver
{
  public:
    void agentFinished(std::optional<std::size_t> thread, isoline::runtime::Store const& store) override
    {
        auto const lock = std::scoped_lock { _mutex };
        _finished.push_back(FinishedAgent {
            .thread = thread, .store = &store, .moduleInstances = store.moduleInstanceCount() });
    }

    [[nodiscard]] std::vector<FinishedAgent> finished() const
    {
        auto const lock = std::scoped_lock { _mutex };
        return _finished;
    }

  private:
    mutable std::mutex _mutex;
    std::vector<FinishedAgent> _finished;
};
} // namespace

TEST_CASE("ScriptRunner.threadGetsItsOwnStore", "[threading]")
{
    // The thread's module is instantiated in a store of its own, never the script's: each store holds the
    // spectest module and the one module its agent instantiated.
    auto observer = RecordingObserver {};
    auto const ran = run("(module $M)\n"
                         "(thread $T (shared (module $M))\n"
                         "  (module (func (export \"f\") (result i32) (i32.const 7)))\n"
                         "  (assert_return (invoke \"f\") (i32.const 7)))\n"
                         "(wait $T)",
                         observer);
    INFO(ran.output);
    CHECK(ran.verdicts == std::vector(5, Verdict::Passed));
    auto const finished = observer.finished();
    REQUIRE(finished.size() == 2);
    // The thread finishes first: its Wait joins it before the script's agent ends.
    CHECK(finished[0].thread == std::optional<std::size_t> { 1 });
    CHECK_FALSE(finished[1].thread.has_value());
    CHECK(finished[0].store != finished[1].store);
    CHECK(finished[0].moduleInstances == 2);
    CHECK(finished[1].moduleInstances == 2);
}

TEST_CASE("ScriptRunner.sharedModuleIsVisibleInThread", "[threading]")
{
    // A thread sees the modules it shares, by name, and their definitions: it may register one and
    // instantiate its definition in its own store. It sees nothing else of the script, and the script
    // nothing of it; a module that exports anything but a shared memory cannot be shared.
    auto const ran =
        run("(module $M)\n"                                                                        // 0
            "(module $Exports (func (export \"f\")))\n"                                            // 1
            "(register \"outer\" $Exports)\n"                                                      // 2
            "(thread $Shares (shared (module $M))\n"                                               // 3
            "  (register \"m\" $M)\n"                                                              // 4
            "  (module instance $I $M)\n"                                                          // 5
            "  (register \"inner\" $I)\n"                                                          // 6
            "  (assert_unlinkable (module (import \"outer\" \"f\" (func))) \"unknown import\"))\n" // 7
            "(thread $Blind (register \"m\" $M))\n"                                                // 8, 9
            "(thread $Exporting (shared (module $Exports)) (register \"x\" $Exports))\n"           // 10, 11
            "(thread $Unknown (shared (module $Nope)))\n"                                          // 12
            "(wait $Shares)\n"                                                                     // 13
            "(wait $Blind)\n"                                                                      // 14
            "(assert_unlinkable (module (import \"inner\" \"f\" (func))) \"unknown import\")\n"    // 15
            "(wait $Exporting)\n"                                                                  // 16
            "(wait)\n");                                                                           // 17
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    CHECK(ran.verdicts == std::vector { P, P, P, P, P, P, P, P, P, F, F, F, F, P, P, P, F, P });
    CHECK(ran.output.contains("script.wast:9: register: no module named M"));
    CHECK(ran.output.contains("script.wast:10: module Exports is not sharable"));
    CHECK(ran.output.contains("script.wast:11: no module named Nope to share"));
    // The threads that never started cannot be waited for.
    CHECK(ran.output.contains("script.wast:15: no thread named Exporting"));
    // A Wait that names none joins the latest thread that started, $Blind, again.
    CHECK_FALSE(ran.output.contains("script.wast:16:"));
    auto const none = run("(wait)");
    CHECK(none.verdicts == std::vector { F });
    CHECK(none.output == "script.wast:1: no thread to wait for\n");
}

TEST_CASE("ScriptRunner.waitJoinsWithDeadline", "[threading]")
{
    // A thread that never ends fails its Wait at the deadline: it is interrupted, so its loop traps, and it
    // is joined; the run never hangs. A thread that ends passes its Wait, and so does a second Wait of it.
    auto const started = std::chrono::steady_clock::now();
    auto observer = NoAgentObserver {};
    auto const ran = run("(thread $Ends (module (func (export \"f\"))) (invoke \"f\"))\n"
                         "(thread $Spins\n"
                         "  (module (func (export \"spin\") (loop (br 0))))\n"
                         "  (invoke \"spin\"))\n"
                         "(wait $Ends)\n"
                         "(wait $Ends)\n"
                         "(wait $Spins)\n",
                         observer,
                         std::chrono::milliseconds { 200 });
    auto const elapsed = std::chrono::steady_clock::now() - started;
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    CHECK(ran.verdicts == std::vector { P, P, P, P, P, F, P, P, F });
    CHECK(ran.output.contains("script.wast:4: unexpected failure: "));
    CHECK(ran.output.contains("script.wast:7: the thread did not end within 200 ms, and was interrupted"));
    CHECK(elapsed >= std::chrono::milliseconds { 200 });
    CHECK(elapsed < std::chrono::seconds { 20 });

    // A thread never waited for is joined, within the deadline, when its parent's commands end.
    auto const unwaited = run("(thread $Spins\n"
                              "  (module (func (export \"spin\") (loop (br 0))))\n"
                              "  (invoke \"spin\"))\n",
                              observer,
                              std::chrono::milliseconds { 100 });
    INFO(unwaited.output);
    CHECK(unwaited.verdicts == std::vector { F, P, F });
    CHECK(unwaited.output.contains(
        "script.wast:1: the thread did not end within 100 ms, and was interrupted (never "
        "waited for, joined at the end of its parent's commands)"));
}

TEST_CASE("ScriptRunner.nestedThreadsAreInterruptedWithTheirParent", "[threading]")
{
    // A thread interrupted at its parent's deadline interrupts its own threads when it waits for them, at
    // once rather than at its own deadline: both spins trap, and the run ends one deadline after it began,
    // not two.
    constexpr auto Deadline = std::chrono::milliseconds { 1'000 };
    auto const started = std::chrono::steady_clock::now();
    auto observer = NoAgentObserver {};
    auto const ran =
        run("(thread $Outer\n"
            "  (thread $Inner (module (func (export \"spin\") (loop (br 0)))) (invoke \"spin\"))\n"
            "  (module (func (export \"spin\") (loop (br 0))))\n"
            "  (invoke \"spin\")\n"
            "  (wait $Inner))\n"
            "(wait $Outer)\n",
            observer,
            Deadline);
    auto const elapsed = std::chrono::steady_clock::now() - started;
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    CHECK(ran.verdicts == std::vector { P, P, P, F, P, F, F, F });
    CHECK(ran.output.contains("script.wast:2: unexpected failure: "));
    CHECK(ran.output.contains("script.wast:4: unexpected failure: "));
    CHECK(ran.output.contains("script.wast:5: the thread was interrupted with the agent waiting for it"));
    CHECK(ran.output.contains("script.wast:6: the thread did not end within 1000 ms, and was interrupted"));
    CHECK(elapsed >= Deadline);
    CHECK(elapsed < 2 * Deadline);
}

TEST_CASE("ScriptRunner.runsEveryCommandOnce")
{
    // A script without threads runs as it always did: one verdict per command, in order.
    auto const ran = run("(module (func (export \"add\") (param i32 i32) (result i32)\n"
                         "  (i32.add (local.get 0) (local.get 1))))\n"
                         "(assert_return (invoke \"add\" (i32.const 1) (i32.const 2)) (i32.const 3))\n"
                         "(assert_return (invoke \"add\" (i32.const 1) (i32.const 2)) (i32.const 4))\n");
    CHECK(ran.verdicts == std::vector { Verdict::Passed, Verdict::Passed, Verdict::Failed });
    CHECK(ran.output == "script.wast:4: 'add': expected i32:4, got i32:3\n");
}
