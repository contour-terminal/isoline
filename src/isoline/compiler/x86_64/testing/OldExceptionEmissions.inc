// SPDX-License-Identifier: Apache-2.0
// x86-64's exception and stub-call selections (#541's L6) as their C++ selected them before they became steps,
// printed by X86_64Steps.captureOldExceptionEmissions at 5809031f3, since removed.
// Since #576 the interrupt is read at offset 7, its step word's last byte (runtime::Interrupter).
    { "throw none",
      R"text(B0:
  entry #1 #1 #1
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v1:def #0
  Mov64RR v2:def p0.15:use
  Mov64RR v3:def p0.14:use
  call-stub #21 v2:use v3:use v1:use #0 #0 #0 ? v4:def v5:def
  throw-exit v4:use
constants:
register constants: 0x0
)text" },
    { "throw one",
      R"text(B0:
  entry #1 #1 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v2+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v2+-*1+0 x0 f0 m0 c-] v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #21 v4:use v5:use v3:use #0 #0 #0 ? v6:def v7:def
  throw-exit v6:use
constants:
register constants: 0x0
)text" },
    { "throw every type",
      R"text(B0:
  entry #1 #1 #15
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Mov64RR v5:def p0.2:use
  Mov64RR v6:def p0.1:use
  Mov64RR v7:def v5:use
  Jmp L1
B1:
  Mov64RM v8:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v9+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v9+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v9+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v9+-*1+16 x0 f0 m0 c-] v1:use
  Mov64MI32 [v9+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+40 x0 f0 m0 c-] #0
  MovssMR [v9+-*1+32 x0 f0 m0 c-] v2:use
  Mov64MI32 [v9+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+56 x0 f0 m0 c-] #0
  MovsdMR [v9+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v9+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+72 x0 f0 m0 c-] #0
  MovdquMR [v9+-*1+64 x0 f0 m0 c-] v4:use
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+80 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+88 x0 f0 m0 c-] v11:use
  Movzx32R16 v12:def v6:use
  Mov64MR [v9+-*1+96 x0 f0 m0 c-] v12:use
  Mov64RR v13:def v6:use
  Shr64RI8 v13:usedef #32
  Mov64MR [v9+-*1+104 x0 f0 m0 c-] v13:use
  Mov32RI v14:def #0
  Mov64RR v15:def p0.15:use
  Mov64RR v16:def p0.14:use
  call-stub #21 v15:use v16:use v14:use #0 #0 #0 ? v17:def v18:def
  throw-exit v17:use
constants:
register constants: 0x0
)text" },
    { "throw every type windows",
      R"text(B0:
  entry #1 #1 #15
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Mov64RR v5:def p0.2:use
  Mov64RR v6:def p0.1:use
  Mov64RR v7:def v5:use
  Jmp L1
B1:
  Mov64RM v8:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v9+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v9+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v9+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v9+-*1+16 x0 f0 m0 c-] v1:use
  Mov64MI32 [v9+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+40 x0 f0 m0 c-] #0
  MovssMR [v9+-*1+32 x0 f0 m0 c-] v2:use
  Mov64MI32 [v9+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+56 x0 f0 m0 c-] #0
  MovsdMR [v9+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v9+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v9+-*1+72 x0 f0 m0 c-] #0
  MovdquMR [v9+-*1+64 x0 f0 m0 c-] v4:use
  Movzx32R16 v10:def v7:use
  Mov64MR [v9+-*1+80 x0 f0 m0 c-] v10:use
  Mov64RR v11:def v7:use
  Shr64RI8 v11:usedef #32
  Mov64MR [v9+-*1+88 x0 f0 m0 c-] v11:use
  Movzx32R16 v12:def v6:use
  Mov64MR [v9+-*1+96 x0 f0 m0 c-] v12:use
  Mov64RR v13:def v6:use
  Shr64RI8 v13:usedef #32
  Mov64MR [v9+-*1+104 x0 f0 m0 c-] v13:use
  Mov32RI v14:def #0
  Mov64RR v15:def p0.15:use
  Mov64RR v16:def p0.14:use
  Lea64RM v17:def [p0.4+-*1+32 x0 f0 m0 c-]
  call-stub #21 v17:use v15:use v16:use v14:use ? #0
  Mov64RM v18:def [p0.4+-*1+32 x0 f0 m0 c-]
  Mov64RM v19:def [p0.4+-*1+40 x0 f0 m0 c-]
  throw-exit v18:use
constants:
register constants: 0x0
)text" },
    { "throw many",
      R"text(B0:
  entry #1 #1 #12
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v2+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+8 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+16 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+40 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+32 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+56 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+48 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+72 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+64 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+80 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+88 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+80 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+96 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+104 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+96 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+112 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+120 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+112 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+128 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+136 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+128 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+144 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+152 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+144 x0 f0 m0 c-] v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #21 v4:use v5:use v3:use #0 #0 #0 ? v6:def v7:def
  throw-exit v6:use
constants:
register constants: 0x0
)text" },
    { "throw many windows",
      R"text(B0:
  entry #1 #1 #12
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v2+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+8 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+24 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+16 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+32 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+40 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+32 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+56 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+48 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+72 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+64 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+80 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+88 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+80 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+96 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+104 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+96 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+112 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+120 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+112 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+128 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+136 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+128 x0 f0 m0 c-] v0:use
  Mov64MI32 [v2+-*1+144 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+152 x0 f0 m0 c-] #0
  Mov64MR [v2+-*1+144 x0 f0 m0 c-] v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  Lea64RM v6:def [p0.4+-*1+32 x0 f0 m0 c-]
  call-stub #21 v6:use v4:use v5:use v3:use ? #0
  Mov64RM v7:def [p0.4+-*1+32 x0 f0 m0 c-]
  Mov64RM v8:def [p0.4+-*1+40 x0 f0 m0 c-]
  throw-exit v7:use
constants:
register constants: 0x0
)text" },
    { "throw ref",
      R"text(B0:
  entry #1 #1 #3
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def v0:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def p0.15:use
  Mov64RR v4:def p0.14:use
  call-stub #22 v3:use v4:use v1:use #0 #0 #0 ? v5:def v6:def
  throw-exit v5:use
constants:
register constants:
)text" },
    { "throw ref windows",
      R"text(B0:
  entry #1 #1 #3
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def v0:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RR v3:def p0.15:use
  Mov64RR v4:def p0.14:use
  Lea64RM v5:def [p0.4+-*1+32 x0 f0 m0 c-]
  call-stub #22 v5:use v3:use v4:use v1:use ? #0
  Mov64RM v6:def [p0.4+-*1+32 x0 f0 m0 c-]
  Mov64RM v7:def [p0.4+-*1+40 x0 f0 m0 c-]
  throw-exit v6:use
constants:
register constants:
)text" },
    { "caught",
      R"text(B0:
  entry #1 #1 #9
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? #0 #0 #0 #0
  Jmp L2
B2:
  Mov64RR v17:def v1:use
  Sub64RI8 v17:usedef #1
  Cmovcc64RR #2 v17:usedef v1:use
  Jmp L5
B3:
  Mov64RM v3:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov32RM v2:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64RM v4:def [v5+-*1+16 x0 f0 m0 c-]
  Mov64RM v7:def [p0.15+-*1+80 x0 f0 m0 c-]
  MovssRM v6:def [v7+-*1+32 x0 f0 m0 c-]
  Mov64RM v9:def [p0.15+-*1+80 x0 f0 m0 c-]
  MovsdRM v8:def [v9+-*1+48 x0 f0 m0 c-]
  Mov64RM v11:def [p0.15+-*1+80 x0 f0 m0 c-]
  MovdquRM v10:def [v11+-*1+64 x0 f0 m0 c-]
  Mov64RM v13:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32M16 v12:def [v13+-*1+80 x0 f0 m0 c-]
  Mov32RM v14:def [v13+-*1+88 x0 f0 m0 c-]
  Shl64RI8 v14:usedef #32
  Or64RR v12:usedef v14:use
  Mov64RM v16:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L4
B4:
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #9
  MovupsMR [v0+-*1+0 x0 f0 m0 c-] v10:use
  Mov64MR [v0+-*1+16 x0 f0 m0 c-] v12:use
  return v2:use v4:use v6:use v8:use #0
B5:
  trap #0
constants:
register constants:
)text" },
    { "caught windows",
      R"text(B0:
  entry #1 #1 #9
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? #0 #0 #0 #0
  Jmp L2
B2:
  Mov64RR v17:def v1:use
  Sub64RI8 v17:usedef #1
  Cmovcc64RR #2 v17:usedef v1:use
  Jmp L5
B3:
  Mov64RM v3:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov32RM v2:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RM v5:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64RM v4:def [v5+-*1+16 x0 f0 m0 c-]
  Mov64RM v7:def [p0.15+-*1+80 x0 f0 m0 c-]
  MovssRM v6:def [v7+-*1+32 x0 f0 m0 c-]
  Mov64RM v9:def [p0.15+-*1+80 x0 f0 m0 c-]
  MovsdRM v8:def [v9+-*1+48 x0 f0 m0 c-]
  Mov64RM v11:def [p0.15+-*1+80 x0 f0 m0 c-]
  MovdquRM v10:def [v11+-*1+64 x0 f0 m0 c-]
  Mov64RM v13:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32M16 v12:def [v13+-*1+80 x0 f0 m0 c-]
  Mov32RM v14:def [v13+-*1+88 x0 f0 m0 c-]
  Shl64RI8 v14:usedef #32
  Or64RR v12:usedef v14:use
  Mov64RM v16:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L4
B4:
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #9
  MovupsMR [v0+-*1+0 x0 f0 m0 c-] v10:use
  Mov64MR [v0+-*1+16 x0 f0 m0 c-] v12:use
  return v2:use v4:use v6:use v8:use #0
B5:
  trap #0
constants:
register constants:
)text" },
    { "caught ref",
      R"text(B0:
  entry #1 #1 #6
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? #0 #0 #0 #0
  Jmp L2
B2:
  Mov64RR v10:def v0:use
  Sub64RI8 v10:usedef #1
  Cmovcc64RR #2 v10:usedef v0:use
  Jmp L5
B3:
  Mov64RM v2:def [p0.15+-*1+80 x0 f0 m0 c-]
  MovsdRM v1:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov32RM v3:def [v4+-*1+16 x0 f0 m0 c-]
  Mov64RM v6:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32M16 v5:def [v6+-*1+32 x0 f0 m0 c-]
  Mov32RM v7:def [v6+-*1+40 x0 f0 m0 c-]
  Shl64RI8 v7:usedef #32
  Or64RR v5:usedef v7:use
  Mov64RM v9:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L4
B4:
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v3:use v5:use v1:use #0 #0
B5:
  trap #0
constants:
register constants:
)text" },
    { "caught all ref",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? #0 #0 #0 #0
  Jmp L2
B2:
  Mov64RM v16:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L7
B3:
  Mov64RM v14:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64RM v13:def [v14+-*1+0 x0 f0 m0 c-]
  Mov64RM v15:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L6
B4:
  Mov64RM v4:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32M16 v3:def [v4+-*1+0 x0 f0 m0 c-]
  Mov32RM v5:def [v4+-*1+8 x0 f0 m0 c-]
  Shl64RI8 v5:usedef #32
  Or64RR v3:usedef v5:use
  Mov64RM v7:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L5
B5:
  Mov64RR v8:def p0.15:use
  Mov64RR v9:def p0.14:use
  call-stub #22 v8:use v9:use v3:use #0 #0 #0 ? v10:def v11:def
  throw-exit v10:use
B6:
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v13:use #0 #0 #0 #0
B7:
  Mov32RI v17:def #0
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v17:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "throw caught here",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov64MI32 [v2+-*1+0 x0 f0 m0 c-] #0
  Mov64MI32 [v2+-*1+8 x0 f0 m0 c-] #0
  Mov32MR [v2+-*1+0 x0 f0 m0 c-] v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #21 v4:use v5:use v3:use #0 #0 #0 ? v6:def v7:def
  throw-exit v6:use
B2:
  Mov64RM v10:def [p0.15+-*1+80 x0 f0 m0 c-]
  Mov32RM v9:def [v10+-*1+0 x0 f0 m0 c-]
  Mov64RM v11:def [p0.15+-*1+8 x0 f0 m0 c-]
  Jmp L3
B3:
  Lea32RM v12:def [v9+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v12:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "stub swizzle",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  PshufdRRI v4:def v0:use #238
  MovqRX v5:def v4:use
  MovqRX v6:def v1:use
  PshufdRRI v7:def v1:use #238
  MovqRX v8:def v7:use
  Mov64RR v9:def p0.15:use
  Mov64RR v10:def p0.14:use
  call-stub #24 v9:use v10:use v3:use v5:use v6:use #0 ? v11:def v12:def
  Test64RR v11:use v11:use
  trap-if-pending #5
  Mov64RR v13:def p0.15:use
  Mov64RR v14:def p0.14:use
  call-stub #24 v13:use v14:use v3:use v5:use v8:use #0 ? v15:def v16:def
  Test64RR v15:use v15:use
  trap-if-pending #5
  MovqXR v17:def v12:use
  MovqXR v18:def v16:use
  MovapsRR v19:def v17:use
  PunpcklqdqRR v19:usedef v18:use
  return #0 #0 v19:use #0 #0
constants:
register constants:
)text" },
    { "stub swizzle windows",
      R"text(B0:
  entry #1 #2 #5
  MovapsRR v0:def p1.0:use
  MovapsRR v1:def p1.1:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v3:def v0:use
  PshufdRRI v4:def v0:use #238
  MovqRX v5:def v4:use
  MovqRX v6:def v1:use
  PshufdRRI v7:def v1:use #238
  MovqRX v8:def v7:use
  Mov64RR v9:def p0.15:use
  Mov64RR v10:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v5:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v6:use
  Lea64RM v11:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #24 v11:use v9:use v10:use v3:use ? #0
  Mov64RM v12:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v13:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v12:use v12:use
  trap-if-pending #5
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v5:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v8:use
  Lea64RM v16:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #24 v16:use v14:use v15:use v3:use ? #0
  Mov64RM v17:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v18:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v17:use v17:use
  trap-if-pending #5
  MovqXR v19:def v13:use
  MovqXR v20:def v18:use
  MovapsRR v21:def v19:use
  PunpcklqdqRR v21:usedef v20:use
  return #0 #0 v21:use #0 #0
constants:
register constants:
)text" },
    { "stub ceil",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovdRX v2:def v0:use
  Mov32RI v3:def #0
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  call-stub #14 v4:use v5:use v3:use v2:use #0 #0 ? v6:def v7:def
  Test64RR v6:use v6:use
  trap-if-pending #5
  MovdXR v8:def v7:use
  return #0 #0 v8:use #0 #0
constants:
register constants: 0x0
)text" },
    { "stub floor windows",
      R"text(B0:
  entry #1 #2 #3
  MovapsRR v0:def p1.0:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovqRX v2:def v0:use
  Mov32RI v3:def #5
  Mov64RR v4:def p0.15:use
  Mov64RR v5:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v2:use
  Lea64RM v6:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #14 v6:use v4:use v5:use v3:use ? #0
  Mov64RM v7:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v8:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v7:use v7:use
  trap-if-pending #5
  MovqXR v9:def v8:use
  return #0 #0 v9:use #0 #0
constants:
register constants: 0x5
)text" },
    { "stub array copy windows",
      R"text(B0:
  entry #1 #1 #9
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v4:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov32RM v6:def [v4+-*1+8 x0 f0 m0 c-]
  Mov64RM v7:def [v4+-*1+16 x0 f0 m0 c-]
  Mov64RR v8:def v0:use
  Shr64RI8 v8:usedef #32
  Mov32RR v9:def v8:use
  Sub32RR v9:usedef v6:use
  Lea64RM v10:def [v9+-*1+16 x0 f0 m0 c-]
  Cmp64RR v10:use v7:use
  trap-if #7 #28
  Mov32RM v11:def [v5+v8*1+8 x0 f0 m0 c-]
  Mov64RR v12:def v1:use
  Shr64RI8 v12:usedef #32
  Mov32RR v13:def v12:use
  Sub32RR v13:usedef v6:use
  Lea64RM v14:def [v13+-*1+16 x0 f0 m0 c-]
  Cmp64RR v14:use v7:use
  trap-if #7 #28
  Mov32RM v15:def [v5+v12*1+8 x0 f0 m0 c-]
  Lea64RM v16:def [v9+v11*4+16 x0 f0 m0 c-]
  Cmp64RR v16:use v7:use
  trap-if #7 #28
  Lea64RM v17:def [v13+v15*4+16 x0 f0 m0 c-]
  Cmp64RR v17:use v7:use
  trap-if #7 #28
  Mov32RR v18:def v2:use
  Mov32RR v19:def v2:use
  Mov32RR v20:def v2:use
  Lea64RM v21:def [v18+v20*1+0 x0 f0 m0 c-]
  Cmp64RR v21:use v11:use
  Setcc8R #6 v22:def
  Movzx32R8 v23:def v22:use
  Lea64RM v24:def [v19+v20*1+0 x0 f0 m0 c-]
  Cmp64RR v24:use v15:use
  Setcc8R #6 v25:def
  Movzx32R8 v26:def v25:use
  Lea64RM v27:def [v20+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v27:use #16383
  Setcc8R #6 v28:def
  Movzx32R8 v29:def v28:use
  Mov64RM v30:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v30:use v30:use
  Setcc8R #5 v31:def
  Movzx32R8 v32:def v31:use
  Mov64RM v33:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v34:def [v33+-*1+7 x0 f0 m0 c-]
  Test32RR v34:use v34:use
  Setcc8R #4 v35:def
  Movzx32R8 v36:def v35:use
  And32RR v23:usedef v26:use
  And32RR v23:usedef v29:use
  And32RR v23:usedef v32:use
  And32RR v23:usedef v36:use
  Sub64RR v30:usedef v23:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v30:use
  Mov64RR v37:def v20:use
  Shl64RI8 v37:usedef #2
  Test32RR v23:use v23:use
  Cmovcc64RM #4 v37:usedef k0.0
  Lea64RM v38:def [v8+v18*4+16 x0 f0 m0 c-]
  Lea64RM v39:def [v12+v19*4+16 x0 f0 m0 c-]
  Mov64RR v40:def p0.15:use
  Mov64RR v41:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v39:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v37:use
  Lea64RM v42:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #29 v42:use v40:use v41:use v38:use ? #0
  Mov64RM v43:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v44:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v43:use v43:use
  trap-if-pending #5
  branch v23:use L3 L4
B2:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #9
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v45:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v46:def v0:use
  Mov64MR [v45+-*1+0 x0 f0 m0 c-] v46:use
  Mov64RR v47:def v0:use
  Shr64RI8 v47:usedef #32
  Mov64MR [v45+-*1+8 x0 f0 m0 c-] v47:use
  Mov64MI32 [v45+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v48:def v1:use
  Mov64MR [v45+-*1+32 x0 f0 m0 c-] v48:use
  Mov64RR v49:def v1:use
  Shr64RI8 v49:usedef #32
  Mov64MR [v45+-*1+40 x0 f0 m0 c-] v49:use
  Mov64MI32 [v45+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+48 x0 f0 m0 c-] v2:use
  Mov64MI32 [v45+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v45+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v45+-*1+64 x0 f0 m0 c-] v2:use
  Mov32RI v50:def #556
  Mov32RI v51:def #0
  Mov32RI v52:def #0
  Mov64RR v53:def p0.15:use
  Mov64RR v54:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v51:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v52:use
  Lea64RM v55:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #27 v55:use v53:use v54:use v50:use ? #0
  Mov64RM v56:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v57:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v56:use v56:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
