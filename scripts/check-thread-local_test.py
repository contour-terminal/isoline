#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The fiber thread-affinity check's decisions (scripts/check-thread-local.py), on fixture trees."""

import contextlib
import importlib.util
import io
import pathlib
import sys
import tempfile
import unittest
import unittest.mock

_spec = importlib.util.spec_from_file_location(
    "check_thread_local", pathlib.Path(__file__).resolve().parent / "check-thread-local.py")
check = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(check)

FIBER = """\
// The switch sites.
ISOLINE_FIBER_SWITCH_SITE void Fiber::switchIntoFiber() noexcept
{
    _switcher->switchIn();
}

ISOLINE_FIBER_SWITCH_SITE void Fiber::switchOutOfFiber() noexcept
{
    _switcher->switchOut();
}

ISOLINE_FIBER_SWITCH_SITE void Fiber::switchOutForGood() noexcept
{
    _switcher->switchOut();
}
"""

SWITCH = """\
extern "C" void isolineFiberSwitch(SwitchFrame* save, SwitchFrame const* load) noexcept;
extern "C" void isolineFiberStart(SwitchFrame* save, SwitchFrame const* load, void* argument) noexcept;
ISOLINE_FIBER_SWITCH_SITE void switchIn() noexcept override
{
    isolineFiberStart(&_resumer, &_fiber, this);
}
ISOLINE_FIBER_SWITCH_SITE void switchOut() noexcept override { isolineFiberSwitch(&_fiber, &_resumer); }
ISOLINE_FIBER_SWITCH_SITE void isolineFiberMain(void* argument) noexcept
{
    static_cast<SwitchSwitcher*>(argument)->switchOut();
}
"""

UCONTEXT = """\
ISOLINE_FIBER_SWITCH_SITE void switchIn() noexcept override
{
    std::ignore = ::swapcontext(&_resumer, &_fiber);
}
ISOLINE_FIBER_SWITCH_SITE void switchOut() noexcept override { std::ignore = ::swapcontext(&_fiber, &_resumer); }
"""

WINDOWS = """\
ISOLINE_FIBER_SWITCH_SITE void switchIn() noexcept override
{
    ::SwitchToFiber(_fiber);
}
ISOLINE_FIBER_SWITCH_SITE void switchOut() noexcept override { ::SwitchToFiber(_resumer); }
ISOLINE_FIBER_SWITCH_SITE static void CALLBACK fiberProc(void* parameter) noexcept
{
    ::SwitchToFiber(static_cast<WindowsFiberSwitcher*>(parameter)->_resumer);
}
"""


# The scheduler's, the calls', the built-ins', the store's and the C API's cache queue's switch sites.
SCHEDULER_SITES = {
    "component/runtime/AsyncBuiltins.cpp": "ISOLINE_FIBER_SWITCH_SITE uint32_t threadSwitch(Thread& thread)\n{\n"
                                           "    std::ignore = thread.suspend(Cancellable::No);\n}\n",
    "component/runtime/Calls.cpp": "ISOLINE_FIBER_SWITCH_SITE CancelHandle liftCall(Thread& thread)\n{\n"
                                   "    std::ignore = scheduler.resume(thread);\n}\n"
                                   "ISOLINE_FIBER_SWITCH_SITE void requestCancellation(Thread& thread)\n{\n"
                                   "    std::ignore = scheduler.resume(thread);\n}\n",
    "api/Store.cpp": "ISOLINE_FIBER_SWITCH_SITE FiberState Store::resumeFiber(Fiber& fiber)\n{\n"
                     "    return fiber.resume(ResumeSignal::Continue);\n}\n",
    "component/runtime/Scheduler.cpp": "ISOLINE_FIBER_SWITCH_SITE void Scheduler::resumeWith(Thread& thread)\n{\n"
                                       "    std::ignore = _switcher->resume(thread);\n}\n",
    "component/runtime/Threads.cpp": "ISOLINE_FIBER_SWITCH_SITE void Thread::block()\n{\n"
                                     "    std::ignore = _fiber->suspend();\n}\n",
    "c/Wasi.cpp": "ISOLINE_FIBER_SWITCH_SITE void runParked(Parked parked) noexcept\n{\n"
                  "    parked.resume();\n}\n",
    "wasi/BlockingExecutor.cpp": "ISOLINE_FIBER_SWITCH_SITE void PoolFront::runInline(Parked parked)\n{\n"
                                 "    parked.resume();\n}\n",
    "c/detail/SynchronousDrive.cpp": "ISOLINE_FIBER_SWITCH_SITE bool DriveQueue::runOne()\n{\n"
                                     "    entry.resume();\n}\n"
                                     "ISOLINE_FIBER_SWITCH_SITE void startTask(std::coroutine_handle<> handle)\n{\n"
                                     "    handle.resume();\n}\n",
}


def findingsOf(files):
    """The findings of a fixture tree holding @p files (path under src/isoline/ to text), with every
    switch-site file present unless @p files replaces it."""
    tree = {"fiber/Fiber.cpp": FIBER, "fiber/SwitchFiber.cpp": SWITCH, "fiber/FiberUContext.cpp": UCONTEXT,
            "fiber/FiberWindows.cpp": WINDOWS, **SCHEDULER_SITES, **files}
    with tempfile.TemporaryDirectory() as root:
        for relative, text in tree.items():
            path = pathlib.Path(root) / "src/isoline" / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        return check.check(root)


def taskFindings(body):
    """The findings of a fixture tree whose component/Task.cpp has one switch site, Task::yield, of @p body."""
    text = f"ISOLINE_FIBER_SWITCH_SITE void Task::yield() noexcept\n{{\n{body}}}\n"
    with unittest.mock.patch.dict(check.SWITCH_SITES, {"component/Task.cpp": {"yield"}}):
        return findingsOf({"component/Task.cpp": text})


def rulesOf(findings):
    return sorted(finding.rule for finding in findings)


class ThreadLocalTest(unittest.TestCase):
    def test_the_shipped_switch_sites_are_clean(self):
        self.assertEqual(findingsOf({}), [])

    def test_a_hit_in_a_library_source_fails(self):
        findings = findingsOf({"runtime/Store.cpp": "namespace x {\nthread_local int depth = 0;\n}\n"})
        self.assertEqual(rulesOf(findings), ["thread-local"])
        self.assertEqual((findings[0].path, findings[0].line), ("src/isoline/runtime/Store.cpp", 2))

    def test_a_hit_in_a_header_fails(self):
        self.assertEqual(rulesOf(findingsOf({"runtime/Store.hpp": "static thread_local int depth;\n"})),
                         ["thread-local"])

    def test_a_hit_in_an_included_fragment_fails(self):
        self.assertEqual(rulesOf(findingsOf({"interpreter/Function.inc": "static thread_local int depth;\n"})),
                         ["thread-local"])

    def test_a_hit_in_test_support_passes(self):
        self.assertEqual(findingsOf({"platform/testing/VirtualUnwindWindows.cpp": "thread_local int x = 0;\n"}),
                         [])

    def test_a_hit_in_a_test_passes(self):
        self.assertEqual(findingsOf({"runtime/Store_test.cpp": "thread_local int x = 0;\n"}), [])

    def test_a_hit_in_a_comment_or_literal_passes(self):
        text = ('// thread_local in a line comment\n/* and thread_local\n in a block */\n'
                'auto const a = "thread_local";\nauto const b = R"(thread_local)";\nauto const c = \'t\';\n')
        self.assertEqual(findingsOf({"runtime/Store.cpp": text}), [])


class SwitchSiteTest(unittest.TestCase):
    def test_a_switch_outside_a_marked_function_fails(self):
        text = FIBER + "void Fiber::other() noexcept\n{\n    _switcher->switchIn();\n}\n"
        findings = findingsOf({"fiber/Fiber.cpp": text})
        self.assertEqual(rulesOf(findings), ["unmarked-switch"])
        self.assertEqual(findings[0].line, 18)

    def test_a_marked_function_that_is_no_row_fails(self):
        text = FIBER + "ISOLINE_FIBER_SWITCH_SITE void Fiber::third() noexcept\n{\n    _switcher->switchIn();\n}\n"
        self.assertEqual(rulesOf(findingsOf({"fiber/Fiber.cpp": text})), ["unlisted-switch-site"])

    def test_a_row_without_its_function_fails(self):
        text = FIBER.replace("ISOLINE_FIBER_SWITCH_SITE void Fiber::switchOutOfFiber", "void Fiber::switchOutOfFiber")
        self.assertEqual(rulesOf(findingsOf({"fiber/Fiber.cpp": text})), ["missing-switch-site", "unmarked-switch"])

    def test_errno_after_a_switch_fails(self):
        text = FIBER.replace("    _switcher->switchIn();\n", "    _switcher->switchIn();\n    auto const e = errno;\n")
        self.assertEqual(rulesOf(findingsOf({"fiber/Fiber.cpp": text})), ["errno-after-switch"])

    def test_errno_before_a_switch_passes(self):
        text = FIBER.replace("    _switcher->switchIn();\n", "    auto const e = errno;\n    _switcher->switchIn();\n")
        self.assertEqual(findingsOf({"fiber/Fiber.cpp": text}), [])

    def test_a_jit_write_scope_in_a_switch_site_fails(self):
        text = FIBER.replace("    _switcher->switchOut();\n",
                             "    auto const scope = platform::JitWriteScope {};\n    _switcher->switchOut();\n", 1)
        self.assertEqual(rulesOf(findingsOf({"fiber/Fiber.cpp": text})), ["jit-write-scope-across-switch"])

    def test_errno_after_a_fibers_suspend_fails(self):
        self.assertEqual(rulesOf(taskFindings("    _fiber->suspend();\n    auto const e = errno;\n")),
                         ["errno-after-switch"])

    def test_errno_after_a_fibers_resume_fails(self):
        self.assertEqual(
            rulesOf(taskFindings("    fiber.resume(ResumeSignal::Continue);\n    auto const e = errno;\n")),
            ["errno-after-switch"])

    def test_a_jit_write_scope_across_a_fibers_suspend_fails(self):
        body = "    auto const scope = platform::JitWriteScope {};\n    std::ignore = _fiber->suspend();\n"
        self.assertEqual(rulesOf(taskFindings(body)), ["jit-write-scope-across-switch"])

    def test_errno_before_a_fibers_suspend_passes(self):
        self.assertEqual(taskFindings("    auto const e = errno;\n    std::ignore = _fiber->suspend();\n"), [])

    def test_a_suspend_outside_a_marked_function_fails(self):
        text = "void Task::run() noexcept\n{\n    std::ignore = _fiber->suspend();\n}\n"
        self.assertEqual(rulesOf(findingsOf({"component/Task.cpp": text})), ["unmarked-switch"])

    def test_a_swapcontext_outside_a_marked_function_fails(self):
        text = UCONTEXT + "void other() noexcept\n{\n    std::ignore = ::swapcontext(&_fiber, &_resumer);\n}\n"
        self.assertEqual(rulesOf(findingsOf({"fiber/FiberUContext.cpp": text})), ["unmarked-switch"])

    def test_a_switch_to_fiber_outside_a_marked_function_fails(self):
        text = WINDOWS + "void other() noexcept\n{\n    ::SwitchToFiber(_fiber);\n}\n"
        self.assertEqual(rulesOf(findingsOf({"fiber/FiberWindows.cpp": text})), ["unmarked-switch"])

    def test_a_declaration_is_no_switch(self):
        self.assertEqual(findingsOf({"fiber/Other.hpp": 'extern "C" void isolineFiberSwitch(void*, void*);\n'}), [])

    def test_a_missing_switch_site_file_fails(self):
        with tempfile.TemporaryDirectory() as root:
            (pathlib.Path(root) / "src/isoline").mkdir(parents=True)
            self.assertEqual(rulesOf(check.check(root)), ["missing-switch-site"] * len(check.SWITCH_SITES))

    def test_main_reports_and_fails(self):
        with tempfile.TemporaryDirectory() as root:
            (pathlib.Path(root) / "src/isoline/runtime").mkdir(parents=True)
            (pathlib.Path(root) / "src/isoline/runtime/Store.cpp").write_text("thread_local int x;\n")
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                status = check.main(["--root", root])
            self.assertEqual(status, 1)
            self.assertIn("src/isoline/runtime/Store.cpp:1: thread-local:", output.getvalue())


if __name__ == "__main__":
    sys.exit(unittest.main())
