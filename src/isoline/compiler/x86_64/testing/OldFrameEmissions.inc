    { "enter at entry charged",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  Lea32RM v4:def [v2+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "enter at entry checked",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v2:def [v0+-*1+1 x0 f0 m0 c-]
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "enter at entry charged imm32",
      R"text(B0:
  entry #1 #1 #128
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  Lea32RM v4:def [v2+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI [p0.15+-*1+16 x0 f0 m0 c-] #128
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "enter charged",
      R"text(B0:
  entry #1 #0 #0
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Sub32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  trap-if #2 #11
  Sub64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  trap-if #2 #11
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  Lea32RM v4:def [v2+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "enter charged imm32",
      R"text(B0:
  entry #1 #0 #0
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Sub32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  trap-if #2 #11
  Sub64MI [p0.15+-*1+16 x0 f0 m0 c-] #128
  trap-if #2 #11
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  Lea32RM v4:def [v2+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI [p0.15+-*1+16 x0 f0 m0 c-] #128
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "enter charged register",
      R"text(B0:
  entry #1 #0 #0
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Sub32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  trap-if #2 #11
  Mov64RI v2:def #8589934592
  Sub64MR [p0.15+-*1+16 x0 f0 m0 c-] v2:use
  trap-if #2 #11
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v3:def #0 #0 #0
  Mov64RR v4:def v1:use
  Sub64RI8 v4:usedef #1
  Cmovcc64RR #2 v4:usedef v1:use
  Lea32RM v5:def [v3+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Mov64RI v6:def #8589934592
  Add64MR [p0.15+-*1+16 x0 f0 m0 c-] v6:use
  return v5:use #0 #0 #0 #0
constants:
register constants: 0x200000000 0x200000000
)text" },
    { "enter checked",
      R"text(B0:
  entry #1 #0 #0
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Sub32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  trap-if #2 #11
  Sub64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  trap-if #2 #11
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  Lea32RM v2:def [v0+-*1+1 x0 f0 m0 c-]
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "enter checked imm32",
      R"text(B0:
  entry #1 #0 #0
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Sub32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  trap-if #2 #11
  Sub64MI [p0.15+-*1+16 x0 f0 m0 c-] #128
  trap-if #2 #11
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI [p0.15+-*1+16 x0 f0 m0 c-] #128
  Lea32RM v2:def [v0+-*1+1 x0 f0 m0 c-]
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "enter checked register",
      R"text(B0:
  entry #1 #0 #0
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Sub32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  trap-if #2 #11
  Mov64RI v2:def #8589934592
  Sub64MR [p0.15+-*1+16 x0 f0 m0 c-] v2:use
  trap-if #2 #11
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Mov64RI v3:def #8589934592
  Add64MR [p0.15+-*1+16 x0 f0 m0 c-] v3:use
  Lea32RM v4:def [v0+-*1+1 x0 f0 m0 c-]
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x200000000 0x200000000
)text" },
    { "leave",
      R"text(B0:
  entry #1 #1 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  Lea32RM v4:def [v2+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #4
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "leave imm32",
      R"text(B0:
  entry #1 #1 #200
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  Lea32RM v4:def [v2+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI [p0.15+-*1+16 x0 f0 m0 c-] #200
  return v4:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "leave register",
      R"text(B0:
  entry #1 #1 #8589934592
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  call-direct #1 #0 #0 v0:use #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 #0 ? v2:def #0 #0 #0
  Mov64RR v3:def v1:use
  Sub64RI8 v3:usedef #1
  Cmovcc64RR #2 v3:usedef v1:use
  Lea32RM v4:def [v2+-*1+1 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Mov64RI v5:def #8589934592
  Add64MR [p0.15+-*1+16 x0 f0 m0 c-] v5:use
  return v4:use #0 #0 #0 #0
constants:
register constants: 0x200000000
)text" },
    { "return one",
      R"text(B0:
  entry #1 #2 #4
  Mov64RR v0:def p0.7:use
  Jmp L1
B1:
  Mov64RM v1:def [p0.15+-*1+8 x0 f0 m0 c-]
  Lea32RM v2:def [v0+-*1+1 x0 f0 m0 c-]
  return v2:use #0 #0 #0 #0
constants:
register constants:
)text" },
    { "return nothing",
      R"text(B0:
  entry #1 #2 #1
  Jmp L1
B1:
  Mov64RM v0:def [p0.15+-*1+8 x0 f0 m0 c-]
  return #0 #0 #0 #0 #0
constants:
register constants:
)text" },
    { "return registers",
      R"text(B0:
  entry #1 #2 #9
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  MovapsRR v3:def p1.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  return v0:use v1:use v2:use v3:use #0
constants:
register constants:
)text" },
    { "return area",
      R"text(B0:
  entry #1 #2 #15
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  Mov64RR v3:def p0.2:use
  MovapsRR v4:def p1.1:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v6:def k0.0
  Mov32RI v7:def #7
  Mov64MR [v0+-*1+0 x0 f0 m0 c-] v1:use
  Mov64MR [v0+-*1+8 x0 f0 m0 c-] v1:use
  MovupsMR [v0+-*1+16 x0 f0 m0 c-] v4:use
  MovsdMR [v0+-*1+32 x0 f0 m0 c-] v6:use
  MovupsMR [v0+-*1+48 x0 f0 m0 c-] v4:use
  Mov64MR [v0+-*1+64 x0 f0 m0 c-] v7:use
  return v1:use v3:use v2:use v2:use #0
constants: 0x3fc00000
register constants: 0x7
)text" },
    { "return area windows",
      R"text(B0:
  entry #1 #2 #15
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  MovapsRR v2:def p1.0:use
  Mov64RR v3:def p0.2:use
  MovapsRR v4:def p1.1:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  MovssRM v6:def k0.0
  Mov32RI v7:def #7
  Mov64MR [v0+-*1+0 x0 f0 m0 c-] v1:use
  Mov64MR [v0+-*1+8 x0 f0 m0 c-] v1:use
  MovupsMR [v0+-*1+16 x0 f0 m0 c-] v4:use
  MovsdMR [v0+-*1+32 x0 f0 m0 c-] v6:use
  MovupsMR [v0+-*1+48 x0 f0 m0 c-] v4:use
  Mov64MR [v0+-*1+64 x0 f0 m0 c-] v7:use
  return v1:use v3:use v2:use v2:use #0
constants: 0x3fc00000
register constants: 0x7
)text" },
