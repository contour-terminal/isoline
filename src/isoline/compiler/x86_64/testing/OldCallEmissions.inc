    { "call none",
      R"text(B0:
  entry #1 #1 #1
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? #0 #0 #0 #0
  Mov64RR v1:def v0:use
  Sub64RI8 v1:usedef #1
  Cmovcc64RR #2 v1:usedef v0:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #1
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "call one",
      R"text(B0:
  entry #1 #1 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #3
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "call seven",
      R"text(B0:
  entry #1 #1 #13
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use v1:use v0:use #0 #0 #0 v2:use v3:use v4:use v3:use #0 #0 #0 #0 ? #0 #0 v6:def #0
  Mov64RR v7:def v5:use
  Sub64RI8 v7:usedef #1
  Cmovcc64RR #2 v7:usedef v5:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #13
  return #0 #0 v6:use #0 #0
constants:
register constants:
)text" },
    { "call nine",
      R"text(B0:
  entry #1 #1 #12
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.4+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MR [p0.4+-*1+8 x0 f0 m0 c-] v1:use
  Mov64MR [p0.4+-*1+16 x0 f0 m0 c-] v0:use
  call-direct #1 #32 #0 v0:use v1:use v0:use v1:use v0:use v1:use #0 #0 #0 #0 #0 #0 #0 #0 ? v3:def #0 #0 #0
  Mov64RR v4:def v2:use
  Sub64RI8 v4:usedef #1
  Cmovcc64RR #2 v4:usedef v2:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #12
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "call twenty",
      R"text(B0:
  entry #1 #1 #27
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Mov64RR v5:def p0.2:use
  Mov64RR v6:def v5:use
  Jmp L1
B1:
  Mov64RM v7:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.4+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MR [p0.4+-*1+8 x0 f0 m0 c-] v1:use
  MovupsMR [p0.4+-*1+16 x0 f0 m0 c-] v4:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v6:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v0:use
  MovsdMR [p0.4+-*1+48 x0 f0 m0 c-] v3:use
  call-direct #1 #64 #0 v0:use v1:use v6:use v0:use v1:use v6:use v2:use v3:use v4:use v2:use v3:use v4:use v2:use v3:use ? v8:def #0 #0 #0
  Mov64RR v9:def v7:use
  Sub64RI8 v9:usedef #1
  Cmovcc64RR #2 v9:usedef v7:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #27
  return v8:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "call results",
      R"text(B0:
  entry #1 #1 #10
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea64RM v2:def [p0.4+-*1+0 x0 f0 m0 c-]
  call-direct #1 #0 #0 v2:use v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v3:def v5:def v4:def v6:def
  MovdquRM v7:def [p0.4+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [p0.4+-*1+16 x0 f0 m0 c-]
  MovsdRM v9:def [p0.4+-*1+24 x0 f0 m0 c-]
  Mov32RM v10:def [p0.4+-*1+32 x0 f0 m0 c-]
  Mov64RM v11:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #10
  return v3:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "call windows",
      R"text(B0:
  entry #1 #1 #27
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  MovapsRR v4:def p1.2:use
  Mov64RR v5:def p0.2:use
  Mov64RR v6:def v5:use
  Jmp L1
B1:
  Mov64RM v7:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64MR [p0.4+-*1+0 x0 f0 m0 c-] v0:use
  Mov64MR [p0.4+-*1+8 x0 f0 m0 c-] v1:use
  MovupsMR [p0.4+-*1+16 x0 f0 m0 c-] v4:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v6:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v0:use
  MovsdMR [p0.4+-*1+48 x0 f0 m0 c-] v3:use
  call-direct #1 #64 #0 v0:use v1:use v6:use v0:use v1:use v6:use v2:use v3:use v4:use v2:use v3:use v4:use v2:use v3:use ? v8:def #0 #0 #0
  Mov64RR v9:def v7:use
  Sub64RI8 v9:usedef #1
  Cmovcc64RR #2 v9:usedef v7:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #27
  return v8:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "import",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [p0.15+-*1+56 x0 f0 m0 c-]
  Lea64RM v7:def [-+v5*4+0 x0 f0 m0 c-]
  Lea64RM v8:def [v6+v7*8+0 x0 f0 m0 c-]
  Mov64RR v9:def p0.14:use
  call-dispatched v8:use v0:use v1:use #0 #0 #0 #0 v2:use #0 #0 #0 #0 #0 #0 #0 ? v10:def #0 #0 #0 #3 #0 #1 #3 #1
  restore-instance-context v9:use
  Mov64RM v11:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return v10:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "import many",
      R"text(B0:
  entry #1 #1 #15
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [p0.15+-*1+56 x0 f0 m0 c-]
  Lea64RM v8:def [-+v6*4+0 x0 f0 m0 c-]
  Lea64RM v9:def [v7+v8*8+0 x0 f0 m0 c-]
  Mov64RR v10:def p0.14:use
  call-dispatched v9:use v0:use v1:use v0:use v1:use v0:use v1:use v2:use v3:use v2:use v3:use #0 #0 #0 #0 ? #0 #0 v11:def #0 #10 #0 #1 #2 #3 #0 #1 #2 #3 #0 #1 #3
  restore-instance-context v10:use
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #15
  return #0 #0 v11:use #0 #0
constants:
register constants:
)text" },
    { "import windows",
      R"text(B0:
  entry #1 #1 #7
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v4:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v5:def [v4+-*1+0 x0 f0 m0 c-]
  Mov64RM v6:def [p0.15+-*1+56 x0 f0 m0 c-]
  Lea64RM v7:def [-+v5*4+0 x0 f0 m0 c-]
  Lea64RM v8:def [v6+v7*8+0 x0 f0 m0 c-]
  Mov64RR v9:def p0.14:use
  call-dispatched v8:use v0:use v1:use #0 #0 #0 #0 v2:use #0 #0 #0 #0 #0 #0 #0 ? v10:def #0 #0 #0 #3 #0 #1 #3 #1
  restore-instance-context v9:use
  Mov64RM v11:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return v10:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "import many windows",
      R"text(B0:
  entry #1 #1 #15
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v5:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Mov64RM v7:def [p0.15+-*1+56 x0 f0 m0 c-]
  Lea64RM v8:def [-+v6*4+0 x0 f0 m0 c-]
  Lea64RM v9:def [v7+v8*8+0 x0 f0 m0 c-]
  Mov64RR v10:def p0.14:use
  call-dispatched v9:use v0:use v1:use v0:use v1:use v0:use v1:use v2:use v3:use v2:use v3:use #0 #0 #0 #0 ? #0 #0 v11:def #0 #10 #0 #1 #2 #3 #0 #1 #2 #3 #0 #1 #3
  restore-instance-context v10:use
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #15
  return #0 #0 v11:use #0 #0
constants:
register constants:
)text" },
    { "indirect",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  MovapsRR v1:def p1.0:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+64 x0 f0 m0 c-]
  Mov32RR v4:def v0:use
  Mov64RM v5:def [v3+-*1+0 x0 f0 m0 c-]
  Mov64RR v6:def v4:use
  Shl64RI8 v6:usedef #4
  Lea64RM v7:def [v5+v6*1+0 x0 f0 m0 c-]
  Cmp64RM v4:use [v3+-*1+8 x0 f0 m0 c-]
  trap-if-subject #3 #6 v4:use
  Cmovcc64RM #3 v7:usedef k0.0
  Mov32RR v8:def v0:use
  Mov64RM v9:def [v7+-*1+8 x0 f0 m0 c-]
  Test64RR v9:use v9:use
  trap-if-subject #4 #7 v8:use
  Mov64RM v10:def [p0.14+-*1+32 x0 f0 m0 c-]
  Mov32RM v11:def [v10+-*1+0 x0 f0 m0 c-]
  Cmp32RM v11:use [v9+-*1+16 x0 f0 m0 c-]
  trap-if #5 #8
  Mov64RR v13:def p0.14:use
  call-dispatched v9:use v0:use #0 #0 #0 #0 #0 v1:use #0 #0 #0 #0 #0 #0 #0 ? v14:def #0 #0 #0 #2 #0 #3 #0
  restore-instance-context v13:use
  Mov64RM v15:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v14:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "reference",
      R"text(B0:
  entry #1 #1 #6
  Mov64RR v0:def p0.7:use
  MovapsRR v1:def p1.0:use
  Jmp L1
B1:
  Mov64RM v2:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v3:def [p0.14+-*1+40 x0 f0 m0 c-]
  Mov32RM v4:def [v3+-*1+0 x0 f0 m0 c-]
  Shl64RI8 v4:usedef #32
  Or64RI v4:usedef #1
  Mov64RM v5:def [p0.15+-*1+56 x0 f0 m0 c-]
  Test8RR v4:use v4:use
  trap-if #4 #9
  Mov64RR v6:def v4:use
  Shr64RI8 v6:usedef #32
  Lea64RM v7:def [-+v6*4+0 x0 f0 m0 c-]
  Lea64RM v8:def [v5+v7*8+0 x0 f0 m0 c-]
  Cmp32RM v6:use [p0.15+-*1+92 x0 f0 m0 c-]
  Cmovcc64RM #3 v8:usedef k0.0
  Mov64RR v9:def p0.14:use
  call-dispatched v8:use v0:use #0 #0 #0 #0 #0 v1:use #0 #0 #0 #0 #0 #0 #0 ? v10:def #0 #0 #0 #2 #0 #3 #0
  restore-instance-context v9:use
  Mov64RM v11:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #6
  return v10:use #0 #0 #0 #0
constants: 0x0
register constants:
)text" },
    { "stub grow",
      R"text(B0:
  entry #1 #1 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RI v5:def #0
  Mov32RR v6:def v0:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v1:use
  Mov64RR v7:def v5:use
  Mov64RR v8:def p0.15:use
  Mov64RR v9:def p0.14:use
  call-stub #1 v8:use v9:use v7:use v6:use #0 #0 ? v10:def v11:def
  Test64RR v10:use v10:use
  trap-if-pending #5
  Mov64RM v12:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v13:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v14:def [v13+-*1+0 x0 f0 m0 c-]
  Mov64RM v15:def [v13+-*1+8 x0 f0 m0 c-]
  Mov32RR v16:def v11:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #3
  return v16:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "stub grow windows",
      R"text(B0:
  entry #1 #1 #3
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v2:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v3:def [v2+-*1+0 x0 f0 m0 c-]
  Mov64RM v4:def [v2+-*1+8 x0 f0 m0 c-]
  Mov32RI v5:def #0
  Mov32RR v6:def v0:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v1:use
  Mov64RR v7:def v5:use
  Mov64RR v8:def p0.15:use
  Mov64RR v9:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v6:use
  Lea64RM v10:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #1 v10:use v8:use v9:use v7:use ? #0
  Mov64RM v11:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v12:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v11:use v11:use
  trap-if-pending #5
  Mov64RM v13:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v14:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v15:def [v14+-*1+0 x0 f0 m0 c-]
  Mov64RM v16:def [v14+-*1+8 x0 f0 m0 c-]
  Mov32RR v17:def v12:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #3
  return v17:use #0 #0 #0 #0
constants:
register constants: 0x0
)text" },
    { "stub table grow",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v2:def #768
  Mov32RI v3:def #0
  Mov32RR v4:def v0:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v1:use
  Mov64RR v5:def v3:use
  Mov64RR v6:def p0.15:use
  Mov64RR v7:def p0.14:use
  call-stub #6 v6:use v7:use v5:use v2:use v4:use #0 ? v8:def v9:def
  Test64RR v8:use v8:use
  trap-if-pending #5
  Mov64RM v10:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RR v11:def v9:use
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v11:use #0 #0 #0 #0
constants:
register constants: 0x300 0x0
)text" },
    { "stub init",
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
  Mov32RI v7:def #0
  Mov32RI v8:def #0
  Mov32RR v9:def v0:use
  Mov32RR v10:def v1:use
  Mov32RR v11:def v2:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v3:use
  Mov64RR v12:def v7:use
  Mov64RR v13:def v8:use
  Mov64RR v14:def p0.15:use
  Mov64RR v15:def p0.14:use
  Mov64MR [p0.4+-*1+0 x0 f0 m0 c-] v11:use
  call-stub #4 v14:use v15:use v12:use v13:use v9:use v10:use ? v16:def v17:def
  Test64RR v16:use v16:use
  trap-if-pending #5
  Mov64RM v18:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v19:def [p0.14+-*1+0 x0 f0 m0 c-]
  Mov64RM v20:def [v19+-*1+0 x0 f0 m0 c-]
  Mov64RM v21:def [v19+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #7
  return #0 #0 #0 #0 #0
constants:
register constants: 0x0 0x0
)text" },
