// SPDX-License-Identifier: Apache-2.0
// x86-64's bulk memory rows (memory.copy and memory.fill, shared and not) as their C++ emitters (copyMemory(),
// fillMemory()) selected them before they became steps (#541's L7), written by
// X86_64Steps.captureOldBulkMemoryEmissions at 30df33bba, since removed: each text case of bulkMemoryTextCases(), its name, then textOf() of
// its selected function.
// clang-format off
    { "copy one page",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  copy-memory #0 #0 k0.0 #0 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "copy",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  copy-memory #0 #0 k0.0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "copy unguarded",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  copy-memory #0 #0 #0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "copy windows",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  copy-memory #0 #0 k0.0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "copy constant count",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RI v6:def #16
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v2:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov64RR v9:def v6:use
  copy-memory #0 #0 k0.0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return #0 #0 #0 #0 #0
constants: 0x0
register constants: 0x10
)text" },
    { "copy across",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  copy-memory #1 #0 k0.0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "copy no span",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  copy-memory #1 #1 k0.0 #0 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "shared copy",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  shared-copy-memory #0 #0 k0.0 #65536 v7:use v8:use v9:use ? v10:def v11:def
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "shared copy unguarded",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  shared-copy-memory #0 #0 #0 #65536 v7:use v8:use v9:use ? v10:def v11:def
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "shared copy windows",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  shared-copy-memory #0 #0 k0.0 #65536 v7:use v8:use v9:use ? v10:def v11:def
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "shared copy across",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  shared-copy-memory #0 #1 k0.0 #65536 v7:use v8:use v9:use ? v10:def v11:def
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "fill",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  fill-memory #0 k0.0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "fill unguarded",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  fill-memory #0 #0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "fill windows",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  fill-memory #0 k0.0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "fill constant value",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v3+-*1+8 x0 f0 m0 c-]
  Mov32RI v6:def #7
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v2:use
  Mov32RR v7:def v0:use
  Mov64RR v8:def v6:use
  Mov32RR v9:def v1:use
  fill-memory #0 k0.0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return #0 #0 #0 #0 #0
constants: 0x0
register constants: 0x7
)text" },
    { "fill no span",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  fill-memory #1 k0.0 #0 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "shared fill",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  shared-fill-memory #0 k0.0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "shared fill unguarded",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov32RR v7:def v0:use
  Mov32RR v8:def v1:use
  Mov32RR v9:def v2:use
  shared-fill-memory #0 #0 #65536 v7:use v8:use v9:use ?
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
// clang-format on
