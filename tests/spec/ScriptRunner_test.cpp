// SPDX-License-Identifier: Apache-2.0
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "Oracle.hpp"
#include "Script.hpp"
#include "ScriptRunner.hpp"
#include "SpecEngine.hpp"
#include "WastReader.hpp"
#include <isoline/Features.hpp>
#include <isoline/api/ExecutionEngines.hpp>
#include <isoline/runtime/ExecutionEngine.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/text/TextLimits.hpp>
#include <isoline/validate/ValidationError.hpp>

using isoline::FeatureSet;
using isoline::spectest::Command;
using isoline::spectest::CommandKind;
using isoline::spectest::IAgentObserver;
using isoline::spectest::NoAgentObserver;
using isoline::spectest::Oracle;
using isoline::spectest::OracleEntry;
using isoline::spectest::parseWast;
using isoline::spectest::ScriptOptions;
using isoline::spectest::ScriptRunner;
using isoline::spectest::SpecEngine;
using isoline::spectest::Verdict;

namespace
{

/// An engine that refuses threads as the unsupported proposal it is to the compiled engine until P21b
/// (EngineRow::unrunnable), and runs everything else as the interpreter, whose executor every host has: what
/// the cases of modules loaded only test of an engine that refuses a proposal does not depend on the host's
/// compiled engine running code, which a host without a backend (s390x) has none of.
/// @return The interpreter's row, with threads unrunnable.
[[nodiscard]] isoline::api::engines::EngineRow threadsRefusingRow()
{
    auto row = *isoline::api::engines::rowOf(isoline::runtime::ExecutionEngine::Interpreter);
    row.unrunnable = isoline::validate::UnrunnableProposals;
    return row;
}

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

/// Runs @p script, under every feature Isoline knows, on @p engine (the reference by default), against
/// @p oracle (one without entries when it counts no command).
Ran run(std::string_view script,
        IAgentObserver& observer,
        std::chrono::milliseconds waitDeadline = isoline::spectest::DefaultWaitDeadline,
        Oracle oracle = {},
        isoline::spectest::SpecEngine engine = {})
{
    auto const commands = commandsOf(script);
    if (oracle.commands == 0)
        oracle.commands = commands.size();
    auto output = std::ostringstream {};
    auto const runner = ScriptRunner {
        ScriptOptions { .features = FeatureSet::all(), .engine = engine, .waitDeadline = waitDeadline },
        output,
        observer
    };
    auto verdicts = runner.run(commands, oracle, "script.wast");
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

/// Throws on every thread's agent as it finishes, as a broken harness would.
class ThrowingObserver final: public IAgentObserver
{
  public:
    /// @param raise Throws what the observer throws.
    explicit ThrowingObserver(std::function<void()> raise): _raise { std::move(raise) } {}

    void agentFinished(std::optional<std::size_t> thread, isoline::runtime::Store const& /*store*/) override
    {
        if (thread)
            _raise();
    }

  private:
    std::function<void()> _raise;
};

/// Holds one thread's agent as it finishes, for a while: a thread that ends late, but by its deadline.
class SlowObserver final: public IAgentObserver
{
  public:
    /// @param slow The ordinal of the Thread command whose agent is held.
    /// @param delay How long it is held.
    SlowObserver(std::size_t slow, std::chrono::milliseconds delay): _slow { slow }, _delay { delay } {}

    void agentFinished(std::optional<std::size_t> thread, isoline::runtime::Store const& /*store*/) override
    {
        if (thread == _slow)
            std::this_thread::sleep_for(_delay);
    }

  private:
    std::size_t _slow;
    std::chrono::milliseconds _delay;
};

/// What a harness may throw that is no exception type.
struct NotAnException
{
};

/// Blocks every thread's agent as it finishes, past any interrupt: a thread stuck where no poll reaches it.
class StuckObserver final: public IAgentObserver
{
  public:
    /// @param stuck The ordinal of the Thread command whose agent never finishes; nullopt for every thread's.
    explicit StuckObserver(std::optional<std::size_t> stuck = std::nullopt): _stuck { stuck } {}

    void agentFinished(std::optional<std::size_t> thread, isoline::runtime::Store const& /*store*/) override
    {
        if (thread && (!_stuck || *_stuck == *thread))
            _never.get_future().wait();
    }

  private:
    std::optional<std::size_t> _stuck;
    std::promise<void> _never;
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
    // The deadline is a second, so that $Ends, which must end inside it, does so on a loaded machine too.
    constexpr auto WaitDeadline = std::chrono::milliseconds { 1'000 };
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
                         WaitDeadline);
    auto const elapsed = std::chrono::steady_clock::now() - started;
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    CHECK(ran.verdicts == std::vector { P, P, P, P, P, F, P, P, F });
    CHECK(ran.output.contains("script.wast:4: unexpected failure: "));
    CHECK(ran.output.contains("script.wast:7: the thread did not end within 1000 ms, and was interrupted"));
    CHECK(elapsed >= WaitDeadline);
    CHECK(elapsed < std::chrono::seconds { 20 });

    // Threads never waited for are joined when their parent's commands end, by one deadline for all of them:
    // both spins trap one deadline after the commands end, not one each. One deadline each would take two,
    // so the bound below leaves a whole deadline of slack for a loaded machine.
    constexpr auto Deadline = std::chrono::milliseconds { 1'000 };
    auto const unwaitedStarted = std::chrono::steady_clock::now();
    auto const unwaited = run("(thread $Spins\n"
                              "  (module (func (export \"spin\") (loop (br 0))))\n"
                              "  (invoke \"spin\"))\n"
                              "(thread $AlsoSpins\n"
                              "  (module (func (export \"spin\") (loop (br 0))))\n"
                              "  (invoke \"spin\"))\n",
                              observer,
                              Deadline);
    auto const unwaitedElapsed = std::chrono::steady_clock::now() - unwaitedStarted;
    INFO(unwaited.output);
    CHECK(unwaited.verdicts == std::vector { F, P, F, F, P, F });
    CHECK(unwaited.output.contains(
        "script.wast:1: the thread did not end within 1000 ms, and was interrupted (never "
        "waited for, joined at the end of its parent's commands)"));
    CHECK(unwaited.output.contains(
        "script.wast:4: the thread did not end within 1000 ms, and was interrupted"));
    CHECK(unwaitedElapsed >= Deadline);
    CHECK(unwaitedElapsed < 2 * Deadline);
}

TEST_CASE("ScriptRunner.unwaitedThreadsShareOneDeadline", "[threading]")
{
    // The threads joined at the end of their parent's commands share one deadline: the spin is interrupted
    // one deadline after the commands end, though the thread joined before it took half that deadline to
    // end. Half, because that splits the deadline into two equal margins against a loaded machine: $Slow must
    // end inside it (a second to spare), and the run must end before $Slow's delay plus a deadline of its
    // own, which is when it would end were the deadline counted per thread (a second of slack).
    constexpr auto Deadline = std::chrono::milliseconds { 2'000 };
    constexpr auto SlowDelay = Deadline / 2;
    auto observer = SlowObserver { 0, SlowDelay };
    auto const started = std::chrono::steady_clock::now();
    auto const ran = run("(thread $Slow (module))\n"
                         "(thread $Spins\n"
                         "  (module (func (export \"spin\") (loop (br 0))))\n"
                         "  (invoke \"spin\"))\n",
                         observer,
                         Deadline);
    auto const elapsed = std::chrono::steady_clock::now() - started;
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    CHECK(ran.verdicts == std::vector { P, P, F, P, F });
    CHECK(ran.output.contains("script.wast:2: the thread did not end within 2000 ms, and was interrupted"));
    CHECK(elapsed >= Deadline);
    CHECK(elapsed < Deadline + SlowDelay);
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

TEST_CASE("ScriptRunner.loadsUnrunnableModulesOnly")
{
    // A module the oracle records as unrunnable is decoded and typed, and must be refused as an unsupported
    // proposal; it is never instantiated, so a module that validates, or fails otherwise, fails the command.
    // It runs on an engine that refuses threads (threadsRefusingRow()), as the compiled engine does until
    // P21b, where the reference and the interpreter run them.
    auto oracle = Oracle { .commands = 4, .entries = {} };
    for (auto const ordinal: { std::size_t { 0 }, std::size_t { 1 }, std::size_t { 2 } })
        oracle.entries.emplace(ordinal, OracleEntry { ordinal, ordinal + 1 }).first->second.unrunnable =
            "threads: runs from P21 Task 9";
    auto observer = NoAgentObserver {};
    auto const refusing = threadsRefusingRow();
    auto const ran = run("(module (memory 1 1 shared))\n"
                         "(module (func (export \"f\")))\n"
                         "(module (memory 1 shared))\n"
                         "(module (memory 1 1 shared))\n",
                         observer,
                         isoline::spectest::DefaultWaitDeadline,
                         oracle,
                         isoline::spectest::SpecEngine { .row = &refusing });
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    // Run as a module, the last one is refused as the proposal it needs.
    CHECK(ran.verdicts == std::vector { P, F, F, F });
    CHECK(ran.output.contains("script.wast:2: expected a module loaded only to be refused as an unsupported "
                              "proposal, but it validates"));
    CHECK(ran.output.contains("script.wast:3: expected a module loaded only to be refused as an unsupported "
                              "proposal, got validate failure 'shared memory must have maximum'"));
    CHECK(ran.output.contains("script.wast:4: unexpected failure: unsupported proposal"));
}

TEST_CASE("ScriptRunner.loadOnlyFollowsTheEngineRow")
{
    // loadOnly() validates for the agent's engine (EngineRow::unrunnable): the reference engine runs threads,
    // so a shared memory the oracle records as unrunnable validates there, which fails the command (the
    // importer's row is stale); an engine that refuses threads (threadsRefusingRow(), as the compiled engine
    // does until P21b) refuses it as the unsupported proposal it is there.
    auto oracle = Oracle { .commands = 1, .entries = {} };
    oracle.entries.emplace(0, OracleEntry { 0, 1 }).first->second.unrunnable =
        "threads: runs from P21 Task 12";
    auto observer = NoAgentObserver {};
    auto const on = [&](isoline::api::engines::EngineRow const* row) {
        return run("(module (memory 1 1 shared))\n",
                   observer,
                   isoline::spectest::DefaultWaitDeadline,
                   oracle,
                   isoline::spectest::SpecEngine { .row = row });
    };
    auto const reference = on(isoline::api::engines::rowOf(isoline::runtime::ExecutionEngine::Reference));
    INFO(reference.output);
    CHECK(reference.verdicts == std::vector { Verdict::Failed });
    CHECK(reference.output.contains("script.wast:1: expected a module loaded only to be refused as an "
                                    "unsupported proposal, but it validates"));
    auto const refusing = threadsRefusingRow();
    auto const refused = on(&refusing);
    INFO(refused.output);
    CHECK(refused.verdicts == std::vector { Verdict::Passed });
}

TEST_CASE("ScriptRunner.loadsUnrunnableModulesOfASkippedThreadOnly", "[threading]")
{
    // A skipped thread runs none of its commands, but a module of its own the oracle records as unrunnable
    // needs no agent to be loaded only, so it is, nested threads' included; every other command is skipped.
    // It runs on an engine that refuses threads (threadsRefusingRow(); loadOnly() validates for the agent's
    // engine).
    auto commands = commandsOf("(thread $T\n"
                               "  (module (memory 1 1 shared))\n"
                               "  (thread $U (module (memory 1 shared)))\n"
                               "  (module (memory 1 1 shared)))\n"
                               "(wait $T)\n");
    for (auto const ordinal: { std::size_t { 0 }, std::size_t { 2 }, std::size_t { 5 } })
    {
        commands.at(ordinal).kind = CommandKind::Skip;
        commands.at(ordinal).text = "threads: runs from P21 Task 9";
    }
    auto oracle = Oracle { .commands = commands.size(), .entries = {} };
    for (auto const ordinal: { std::size_t { 1 }, std::size_t { 3 }, std::size_t { 4 } })
        oracle.entries.emplace(ordinal, OracleEntry { ordinal, ordinal + 1 }).first->second.unrunnable =
            "threads: runs from P21 Task 9";
    auto output = std::ostringstream {};
    auto observer = NoAgentObserver {};
    auto const refusing = threadsRefusingRow();
    auto const runner = ScriptRunner { ScriptOptions { .features = FeatureSet::all(),
                                                       .engine = SpecEngine { .row = &refusing } },
                                       output,
                                       observer };
    auto const verdicts = runner.run(commands, oracle, "script.wast");
    INFO(output.str());
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    constexpr auto S = Verdict::Skipped;
    CHECK(verdicts == std::vector { S, P, S, F, P, S });
    CHECK(output.str()
          == "script.wast:3: expected a module loaded only to be refused as an unsupported proposal, got "
             "validate "
             "failure 'shared memory must have maximum'\n");
}

TEST_CASE("ScriptRunner.harnessExceptionsCrossThePromise", "[threading]")
{
    // An exception the harness throws on a thread ends it, and fails the Wait that joins it with its text;
    // one of no exception type fails it too, and the run goes on.
    auto standard = ThrowingObserver { [] { throw std::runtime_error { "the observer broke" }; } };
    auto const ran = run("(thread $T (module))\n(wait $T)\n(module)\n", standard);
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    CHECK(ran.verdicts == std::vector { P, P, F, P });
    CHECK(ran.output == "script.wast:2: the thread ended: the observer broke\n");
    auto other = ThrowingObserver { [] { throw NotAnException {}; } };
    auto const unknown = run("(thread $T (module))\n(wait $T)\n(module)\n", other);
    INFO(unknown.output);
    CHECK(unknown.verdicts == std::vector { P, P, F, P });
    CHECK(unknown.output == "script.wast:2: the thread ended: an exception of an unknown type\n");
}

TEST_CASE("ScriptRunner.importsOnlyMemoriesFromASharedModule", "[threading]")
{
    // A thread imports the shared memories of a module another agent shares into its own store, and nothing
    // else: a sharable module exports only those, so any other name is an unknown import.
    auto const ran = run("(module $M (memory (export \"m\") 1 1 shared))\n"
                         "(thread $T (shared (module $M))\n"
                         "  (register \"m\" $M)\n"
                         "  (module (import \"m\" \"m\" (memory 1 1 shared)))\n"
                         "  (module (import \"m\" \"f\" (func))))\n"
                         "(wait $T)\n");
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    CHECK(ran.verdicts == std::vector { P, P, P, P, F, P });
    CHECK(ran.output == "script.wast:5: unexpected failure: unknown import\n");
}

namespace
{
/// Runs @p script with its threads interleaved by the deterministic scheduler, seeded by @p seed, each Wait
/// failing past @p waitDeadline.
Ran runInterleaved(std::string_view script,
                   uint64_t seed,
                   std::chrono::milliseconds waitDeadline = isoline::spectest::DefaultWaitDeadline)
{
    auto const commands = commandsOf(script);
    auto output = std::ostringstream {};
    auto observer = NoAgentObserver {};
    auto const runner =
        ScriptRunner { ScriptOptions { .features = FeatureSet::all(),
                                       .engine = {},
                                       .waitDeadline = waitDeadline,
                                       .schedule = isoline::spectest::ThreadSchedule::Interleaved,
                                       .scheduleSeed = seed },
                       output,
                       observer };
    auto verdicts = runner.run(commands, Oracle { .commands = commands.size() }, "script.wast");
    return Ran { .verdicts = std::move(verdicts), .output = output.str() };
}
} // namespace

TEST_CASE("ScriptRunner.interleavedThreadsRunAsOneBatch", "[threading][atomics]")
{
    // Consecutive Thread commands are one batch of the scheduler: a thread that waits for a notify its
    // sibling sends ends woken under every seed, and the same seed gives the same run.
    constexpr auto Script =
        "(module $M (memory (export \"m\") 1 1 shared))\n"
        "(thread $A (shared (module $M))\n"
        "  (register \"m\" $M)\n"
        "  (module (memory (import \"m\" \"m\") 1 1 shared)\n"
        "    (func (export \"run\") (result i32)\n"
        "      (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1))))\n"
        "  (assert_return (invoke \"run\") (i32.const 0)))\n"
        "(thread $B (shared (module $M))\n"
        "  (register \"m\" $M)\n"
        "  (module (memory (import \"m\" \"m\") 1 1 shared)\n"
        "    (func (export \"run\")\n"
        "      (loop (br_if 0 (i32.eqz (memory.atomic.notify (i32.const 0) (i32.const 1)))))))\n"
        "  (invoke \"run\"))\n"
        "(wait $A)\n"
        "(wait $B)\n";
    for (auto const seed: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 2 } })
    {
        auto const ran = runInterleaved(Script, seed);
        INFO("seed " << seed << ": " << ran.output);
        CHECK(ran.verdicts == std::vector(ran.verdicts.size(), Verdict::Passed));
    }
}

TEST_CASE("ScriptRunner.interleavedWaitNobodyNotifiesFailsAtTheDeadline", "[threading][atomics]")
{
    // A thread waiting where nobody notifies is no deadlock of its batch, as the script's own agent could
    // still notify: it waits until its Wait's deadline interrupts it, then its invocation traps and its Wait
    // fails. The deadline is a second, so that the thread's commands before the wait pass inside it on a
    // loaded machine too.
    constexpr auto Deadline = std::chrono::milliseconds { 1'000 };
    auto const started = std::chrono::steady_clock::now();
    auto const ran =
        runInterleaved("(module $M (memory (export \"m\") 1 1 shared))\n"
                       "(thread $T (shared (module $M))\n"
                       "  (register \"m\" $M)\n"
                       "  (module (memory (import \"m\" \"m\") 1 1 shared)\n"
                       "    (func (export \"run\") (result i32)\n"
                       "      (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1))))\n"
                       "  (assert_return (invoke \"run\") (i32.const 0)))\n"
                       "(wait $T)\n",
                       3,
                       Deadline);
    INFO(ran.output);
    constexpr auto P = Verdict::Passed;
    constexpr auto F = Verdict::Failed;
    CHECK(ran.verdicts == std::vector { P, P, P, P, F, F });
    CHECK_FALSE(ran.output.contains("every agent left was parked with no deadline"));
    CHECK(std::chrono::steady_clock::now() - started >= Deadline);
}

TEST_CASE("ScriptRunner.interleavedThreadWokenByTheScript", "[threading][atomics]")
{
    // The script's own agent runs beside a batch, so it may wake a thread every agent of whose batch is
    // parked: a thread waiting forever ends woken by the script's notify, under every seed.
    constexpr auto Script =
        "(module $M (memory (export \"m\") 1 1 shared))\n"
        "(thread $T (shared (module $M))\n"
        "  (register \"m\" $M)\n"
        "  (module (memory (import \"m\" \"m\") 1 1 shared)\n"
        "    (func (export \"run\") (result i32)\n"
        "      (memory.atomic.wait32 (i32.const 0) (i32.const 0) (i64.const -1))))\n"
        "  (assert_return (invoke \"run\") (i32.const 0)))\n"
        "(register \"m\" $M)\n"
        "(module $N (memory (import \"m\" \"m\") 1 1 shared)\n"
        "  (func (export \"notify\") (result i32)\n"
        "    (loop (br_if 0 (i32.eqz (memory.atomic.notify (i32.const 0) (i32.const 1)))))\n"
        "    (i32.const 1)))\n"
        "(assert_return (invoke $N \"notify\") (i32.const 1))\n"
        "(wait $T)\n";
    for (auto const seed: { uint64_t { 0 }, uint64_t { 1 }, uint64_t { 2 } })
    {
        auto const ran = runInterleaved(Script, seed);
        INFO("seed " << seed << ": " << ran.output);
        CHECK(ran.verdicts == std::vector(ran.verdicts.size(), Verdict::Passed));
    }
}

namespace
{
/// Ends the process normally on SIGABRT: CTest fails a test that dies of a signal whatever its output, so the
/// abort the case expects becomes an exit, and its output decides (tests/spec/CMakeLists.txt).
extern "C" void exitOnAbort(int /*signal*/)
{
    std::_Exit(EXIT_SUCCESS);
}
} // namespace

TEST_CASE("ScriptRunner.abortsOverAThreadStuckPastItsInterrupt", "[.abandon]")
{
    // A thread that does not end once interrupted is stuck where no poll reaches it, here its observer; it
    // references the run, so it is never detached: the run reports it and aborts, one deadline and one grace
    // after the Wait began. Run apart, as its own CTest test, which judges it by the report (and fails on the
    // line below, which only a run that returned prints).
    std::signal(SIGABRT, exitOnAbort);
    auto const commands = commandsOf("(thread $T (module))\n(wait $T)\n");
    auto observer = StuckObserver {};
    auto const runner = ScriptRunner { ScriptOptions { .features = FeatureSet::all(),
                                                       .engine = {},
                                                       .waitDeadline = std::chrono::milliseconds { 100 },
                                                       .interruptGrace = std::chrono::milliseconds { 200 } },
                                       std::cerr,
                                       observer };
    auto const verdicts =
        runner.run(commands, Oracle { .commands = commands.size(), .entries = {} }, "stuck.wast");
    FAIL("the run returned over a stuck thread, with " << verdicts.size() << " verdicts");
}

TEST_CASE("ScriptRunner.abortsNamingTheInnermostStuckThread", "[.abandon]")
{
    // A thread stuck below another is the one reported: each level's grace outlasts the one below it by
    // ScriptOptions::nestedGraceSlack, so the agent that waits for the stuck thread aborts before the agents
    // above it give up on theirs. Run apart, as abortsOverAThreadStuckPastItsInterrupt is.
    std::signal(SIGABRT, exitOnAbort);
    // $T spins until the deadline interrupts it, and only then waits for $U: $U's own deadline has not passed
    // yet, so $U is interrupted after $T, and without the slack $T's grace would end first.
    auto const commands = commandsOf("(thread $T\n"
                                     "  (thread $U (module))\n"
                                     "  (module (func (export \"spin\") (loop (br 0))))\n"
                                     "  (invoke \"spin\")\n"
                                     "  (wait $U))\n"
                                     "(wait $T)\n");
    auto observer = StuckObserver { std::size_t { 1 } };
    auto const runner =
        ScriptRunner { ScriptOptions { .features = FeatureSet::all(),
                                       .engine = {},
                                       .waitDeadline = std::chrono::milliseconds { 100 },
                                       .interruptGrace = std::chrono::milliseconds { 200 },
                                       .nestedGraceSlack = std::chrono::milliseconds { 500 } },
                       std::cerr,
                       observer };
    auto const verdicts =
        runner.run(commands, Oracle { .commands = commands.size(), .entries = {} }, "nested.wast");
    FAIL("the run returned over a stuck thread, with " << verdicts.size() << " verdicts");
}
