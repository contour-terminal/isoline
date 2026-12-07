#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Self-test of check-enum-tables.py: lints fixture trees with a real Clang and checks its verdicts.

Usage: python3 -I scripts/check-enum-tables_test.py [--clang <clang++>]
"""

import importlib.util
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent / "check-enum-tables.py"


def loadCheckEnumTables():
    """Loads check-enum-tables.py by path: its name is not an importable module name."""
    spec = importlib.util.spec_from_file_location("check_enum_tables", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


checkEnumTables = loadCheckEnumTables()
CLANG = "clang++"

HEADER = """\
#pragma once
#include <array>
#include <cstdint>
namespace isoline::lib
{
enum class Kind : uint8_t { A, B };
enum Plain : uint8_t { P };
/// A row a source file's table uses.
struct HeaderRow
{
    Kind kind;
    int payload;
};
/// A header's namespace-scope table: the reflection checks', not the lint's.
inline constexpr auto HeaderTable = std::to_array<HeaderRow>({ { Kind::A, 1 } });
template <typename T>
struct Pair
{
    T first;
    int second;
};
} // namespace isoline::lib
"""

LOCAL_HEADER = """\
#pragma once
#include "Thing.hpp"
namespace isoline::lib
{
/// A header's function-local table: the lint's, named by its header.
inline int headerLocal()
{
    static constexpr auto InHeaderFunction = std::to_array<HeaderRow>({ { Kind::A, 1 } });
    return InHeaderFunction[static_cast<unsigned>(Kind::A)].payload;
}
} // namespace isoline::lib
"""

# Every form the lint must see, each a table an enum indexes or sizes, and the forms it must not flag:
# those only integers index, whatever their rows begin with.
FORMS = """\
#include "Local.hpp"
#include <algorithm>
#include <cstddef>
#include <utility>
#define ISOLINE_FIXTURE_TABLE(name) constexpr auto name = std::to_array<Row>({ { Kind::A, 1 } });
namespace isoline::lib
{
namespace remote
{
    enum class Remote : uint8_t { X };
} // namespace remote
namespace elsewhere
{
    /// A class named like the enum: Kind alone cannot tell the two apart, the scope can.
    struct Kind
    {
        int value;
    };
} // namespace elsewhere
namespace
{
    using remote::Remote;
    using Alias = Kind;
    struct Row
    {
        Kind kind;
        int payload;
    };
    struct EastRow
    {
        Kind const kind;
        int payload;
    };
    struct AliasRow
    {
        Alias kind;
        int payload;
    };
    struct UsingRow
    {
        Remote remote;
        int payload;
    };
    struct IntRow
    {
        int number;
        Kind kind;
    };
    struct PlainRow
    {
        Plain plain;
        int payload;
    };
    constexpr std::array<Row, 1> build() { return { { { Kind::A, 1 } } }; }

    constexpr auto WestConst = std::to_array<Row>({ { Kind::A, 1 } });
    auto const EastConst = std::to_array<Row>({ { Kind::A, 1 } });
    std::array<Row, 1> const ArrayConst { { { Kind::A, 1 } } };
    constexpr auto const AutoConst = std::to_array<Row>({ { Kind::A, 1 } });
    constexpr auto Deduced = std::to_array({ Row { Kind::A, 1 } });
    constexpr std::array Ctad { Row { Kind::A, 1 } };
    constexpr auto TemplateRow = std::to_array<Pair<Kind>>({ { Kind::A, 1 } });
    constexpr auto EastMember = std::to_array<EastRow>({ { Kind::A, 1 } });
    constexpr auto AliasMember = std::to_array<AliasRow>({ { Kind::A, 1 } });
    constexpr auto UsingMember = std::to_array<UsingRow>({ { Remote::X, 1 } });
    constexpr auto FromHeader = std::to_array<HeaderRow>({ { Kind::A, 1 } });
    ISOLINE_FIXTURE_TABLE(FromMacro)
    constexpr auto FromHelper = build();

    constexpr auto NotEnumFirst = std::to_array<IntRow>({ { 1, Kind::A } });
    constexpr auto IntIndexed = std::to_array<Row>({ { Kind::A, 1 } });
    constexpr auto KeyedByProjection = std::to_array<Row>({ { Kind::A, 1 } });
    constexpr bool isFirstKind(Kind kind) { return kind == Kind::A; }
    constexpr auto KeyedByValue = std::to_array<Kind>({ Kind::A });
    constexpr auto KeyedByPredicate = std::to_array<Row>({ { Kind::A, 1 } });
    constexpr auto KeyedContains = std::to_array<Row>({ { Kind::A, 1 } });
    constexpr auto SearchedByInt = std::to_array<IntRow>({ { 1, Kind::A } });
    using KindSizedRows = std::array<int, static_cast<std::size_t>(Kind::B) + 1>;
    using SameRows = KindSizedRows;
    constexpr KindSizedRows AliasSized {};
    constexpr SameRows AliasOfAliasSized {};
    using IntSizedRows = std::array<Row, 2>;
    constexpr IntSizedRows IntAliasSized {};
    template <typename E, typename T>
    struct EnumArray
    {
        std::array<T, 2> values;
    };
    constexpr auto ByEnum = EnumArray<Kind, int> {};
    constexpr std::array<int, static_cast<std::size_t>(Kind::B) + 1> SizedByType {};
    constexpr auto SizedByCheck = std::to_array<int>({ 1, 2 });
    static_assert(SizedByCheck.size() == static_cast<std::size_t>(Kind::B) + 1);
    constexpr auto UnscopedFirst = std::to_array<PlainRow>({ { P, 1 } });
    constexpr auto TemplateIntRow = std::to_array<Pair<int>>({ { 1, 1 } });
    constexpr auto Enums = std::to_array<Kind>({ Kind::A });
} // namespace

/// Namespace scope of a source file, outside any anonymous namespace.
constexpr auto InNamespace = std::to_array<Row>({ { Kind::A, 1 } });

int locals()
{
    struct Local
    {
        Kind kind;
    };
    static constexpr auto StaticLocal = std::to_array<Row>({ { Kind::A, 1 } });
    auto const plainLocal = std::to_array<Local>({ { Kind::B } });
    return StaticLocal[std::to_underlying(Kind::A)].payload
           + static_cast<int>(plainLocal[static_cast<std::size_t>(Kind::A)].kind) + headerLocal();
}

/// Each table indexed by an enum value, through each spelling an index comes in; the others by integers.
int indexAll(Kind kind, Remote remote)
{
    auto const at = static_cast<std::size_t>(kind);
    auto sum = WestConst[at].payload + EastConst[std::to_underlying(kind)].payload
               + ArrayConst[static_cast<std::size_t>(Kind::A)].payload + AutoConst[(std::size_t)kind].payload
               + Deduced[std::size_t(kind)].payload + Ctad[at].payload + TemplateRow[at].second
               + EastMember[at].payload + AliasMember[at].payload
               + UsingMember[static_cast<std::size_t>(remote)].payload + FromHeader[at].payload
               + FromMacro[at].payload + FromHelper[at].payload + InNamespace[at].payload;
    for (auto const index: { 0 })
        sum += NotEnumFirst[index].number + static_cast<int>(UnscopedFirst[0].plain) + TemplateIntRow[0].first
               + static_cast<int>(Enums[0]) + HeaderTable[0].payload + IntIndexed[index].payload + SizedByType[0]
               + IntAliasSized[index].payload;
    // Only the projection names the enum: the predicate is a function, whose type is no enum.
    sum += std::ranges::find_if(KeyedByProjection, isFirstKind, &Row::kind)->payload;
    sum += std::ranges::find(KeyedByValue, kind) == KeyedByValue.end() ? 0 : 1;
    sum += std::ranges::find_if(KeyedByPredicate, [kind](Row const& row) { return row.kind == kind; })->payload;
    sum += std::ranges::contains(KeyedContains, kind, &Row::kind) ? 1 : 0;
    sum += std::ranges::find(SearchedByInt, 1, &IntRow::number)->number;
    sum += AliasSized[0] + AliasOfAliasSized[0] + ByEnum.values[0];
    return sum;
}
} // namespace isoline::lib
"""

FLAGGED = {"WestConst", "EastConst", "ArrayConst", "AutoConst", "Deduced", "Ctad", "TemplateRow", "EastMember",
           "AliasMember", "UsingMember", "FromHeader", "FromMacro", "FromHelper", "InNamespace", "StaticLocal", "plainLocal",
           "InHeaderFunction", "SizedByType", "SizedByCheck", "KeyedByProjection", "KeyedByValue", "KeyedByPredicate",
           "KeyedContains", "AliasSized", "AliasOfAliasSized", "ByEnum"}
NOT_FLAGGED = {"NotEnumFirst", "UnscopedFirst", "TemplateIntRow", "Enums", "HeaderTable", "IntIndexed", "SearchedByInt",
               "IntAliasSized"}

SIMPLE = """\
#include "Thing.hpp"
namespace isoline::lib
{
namespace
{
    struct Row
    {
        Kind kind;
        int payload;
    };
    constexpr auto Registered = std::to_array<Row>({ { Kind::A, 1 } });
} // namespace
int use(Kind kind) { return Registered[static_cast<unsigned>(kind)].payload; }
} // namespace isoline::lib
"""

ROW = 'ISOLINE_SOURCE_LOCAL_TABLE("lib/Simple.cpp", Registered, "the reason")\n'
DOC_LINE = "- `lib/Simple.cpp`: `Registered`, the reason"


# An instruction's operand slots, as compiler/x86_64's roles and Instructions.hpp's constraints are: rows whose
# first member is a scoped enum, read only at integer indices. None is a table of that enum, so none is
# flagged, wherever it is declared: a source file's namespace, a function, or a header's class.
SLOTS_HEADER = """\
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
namespace isoline::lib
{
enum class OperandKind : uint8_t { General, Memory };
enum class OperandRole : uint8_t { Use, Def };
struct OperandSlot
{
    OperandKind kind;
    OperandRole role;
};
struct Constraint
{
    OperandRole role;
    int registerClass;
};
/// A header class's per-instruction lists: the lint's to read, being in a class.
struct PseudoConstraints
{
    static constexpr auto Branch = std::to_array<Constraint>({ { OperandRole::Use, 0 } });
    static constexpr auto Call = std::to_array<Constraint>({ { OperandRole::Use, 0 }, { OperandRole::Def, 1 } });
};
} // namespace isoline::lib
"""

SLOTS = """\
#include "Slots.hpp"
namespace isoline::lib
{
namespace roles
{
    constexpr auto Add32RR = std::to_array<OperandSlot>({ { OperandKind::General, OperandRole::Def },
                                                          { OperandKind::General, OperandRole::Use } });
    constexpr auto Add32RM = std::to_array<OperandSlot>({ { OperandKind::General, OperandRole::Def },
                                                          { OperandKind::Memory, OperandRole::Use } });
} // namespace roles
int slots(std::size_t operand)
{
    static constexpr auto local = std::to_array<OperandSlot>({ { OperandKind::Memory, OperandRole::Use } });
    auto count = 0;
    for (auto const index: { std::size_t { 0 }, std::size_t { 1 } })
        count += static_cast<int>(roles::Add32RR[index].kind) + static_cast<int>(PseudoConstraints::Call[index].role);
    return count + static_cast<int>(local[0].role) + static_cast<int>(roles::Add32RM.size())
           + PseudoConstraints::Branch[operand].registerClass
           + (roles::Add32RR.size() == operand ? 1 : 0);
}
} // namespace isoline::lib
"""


# Arrays outside namespace isoline, where the dump does not reach: each is flagged by its line, whatever
# its row, xisoline's included; the mentions in comments, strings and a file-scope macro are not, nor
# those in a function defined by its name under isoline.
ESCAPED = """\
#include <array>
#define ISOLINE_FIXTURE_MACRO(name) constexpr auto name = std::to_array<int>({ 1 });
// std::array in a comment, /* std::to_array */ in a block comment
namespace
{
constexpr auto InGlobalAnonymous = std::to_array<int>({ 1 });
} // namespace
namespace xisoline
{
std::array<int, 1> const InOther { 1 };
int defined();
} // namespace xisoline
namespace isoline::lib
{
ISOLINE_FIXTURE_MACRO(FromMacroInside)
constexpr auto Separated = std::to_array<int>({ 1'0 });
constexpr auto Brace = '}';
constexpr auto Raw = R"x(" } std::array ")x";
constexpr auto Inside = std::to_array<int>({ Separated[0] });
int qualified();
} // namespace isoline::lib
int isoline::lib::qualified()
{
    constexpr auto InQualified = std::to_array<int>({ 1 });
    return InQualified[0];
}
int xisoline::defined()
{
    constexpr auto InOtherQualified = std::to_array<int>({ 1 });
    return InOtherQualified[0];
}
int main()
{
    char const* text = "std::array in a string";
    constexpr auto InMain = std::to_array<int>({ 1 });
    return InMain[0] + Inside[0] + (text != nullptr ? 0 : 1);
}
int const Global = isoline::lib::qualified() + [] {
    constexpr auto InLambda = std::to_array<int>({ 1 });
    return InLambda[0];
}();
"""
ESCAPED_LINES = {6, 10, 29, 35, 39}


# The contracts seam's macros, spelled as the fallback spells them: what the lint reads is the macro's
# name where it is invoked, not its expansion.
CHECK = """\
#pragma once
#define Require(cond) do { if (!(cond)) { __builtin_abort(); } } while (false)
#define ISOLINE_PRECONDITION(condition) Require(condition)
#define ISOLINE_INVARIANT(condition) Require(condition)
"""

# The macros inside a try block or a function-try-block, a constructor's included, and in a handler of
# a try nested in one, are flagged (by line); in a handler of an outermost try, after a try, as a plain
# Require, and in a noexcept lambda defined inside a try block, whose own noexcept boundary ends the
# process before any handler of the enclosing function is reached, they are not. A try block in such a
# lambda is the lambda's own, and flagged.
TRY_BLOCKS = """\
#include "Check.hpp"
namespace isoline::lib
{
int inTryBlock(int x) noexcept
{
    try
    {
        ISOLINE_PRECONDITION(x > 0);
        Require(x > 1);
    }
    catch (...)
    {
        ISOLINE_INVARIANT(x > 2);
    }
    ISOLINE_INVARIANT(x > 3);
    return x;
}
int functionTryBlock(int x) noexcept
try
{
    ISOLINE_INVARIANT(x > 4);
    return x;
}
catch (...)
{
    return 0;
}
int lambdaInTryBlock(int x) noexcept
{
    try
    {
        auto const check = [x]() noexcept { ISOLINE_PRECONDITION(x > 5); };
        check();
        auto const ownTry = [x]() noexcept {
            try
            {
                ISOLINE_INVARIANT(x > 6);
            }
            catch (...)
            {
            }
        };
        ownTry();
        try
        {
        }
        catch (...)
        {
            ISOLINE_INVARIANT(x > 7);
        }
    }
    catch (...)
    {
    }
    return x;
}
struct Holder
{
    explicit Holder(int x) noexcept
    try: value { x }
    {
        ISOLINE_INVARIANT(x > 8);
    }
    catch (...)
    {
    }
    int value;
};
} // namespace isoline::lib
"""
TRY_LINES = {8, 21, 37, 49, 62}


# Conditions of the contract macros that write, each flagged by its line, and those that only read, which
# pass: a const member call (through a reference, a pointer, or on a const object), a free function
# taking a const reference or a value, comparisons, and a plain Require that writes (Require is no
# contract, so its condition is not this rule's).
SIDE_EFFECTS = """\
#include "Check.hpp"
namespace isoline::lib
{
struct Store
{
    int intern() noexcept;
    bool alive() const noexcept;
    Store& operator++() noexcept;
    bool operator==(Store const&) const noexcept = default;
    static bool valid(int value) noexcept;
};
bool touch(int& value) noexcept;
bool point(int* value) noexcept;
bool look(int const& value) noexcept;
bool byValue(int value) noexcept;
struct Holder
{
    Store& store;
    Store* pointer;
    int count;
    void writes() noexcept
    {
        ISOLINE_PRECONDITION(++count > 0);
        ISOLINE_INVARIANT(count-- > 0);
        ISOLINE_INVARIANT(store.intern() > 0);
        ISOLINE_INVARIANT(pointer->intern() > 0);
        ISOLINE_INVARIANT((count = 3) > 0);
        ISOLINE_INVARIANT((count += 3) > 0);
        ISOLINE_INVARIANT(touch(count));
        ISOLINE_INVARIANT(point(&count));
        ISOLINE_INVARIANT((++store).alive());
    }
    void reads() const noexcept
    {
        ISOLINE_PRECONDITION(store.alive());
        ISOLINE_INVARIANT(pointer->alive());
        ISOLINE_INVARIANT(look(count) && byValue(count));
        ISOLINE_INVARIANT(count > 0 && store == *pointer && Store::valid(count));
        Require(store.intern() > 0);
    }
    void readsInAWritingFunction() noexcept
    {
        ISOLINE_INVARIANT(store.alive() && pointer->alive() && look(count));
    }
};
} // namespace isoline::lib
"""
SIDE_EFFECT_LINES = set(range(23, 32))

# A known gap of the side-effect rule: a lambda defined before the check whose operator() is const (the
# default) but writes through a by-reference capture. The call in the condition is a const member call, so
# nothing in the expansion writes, and the lint passes it. It stays a review question (see the script's
# docstring and docs/language-features.md); this fixture pins the gap, so closing it shows here.
NAMED_LAMBDA = """\
#include "Check.hpp"
namespace isoline::lib
{
int counted(int count) noexcept
{
    auto const bump = [&count]() noexcept { return ++count > 0; };
    ISOLINE_INVARIANT(bump());
    return count;
}
} // namespace isoline::lib
"""


# A const operator() spelled as libc++ spells std::less<void>'s: its exception specification and trailing
# return type hold parentheses of their own, after the const.
TRAILING_RETURN = """\
#include "Check.hpp"
namespace isoline::lib
{
struct Less
{
    template <typename A, typename B>
    constexpr auto operator()(A&& a, B&& b) const noexcept(noexcept(a < b)) -> decltype(a < b)
    {
        return a < b;
    }
};
int ordered(int const* a, int const* b) noexcept
{
    ISOLINE_PRECONDITION(Less {}(a, b));
    return 0;
}
} // namespace isoline::lib
"""


def document(lines):
    return "# Doc\n\n<!-- source-local-tables:begin -->\n" + "".join(f"{line}\n" for line in lines) \
        + "<!-- source-local-tables:end -->\n\nAfter.\n"


class CheckEnumTablesTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = pathlib.Path(self.directory.name)
        self.sources = []
        self.write("src/isoline/lib/Thing.hpp", HEADER)
        self.write("src/isoline/lib/Local.hpp", LOCAL_HEADER)
        self.addSource("lib/Simple.cpp", SIMPLE)
        self.write("src/isoline/meta/EnumTables.def", '// ISOLINE_SOURCE_LOCAL_TABLE("x.cpp", Commented, "")\n' + ROW)
        self.write("docs/language-features.md", document([DOC_LINE]))

    def tearDown(self):
        self.directory.cleanup()

    def write(self, relative, text):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(textwrap.dedent(text), encoding="utf-8")

    def addSource(self, relative, text):
        self.write(f"src/isoline/{relative}", text)
        self.sources.append(relative)

    def run_check(self, *arguments):
        commands = [{"directory": str(self.root), "file": f"src/isoline/{relative}",
                     "command": f"{CLANG} -std=c++23 -Isrc/isoline/lib -c src/isoline/{relative} -o {relative}.o"}
                    for relative in self.sources]
        (self.root / "compile_commands.json").write_text(json.dumps(commands), encoding="utf-8")
        return subprocess.run([sys.executable, "-I", str(SCRIPT), "--root", str(self.root), "--compile-commands",
                               str(self.root / "compile_commands.json"), "--jobs", "2", *arguments],
                              capture_output=True, text=True)

    def flagged(self, result):
        prefix = "src/isoline/"
        return {line.split(": ", 1)[1].split(" ", 1)[0] for line in result.stderr.splitlines()
                if line.startswith(prefix) and "is an enum-indexed table" in line}

    def test_registeredTablePasses(self):
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_everyFormIsFlagged(self):
        self.addSource("lib/Forms.cpp", FORMS)
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(self.flagged(result), FLAGGED, result.stderr)
        self.assertFalse(self.flagged(result) & NOT_FLAGGED)

    def test_headerFunctionLocalIsNamedByItsHeader(self):
        self.addSource("lib/Forms.cpp", FORMS)
        result = self.run_check()
        self.assertIn("src/isoline/lib/Local.hpp: InHeaderFunction is an enum-indexed table", result.stderr)

    def test_deletingARealTablesRowFails(self):
        # The criterion is the table's index type, not the registry: a registered table whose row goes away
        # is flagged, not silently let go.
        self.write("src/isoline/meta/EnumTables.def", "")
        self.write("docs/language-features.md", document([]))
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(self.flagged(result), {"Registered"}, result.stderr)

    def test_operandSlotListsAreNotTables(self):
        self.write("src/isoline/lib/Slots.hpp", SLOTS_HEADER)
        self.addSource("lib/Slots.cpp", SLOTS)
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.flagged(result), set(), result.stderr)

    def test_aSlotListAnEnumIndexesIsATable(self):
        # The same lists, one of them read at an operand kind's index: that one is a table of OperandKind.
        self.write("src/isoline/lib/Slots.hpp", SLOTS_HEADER)
        self.addSource("lib/Slots.cpp", SLOTS.replace("roles::Add32RM.size()",
                                                      "roles::Add32RM[static_cast<std::size_t>(OperandKind::Memory)].kind"
                                                      " == OperandKind::Memory"))
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(self.flagged(result), {"Add32RM"}, result.stderr)

    def test_testsAndHelpersAreNotLinted(self):
        for relative in ("lib/Forms_test.cpp", "lib/testing/Forms.cpp", "meta/reflection/Forms.cpp"):
            self.addSource(relative, FORMS.replace('"Local.hpp"', '"../lib/Local.hpp"'))
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_staleRowFails(self):
        self.write("src/isoline/meta/EnumTables.def", ROW + 'ISOLINE_SOURCE_LOCAL_TABLE("lib/Simple.cpp", Gone, "r")\n')
        self.write("docs/language-features.md", document([DOC_LINE, "- `lib/Simple.cpp`: `Gone`, r"]))
        result = self.run_check()
        self.assertEqual(result.returncode, 1)
        self.assertIn('ISOLINE_SOURCE_LOCAL_TABLE("lib/Simple.cpp", Gone, …) is stale', result.stderr)

    def test_documentOutOfDateFailsAndUpdates(self):
        self.write("docs/language-features.md", document([]))
        result = self.run_check()
        self.assertEqual(result.returncode, 1)
        self.assertIn("differs from the registry's rows", result.stderr)
        self.assertEqual(self.run_check("--update").returncode, 0)
        self.assertEqual((self.root / "docs/language-features.md").read_text(encoding="utf-8"), document([DOC_LINE]))

    def test_arraysOutsideNamespaceIsolineAreFlagged(self):
        self.addSource("lib/Escaped.cpp", ESCAPED.replace("Inside[0]", "isoline::lib::Inside[0]"))
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stderr)
        prefix = "src/isoline/lib/Escaped.cpp:"
        lines = {int(line[len(prefix):].split(":", 1)[0]) for line in result.stderr.splitlines()
                 if line.startswith(prefix) and "outside namespace isoline" in line}
        self.assertEqual(lines, ESCAPED_LINES, result.stderr)

    def test_everyFormSitsInsideNamespaceIsoline(self):
        self.addSource("lib/Forms.cpp", FORMS)
        result = self.run_check()
        self.assertNotIn("outside namespace isoline", result.stderr)

    def test_contractMacrosInsideATryBlockAreFlagged(self):
        self.write("src/isoline/lib/Check.hpp", CHECK)
        self.addSource("lib/Try.cpp", TRY_BLOCKS)
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stderr)
        prefix = "src/isoline/lib/Try.cpp:"
        lines = {int(line[len(prefix):].split(":", 1)[0]) for line in result.stderr.splitlines()
                 if line.startswith(prefix) and "inside a try block" in line}
        self.assertEqual(lines, TRY_LINES, result.stderr)
        self.assertIn("src/isoline/lib/Try.cpp:8: ISOLINE_PRECONDITION inside a try block", result.stderr)
        self.assertIn("src/isoline/lib/Try.cpp:21: ISOLINE_INVARIANT inside a try block", result.stderr)

    def test_contractMacrosOutsideTryBlocksPass(self):
        self.write("src/isoline/lib/Check.hpp", CHECK)
        self.addSource("lib/Checked.cpp", "#include \"Check.hpp\"\nnamespace isoline::lib\n{\n"
                       "int checked(int x) noexcept\n{\n    ISOLINE_PRECONDITION(x > 0);\n    return x;\n}\n"
                       "} // namespace isoline::lib\n")
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_contractConditionsThatWriteAreFlagged(self):
        self.write("src/isoline/lib/Check.hpp", CHECK)
        self.addSource("lib/Effects.cpp", SIDE_EFFECTS)
        result = self.run_check()
        self.assertEqual(result.returncode, 1, result.stderr)
        prefix = "src/isoline/lib/Effects.cpp:"
        lines = {int(line[len(prefix):].split(":", 1)[0]) for line in result.stderr.splitlines()
                 if line.startswith(prefix) and "a check only reads" in line}
        self.assertEqual(lines, SIDE_EFFECT_LINES, result.stderr)
        self.assertIn("src/isoline/lib/Effects.cpp:25: ISOLINE_INVARIANT condition calls the non-const member "
                      "intern()", result.stderr)
        self.assertIn("src/isoline/lib/Effects.cpp:29: ISOLINE_INVARIANT condition calls touch(), which takes "
                      "int &", result.stderr)

    def test_namedLambdaWritingThroughACaptureIsAKnownGap(self):
        self.write("src/isoline/lib/Check.hpp", CHECK)
        self.addSource("lib/Lambda.cpp", NAMED_LAMBDA)
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("a check only reads", result.stderr)

    def test_constOperatorWithTrailingReturnTypeOnlyReads(self):
        self.write("src/isoline/lib/Check.hpp", CHECK)
        self.addSource("lib/Trailing.cpp", TRAILING_RETURN)
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("a check only reads", result.stderr)

    def test_qualifiersAreReadAfterTheParameterList(self):
        rows = [("bool (int) const", " const"),
                ("bool (int)", ""),
                ("auto (A &&, B &&) const noexcept(noexcept(a < b)) -> decltype(a < b)", " const "),
                ("auto (A &&) noexcept(noexcept(f())) -> decltype(f())", " "),
                ("void (std::function<void (int)>) const &", " const &"),
                ("decltype(a < b) (A &&, B &&) const", " const"),
                ("std::enable_if_t<(N > 0), bool> (int) const", " const"),
                ("auto (int) -> const int &", " "),
                ("const int &(int) const", " const")]
        for functionType, qualifiers in rows:
            with self.subTest(functionType=functionType):
                self.assertEqual(checkEnumTables.qualifiersOf(functionType), qualifiers)

    def test_parametersAreReadInsideTheParameterList(self):
        rows = [("bool (int)", ["int"]),
                ("void (void)", []),
                ("decltype(a < b) (A &&, B &&) const", ["A &&", "B &&"]),
                ("std::enable_if_t<(N > 0), bool> (int &, const int *) const", ["int &", "const int *"]),
                ("void (std::map<int, int> &, std::array<int, (N > 0)>)", ["std::map<int, int> &",
                                                                            "std::array<int, (N > 0)>"]),
                ("auto (int &) const noexcept(noexcept(f(x, y))) -> decltype(f(x, y))", ["int &"]),
                ("int *(int &)", ["int &"]),
                ("char *(char *, const char *)", ["char *", "const char *"]),
                ("_Atomic(int) (int &)", ["int &"]),
                ("int", [])]
        for functionType, parameters in rows:
            with self.subTest(functionType=functionType):
                self.assertEqual(checkEnumTables.parametersOf(functionType), parameters)

    def test_clangFailureIsAToolError(self):
        self.addSource("lib/Broken.cpp", "namespace isoline { int broken = ; }\n")
        result = self.run_check()
        self.assertEqual(result.returncode, 2)
        self.assertIn("Clang failed", result.stderr)

    def test_cachedResultIsReusedUntilTheSourceChanges(self):
        cache = self.root / "cache"
        self.assertEqual(self.run_check("--cache", str(cache)).returncode, 0)
        self.assertEqual(len(list(cache.iterdir())), 1)
        # A new time stamp alone keeps the cached result, which is keyed by content: nothing is dumped
        # again, so the entry is not rewritten.
        source = self.root / "src/isoline/lib/Simple.cpp"
        entry = next(cache.iterdir())
        stored = json.loads(entry.read_text(encoding="utf-8"))
        stat = source.stat()
        os.utime(source, ns=(stat.st_atime_ns, stat.st_mtime_ns + 1_000_000_000))
        self.assertEqual(self.run_check("--cache", str(cache)).returncode, 0)
        self.assertEqual(json.loads(entry.read_text(encoding="utf-8")), stored)
        # Changed content, its old time stamp kept: the cache no longer stands for it, so it is compiled.
        source.write_text("namespace isoline { int broken = ; }\n", encoding="utf-8")
        os.utime(source, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        self.assertEqual(self.run_check("--cache", str(cache)).returncode, 2)

    def test_cachedResultIsDroppedWhenClangChanges(self):
        cache = self.root / "cache"
        wrapper = self.root / "clang-wrapper"
        real = shutil.which(CLANG)
        wrapper.write_text(f'#!/bin/sh\nexec "{real}" "$@"\n', encoding="utf-8")
        wrapper.chmod(0o755)
        self.assertEqual(self.run_check("--cache", str(cache), "--clang", str(wrapper)).returncode, 0)
        # Another compiler behind the same path, failing: the cached result no longer stands for it.
        wrapper.write_text("#!/bin/sh\nexit 1\n", encoding="utf-8")
        self.assertEqual(self.run_check("--cache", str(cache), "--clang", str(wrapper)).returncode, 2)

    def test_thePartsPartitionTheUnits(self):
        # Every unit is in exactly one part, for any number of parts, and every part computes the same split.
        units = {}
        for number in range(23):
            relative = f"lib/Unit{number}.cpp"
            self.write(f"src/isoline/{relative}", "//" + "x" * (number * 37 % 11) + "\n")
            units[relative] = {"file": relative}
        sources = self.root / "src/isoline"
        for parts in (1, 2, 4, 7, 23, 30):
            owned = [checkEnumTables.partOf(units, sources, part, parts) for part in range(parts)]
            self.assertEqual(sum(len(members) for members in owned), len(units), parts)
            self.assertEqual(set().union(*owned), set(units), parts)
            self.assertEqual(owned, [checkEnumTables.partOf(units, sources, part, parts) for part in range(parts)])

    def test_thePartsReportTheirUnitsAndTheWholeRunTheRest(self):
        # Each part reports its own units' per-unit findings, and fills the cache the whole run then reads:
        # the parts' findings together are the whole run's per-unit ones, and the whole run's table check
        # stays its own.
        self.write("src/isoline/lib/Check.hpp", CHECK)
        self.addSource("lib/Try.cpp", TRY_BLOCKS)
        self.addSource("lib/Effects.cpp", SIDE_EFFECTS)
        self.addSource("lib/Escaped.cpp", ESCAPED.replace("Inside[0]", "isoline::lib::Inside[0]"))
        self.addSource("lib/Forms.cpp", FORMS)
        cache = self.root / "cache"
        findings = set()
        for part in range(3):
            result = self.run_check("--cache", str(cache), "--part", str(part), "--parts", "3")
            self.assertIn(result.returncode, (0, 1), result.stderr)
            self.assertFalse(self.flagged(result), result.stderr)
            findings.update(result.stderr.splitlines())
        self.assertEqual(len(list(cache.iterdir())), len(self.sources))
        whole = self.run_check("--cache", str(cache))
        self.assertEqual(whole.returncode, 1, whole.stderr)
        self.assertEqual(self.flagged(whole), FLAGGED, whole.stderr)
        perUnit = {line for line in whole.stderr.splitlines()
                   if line.startswith("src/isoline/") and "is an enum-indexed table" not in line}
        self.assertTrue(perUnit)
        self.assertEqual(findings, perUnit)

    def test_aPartNeedsItsCount(self):
        self.assertEqual(self.run_check("--part", "0").returncode, 2)
        self.assertEqual(self.run_check("--part", "2", "--parts", "2").returncode, 2)
        self.assertEqual(self.run_check("--part", "0", "--parts", "1", "--update").returncode, 2)

    def test_cachedResultIsDroppedWhenAHeaderChanges(self):
        cache = self.root / "cache"
        self.assertEqual(self.run_check("--cache", str(cache)).returncode, 0)
        header = self.root / "src/isoline/lib/Thing.hpp"
        stat = header.stat()
        header.write_text(HEADER.replace("int payload;", "int payload = ;", 1), encoding="utf-8")
        os.utime(header, ns=(stat.st_atime_ns, stat.st_mtime_ns))
        self.assertEqual(self.run_check("--cache", str(cache)).returncode, 2)


if __name__ == "__main__":
    if len(sys.argv) > 2 and sys.argv[1] == "--clang":
        CLANG = sys.argv[2]
        del sys.argv[1:3]
    if shutil.which(CLANG) is None:
        print(f"check-enum-tables_test: no {CLANG}", file=sys.stderr)
        sys.exit(1)
    unittest.main()
