#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Holds every declaration of the public C++ surface to carrying a documentation comment (P16 Task 8).

The surface is the export lint's (walkSurface() of check-module-exports.py, D5 of the P16 plan): each public name of
the module, and each declaration a public using-declaration re-exports. Each needs a comment (Clang's FullComment)
on some declaration of its redeclaration chain: a forward declaration is satisfied by its commented definition, and
the other way round. So does each public or protected member of a class it defines, nested classes' members
included, and each enumerator of an enumeration it defines, as MEMBER_KINDS says. A member of a kind the table does
not know is a finding of its own: the check fails closed.

With --c-header, it holds the C API to the same rule instead (P16 Task 15): every function, type and enumerator the
header and the headers of its own directory declare (isoline.h's isoline_ names), and every field of a struct they
define, as C_DECLARATION_KINDS and C_MEMBER_KINDS say; what those headers include from elsewhere (wasm.h, the C
library) is upstream's to document, and not judged.

Usage: check-docs-coverage.py --manifest <isoline.surface.json> --clang <clang++> --work-directory <dir>
       check-docs-coverage.py --c-header <isoline.h> [--include-directory <dir>]... --clang <clang> --work-directory <dir>
Exit 0: every declaration is documented; 1: each finding is printed as
`undocumented <qualified name> (declared in <file>:<line>)`; 2: the walk failed.
"""

import argparse
import importlib.util
import json
import pathlib
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("checkModuleExports", HERE / "check-module-exports.py")
lint = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(lint)

## What a member of a documented class is to the check: NEEDS a comment, EXEMPT (and why), or a scope whose own
## members are judged (NESTED). A kind not listed is a finding.
NEEDS, EXEMPT, NESTED = "needs a comment", "exempt", "nested"
MEMBER_KINDS = {
    "FieldDecl": (NEEDS, "a data member"),
    "VarDecl": (NEEDS, "a static data member"),
    "CXXMethodDecl": (NEEDS, "a member function"),
    "CXXConstructorDecl": (NEEDS, "a constructor"),
    "CXXConversionDecl": (NEEDS, "a conversion function"),
    "CXXDestructorDecl": (EXEMPT, "a destructor says nothing a reader needs"),
    "FunctionTemplateDecl": (NEEDS, "a member function template"),
    "TypeAliasDecl": (NEEDS, "a member alias"),
    "TypedefDecl": (NEEDS, "a member typedef"),
    "TypeAliasTemplateDecl": (NEEDS, "a member alias template"),
    "UsingDecl": (EXEMPT, "a member using-declaration names what its base documents"),
    "FriendDecl": (NEEDS, "a hidden friend"),
    "CXXRecordDecl": (NESTED, "a nested class"),
    "ClassTemplateDecl": (NESTED, "a nested class template"),
    "EnumDecl": (NESTED, "a nested enumeration"),
    "EnumConstantDecl": (NEEDS, "an enumerator"),
    "AccessSpecDecl": (EXEMPT, "an access specifier declares nothing"),
    "StaticAssertDecl": (EXEMPT, "a static_assert declares nothing"),
    "IndirectFieldDecl": (EXEMPT, "an anonymous union's member, documented with the union"),
    "ClassTemplatePartialSpecializationDecl": (EXEMPT, "a specialization; the template is documented"),
    "ClassTemplateSpecializationDecl": (EXEMPT, "a specialization; the template is documented"),
    "VarTemplateDecl": (NEEDS, "a static data member template"),
    "VarTemplateSpecializationDecl": (EXEMPT, "a specialization; the template is documented"),
    "UsingEnumDecl": (EXEMPT, "names enumerators documented with their enumeration"),
    "UsingShadowDecl": (EXEMPT, "implicit beside a using-declaration"),
    "ConceptDecl": (NEEDS, "a concept"),
    "UsingDirectiveDecl": (EXEMPT, "declares nothing"),
}

## The declarations of which a name may have several entities, overloads, each to be documented.
FUNCTION_KINDS = ("FunctionDecl", "FunctionTemplateDecl")

## The access a class key starts its members with.
DEFAULT_ACCESS = {"class": "private", "struct": "public", "union": "public"}

## The accesses whose members are part of the surface.
DOCUMENTED_ACCESS = ("public", "protected")


def hasComment(node):
    """Whether @p node carries a documentation comment."""
    return any(child.get("kind") == "FullComment" for child in node.get("inner", []))


def commentOffsets(node):
    """Where the documentation comments of @p node begin, by byte offset."""
    return {child.get("loc", {}).get("offset") for child in node.get("inner", []) if child.get("kind") == "FullComment"}


def lineOf(file, offset, cache={}):  # noqa: B006 -- a cache of the files read, shared by every call
    """The line of the byte @p offset in @p file, or 0 where it cannot be read."""
    if file is None or offset is None:
        return 0
    if file not in cache:
        try:
            cache[file] = pathlib.Path(file).read_bytes()
        except OSError:
            cache[file] = b""
    return cache[file][:offset].count(b"\n") + 1


class CoverageVisitor(lint.SurfaceVisitor):
    """Collects, from the one walk, every declaration of the surface without a comment."""

    def __init__(self):
        # Public qualified name -> [(id, file, offset, kind)] of its declarations, in document order.
        self.public = {}
        # Declaration id -> whether it, or the declaration it templates, carries a comment.
        self.commented = {}
        # Class or enumeration id -> its undocumented members, (qualified name, file, offset).
        self.members = {}
        # (kind, qualified name, file) of the members of a kind MEMBER_KINDS does not know.
        self.unknown = []
        # (exported name, target id) of every re-export.
        self.reexports = []

    def onDeclaration(self, node, qualifiedName, header, isDefinition):
        if node.get("kind") == "UsingDecl":
            return
        file = header
        self.public.setdefault(qualifiedName, []).append(
            (node.get("id"), file, node.get("loc", {}).get("offset"), node.get("kind")))
        self.commented[node.get("id")] = hasComment(node) or hasComment(self._templated(node))
        self._judgeMembers(node, qualifiedName, file)

    def onInternalDeclaration(self, node, qualifiedName, file):
        self.commented[node.get("id")] = hasComment(node) or hasComment(self._templated(node))
        self._judgeMembers(node, qualifiedName, file)

    def onUsingTarget(self, usingNode, qualifiedName, target):
        if target is not None:
            self.reexports.append((qualifiedName, target.id))

    @staticmethod
    def _templated(node):
        """A template's templated declaration, where its comment may sit; else @p node."""
        if node.get("kind", "").endswith("TemplateDecl"):
            return next((inner for inner in node.get("inner", []) if inner.get("kind", "").endswith("Decl")
                         and inner.get("kind") not in lint.TEMPLATE_PARAMETER_KINDS), {})
        return node

    def _judgeMembers(self, node, qualifiedName, file):
        """Records the undocumented members of @p node, a class or an enumeration that defines them."""
        definition = self._templated(node)
        kind = definition.get("kind")
        if kind == "EnumDecl":
            access = "public"
        elif kind == "CXXRecordDecl" and definition.get("completeDefinition"):
            access = DEFAULT_ACCESS.get(definition.get("tagUsed"), "public")
        else:
            return
        found = self.members.setdefault(node.get("id"), [])
        self._walkMembers(definition, qualifiedName, file, access, found)

    def _walkMembers(self, scope, qualifiedName, file, access, found):
        # Clang hands an undocumented enumerator the comment of the documented one before it, at that one's place:
        # a comment counts for the first member that carries it only.
        seen = set()
        for member in scope.get("inner", []):
            kind = member.get("kind", "")
            if kind == "AccessSpecDecl":
                access = member.get("access", access)
                continue
            if not kind.endswith("Decl") or member.get("isImplicit"):
                continue
            if kind not in MEMBER_KINDS:
                self.unknown.append((kind, f"{qualifiedName}::{member.get('name', '(unnamed)')}", file))
                continue
            action = MEMBER_KINDS[kind][0]
            if action == EXEMPT or access not in DOCUMENTED_ACCESS:
                continue
            if member.get("explicitlyDefaulted") or member.get("explicitlyDeleted"):
                continue
            # An override is documented by the function it overrides, which Doxygen shows it with (INHERIT_DOCS).
            if any(inner.get("kind") in ("OverrideAttr", "FinalAttr") for inner in member.get("inner", [])):
                continue
            name = f"{qualifiedName}::{member.get('name') or self._friendName(member)}"
            comments = commentOffsets(member) | commentOffsets(self._templated(member))
            if kind == "FriendDecl":
                comments |= {offset for inner in member.get("inner", []) for offset in commentOffsets(inner)}
            commented = bool(comments - seen)
            seen |= comments
            if action == NEEDS and not commented:
                found.append((name, file, member.get("loc", {}).get("offset")))
            elif action == NESTED:
                if not commented and (member.get("name") or kind == "EnumDecl"):
                    found.append((name, file, member.get("loc", {}).get("offset")))
                nested = self._templated(member)
                if nested.get("completeDefinition") or nested.get("kind") == "EnumDecl":
                    nestedAccess = ("public" if nested.get("kind") == "EnumDecl"
                                    else DEFAULT_ACCESS.get(nested.get("tagUsed"), "public"))
                    self._walkMembers(nested, name, file, nestedAccess, found)

    @staticmethod
    def _friendName(member):
        inner = next((child for child in member.get("inner", []) if child.get("kind", "").endswith("Decl")), {})
        return inner.get("name", "(friend)")


def findings(visitor, index):
    """Every finding of a walk's @p visitor, with its @p index for redeclaration chains."""
    found, judged = [], set()

    def judgeChain(nodeId, name, file, offset):
        """A declaration's chain needs one comment; each of its definitions' members are judged."""
        chain = index.redeclarations(nodeId) or []
        first = chain[0].id if chain else nodeId
        if first in judged:
            return
        judged.add(first)
        ids = [record.id for record in chain] or [nodeId]
        if not any(visitor.commented.get(each, False) for each in ids):
            found.append((name, file, offset))
        for each in ids:
            found.extend(visitor.members.get(each, []))

    for qualifiedName, declarations in sorted(visitor.public.items()):
        # A function's overloads are as many entities, each with its own chain. Any other name is one entity, all
        # of whose declarations are one chain, though a friend declaration between them (no namespace's child,
        # so never in the index) may break the chain's previousDecl links.
        functions = [entry for entry in declarations if entry[3] in FUNCTION_KINDS]
        for nodeId, file, offset, _ in functions:
            judgeChain(nodeId, qualifiedName, file, offset)
        others = [entry for entry in declarations if entry[3] not in FUNCTION_KINDS]
        if others:
            ids = [nodeId for nodeId, _, _, _ in others]
            if not any(visitor.commented.get(nodeId, False) for nodeId in ids):
                found.append((qualifiedName, others[0][1], others[0][2]))
            for nodeId in ids:
                judged.add(nodeId)
                found.extend(visitor.members.get(nodeId, []))
    for _, targetId in visitor.reexports:
        record = index.get(targetId)
        if record is not None:
            first = index.first(targetId)
            judgeChain(targetId, record.qualifiedName, first.file, None)
    lines = sorted({f"undocumented {name} (declared in {file}:{lineOf(file, offset)})" for name, file, offset in found})
    lines += sorted({f"unknown member kind {kind}: {name} (declared in {file})" for kind, name, file in visitor.unknown})
    return lines


## What a declaration at file scope of the C API's headers is to the check (--c-header): NEEDS a comment, EXEMPT (and
## why), or NESTED, a definition whose members C_MEMBER_KINDS judges besides. A kind not listed is a finding.
C_DECLARATION_KINDS = {
    "FunctionDecl": (NEEDS, "a function"),
    "TypedefDecl": (NEEDS, "a type"),
    "VarDecl": (NEEDS, "a variable"),
    "RecordDecl": (NESTED, "a struct or union, whose fields are judged"),
    "EnumDecl": (NESTED, "an enumeration, whose enumerators are judged"),
    "StaticAssertDecl": (EXEMPT, "a _Static_assert declares nothing"),
    "EmptyDecl": (EXEMPT, "a lone semicolon declares nothing"),
}

## What a member of a struct or an enumeration of the C API is to the check.
C_MEMBER_KINDS = {
    "FieldDecl": (NEEDS, "a field"),
    "EnumConstantDecl": (NEEDS, "an enumerator"),
    "RecordDecl": (NESTED, "a nested struct or union"),
    "IndirectFieldDecl": (EXEMPT, "an anonymous member's field, judged as that member's"),
}

## The C standard the C API's headers are read with: the oldest a C program of it may be.
C_STANDARD = "c11"


def locationOf(node):
    """The part of @p node's `loc` that places it in a file: the expansion's, where it is in a macro expansion."""
    location = node.get("loc", {})
    return location.get("expansionLoc", location)


def dumpCHeader(header, includeDirectories, clang, workDirectory):
    """The JSON AST of a C translation unit that includes @p header, as Clang gives it."""
    umbrella = workDirectory / "c-header.umbrella.c"
    umbrella.write_text(f'#include "{header.resolve().as_posix()}"\n', encoding="utf-8")
    arguments = [clang, "-x", "c", f"-std={C_STANDARD}", "-fsyntax-only"]
    arguments += [f"-I{directory.resolve().as_posix()}" for directory in includeDirectories]
    arguments += ["-Xclang", "-ast-dump=json", str(umbrella)]
    try:
        completed = subprocess.run(arguments, capture_output=True, check=False)
    except OSError as error:
        raise lint.ToolError(f"cannot run Clang {clang}: {error.strerror}") from error
    if completed.returncode != 0:
        diagnostics = completed.stderr.decode("utf-8", "replace").splitlines()
        errors = [line for line in diagnostics if "error:" in line] or diagnostics
        raise lint.ToolError(f"Clang failed on {header} (exit {completed.returncode}): " + " | ".join(errors[:3]))
    try:
        return json.loads(completed.stdout)
    except ValueError as error:
        raise lint.ToolError(f"unreadable AST dump: {error}") from error


def cFindings(translationUnit, apiDirectory):
    """Every finding of the C translation unit @p translationUnit among the declarations of the headers in
    @p apiDirectory: a name none of whose declarations carries a comment (`typedef struct x x;` and the struct are one
    name), a member without one, a declaration of a kind the tables do not know."""
    apiDirectory = pathlib.Path(apiDirectory).resolve()
    names, found, unknown = {}, [], []
    currentFile = None
    for node in translationUnit.get("inner", []):
        file, _ = lint.fileOfLocation(node.get("loc", {}), currentFile)
        last = lint.lastFileIn(node)
        if last is not None:
            currentFile = last
        if file is None or node.get("isImplicit") or pathlib.Path(file).resolve().parent != apiDirectory:
            continue
        kind = node.get("kind")
        if kind not in C_DECLARATION_KINDS:
            unknown.append((kind, node.get("name", lint.UNNAMED), file))
            continue
        action = C_DECLARATION_KINDS[kind][0]
        if action == EXEMPT:
            continue
        offset = locationOf(node).get("offset")
        if node.get("name"):
            names.setdefault(node["name"], []).append((hasComment(node), file, offset))
        if action == NESTED:
            _walkCMembers(node, node.get("name", lint.UNNAMED), file, found, unknown)
    for name, declarations in sorted(names.items()):
        if not any(commented for commented, _, _ in declarations):
            _, file, offset = declarations[0]
            found.append((name, file, offset))
    lines = sorted({f"undocumented {name} (declared in {file}:{lineOf(file, offset)})" for name, file, offset in found})
    lines += sorted({f"unknown declaration kind {kind}: {name} (declared in {file})" for kind, name, file in unknown})
    return lines


def _walkCMembers(scope, scopeName, file, found, unknown):
    """Records the members of the C struct or enumeration @p scope without a comment."""
    # As for C++ (CoverageVisitor._walkMembers): a comment counts for the first member that carries it only.
    # The comment of `/** ... */ union { ... } of;` is the unnamed union's, which the field after it declares: it
    # counts for that field.
    seen, unnamedComments = set(), set()
    for member in scope.get("inner", []):
        kind = member.get("kind", "")
        if not kind.endswith("Decl") or member.get("isImplicit"):
            continue
        if kind not in C_MEMBER_KINDS:
            unknown.append((kind, f"{scopeName}::{member.get('name', lint.UNNAMED)}", file))
            continue
        action = C_MEMBER_KINDS[kind][0]
        if action == EXEMPT:
            continue
        comments = commentOffsets(member)
        if kind == "FieldDecl":
            comments |= unnamedComments
            unnamedComments = set()
        elif action == NESTED and not member.get("name"):
            unnamedComments = comments
            _walkCMembers(member, scopeName, file, found, unknown)
            continue
        commented = bool(comments - seen)
        seen |= comments
        name = f"{scopeName}::{member.get('name', lint.UNNAMED)}"
        if action == NEEDS and not commented:
            found.append((member.get("name", name) if kind == "EnumConstantDecl" else name, file,
                          locationOf(member).get("offset")))
        elif action == NESTED:
            _walkCMembers(member, name, file, found, unknown)


def main(arguments):
    """Walks the surface and prints what is undocumented."""
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--manifest", type=pathlib.Path)
    source.add_argument("--c-header", type=pathlib.Path)
    parser.add_argument("--include-directory", type=pathlib.Path, action="append", default=[])
    parser.add_argument("--clang", required=True)
    parser.add_argument("--work-directory", type=pathlib.Path, required=True)
    options = parser.parse_args(arguments)
    options.work_directory.mkdir(parents=True, exist_ok=True)
    try:
        if options.c_header:
            lines = cFindings(dumpCHeader(options.c_header, options.include_directory, options.clang,
                                          options.work_directory), options.c_header.resolve().parent)
        else:
            visitor = CoverageVisitor()
            _, index = lint.walkSurface(lint.readManifest(options.manifest), options.clang, options.work_directory,
                                        lint.DUMP_SIZE_LIMIT_BYTES, visitor)
            lines = findings(visitor, index)
    except lint.ToolError as error:
        print(f"check-docs-coverage: {error}", file=sys.stderr)
        return 2
    for line in lines:
        print(line, file=sys.stderr)
    return 1 if lines else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
