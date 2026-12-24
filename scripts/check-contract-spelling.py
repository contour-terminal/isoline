#!/usr/bin/env -S python3 -I
# SPDX-License-Identifier: Apache-2.0
"""Checks how Isoline's sources spell their preconditions (docs/language-features.md).

Four kinds of rule:

- RULES: what a set of files must not spell. Each row names the files it reads (globs under the
  repository, the paths it exempts, and whether it reads only the installed headers), the pattern it
  forbids, and the message that names the fix. A finding prints as `<path>:<line>: <rule>: <message>`.
- The throwing-site rows of scripts/contract-spelling-rows.txt, one per function that keeps Require():
  `file | function | count | reason`, the file under src/isoline/, the reason one of REASONS. Every
  `Require(`/`Guarantee(` of a source file (src/isoline/**/*.{cpp,inc}, tests and `testing/` directories
  left out) is a row's: a file whose sites outnumber its rows' counts fails, naming its rows, and so does one
  whose rows count more than it has. A row whose file is gone, or whose function the file no longer
  defines, is stale. A function is defined where its last name, a whole identifier not reached through
  `.` or `->`, stands before a parameter list (template arguments between allowed) followed by what
  only a definition has there (a qualifier, a trailing return type, member initializers or the body),
  and every class it is qualified by is named in the file; a lambda's site is its enclosing function's.

- The inline rule (declaration-contract-inline): a declaration contract, ISOLINE_PRE or ISOLINE_POST
  (<isoline/Contracts.hpp>), sits on a header's declaration that ends there, with `;`, and is not inline,
  constexpr, consteval, a template's, or a class template's member. Its function is then defined in an implementation file, which
  evaluates the contract under Isoline's pinned semantic, never under a consumer's.

- The lambda rule (contract-in-lambda): no ISOLINE_PRECONDITION or ISOLINE_INVARIANT lexically inside a
  lambda's body in src/isoline/**/*.{cpp,inc}, at any depth, a plain block of it included. GCC 16.2
  miscompiles a native contract there, checking the closure object instead of the captured `this`. A lambda is an
  introducer `[…]` that follows no operand (a subscript's `[` does), then optional template parameters and
  their requires clause, a parameter list, specifiers, `noexcept(…)`, attributes, a requires clause and a
  trailing return type, then `{`.

Comments are never code, and string and character literals are blanked for every pattern but an
`#include`. Any finding, or a row that is no row, fails the check (exit status 1); a missing rows file is
an error (2). On success it prints the count of the Require()s installed headers keep.

Usage: python3 -I scripts/check-contract-spelling.py [--root <repository>]
"""

import argparse
import dataclasses
import enum
import pathlib
import re
import sys

SOURCES = pathlib.PurePosixPath("src/isoline")
ROWS = pathlib.PurePosixPath("scripts/contract-spelling-rows.txt")


class Text(enum.Enum):
    """What of a file a rule's pattern reads."""

    CODE = "code"  # comments and the contents of literals blanked
    CODE_AND_LITERALS = "code and literals"  # comments blanked: an `#include "…"` is a literal


class Scope(enum.Enum):
    """Which of the globbed files a rule reads."""

    EVERY_FILE = "every file"
    INSTALLED_HEADERS = "installed headers"  # those a FILE_SET HEADERS of src/isoline/**/CMakeLists.txt lists


@dataclasses.dataclass(frozen=True)
class Rule:
    """One spelling rule: where it applies, what it forbids, and the fix."""

    name: str  # What the rule protects, as findings name it.
    globs: tuple[str, ...]  # The files it reads, relative to the repository.
    exempt: tuple[str, ...]  # Paths under the globs it does not read, relative to the repository.
    scope: Scope  # Every globbed file, or the installed headers among them.
    text: Text  # What of each file the pattern reads.
    forbidden: re.Pattern[str]  # What it refuses.
    message: str  # The finding's text.


# The contracts seam: the two headers CMake selects between, the only files that spell a contract.
SEAM_HEADERS = ("src/isoline/meta/contracts/Check.hpp", "src/isoline/meta/fallback/contracts/Check.hpp")

RULES = (
    Rule(name="raw-contract-assert",
         globs=("src/isoline/**/*.cpp", "src/isoline/**/*.inc"),
         exempt=(),
         scope=Scope.EVERY_FILE,
         text=Text.CODE,
         forbidden=re.compile(r"\bcontract_assert\b"),
         message="a contract_assert outside the seam: spell it ISOLINE_PRECONDITION or ISOLINE_INVARIANT "
                 "(<isoline/meta/Check.hpp>), whose native expansion proves the function noexcept"),
    # A declaration contract where the noexcept proof does not read it. The proof
    # (isoline_declaration_contracts_check, src/isoline/CMakeLists.txt) reads every .hpp under src/isoline/
    # but its own seam's (meta/reflection/, meta/contracts/, meta/fallback/); so every other file is
    # refused, the header's own fixtures excepted, which test the proof, its expansion and the refusal.
    Rule(name="declaration-contract-unproven",
         globs=("src/**/*.cpp", "src/**/*.inc", "src/**/*.def", "src/**/*.h",
                "src/isoline/meta/reflection/**/*.hpp", "src/isoline/meta/contracts/**/*.hpp",
                "src/isoline/meta/fallback/**/*.hpp", "tests/**/*.cpp", "tests/**/*.inc", "tests/**/*.hpp",
                "tests/**/*.h", "tests/**/*.def"),
         exempt=("tests/compile-fail/DeclarationContractMayThrow.cpp", "tests/contracts-consumer/Expansion.cpp",
                 "tests/compile-fail/DeclarationContractOnClassTemplate.cpp",
                 "tests/compile-fail/DeclarationContractOnFreeFunction.cpp",
                 "tests/contracts-consumer/Consumer.cpp",
                 "tests/cmake/contracts-proof-testing/src/isoline/fixture/Api.hpp",
                 "tests/cmake/contracts-proof-testing/src/isoline/fixture/testing/Throwing.hpp"),
         scope=Scope.EVERY_FILE,
         text=Text.CODE,
         forbidden=re.compile(r"\bISOLINE_(?:PRE|POST)\b"),
         message="a declaration contract where the noexcept proof (isoline_declaration_contracts_check) does not "
                 "read it: put it on a declaration in a header under src/isoline/, or spell the check "
                 "ISOLINE_PRECONDITION or ISOLINE_INVARIANT"),
    # A raw contract in a header: the body macros, contract_assert, or a contract specifier written out. A
    # declaration contract is spelled ISOLINE_PRE/ISOLINE_POST (the generated isoline/Contracts.hpp), which
    # the pattern does not match: `ISOLINE_PRE(` has no word boundary before `PRE`, and is upper case.
    # A contract specifier after a declarator: after its `)`, any run of cv-, ref- and noexcept
    # qualifiers, `override`, `final` and a trailing return type (`) pre(`, `) const & post(`,
    # `) -> T pre(`, `) override pre(`); not a call such as `loop.post(`.
    Rule(name="contract-in-header",
         globs=("src/isoline/**/*.hpp", "src/isoline/**/*.def"),
         exempt=SEAM_HEADERS,
         scope=Scope.EVERY_FILE,
         text=Text.CODE,
         forbidden=re.compile(r"\bISOLINE_PRECONDITION\b|\bISOLINE_INVARIANT\b|\bcontract_assert\b"
                              r"|\)(?:\s*(?:\b(?:const|volatile|noexcept|override|final)\b|&&?"
                              r"|->\s*[\w:<>*&, ]*?[\w>*&]))*\s*\b(?:pre|post)\s*\("),
         message="a contract in a header is spelled ISOLINE_PRE or ISOLINE_POST on a declaration "
                 "(<isoline/Contracts.hpp>), whose expansion is fixed per package and proves the function noexcept"),
    # The C API's boundary: host misuse a C caller reaches is an error value (plan P17a), never a contract,
    # which would end the process. Its noexcept functions look like natural contract sites, so the rule
    # refuses every spelling of one there, the body macros and the declaration contracts alike.
    Rule(name="contract-in-c-api",
         globs=("src/isoline/c/**/*.cpp", "src/isoline/c/**/*.inc", "src/isoline/c/**/*.hpp"),
         exempt=(),
         scope=Scope.EVERY_FILE,
         text=Text.CODE,
         forbidden=re.compile(r"\bISOLINE_(?:PRECONDITION|INVARIANT|PRE|POST)\b"),
         message="a contract in the C API, which a C caller's misuse would reach: check the argument and "
                 "return an error value (detail/Boundary.hpp), as every isoline_ and wasm_ function does"),
    Rule(name="meta-include-in-installed-header",
         globs=("src/isoline/**/*.hpp", "src/isoline/**/*.def"),
         exempt=(),
         scope=Scope.INSTALLED_HEADERS,
         text=Text.CODE_AND_LITERALS,
         forbidden=re.compile(r'#\s*include\s*[<"]isoline/meta/(?!EnumRows\.hpp[>"])'),
         message="an installed header includes only meta/EnumRows.hpp"),
)

# A declaration contract, which the inline rule follows to the end of its declaration.
DECLARATION_CONTRACT = re.compile(r"\bISOLINE_(?:PRE|POST)\s*\(")
# What makes a declaration inline, whose function is compiled into each consumer's translation unit: a
# specifier, or a template, whose definition a header holds. A member of a class template is
# found by inClassTemplate().
INLINE_SPECIFIER = re.compile(r"\b(?:inline|constexpr|consteval|template)\b")
# The head of a template's declaration, which the inline rule looks for before every enclosing class too.
TEMPLATE_HEAD = re.compile(r"\btemplate\s*<")
# The headers the inline rule reads: every header, installed or private.
DECLARATION_CONTRACT_GLOBS = ("src/isoline/**/*.hpp",)
INLINE_MESSAGE = ("a declaration contract on a function a header defines, or declares inline: its consumers would "
                  "compile the check under their own semantic. Declare it here and define it in a .cpp, whose "
                  "contract is checked under Isoline's enforce")

# Why a function keeps Require(): its site cannot be a contract, which needs a noexcept function.
REASONS = (
    "allocates (std::bad_alloc reaches the P17 boundary)",
    "calls a function that may throw",
    "a throwing interface",
)

# The checks the throwing-site rows count, and the source files whose checks they are not.
CHECK_CALL = re.compile(r"\b(?:Require|Guarantee)\s*\(")
NOT_COUNTED = (re.compile(r"_test\.cpp$"), re.compile(r"(^|/)testing/"))
ROW_MESSAGE = "use ISOLINE_PRECONDITION/ISOLINE_INVARIANT in a noexcept function, or add a row"

# A comment, line or block, or a string or character literal; the literals are matched so that a `//`
# inside one is not taken for a comment.
COMMENT_OR_LITERAL = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.DOTALL)


def blanked(token):
    """@p token with every character but a line break a space."""
    return re.sub(r"[^\n]", " ", token)


def withoutComments(text):
    """Returns @p text with every comment blanked, keeping its line breaks so that lines still count."""

    def blank(match):
        token = match.group(0)
        return blanked(token) if token.startswith(("//", "/*")) else token

    return COMMENT_OR_LITERAL.sub(blank, text)


def codeOnly(text):
    """Returns @p text with every comment blanked, and the contents of every literal, its quotes kept."""

    def blank(match):
        token = match.group(0)
        if token.startswith(("//", "/*")):
            return blanked(token)
        return token[0] + blanked(token[1:-1]) + token[-1]

    return COMMENT_OR_LITERAL.sub(blank, text)


def readText(path, text):
    """What of the file at @p path a rule reading @p text sees."""
    content = path.read_text(encoding="utf-8")
    return codeOnly(content) if text == Text.CODE else withoutComments(content)


def installedHeaders(root):
    """The headers every `FILE_SET HEADERS … FILES …` of src/isoline/**/CMakeLists.txt lists, relative to the
    repository; generated ones (`${…}`) are left out."""
    headers = set()
    for listFile in sorted((root / SOURCES).rglob("CMakeLists.txt")):
        code = re.sub(r"#[^\n]*", "", listFile.read_text(encoding="utf-8"))
        for fileSet in re.finditer(r"\bFILE_SET\s+HEADERS\b(?P<body>[^)]*)", code):
            files = re.search(r"\bFILES\b(?P<files>.*)", fileSet.group("body"), re.DOTALL)
            if files is None:
                continue
            for token in re.findall(r'"[^"]*"|\S+', files.group("files")):
                token = token.strip('"')
                if re.fullmatch(r"[A-Z_]+", token):
                    break  # the next keyword of target_sources()
                if "${" not in token:
                    headers.add((listFile.parent / token).relative_to(root).as_posix())
    return headers


def ruleFindings(root, rules, installed):
    """Every finding of the pattern rules @p rules, as `<path>:<line>: <rule>: <message>`."""
    result = []
    for rule in rules:
        paths = sorted({path for glob in rule.globs for path in root.glob(glob) if path.is_file()})
        for path in paths:
            relative = path.relative_to(root).as_posix()
            if relative in rule.exempt or (rule.scope == Scope.INSTALLED_HEADERS and relative not in installed):
                continue
            code = readText(path, rule.text)
            for match in rule.forbidden.finditer(code):
                line = code.count("\n", 0, match.start()) + 1
                result.append(f"{relative}:{line}: {rule.name}: {rule.message}")
    return result


def declarationEnd(code, index):
    """The index of the first character after the declaration contracts that start at @p index of @p code,
    each `ISOLINE_PRE(…)`/`ISOLINE_POST(…)` and the space around it skipped; -1 if one does not close."""
    while True:
        while index < len(code) and code[index].isspace():
            index += 1
        match = DECLARATION_CONTRACT.match(code, index)
        if match is None:
            return index
        closing = closingParenthesis(code, match.end() - 1)
        if closing == -1:
            return -1
        index = closing + 1


def inClassTemplate(code, index):
    """Whether @p index of @p code lies inside the braces of a class template, at any depth: an enclosing
    `{` whose head, from the previous `;`, `{` or `}`, holds `template <`. Its members' contracts are
    compiled with the template, in each consumer's translation unit."""
    depth = 0
    for position in range(index - 1, -1, -1):
        character = code[position]
        if character == "}":
            depth += 1
        elif character == "{":
            if depth > 0:
                depth -= 1
                continue
            head = max(code.rfind(boundary, 0, position) for boundary in ";{}") + 1
            if TEMPLATE_HEAD.search(code, head, position):
                return True
    return False


def inlineContractFindings(root):
    """Every declaration contract of a header whose declaration is a definition (a body, member
    initializers, `= default`), inline (INLINE_SPECIFIER between it and the previous `;`, `{` or `}`), or a
    member of a class template (inClassTemplate()), as
    `<path>:<line>: declaration-contract-inline: <message>`."""
    result = []
    paths = sorted({path for glob in DECLARATION_CONTRACT_GLOBS for path in root.glob(glob) if path.is_file()})
    for path in paths:
        relative = path.relative_to(root).as_posix()
        code = codeOnly(path.read_text(encoding="utf-8"))
        position = 0
        while (match := DECLARATION_CONTRACT.search(code, position)) is not None:
            end = declarationEnd(code, match.start())
            position = match.end() if end == -1 else max(end, match.end())
            start = max(code.rfind(character, 0, match.start()) for character in ";{}") + 1
            isDefinition = end == -1 or end >= len(code) or code[end] != ";"
            if isDefinition or INLINE_SPECIFIER.search(code, start, match.start()) or inClassTemplate(code, match.start()):
                line = code.count("\n", 0, match.start()) + 1
                result.append(f"{relative}:{line}: declaration-contract-inline: {INLINE_MESSAGE}")
    return result


# The lambda rule (contract-in-lambda): GCC 16.2 miscompiles a native contract assertion inside a lambda,
# evaluating it against the closure object instead of the `this` the lambda captured, so a check of a
# member reads a stack word. The rule refuses ISOLINE_PRECONDITION and ISOLINE_INVARIANT lexically inside a
# lambda's body, at any depth, in the implementation files (the canaries under tests/ keep theirs on purpose).
LAMBDA_GLOBS = ("src/isoline/**/*.cpp", "src/isoline/**/*.inc")
LAMBDA_CHECK = re.compile(r"\bISOLINE_(?:PRECONDITION|INVARIANT)\b")
LAMBDA_MESSAGE = ("a contract inside a lambda, which GCC 16.2 miscompiles: it checks the closure object instead "
                  "of the captured `this`. Check before or after the lambda, or in a plain block")
# What may stand before a `[` that subscripts: an identifier's last character, a closing bracket, or the `>`
# of a template's arguments. Before an introducer stands an operator, `(`, `,`, `{`, `;`, or a keyword below.
SUBSCRIPT_BEFORE = re.compile(r"[\w)\]>]")
INTRODUCER_KEYWORDS = frozenset(("return", "co_return", "co_yield", "co_await", "case", "else", "do", "throw"))
# A lambda's specifiers between its parameter list (or introducer) and its body; `noexcept(…)`, an attribute
# and a trailing return type are skipped apart.
LAMBDA_SPECIFIER = re.compile(r"\s*(?:mutable|constexpr|consteval|static)\b")


def closingBracket(code, opening):
    """The index of the bracket that closes the `(`, `[`, `{` or `<` at @p opening of @p code, or -1. Only
    the bracket's own kind is counted, but for `<`, whose arguments may hold `(` and `)`, which are
    balanced themselves."""
    pairs = {"(": ")", "[": "]", "{": "}", "<": ">"}
    opener, closer = code[opening], pairs[code[opening]]
    depth = 0
    index = opening
    while index < len(code):
        character = code[index]
        if opener == "<" and character == "(":
            index = closingBracket(code, index)
            if index == -1:
                return -1
        elif character == opener:
            depth += 1
        elif character == closer:
            depth -= 1
            if depth == 0:
                return index
        elif opener == "<" and character in ";{}":
            return -1
        index += 1
    return -1


def isIntroducer(code, index):
    """Whether the `[` at @p index of @p code may begin a lambda's introducer: not an attribute's `[[`, nor a
    subscript, which follows an operand."""
    if code.startswith("[[", index) or (index > 0 and code[index - 1] == "["):
        return False
    before = index - 1
    while before >= 0 and code[before].isspace():
        before -= 1
    if before < 0 or not SUBSCRIPT_BEFORE.match(code[before]):
        return True
    word = re.search(r"\w+$", code[: before + 1])
    return word is not None and word.group(0) in INTRODUCER_KEYWORDS


REQUIRES = re.compile(r"requires\b")
NOEXCEPT = re.compile(r"noexcept\b")


def skipConstraint(code, index):
    """The index after the requires clause's constraint at @p index of @p code, a template parameter list's:
    primaries, each a parenthesized expression or a name with template arguments, joined by `&&` or `||`;
    -1 if a bracket does not close."""
    while True:
        while index < len(code) and code[index].isspace():
            index += 1
        if code.startswith("(", index):
            index = closingBracket(code, index)
            if index == -1:
                return -1
            index += 1
        else:
            name = re.compile(r"[\w:]+\s*").match(code, index)
            if name is None:
                return index
            index = name.end()
            if code.startswith("<", index):
                index = closingBracket(code, index)
                if index == -1:
                    return -1
                index += 1
        join = re.compile(r"\s*(?:&&|\|\|)").match(code, index)
        if join is None:
            return index
        index = join.end()


def lambdaBody(code, introducer):
    """The `(start, end)` of the body of the lambda whose introducer `[` stands at @p introducer of @p code,
    its braces included, or None if no lambda begins there: after the introducer's `]`, optional template
    parameters, a parameter list, specifiers, `noexcept`, attributes, a requires clause and a trailing
    return type, then `{`."""
    index = closingBracket(code, introducer)
    if index == -1:
        return None
    index += 1

    def skipSpace(position):
        while position < len(code) and code[position].isspace():
            position += 1
        return position

    index = skipSpace(index)
    if code.startswith("<", index):
        closing = closingBracket(code, index)
        if closing == -1:
            return None
        index = skipSpace(closing + 1)
        if (keyword := REQUIRES.match(code, index)) is not None:
            index = skipConstraint(code, skipSpace(keyword.end()))
            if index == -1:
                return None
            index = skipSpace(index)
    if code.startswith("(", index):
        closing = closingBracket(code, index)
        if closing == -1:
            return None
        index = skipSpace(closing + 1)
    while index < len(code):
        if (specifier := LAMBDA_SPECIFIER.match(code, index)) is not None:
            index = skipSpace(specifier.end())
        elif (keyword := REQUIRES.match(code, index)) is not None:
            index = skipConstraint(code, keyword.end())
            if index == -1:
                return None
            index = skipSpace(index)
        elif (keyword := NOEXCEPT.match(code, index)) is not None:
            index = skipSpace(keyword.end())
            if code.startswith("(", index):
                closing = closingBracket(code, index)
                if closing == -1:
                    return None
                index = skipSpace(closing + 1)
        elif code.startswith("[[", index):
            closing = closingBracket(code, index)
            if closing == -1:
                return None
            index = skipSpace(closing + 1)
        elif code.startswith("->", index):
            # The return type runs to the body's `{`; its parentheses and angle brackets are balanced.
            index += 2
            while index < len(code) and code[index] not in "{;":
                if code[index] in "(<":
                    closing = closingBracket(code, index)
                    if closing == -1:
                        return None
                    index = closing
                index += 1
        else:
            break
    if not code.startswith("{", index):
        return None
    closing = closingBracket(code, index)
    return None if closing == -1 else (index, closing)


def lambdaBodies(code):
    """The `(start, end)` of every lambda body of @p code, comments and literals blanked, nested ones
    included."""
    return [body for match in re.finditer(r"\[", code) if isIntroducer(code, match.start())
            and (body := lambdaBody(code, match.start())) is not None]


def lambdaContractFindings(root):
    """Every ISOLINE_PRECONDITION or ISOLINE_INVARIANT inside a lambda's body, as
    `<path>:<line>: contract-in-lambda: <message>`."""
    result = []
    paths = sorted({path for glob in LAMBDA_GLOBS for path in root.glob(glob) if path.is_file()})
    for path in paths:
        relative = path.relative_to(root).as_posix()
        code = codeOnly(path.read_text(encoding="utf-8"))
        if LAMBDA_CHECK.search(code) is None:
            continue
        bodies = lambdaBodies(code)
        for match in LAMBDA_CHECK.finditer(code):
            if any(start < match.start() < end for start, end in bodies):
                line = code.count("\n", 0, match.start()) + 1
                result.append(f"{relative}:{line}: contract-in-lambda: {LAMBDA_MESSAGE}")
    return result


@dataclasses.dataclass(frozen=True)
class Row:
    """One throwing-site row: a function of a source file that keeps @p count Require()s, and why."""

    line: int  # Its line in the rows file.
    file: str  # The source file, relative to src/isoline/.
    function: str  # The function, qualified by its class where it has one.
    count: int
    reason: str


def readRows(root):
    """The throwing-site rows, and a finding for every line that is no row."""
    rows = []
    problems = []
    for number, line in enumerate((root / ROWS).read_text(encoding="utf-8").splitlines(), 1):
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        fields = [field.strip() for field in line.split("|")]
        if len(fields) != 4 or not fields[0] or not fields[1] or not re.fullmatch(r"[1-9][0-9]*", fields[2]):
            problems.append(f"{ROWS}:{number}: not a row: file | function | count (a positive number) | reason")
            continue
        if fields[3] not in REASONS:
            known = ", ".join(f'"{reason}"' for reason in REASONS)
            problems.append(f'{ROWS}:{number}: unknown reason "{fields[3]}": one of {known}')
            continue
        rows.append(Row(number, fields[0], fields[1], int(fields[2]), fields[3]))
    return rows, problems


# What follows a function's parameter list where it is defined, and never where it is called: a
# qualifier (a ref-qualifier only before the body or another qualifier), a trailing return type, or the
# body; a constructor's member initializers too, for a constructor alone, as a `:` follows a call in a
# conditional expression.
DEFINITION_TAIL = re.compile(r"\s*(?:const\b|volatile\b|noexcept\b|override\b|final\b|requires\b|->|\{|try\b"
                             r"|&&?\s*(?:\{|noexcept\b|override\b|final\b|requires\b|->))")
CONSTRUCTOR_TAIL = re.compile(r"\s*:(?!:)")


def closingParenthesis(code, opening):
    """The index of the `)` that closes the `(` at @p opening of @p code, or -1."""
    depth = 0
    for index in range(opening, len(code)):
        if code[index] == "(":
            depth += 1
        elif code[index] == ")":
            depth -= 1
            if depth == 0:
                return index
    return -1


def spells(code, function):
    """Whether @p code, comments and literals blanked, defines @p function: its last name, as a whole
    identifier not reached through `.` or `->`, before a parameter list (template arguments between
    allowed) that a definition's tail follows, and every class it is qualified by named in the file."""
    *classes, name = function.split("::")
    if not all(re.search(rf"\b{re.escape(owner)}\b", code) for owner in classes):
        return False
    for match in re.finditer(rf"(?<![\w.>]){re.escape(name)}\s*(?:<[^;{{}}()]*>\s*)?\(", code):
        closing = closingParenthesis(code, match.end() - 1)
        if closing == -1:
            continue
        if DEFINITION_TAIL.match(code, closing + 1) or (classes and classes[-1] == name
                                                         and CONSTRUCTOR_TAIL.match(code, closing + 1)):
            return True
    return False


def rowFindings(root, rows):
    """Every finding of the throwing-site rows @p rows over the source files, and the number of checks
    they count."""
    problems = []
    byFile = {}
    for row in rows:
        byFile.setdefault(row.file, []).append(row)
    sources = root / SOURCES
    codes = {}
    for path in sorted(path for glob in ("*.cpp", "*.inc") for path in sources.rglob(glob)):
        relative = path.relative_to(sources).as_posix()
        if not any(pattern.search(relative) for pattern in NOT_COUNTED):
            codes[relative] = codeOnly(path.read_text(encoding="utf-8"))
    for row in rows:
        if row.file not in codes:
            problems.append(f"{ROWS}:{row.line}: stale row: {SOURCES}/{row.file} does not exist")
        elif not spells(codes[row.file], row.function):
            problems.append(f"{ROWS}:{row.line}: stale row: {SOURCES}/{row.file} has no function {row.function}")
    for relative, code in codes.items():
        sites = len(CHECK_CALL.findall(code))
        fileRows = byFile.get(relative, [])
        counted = sum(row.count for row in fileRows)
        named = ", ".join(f"{row.function}: {row.count}" for row in fileRows)
        if sites > counted:
            listed = f" ({named})" if named else ""
            problems.append(f"{SOURCES}/{relative}: {sites} Require/Guarantee, but its rows count {counted}{listed}: "
                            f"{ROW_MESSAGE}")
        elif sites < counted:
            problems.append(f"{SOURCES}/{relative}: its rows count {counted} Require/Guarantee ({named}), but it has "
                            f"{sites}: lower the row's count, or remove the row")
    return problems, sum(row.count for row in rows)


def installedRequires(root, installed):
    """The number of Require()/Guarantee()s the installed headers spell."""
    return sum(len(CHECK_CALL.findall(codeOnly((root / header).read_text(encoding="utf-8"))))
               for header in sorted(installed) if (root / header).is_file())


# A finding's place: `<path>:<line>: …`.
FINDING_PLACE = re.compile(r"^(?P<path>[^:\n]+):(?P<line>\d+): ")


def findingOrder(finding):
    """The key findings print in: their path, as `/`-separated text, then their line, then the rest; so
    that the order is the same on every operating system, whatever order its filesystem walks a tree in or
    its paths compare in (Windows' are case-insensitive)."""
    place = FINDING_PLACE.match(finding)
    if place is None:
        return (finding, 0, finding)
    return (place.group("path").replace("\\", "/"), int(place.group("line")), finding)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--root", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parent.parent,
                        help="the repository (default: this script's)")
    arguments = parser.parse_args(argv)
    root = arguments.root
    if not (root / ROWS).is_file():
        print(f"contract-spelling: {ROWS} is missing", file=sys.stderr)
        return 2
    installed = installedHeaders(root)
    rows, problems = readRows(root)
    counted = 0
    if not problems:
        rowProblems, counted = rowFindings(root, rows)
        problems += rowProblems
    problems = sorted(problems + ruleFindings(root, RULES, installed) + inlineContractFindings(root)
                      + lambdaContractFindings(root),
                      key=findingOrder)
    for problem in problems:
        print(problem)
    if problems:
        print(f"contract-spelling: {len(problems)} finding(s)")
        return 1
    print(f"contract-spelling: {counted} Require/Guarantee in {len(rows)} row(s) of {ROWS}; installed headers keep "
          f"{installedRequires(root, installed)} Require/Guarantee")
    return 0


if __name__ == "__main__":
    sys.exit(main())
