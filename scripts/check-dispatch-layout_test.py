#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""The dispatch layout check's decisions, on disassembly fixtures: no compiler or object needed."""

import contextlib
import importlib.util
import io
import pathlib
import struct
import unittest
import unittest.mock

_spec = importlib.util.spec_from_file_location(
    "check_dispatch_layout", pathlib.Path(__file__).resolve().parent / "check-dispatch-layout.py")
check = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(check)

ALIGNED = {".text": 64}


def loop(before, start=0x40, head=0x80):
    """A loop's disassembly: its function at @p start, the instruction @p before, padding, and the dispatch at
    @p head, 0x11 bytes long, then one case."""
    return (f"Disassembly of section .text:\n\n{start:016x} <run>:\n"
            f"  {start:x}:\tpush   %rbp\n  {head - 8:x}:\t{before}\n  {head - 4:x}:\tnopl   0x0(%rax)\n"
            f"  {head:x}:\tmovzwl (%r12),%ecx\n  {head + 7:x}:\tmovslq (%r15,%rcx,4),%rcx\n"
            f"  {head + 11:x}:\tadd    %r15,%rcx\n  {head + 14:x}:\tnotrack jmp *%rcx\n"
            f"  {head + 17:x}:\tadd    $0x8,%r12\n  {head + 21:x}:\tjmp    {head:x} <run+0x40>\n")


def found(text, alignments=None):
    """The findings on the loop in the disassembly @p text."""
    return check.findings("Loop.cpp", check.functionOf(text, "run"), ALIGNED if alignments is None else alignments)


class DispatchLayoutTest(unittest.TestCase):
    def test_a_dispatch_in_one_line_that_no_case_runs_into_passes(self):
        self.assertEqual(found(loop("mov    %r10,0x20(%rsp)")), [])

    def test_a_dispatch_that_ends_with_its_line_passes(self):
        self.assertEqual(found(loop("mov    %r10,0x20(%rsp)", head=0x80 + 64 - 17)), [])

    def test_a_dispatch_across_two_lines_is_found(self):
        self.assertIn("crosses a 64-byte line", found(loop("mov    %r10,0x20(%rsp)", head=0x80 + 64 - 16))[0])

    def test_a_case_that_runs_into_the_dispatch_is_found_past_the_padding(self):
        for advance in ("add    $0x18,%r12", "addq   $0x18,%r12", "lea    0x18(%r12),%r12"):
            with self.subTest(advance):
                self.assertIn("merged the cases' ends", found(loop(advance))[0])

    def test_an_add_to_another_register_is_no_advance(self):
        self.assertEqual(found(loop("add    $0x18,%r13")), [])

    def test_a_function_off_a_line_is_found_by_its_offset_and_by_its_sections_alignment(self):
        self.assertIn("not on a 64-byte line", found(loop("nop", start=0x50))[0])
        self.assertIn("not on a 64-byte line", found(loop("nop"), {".text": 16})[0])

    def test_a_loop_or_a_dispatch_that_is_not_there_is_found(self):
        self.assertIn("not in the object", check.findings("Loop.cpp", check.functionOf("", "run"), ALIGNED)[0])
        self.assertIn("no dispatch found", found(loop("nop").replace("notrack jmp *%rcx", "ret"))[0])

    def test_llvm_objdumps_spelling_is_read_as_gnus(self):
        text = (loop("addq\t$0x18, %r12").replace("movzwl (%r12),%ecx", "movzwl\t(%r12), %ecx")
                .replace("notrack jmp *%rcx", "notrack\t\tjmpq\t*%rcx").replace("jmp    80", "jmp\t0x80"))
        self.assertIn("merged the cases' ends", found(text)[0])
        self.assertEqual(found(text.replace("addq\t$0x18, %r12", "movq\t%r10, 0x20(%rsp)")), [])

    def test_the_absolute_jump_table_of_position_dependent_code_is_a_dispatch(self):
        text = (loop("add    $0x18,%r12").replace("movzwl (%r12),%ecx", "movzwl 0x0(%r12),%ecx")
                .replace("notrack jmp *%rcx", "notrack jmp *0x0(,%rcx,8)"))
        self.assertIn("merged the cases' ends", found(text)[0])

    def test_a_dispatch_of_every_cases_own_needs_the_functions_start_alone(self):
        case = "  {0:x}:\tadd    $0x18,%r12\n  {1:x}:\tmovzwl (%r12),%ecx\n  {2:x}:\tjmp    *0x0(,%rcx,8)\n"
        cases = "".join(case.format(at, at + 4, at + 9) for at in range(0x80, 0x80 + 16 * check.REPLICATED, 16))
        self.assertEqual(found(loop("nop") + cases), [])
        self.assertIn("not on a 64-byte line", found(loop("nop", start=0x50) + cases)[0])

    def test_section_alignments_are_read_from_an_x86_64_object_alone(self):
        names = b"\0.text\0"
        sections = [struct.pack("<IIQQQQIIQQ", name, 0, 0, 0, offset, 0, 0, 0, alignment, 0)
                    for name, offset, alignment in ((0, 0, 0), (1, 0, 64), (0, 64, 1))]
        header = (b"\x7fELF\x02\x01".ljust(16, b"\0")
                  + struct.pack("<HHIQQQIHHHHHH", 1, 62, 1, 0, 0, 64 + len(names), 0, 64, 0, 0, 64, 3, 2))
        elf = header + names + b"".join(sections)
        self.assertEqual(check.sectionAlignments(elf)[".text"], 64)
        self.assertIsNone(check.sectionAlignments(elf[:18] + struct.pack("<H", 183) + elf[20:]))
        self.assertIsNone(check.sectionAlignments(b"\xcf\xfa\xed\xfe" + elf[4:]))

    def test_a_skip_gives_its_reason_and_reads_no_object(self):
        arguments = ["check-dispatch-layout.py", "--object", "missing.o", "--skip", "no such option"]
        output = io.StringIO()
        with unittest.mock.patch("sys.argv", arguments), contextlib.redirect_stdout(output):
            self.assertEqual(check.main(), check.SKIP_STATUS)
        self.assertEqual(output.getvalue(), "check-dispatch-layout: no such option, nothing checked\n")


if __name__ == "__main__":
    unittest.main()
