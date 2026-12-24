#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Writes src/isoline/symbols/testing/CompiledExpressions.txt: expressions and what clang makes of them.

isoline::symbols evaluates a debugger's expressions as C does (symbols/Expression.hpp), and its tests hold it to this
table, whose results no person wrote: clang compiles each expression for wasm32 and wasm64 and folds it to a constant.
Neither a build nor a test runs this; the table is committed. With --check it compares the table with what the clang
at hand gives.

    make-compiled-expressions.py [--check] [--clang <path>]

The table's rows, separated by `|`:
    let|<type>|<bits>|<name>        a variable
    <bits of an address>|<type>|<bits>|<expression>
The types are bool, i8, u8, i16, u16, i32, u32, i64, u64, f32 and f64; the bits are hexadecimal, of a negative integer
those of 64 bits, or `overflow` where a signed result is beyond its type. An expression whose result is the same for both widths of an address has the width `*`."""

import argparse
import pathlib
import re
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
TABLE = ROOT / "src" / "isoline" / "symbols" / "testing" / "CompiledExpressions.txt"

# Name, C type, initializer.
VARIABLES = [
    ("imin", "int", "-2147483647 - 1"), ("neg", "int", "-1"), ("three", "int", "3"), ("imax", "int", "2147483647"),
    ("zero", "unsigned", "0"), ("five", "unsigned", "5"), ("umax", "unsigned", "0xffffffffu"),
    ("wneg", "long long", "-6"), ("wmax", "long long", "9223372036854775807"),
    ("ubig", "unsigned long long", "0xffffffffffffffffull"),
    ("byte", "unsigned char", "0"), ("full", "unsigned char", "255"), ("tiny", "signed char", "-5"),
    ("half", "unsigned short", "65535"), ("yes", "bool", "true"),
    ("f24", "float", "16777216.0f"), ("i24", "int", "16777217"), ("frac", "float", "0.7f"),
    ("d53", "double", "9007199254740992.0"), ("i53", "long long", "9007199254740993"),
]

# Every one of these beside every other, with every operator.
OPERANDS = ["imin", "neg", "imax", "zero", "five", "umax", "wneg", "wmax", "ubig", "full", "tiny", "yes", "f24", "i24",
            "d53", "i53", "-1", "0x80004005", "4294967295", "1ul"]
OPERATORS = ["+", "-", "*", "/", "%", "&", "|", "^", "==", "!=", "<", "<=", ">", ">="]
REAL = {"f24", "d53"}

# What people write, and what the pairs do not have.
PICKED = [
    "umax == -1", "umax == -1u", "umax == ~0u", "umax == ~0", "umax + 1 == 0", "zero - 1 == 4294967295",
    "zero - 1 > 3", "neg >= five", "neg < five", "neg == 0xffffffff", "neg == 4294967295", "imin == 1 << 31",
    "imin == 0x80000000", "imax + 1 < 0", "~zero == 0xffffffff", "~five == 0xfffffffa", "-zero", "-five", "-umax",
    "-imin", "~imin", "~wneg", "-ubig", "~ubig", "-yes", "~yes", "-full", "~full", "~byte", "-tiny",
    "byte - 1 < 0", "full + 1 == 256", "half + 1 == 65536", "half * half", "tiny >> 1", "full << 24",
    "1 << 31", "1u << 31", "1ll << 40", "1ul << 31", "3 << 31", "umax << 4", "umax >> 4", "neg >> 4", "wneg >> 1",
    "ubig >> 63", "ubig << 63", "yes << 3", "five << 1ll", "three << five", "umax * 31", "umax * umax", "imax * imax",
    "wmax * 2", "wmax + 1", "wmax + 1u", "umax + 1ll", "umax + 1ul", "umax + 1l", "neg + 1ul", "neg == 0xfffffffful",
    "0xffffffffl + 1", "2147483648l + 1", "0x80000000l", "0xffffffff + 1", "4294967295 + 1", "4294967296u",
    "0x100000000", "2147483647 + 1", "2147483648 + 1", "0x7fffffff + 1", "0b1l << 31", "0ul - 1", "0ull - 1",
    "9223372036854775807 + 1", "-9223372036854775807 - 1", "f24 == i24", "i24 > f24", "d53 == i53", "frac * 100.0f >= 70",
    "frac + 1", "frac * 2ul", "f24 + umax", "d53 + ubig", "d53 * frac", "'a' + 1", "yes + yes", "yes == 1",
    "(umax & 0xf0) == 240", "(neg & 0xffffffff) == umax", "five / 2 * 2 + five % 2", "wneg / 2u", "wneg % 4u", "neg / 2u",
    "neg / 2ul", "neg % 10u", "three - five", "three - five > 0", "ubig + 1 == 0", "half - full * full",
]

PRELUDE = """
template <typename T> struct Kind;
#define KIND(type, number) template <> struct Kind<type> { static constexpr int value = number; };
KIND(bool, 0) KIND(int, 1) KIND(unsigned, 2) KIND(long long, 3) KIND(unsigned long long, 4) KIND(float, 5) KIND(double, 6)
template <> struct Kind<long> { static constexpr int value = sizeof(long) == 4 ? 1 : 3; };
template <> struct Kind<unsigned long> { static constexpr int value = sizeof(long) == 4 ? 2 : 4; };
template <typename T> constexpr unsigned long long bits(T value) { return (unsigned long long) value; }
constexpr unsigned long long bits(float value) { return __builtin_bit_cast(unsigned, value); }
constexpr unsigned long long bits(double value) { return __builtin_bit_cast(unsigned long long, value); }
"""
KINDS = ["bool", "i32", "u32", "i64", "u64", "f32", "f64"]
VARIABLE_TYPES = {"int": "i32", "unsigned": "u32", "long long": "i64", "unsigned long long": "u64", "unsigned char": "u8",
                  "signed char": "i8", "unsigned short": "u16", "bool": "bool", "float": "f32", "double": "f64"}


def expressions():
    """Every expression, each once."""
    rows = []
    for operator in OPERATORS:
        for left in OPERANDS:
            for right in OPERANDS:
                if operator in "%&|^" and (left in REAL or right in REAL):
                    continue
                if operator in "/%" and right == "zero":
                    continue
                rows.append(f"{left} {operator} {right}")
    return list(dict.fromkeys(rows + PICKED))


def results(clang, target, texts):
    """The type and the bits of each expression, folded by @p clang for @p target."""
    source = PRELUDE
    for name, kind, value in VARIABLES:
        source += f"static constexpr {kind} {name} = {value};\n"
    for index, text in enumerate(texts):
        source += f"unsigned long long bits{index}() {{ return bits({text}); }}\n"
        source += f"int kind{index}() {{ return Kind<decltype({text})>::value; }}\n"
    with tempfile.TemporaryDirectory() as directory:
        path = pathlib.Path(directory) / "expressions.cpp"
        path.write_text(source, "utf-8")
        output = subprocess.run([clang, f"--target={target}", "-std=c++20", "-O1", "-w",
                                 # An overflow becomes a trap, so that its function returns no constant.
                                 "-fsanitize=signed-integer-overflow", "-fsanitize-trap=all", "-S", "-emit-llvm",
                                 "-o", "-", path], check=True, capture_output=True, text=True).stdout
    found = {(name, int(index)): int(value) for name, index, value in re.findall(
        r"define [^\n]*@_Z\d+(bits|kind)(\d+)v\([^\n]*\n(?:entry:\n)?\s*ret i(?:32|64) (-?\d+)", output)}
    traps = {int(index) for index in re.findall(
        r"define [^\n]*@_Z\d+bits(\d+)v\([^\n]*\n(?:entry:\n)?[^}]*call void @llvm.ubsantrap", output)}
    missing = [text for index, text in enumerate(texts)
               if ("kind", index) not in found or (("bits", index) in found) == (index in traps)]
    if missing:
        sys.exit(f"make-compiled-expressions: {target}: no constant for {missing[:5]}")
    return [(KINDS[found["kind", index]],
             "overflow" if index in traps else f"{found['bits', index] % 2**64:x}") for index in range(len(texts))]


def table(clang):
    """The text of the table."""
    names = [name for name, _, _ in VARIABLES]
    texts = expressions()
    # A variable's own bits, whose type an operator would promote.
    values = results(clang, "wasm32", [f"+{name}" for name in names])
    lines = ["# SPDX-License-Identifier: Apache-2.0", "# Written by scripts/make-compiled-expressions.py, which says what it holds."]
    for (name, kind, _), (_, value) in zip(VARIABLES, values):
        lines.append(f"let|{VARIABLE_TYPES[kind]}|{value}|{name}")
    for text, narrow, wide in zip(texts, results(clang, "wasm32", texts), results(clang, "wasm64", texts)):
        for width, (kind, value) in [("*", narrow)] if narrow == wide else [("32", narrow), ("64", wide)]:
            lines.append(f"{width}|{kind}|{value}|{text}")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="compare the table with what clang gives, and write nothing")
    parser.add_argument("--clang", default="clang++", help="the compiler, with the wasm32 and wasm64 targets")
    arguments = parser.parse_args()
    text = table(arguments.clang)
    if not arguments.check:
        TABLE.write_text(text, "utf-8")
        return 0
    if TABLE.read_text("utf-8") == text:
        return 0
    print(f"{TABLE.relative_to(ROOT)} is not what {arguments.clang} gives", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
