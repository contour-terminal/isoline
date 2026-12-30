// Since #576 the interrupt is read at offset 7, its step word's last byte (runtime::Interrupter).
    { "copy i8",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v11+v13*1+16 x0 f0 m0 c-]
  Cmp64RR v18:use v9:use
  trap-if #7 #28
  Lea64RM v19:def [v15+v17*1+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RR v20:def v2:use
  Mov32RR v21:def v3:use
  Mov32RR v22:def v4:use
  Lea64RM v23:def [v20+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v23:use v13:use
  Setcc8R #6 v24:def
  Movzx32R8 v25:def v24:use
  Lea64RM v26:def [v21+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v26:use v17:use
  Setcc8R #6 v27:def
  Movzx32R8 v28:def v27:use
  Lea64RM v29:def [v22+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v29:use #65535
  Setcc8R #6 v30:def
  Movzx32R8 v31:def v30:use
  Mov64RM v32:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v32:use v32:use
  Setcc8R #5 v33:def
  Movzx32R8 v34:def v33:use
  Mov64RM v35:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v36:def [v35+-*1+7 x0 f0 m0 c-]
  Test32RR v36:use v36:use
  Setcc8R #4 v37:def
  Movzx32R8 v38:def v37:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v31:use
  And32RR v25:usedef v34:use
  And32RR v25:usedef v38:use
  Sub64RR v32:usedef v25:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v32:use
  Mov64RR v39:def v22:use
  Test32RR v25:use v25:use
  Cmovcc64RM #4 v39:usedef k0.0
  Lea64RM v40:def [v10+v20*1+16 x0 f0 m0 c-]
  Lea64RM v41:def [v14+v21*1+16 x0 f0 m0 c-]
  Mov64RR v42:def p0.15:use
  Mov64RR v43:def p0.14:use
  call-stub #29 v42:use v43:use v40:use v41:use v39:use #0 ? v44:def v45:def
  Test64RR v44:use v44:use
  trap-if-pending #5
  branch v25:use L3 L4
B2:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v46:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v47:def v0:use
  Mov64MR [v46+-*1+0 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v0:use
  Shr64RI8 v48:usedef #32
  Mov64MR [v46+-*1+8 x0 f0 m0 c-] v48:use
  Mov64MI32 [v46+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v49:def v1:use
  Mov64MR [v46+-*1+32 x0 f0 m0 c-] v49:use
  Mov64RR v50:def v1:use
  Shr64RI8 v50:usedef #32
  Mov64MR [v46+-*1+40 x0 f0 m0 c-] v50:use
  Mov64MI32 [v46+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v46+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v51:def #556
  Mov32RI v52:def #0
  Mov32RI v53:def #0
  Mov64RR v54:def p0.15:use
  Mov64RR v55:def p0.14:use
  call-stub #27 v54:use v55:use v51:use v52:use v53:use #0 ? v56:def v57:def
  Test64RR v56:use v56:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
    { "copy i16",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v11+v13*2+16 x0 f0 m0 c-]
  Cmp64RR v18:use v9:use
  trap-if #7 #28
  Lea64RM v19:def [v15+v17*2+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RR v20:def v2:use
  Mov32RR v21:def v3:use
  Mov32RR v22:def v4:use
  Lea64RM v23:def [v20+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v23:use v13:use
  Setcc8R #6 v24:def
  Movzx32R8 v25:def v24:use
  Lea64RM v26:def [v21+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v26:use v17:use
  Setcc8R #6 v27:def
  Movzx32R8 v28:def v27:use
  Lea64RM v29:def [v22+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v29:use #32767
  Setcc8R #6 v30:def
  Movzx32R8 v31:def v30:use
  Mov64RM v32:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v32:use v32:use
  Setcc8R #5 v33:def
  Movzx32R8 v34:def v33:use
  Mov64RM v35:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v36:def [v35+-*1+7 x0 f0 m0 c-]
  Test32RR v36:use v36:use
  Setcc8R #4 v37:def
  Movzx32R8 v38:def v37:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v31:use
  And32RR v25:usedef v34:use
  And32RR v25:usedef v38:use
  Sub64RR v32:usedef v25:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v32:use
  Mov64RR v39:def v22:use
  Shl64RI8 v39:usedef #1
  Test32RR v25:use v25:use
  Cmovcc64RM #4 v39:usedef k0.0
  Lea64RM v40:def [v10+v20*2+16 x0 f0 m0 c-]
  Lea64RM v41:def [v14+v21*2+16 x0 f0 m0 c-]
  Mov64RR v42:def p0.15:use
  Mov64RR v43:def p0.14:use
  call-stub #29 v42:use v43:use v40:use v41:use v39:use #0 ? v44:def v45:def
  Test64RR v44:use v44:use
  trap-if-pending #5
  branch v25:use L3 L4
B2:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v46:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v47:def v0:use
  Mov64MR [v46+-*1+0 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v0:use
  Shr64RI8 v48:usedef #32
  Mov64MR [v46+-*1+8 x0 f0 m0 c-] v48:use
  Mov64MI32 [v46+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v49:def v1:use
  Mov64MR [v46+-*1+32 x0 f0 m0 c-] v49:use
  Mov64RR v50:def v1:use
  Shr64RI8 v50:usedef #32
  Mov64MR [v46+-*1+40 x0 f0 m0 c-] v50:use
  Mov64MI32 [v46+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v46+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v51:def #556
  Mov32RI v52:def #0
  Mov32RI v53:def #0
  Mov64RR v54:def p0.15:use
  Mov64RR v55:def p0.14:use
  call-stub #27 v54:use v55:use v51:use v52:use v53:use #0 ? v56:def v57:def
  Test64RR v56:use v56:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
    { "copy i32",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v11+v13*4+16 x0 f0 m0 c-]
  Cmp64RR v18:use v9:use
  trap-if #7 #28
  Lea64RM v19:def [v15+v17*4+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RR v20:def v2:use
  Mov32RR v21:def v3:use
  Mov32RR v22:def v4:use
  Lea64RM v23:def [v20+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v23:use v13:use
  Setcc8R #6 v24:def
  Movzx32R8 v25:def v24:use
  Lea64RM v26:def [v21+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v26:use v17:use
  Setcc8R #6 v27:def
  Movzx32R8 v28:def v27:use
  Lea64RM v29:def [v22+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v29:use #16383
  Setcc8R #6 v30:def
  Movzx32R8 v31:def v30:use
  Mov64RM v32:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v32:use v32:use
  Setcc8R #5 v33:def
  Movzx32R8 v34:def v33:use
  Mov64RM v35:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v36:def [v35+-*1+7 x0 f0 m0 c-]
  Test32RR v36:use v36:use
  Setcc8R #4 v37:def
  Movzx32R8 v38:def v37:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v31:use
  And32RR v25:usedef v34:use
  And32RR v25:usedef v38:use
  Sub64RR v32:usedef v25:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v32:use
  Mov64RR v39:def v22:use
  Shl64RI8 v39:usedef #2
  Test32RR v25:use v25:use
  Cmovcc64RM #4 v39:usedef k0.0
  Lea64RM v40:def [v10+v20*4+16 x0 f0 m0 c-]
  Lea64RM v41:def [v14+v21*4+16 x0 f0 m0 c-]
  Mov64RR v42:def p0.15:use
  Mov64RR v43:def p0.14:use
  call-stub #29 v42:use v43:use v40:use v41:use v39:use #0 ? v44:def v45:def
  Test64RR v44:use v44:use
  trap-if-pending #5
  branch v25:use L3 L4
B2:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v46:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v47:def v0:use
  Mov64MR [v46+-*1+0 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v0:use
  Shr64RI8 v48:usedef #32
  Mov64MR [v46+-*1+8 x0 f0 m0 c-] v48:use
  Mov64MI32 [v46+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v49:def v1:use
  Mov64MR [v46+-*1+32 x0 f0 m0 c-] v49:use
  Mov64RR v50:def v1:use
  Shr64RI8 v50:usedef #32
  Mov64MR [v46+-*1+40 x0 f0 m0 c-] v50:use
  Mov64MI32 [v46+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v46+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v51:def #556
  Mov32RI v52:def #0
  Mov32RI v53:def #0
  Mov64RR v54:def p0.15:use
  Mov64RR v55:def p0.14:use
  call-stub #27 v54:use v55:use v51:use v52:use v53:use #0 ? v56:def v57:def
  Test64RR v56:use v56:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
    { "copy i32 off",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v11+v13*4+16 x0 f0 m0 c-]
  Cmp64RR v18:use v9:use
  trap-if #7 #28
  Lea64RM v19:def [v15+v17*4+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RR v20:def v2:use
  Mov32RR v21:def v3:use
  Mov32RR v22:def v4:use
  Lea64RM v23:def [v20+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v23:use v13:use
  Setcc8R #6 v24:def
  Movzx32R8 v25:def v24:use
  Lea64RM v26:def [v21+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v26:use v17:use
  Setcc8R #6 v27:def
  Movzx32R8 v28:def v27:use
  Lea64RM v29:def [v22+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v29:use #16383
  Setcc8R #6 v30:def
  Movzx32R8 v31:def v30:use
  Mov64RM v32:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v32:use v32:use
  Setcc8R #5 v33:def
  Movzx32R8 v34:def v33:use
  Mov64RM v35:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v36:def [v35+-*1+7 x0 f0 m0 c-]
  Test32RR v36:use v36:use
  Setcc8R #4 v37:def
  Movzx32R8 v38:def v37:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v31:use
  And32RR v25:usedef v34:use
  And32RR v25:usedef v38:use
  Sub64RR v32:usedef v25:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v32:use
  Mov64RR v39:def v22:use
  Shl64RI8 v39:usedef #2
  Test32RR v25:use v25:use
  Cmovcc64RM #4 v39:usedef k0.0
  Lea64RM v40:def [v10+v20*4+16 x0 f0 m0 c-]
  Lea64RM v41:def [v14+v21*4+16 x0 f0 m0 c-]
  Mov64RR v42:def p0.15:use
  Mov64RR v43:def p0.14:use
  call-stub #29 v42:use v43:use v40:use v41:use v39:use #0 ? v44:def v45:def
  Test64RR v44:use v44:use
  trap-if-pending #5
  branch v25:use L3 L4
B2:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v46:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v47:def v0:use
  Mov64MR [v46+-*1+0 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v0:use
  Shr64RI8 v48:usedef #32
  Mov64MR [v46+-*1+8 x0 f0 m0 c-] v48:use
  Mov64MI32 [v46+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v49:def v1:use
  Mov64MR [v46+-*1+32 x0 f0 m0 c-] v49:use
  Mov64RR v50:def v1:use
  Shr64RI8 v50:usedef #32
  Mov64MR [v46+-*1+40 x0 f0 m0 c-] v50:use
  Mov64MI32 [v46+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v46+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v51:def #556
  Mov32RI v52:def #0
  Mov32RI v53:def #0
  Mov64RR v54:def p0.15:use
  Mov64RR v55:def p0.14:use
  call-stub #27 v54:use v55:use v51:use v52:use v53:use #0 ? v56:def v57:def
  Test64RR v56:use v56:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
    { "copy f64",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v11+v13*8+16 x0 f0 m0 c-]
  Cmp64RR v18:use v9:use
  trap-if #7 #28
  Lea64RM v19:def [v15+v17*8+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RR v20:def v2:use
  Mov32RR v21:def v3:use
  Mov32RR v22:def v4:use
  Lea64RM v23:def [v20+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v23:use v13:use
  Setcc8R #6 v24:def
  Movzx32R8 v25:def v24:use
  Lea64RM v26:def [v21+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v26:use v17:use
  Setcc8R #6 v27:def
  Movzx32R8 v28:def v27:use
  Lea64RM v29:def [v22+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v29:use #8191
  Setcc8R #6 v30:def
  Movzx32R8 v31:def v30:use
  Mov64RM v32:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v32:use v32:use
  Setcc8R #5 v33:def
  Movzx32R8 v34:def v33:use
  Mov64RM v35:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v36:def [v35+-*1+7 x0 f0 m0 c-]
  Test32RR v36:use v36:use
  Setcc8R #4 v37:def
  Movzx32R8 v38:def v37:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v31:use
  And32RR v25:usedef v34:use
  And32RR v25:usedef v38:use
  Sub64RR v32:usedef v25:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v32:use
  Mov64RR v39:def v22:use
  Shl64RI8 v39:usedef #3
  Test32RR v25:use v25:use
  Cmovcc64RM #4 v39:usedef k0.0
  Lea64RM v40:def [v10+v20*8+16 x0 f0 m0 c-]
  Lea64RM v41:def [v14+v21*8+16 x0 f0 m0 c-]
  Mov64RR v42:def p0.15:use
  Mov64RR v43:def p0.14:use
  call-stub #29 v42:use v43:use v40:use v41:use v39:use #0 ? v44:def v45:def
  Test64RR v44:use v44:use
  trap-if-pending #5
  branch v25:use L3 L4
B2:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v46:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v47:def v0:use
  Mov64MR [v46+-*1+0 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v0:use
  Shr64RI8 v48:usedef #32
  Mov64MR [v46+-*1+8 x0 f0 m0 c-] v48:use
  Mov64MI32 [v46+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v49:def v1:use
  Mov64MR [v46+-*1+32 x0 f0 m0 c-] v49:use
  Mov64RR v50:def v1:use
  Shr64RI8 v50:usedef #32
  Mov64MR [v46+-*1+40 x0 f0 m0 c-] v50:use
  Mov64MI32 [v46+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v46+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v51:def #556
  Mov32RI v52:def #0
  Mov32RI v53:def #0
  Mov64RR v54:def p0.15:use
  Mov64RR v55:def p0.14:use
  call-stub #27 v54:use v55:use v51:use v52:use v53:use #0 ? v56:def v57:def
  Test64RR v56:use v56:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
    { "copy v128",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Mov64RR v18:def v13:use
  Shl64RI8 v18:usedef #4
  Lea64RM v19:def [v11+v18*1+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov64RR v20:def v17:use
  Shl64RI8 v20:usedef #4
  Lea64RM v21:def [v15+v20*1+16 x0 f0 m0 c-]
  Cmp64RR v21:use v9:use
  trap-if #7 #28
  Mov32RR v22:def v2:use
  Mov32RR v23:def v3:use
  Mov32RR v24:def v4:use
  Lea64RM v25:def [v22+v24*1+0 x0 f0 m0 c-]
  Cmp64RR v25:use v13:use
  Setcc8R #6 v26:def
  Movzx32R8 v27:def v26:use
  Lea64RM v28:def [v23+v24*1+0 x0 f0 m0 c-]
  Cmp64RR v28:use v17:use
  Setcc8R #6 v29:def
  Movzx32R8 v30:def v29:use
  Lea64RM v31:def [v24+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v31:use #4095
  Setcc8R #6 v32:def
  Movzx32R8 v33:def v32:use
  Mov64RM v34:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v34:use v34:use
  Setcc8R #5 v35:def
  Movzx32R8 v36:def v35:use
  Mov64RM v37:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v38:def [v37+-*1+7 x0 f0 m0 c-]
  Test32RR v38:use v38:use
  Setcc8R #4 v39:def
  Movzx32R8 v40:def v39:use
  And32RR v27:usedef v30:use
  And32RR v27:usedef v33:use
  And32RR v27:usedef v36:use
  And32RR v27:usedef v40:use
  Sub64RR v34:usedef v27:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v34:use
  Mov64RR v41:def v24:use
  Shl64RI8 v41:usedef #4
  Test32RR v27:use v27:use
  Cmovcc64RM #4 v41:usedef k0.0
  Mov64RR v42:def v22:use
  Shl64RI8 v42:usedef #4
  Lea64RM v43:def [v10+v42*1+16 x0 f0 m0 c-]
  Mov64RR v44:def v23:use
  Shl64RI8 v44:usedef #4
  Lea64RM v45:def [v14+v44*1+16 x0 f0 m0 c-]
  Mov64RR v46:def p0.15:use
  Mov64RR v47:def p0.14:use
  call-stub #29 v46:use v47:use v43:use v45:use v41:use #0 ? v48:def v49:def
  Test64RR v48:use v48:use
  trap-if-pending #5
  branch v27:use L3 L4
B2:
  Mov64RM v62:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v50:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v51:def v0:use
  Mov64MR [v50+-*1+0 x0 f0 m0 c-] v51:use
  Mov64RR v52:def v0:use
  Shr64RI8 v52:usedef #32
  Mov64MR [v50+-*1+8 x0 f0 m0 c-] v52:use
  Mov64MI32 [v50+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v50+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v50+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v53:def v1:use
  Mov64MR [v50+-*1+32 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v1:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v50+-*1+40 x0 f0 m0 c-] v54:use
  Mov64MI32 [v50+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v50+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v50+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v50+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v50+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v50+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v55:def #556
  Mov32RI v56:def #0
  Mov32RI v57:def #0
  Mov64RR v58:def p0.15:use
  Mov64RR v59:def p0.14:use
  call-stub #27 v58:use v59:use v55:use v56:use v57:use #0 ? v60:def v61:def
  Test64RR v60:use v60:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
    { "copy both checked",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Mov32RR v18:def v2:use
  Cmp32RR v18:use v17:use
  trap-if #3 #23
  Cmovcc64RM #3 v18:usedef k0.0
  Lea64RM v19:def [v15+v18*8+24 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Lea64RM v20:def [v7+v18*8+0 x0 f0 m0 c-]
  Mov64RM v21:def [v20+v14*1+16 x0 f0 m0 c-]
  Lea64RM v22:def [v11+v13*8+16 x0 f0 m0 c-]
  Cmp64RR v22:use v9:use
  trap-if #7 #28
  Lea64RM v23:def [v15+v17*8+16 x0 f0 m0 c-]
  Cmp64RR v23:use v9:use
  trap-if #7 #28
  Mov32RR v24:def v2:use
  Mov32RR v25:def v3:use
  Mov32RR v26:def v4:use
  Lea64RM v27:def [v24+v26*1+0 x0 f0 m0 c-]
  Cmp64RR v27:use v13:use
  Setcc8R #6 v28:def
  Movzx32R8 v29:def v28:use
  Lea64RM v30:def [v25+v26*1+0 x0 f0 m0 c-]
  Cmp64RR v30:use v17:use
  Setcc8R #6 v31:def
  Movzx32R8 v32:def v31:use
  Lea64RM v33:def [v26+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v33:use #8191
  Setcc8R #6 v34:def
  Movzx32R8 v35:def v34:use
  Mov64RM v36:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v36:use v36:use
  Setcc8R #5 v37:def
  Movzx32R8 v38:def v37:use
  Mov64RM v39:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v40:def [v39+-*1+7 x0 f0 m0 c-]
  Test32RR v40:use v40:use
  Setcc8R #4 v41:def
  Movzx32R8 v42:def v41:use
  And32RR v29:usedef v32:use
  And32RR v29:usedef v35:use
  And32RR v29:usedef v38:use
  And32RR v29:usedef v42:use
  Sub64RR v36:usedef v29:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v36:use
  Mov64RR v43:def v26:use
  Shl64RI8 v43:usedef #3
  Test32RR v29:use v29:use
  Cmovcc64RM #4 v43:usedef k0.0
  Lea64RM v44:def [v10+v24*8+16 x0 f0 m0 c-]
  Lea64RM v45:def [v14+v25*8+16 x0 f0 m0 c-]
  Mov64RR v46:def p0.15:use
  Mov64RR v47:def p0.14:use
  call-stub #29 v46:use v47:use v44:use v45:use v43:use #0 ? v48:def v49:def
  Test64RR v48:use v48:use
  trap-if-pending #5
  branch v29:use L3 L4
B2:
  Mov64RM v62:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v63:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v64:def [v63+-*1+0 x0 f0 m0 c-]
  Mov32RM v65:def [v63+-*1+8 x0 f0 m0 c-]
  Mov64RM v66:def [v63+-*1+16 x0 f0 m0 c-]
  Mov64RR v67:def v1:use
  Shr64RI8 v67:usedef #32
  Mov32RR v68:def v67:use
  Sub32RR v68:usedef v65:use
  Lea64RM v69:def [v68+-*1+16 x0 f0 m0 c-]
  Cmp64RR v69:use v66:use
  trap-if #7 #28
  Mov32RM v70:def [v64+v67*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return v70:use #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v50:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v51:def v0:use
  Mov64MR [v50+-*1+0 x0 f0 m0 c-] v51:use
  Mov64RR v52:def v0:use
  Shr64RI8 v52:usedef #32
  Mov64MR [v50+-*1+8 x0 f0 m0 c-] v52:use
  Mov64MI32 [v50+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v50+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v50+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v53:def v1:use
  Mov64MR [v50+-*1+32 x0 f0 m0 c-] v53:use
  Mov64RR v54:def v1:use
  Shr64RI8 v54:usedef #32
  Mov64MR [v50+-*1+40 x0 f0 m0 c-] v54:use
  Mov64MI32 [v50+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v50+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v50+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v50+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v50+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v50+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v55:def #556
  Mov32RI v56:def #0
  Mov32RI v57:def #0
  Mov64RR v58:def p0.15:use
  Mov64RR v59:def p0.14:use
  call-stub #27 v58:use v59:use v55:use v56:use v57:use #0 ? v60:def v61:def
  Test64RR v60:use v60:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
    { "copy source checked",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v1:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RR v14:def v0:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v15+v17*2+16 x0 f0 m0 c-]
  Cmp64RR v18:use v9:use
  trap-if #7 #28
  Lea64RM v19:def [v11+v13*2+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RR v20:def v2:use
  Mov32RR v21:def v3:use
  Mov32RR v22:def v4:use
  Lea64RM v23:def [v20+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v23:use v17:use
  Setcc8R #6 v24:def
  Movzx32R8 v25:def v24:use
  Lea64RM v26:def [v21+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v26:use v13:use
  Setcc8R #6 v27:def
  Movzx32R8 v28:def v27:use
  Lea64RM v29:def [v22+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v29:use #32767
  Setcc8R #6 v30:def
  Movzx32R8 v31:def v30:use
  Mov64RM v32:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v32:use v32:use
  Setcc8R #5 v33:def
  Movzx32R8 v34:def v33:use
  Mov64RM v35:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v36:def [v35+-*1+7 x0 f0 m0 c-]
  Test32RR v36:use v36:use
  Setcc8R #4 v37:def
  Movzx32R8 v38:def v37:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v31:use
  And32RR v25:usedef v34:use
  And32RR v25:usedef v38:use
  Sub64RR v32:usedef v25:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v32:use
  Mov64RR v39:def v22:use
  Shl64RI8 v39:usedef #1
  Test32RR v25:use v25:use
  Cmovcc64RM #4 v39:usedef k0.0
  Lea64RM v40:def [v14+v20*2+16 x0 f0 m0 c-]
  Lea64RM v41:def [v10+v21*2+16 x0 f0 m0 c-]
  Mov64RR v42:def p0.15:use
  Mov64RR v43:def p0.14:use
  call-stub #29 v42:use v43:use v40:use v41:use v39:use #0 ? v44:def v45:def
  Test64RR v44:use v44:use
  trap-if-pending #5
  branch v25:use L3 L4
B2:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v46:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v47:def v0:use
  Mov64MR [v46+-*1+0 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v0:use
  Shr64RI8 v48:usedef #32
  Mov64MR [v46+-*1+8 x0 f0 m0 c-] v48:use
  Mov64MI32 [v46+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v49:def v1:use
  Mov64MR [v46+-*1+32 x0 f0 m0 c-] v49:use
  Mov64RR v50:def v1:use
  Shr64RI8 v50:usedef #32
  Mov64MR [v46+-*1+40 x0 f0 m0 c-] v50:use
  Mov64MI32 [v46+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v46+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v51:def #556
  Mov32RI v52:def #0
  Mov32RI v53:def #0
  Mov64RR v54:def p0.15:use
  Mov64RR v55:def p0.14:use
  call-stub #27 v54:use v55:use v51:use v52:use v53:use #0 ? v56:def v57:def
  Test64RR v56:use v56:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
    { "copy within one array",
      R"text(B0:
  entry #1 #1 #10
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Jmp L1
B1:
  Mov64RM v4:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Mov64RM v5:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v6:def [v5+-*1+0 x0 f0 m0 c-]
  Mov32RM v7:def [v5+-*1+8 x0 f0 m0 c-]
  Mov64RM v8:def [v5+-*1+16 x0 f0 m0 c-]
  Mov64RR v9:def v0:use
  Shr64RI8 v9:usedef #32
  Mov32RR v10:def v9:use
  Sub32RR v10:usedef v7:use
  Lea64RM v11:def [v10+-*1+16 x0 f0 m0 c-]
  Cmp64RR v11:use v8:use
  trap-if #7 #28
  Mov32RM v12:def [v6+v9*1+8 x0 f0 m0 c-]
  Lea64RM v13:def [v10+v12*4+16 x0 f0 m0 c-]
  Cmp64RR v13:use v8:use
  trap-if #7 #28
  Lea64RM v14:def [v10+v12*4+16 x0 f0 m0 c-]
  Cmp64RR v14:use v8:use
  trap-if #7 #28
  Mov32RR v15:def v1:use
  Mov32RR v16:def v2:use
  Mov32RR v17:def v3:use
  Lea64RM v18:def [v15+v17*1+0 x0 f0 m0 c-]
  Cmp64RR v18:use v12:use
  Setcc8R #6 v19:def
  Movzx32R8 v20:def v19:use
  Lea64RM v21:def [v16+v17*1+0 x0 f0 m0 c-]
  Cmp64RR v21:use v12:use
  Setcc8R #6 v22:def
  Movzx32R8 v23:def v22:use
  Lea64RM v24:def [v17+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v24:use #16383
  Setcc8R #6 v25:def
  Movzx32R8 v26:def v25:use
  Mov64RM v27:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v27:use v27:use
  Setcc8R #5 v28:def
  Movzx32R8 v29:def v28:use
  Mov64RM v30:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v31:def [v30+-*1+7 x0 f0 m0 c-]
  Test32RR v31:use v31:use
  Setcc8R #4 v32:def
  Movzx32R8 v33:def v32:use
  And32RR v20:usedef v23:use
  And32RR v20:usedef v26:use
  And32RR v20:usedef v29:use
  And32RR v20:usedef v33:use
  Sub64RR v27:usedef v20:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v27:use
  Mov64RR v34:def v17:use
  Shl64RI8 v34:usedef #2
  Test32RR v20:use v20:use
  Cmovcc64RM #4 v34:usedef k0.0
  Lea64RM v35:def [v9+v15*4+16 x0 f0 m0 c-]
  Lea64RM v36:def [v9+v16*4+16 x0 f0 m0 c-]
  Mov64RR v37:def p0.15:use
  Mov64RR v38:def p0.14:use
  call-stub #29 v37:use v38:use v35:use v36:use v34:use #0 ? v39:def v40:def
  Test64RR v39:use v39:use
  trap-if-pending #5
  branch v20:use L3 L4
B2:
  Mov64RM v53:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov64RM v54:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v55:def [v54+-*1+0 x0 f0 m0 c-]
  Mov32RM v56:def [v54+-*1+8 x0 f0 m0 c-]
  Mov64RM v57:def [v54+-*1+16 x0 f0 m0 c-]
  Mov64RR v58:def v0:use
  Shr64RI8 v58:usedef #32
  Mov32RR v59:def v58:use
  Sub32RR v59:usedef v56:use
  Lea64RM v60:def [v59+-*1+16 x0 f0 m0 c-]
  Cmp64RR v60:use v57:use
  trap-if #7 #28
  Mov32RM v61:def [v55+v58*1+8 x0 f0 m0 c-]
  Lea64RM v62:def [v59+v61*4+16 x0 f0 m0 c-]
  Cmp64RR v62:use v57:use
  trap-if #7 #28
  Lea64RM v63:def [v59+v61*4+16 x0 f0 m0 c-]
  Cmp64RR v63:use v57:use
  trap-if #7 #28
  Mov32RR v64:def v2:use
  Mov32RR v65:def v1:use
  Mov32RR v66:def v3:use
  Lea64RM v67:def [v64+v66*1+0 x0 f0 m0 c-]
  Cmp64RR v67:use v61:use
  Setcc8R #6 v68:def
  Movzx32R8 v69:def v68:use
  Lea64RM v70:def [v65+v66*1+0 x0 f0 m0 c-]
  Cmp64RR v70:use v61:use
  Setcc8R #6 v71:def
  Movzx32R8 v72:def v71:use
  Lea64RM v73:def [v66+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v73:use #16383
  Setcc8R #6 v74:def
  Movzx32R8 v75:def v74:use
  Mov64RM v76:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v76:use v76:use
  Setcc8R #5 v77:def
  Movzx32R8 v78:def v77:use
  Mov64RM v79:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v80:def [v79+-*1+7 x0 f0 m0 c-]
  Test32RR v80:use v80:use
  Setcc8R #4 v81:def
  Movzx32R8 v82:def v81:use
  And32RR v69:usedef v72:use
  And32RR v69:usedef v75:use
  And32RR v69:usedef v78:use
  And32RR v69:usedef v82:use
  Sub64RR v76:usedef v69:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v76:use
  Mov64RR v83:def v66:use
  Shl64RI8 v83:usedef #2
  Test32RR v69:use v69:use
  Cmovcc64RM #4 v83:usedef k0.0
  Lea64RM v84:def [v58+v64*4+16 x0 f0 m0 c-]
  Lea64RM v85:def [v58+v65*4+16 x0 f0 m0 c-]
  Mov64RR v86:def p0.15:use
  Mov64RR v87:def p0.14:use
  call-stub #29 v86:use v87:use v84:use v85:use v83:use #0 ? v88:def v89:def
  Test64RR v88:use v88:use
  trap-if-pending #5
  branch v69:use L6 L7
B3:
  Jmp L2
B4:
  Mov64RM v41:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v42:def v0:use
  Mov64MR [v41+-*1+0 x0 f0 m0 c-] v42:use
  Mov64RR v43:def v0:use
  Shr64RI8 v43:usedef #32
  Mov64MR [v41+-*1+8 x0 f0 m0 c-] v43:use
  Mov64MI32 [v41+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v41+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v41+-*1+16 x0 f0 m0 c-] v1:use
  Movzx32R16 v44:def v0:use
  Mov64MR [v41+-*1+32 x0 f0 m0 c-] v44:use
  Mov64RR v45:def v0:use
  Shr64RI8 v45:usedef #32
  Mov64MR [v41+-*1+40 x0 f0 m0 c-] v45:use
  Mov64MI32 [v41+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v41+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v41+-*1+48 x0 f0 m0 c-] v2:use
  Mov64MI32 [v41+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v41+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v41+-*1+64 x0 f0 m0 c-] v3:use
  Mov32RI v46:def #556
  Mov32RI v47:def #0
  Mov32RI v48:def #0
  Mov64RR v49:def p0.15:use
  Mov64RR v50:def p0.14:use
  call-stub #27 v49:use v50:use v46:use v47:use v48:use #0 ? v51:def v52:def
  Test64RR v51:use v51:use
  trap-if-pending #5
  Jmp L2
B5:
  Mov64RM v102:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #10
  return #0 #0 #0 #0 #0
B6:
  Jmp L5
B7:
  Mov64RM v90:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v91:def v0:use
  Mov64MR [v90+-*1+0 x0 f0 m0 c-] v91:use
  Mov64RR v92:def v0:use
  Shr64RI8 v92:usedef #32
  Mov64MR [v90+-*1+8 x0 f0 m0 c-] v92:use
  Mov64MI32 [v90+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v90+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v90+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v93:def v0:use
  Mov64MR [v90+-*1+32 x0 f0 m0 c-] v93:use
  Mov64RR v94:def v0:use
  Shr64RI8 v94:usedef #32
  Mov64MR [v90+-*1+40 x0 f0 m0 c-] v94:use
  Mov64MI32 [v90+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v90+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v90+-*1+48 x0 f0 m0 c-] v1:use
  Mov64MI32 [v90+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v90+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v90+-*1+64 x0 f0 m0 c-] v3:use
  Mov32RI v95:def #556
  Mov32RI v96:def #0
  Mov32RI v97:def #0
  Mov64RR v98:def p0.15:use
  Mov64RR v99:def p0.14:use
  call-stub #27 v98:use v99:use v95:use v96:use v97:use #0 ? v100:def v101:def
  Test64RR v100:use v100:use
  trap-if-pending #5
  Jmp L5
constants: 0x0
register constants: 0x22c 0x0 0x0 0x22c 0x0 0x0
)text" },
    { "copy of constants",
      R"text(B0:
  entry #1 #1 #9
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Jmp L1
B1:
  Mov64RM v3:def [p0.15+-*1+8 x0 f0 m0 c-]
  Mov32RI v4:def #0
  Mov32RI v5:def #4
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v11+v13*1+16 x0 f0 m0 c-]
  Cmp64RR v18:use v9:use
  trap-if #7 #28
  Lea64RM v19:def [v15+v17*1+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov64RR v20:def v4:use
  Mov64RR v21:def v5:use
  Mov32RR v22:def v2:use
  Lea64RM v23:def [v20+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v23:use v13:use
  Setcc8R #6 v24:def
  Movzx32R8 v25:def v24:use
  Lea64RM v26:def [v21+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v26:use v17:use
  Setcc8R #6 v27:def
  Movzx32R8 v28:def v27:use
  Lea64RM v29:def [v22+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v29:use #65535
  Setcc8R #6 v30:def
  Movzx32R8 v31:def v30:use
  Mov64RM v32:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v32:use v32:use
  Setcc8R #5 v33:def
  Movzx32R8 v34:def v33:use
  Mov64RM v35:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v36:def [v35+-*1+7 x0 f0 m0 c-]
  Test32RR v36:use v36:use
  Setcc8R #4 v37:def
  Movzx32R8 v38:def v37:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v31:use
  And32RR v25:usedef v34:use
  And32RR v25:usedef v38:use
  Sub64RR v32:usedef v25:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v32:use
  Mov64RR v39:def v22:use
  Test32RR v25:use v25:use
  Cmovcc64RM #4 v39:usedef k0.0
  Lea64RM v40:def [v10+v20*1+16 x0 f0 m0 c-]
  Lea64RM v41:def [v14+v21*1+16 x0 f0 m0 c-]
  Mov64RR v42:def p0.15:use
  Mov64RR v43:def p0.14:use
  call-stub #29 v42:use v43:use v40:use v41:use v39:use #0 ? v44:def v45:def
  Test64RR v44:use v44:use
  trap-if-pending #5
  branch v25:use L3 L4
B2:
  Mov64RM v58:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #9
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v46:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v47:def v0:use
  Mov64MR [v46+-*1+0 x0 f0 m0 c-] v47:use
  Mov64RR v48:def v0:use
  Shr64RI8 v48:usedef #32
  Mov64MR [v46+-*1+8 x0 f0 m0 c-] v48:use
  Mov64MI32 [v46+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+16 x0 f0 m0 c-] v4:use
  Movzx32R16 v49:def v1:use
  Mov64MR [v46+-*1+32 x0 f0 m0 c-] v49:use
  Mov64RR v50:def v1:use
  Shr64RI8 v50:usedef #32
  Mov64MR [v46+-*1+40 x0 f0 m0 c-] v50:use
  Mov64MI32 [v46+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+48 x0 f0 m0 c-] v5:use
  Mov64MI32 [v46+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v46+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v46+-*1+64 x0 f0 m0 c-] v2:use
  Mov32RI v51:def #556
  Mov32RI v52:def #0
  Mov32RI v53:def #0
  Mov64RR v54:def p0.15:use
  Mov64RR v55:def p0.14:use
  call-stub #27 v54:use v55:use v51:use v52:use v53:use #0 ? v56:def v57:def
  Test64RR v56:use v56:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x0 0x4 0x22c 0x0 0x0
)text" },
    { "copy windows",
      R"text(B0:
  entry #1 #1 #11
  Mov64RR v0:def p0.7:use
  Mov64RR v1:def p0.6:use
  Mov64RR v2:def p0.2:use
  Mov64RR v3:def p0.1:use
  Mov64RR v4:def p0.8:use
  Jmp L1
B1:
  Mov64RM v5:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test8RR v0:use v0:use
  trap-if #4 #25
  Test8RR v1:use v1:use
  trap-if #4 #25
  Mov64RM v6:def [p0.15+-*1+304 x0 f0 m0 c-]
  Mov64RM v7:def [v6+-*1+0 x0 f0 m0 c-]
  Mov32RM v8:def [v6+-*1+8 x0 f0 m0 c-]
  Mov64RM v9:def [v6+-*1+16 x0 f0 m0 c-]
  Mov64RR v10:def v0:use
  Shr64RI8 v10:usedef #32
  Mov32RR v11:def v10:use
  Sub32RR v11:usedef v8:use
  Lea64RM v12:def [v11+-*1+16 x0 f0 m0 c-]
  Cmp64RR v12:use v9:use
  trap-if #7 #28
  Mov32RM v13:def [v7+v10*1+8 x0 f0 m0 c-]
  Mov64RR v14:def v1:use
  Shr64RI8 v14:usedef #32
  Mov32RR v15:def v14:use
  Sub32RR v15:usedef v8:use
  Lea64RM v16:def [v15+-*1+16 x0 f0 m0 c-]
  Cmp64RR v16:use v9:use
  trap-if #7 #28
  Mov32RM v17:def [v7+v14*1+8 x0 f0 m0 c-]
  Lea64RM v18:def [v11+v13*4+16 x0 f0 m0 c-]
  Cmp64RR v18:use v9:use
  trap-if #7 #28
  Lea64RM v19:def [v15+v17*4+16 x0 f0 m0 c-]
  Cmp64RR v19:use v9:use
  trap-if #7 #28
  Mov32RR v20:def v2:use
  Mov32RR v21:def v3:use
  Mov32RR v22:def v4:use
  Lea64RM v23:def [v20+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v23:use v13:use
  Setcc8R #6 v24:def
  Movzx32R8 v25:def v24:use
  Lea64RM v26:def [v21+v22*1+0 x0 f0 m0 c-]
  Cmp64RR v26:use v17:use
  Setcc8R #6 v27:def
  Movzx32R8 v28:def v27:use
  Lea64RM v29:def [v22+-*1+-1 x0 f0 m0 c-]
  Cmp64RI v29:use #16383
  Setcc8R #6 v30:def
  Movzx32R8 v31:def v30:use
  Mov64RM v32:def [p0.15+-*1+8 x0 f0 m0 c-]
  Test64RR v32:use v32:use
  Setcc8R #5 v33:def
  Movzx32R8 v34:def v33:use
  Mov64RM v35:def [p0.15+-*1+0 x0 f0 m0 c-]
  Movzx32M8 v36:def [v35+-*1+7 x0 f0 m0 c-]
  Test32RR v36:use v36:use
  Setcc8R #4 v37:def
  Movzx32R8 v38:def v37:use
  And32RR v25:usedef v28:use
  And32RR v25:usedef v31:use
  And32RR v25:usedef v34:use
  And32RR v25:usedef v38:use
  Sub64RR v32:usedef v25:use
  Mov64MR [p0.15+-*1+8 x0 f0 m0 c-] v32:use
  Mov64RR v39:def v22:use
  Shl64RI8 v39:usedef #2
  Test32RR v25:use v25:use
  Cmovcc64RM #4 v39:usedef k0.0
  Lea64RM v40:def [v10+v20*4+16 x0 f0 m0 c-]
  Lea64RM v41:def [v14+v21*4+16 x0 f0 m0 c-]
  Mov64RR v42:def p0.15:use
  Mov64RR v43:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v41:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v39:use
  Lea64RM v44:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #29 v44:use v42:use v43:use v40:use ? #0
  Mov64RM v45:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v46:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v45:use v45:use
  trap-if-pending #5
  branch v25:use L3 L4
B2:
  Mov64RM v60:def [p0.15+-*1+8 x0 f0 m0 c-]
  Add32MI8 [p0.15+-*1+24 x0 f0 m0 c-] #1
  Add64MI8 [p0.15+-*1+16 x0 f0 m0 c-] #11
  return #0 #0 #0 #0 #0
B3:
  Jmp L2
B4:
  Mov64RM v47:def [p0.15+-*1+80 x0 f0 m0 c-]
  Movzx32R16 v48:def v0:use
  Mov64MR [v47+-*1+0 x0 f0 m0 c-] v48:use
  Mov64RR v49:def v0:use
  Shr64RI8 v49:usedef #32
  Mov64MR [v47+-*1+8 x0 f0 m0 c-] v49:use
  Mov64MI32 [v47+-*1+16 x0 f0 m0 c-] #0
  Mov64MI32 [v47+-*1+24 x0 f0 m0 c-] #0
  Mov32MR [v47+-*1+16 x0 f0 m0 c-] v2:use
  Movzx32R16 v50:def v1:use
  Mov64MR [v47+-*1+32 x0 f0 m0 c-] v50:use
  Mov64RR v51:def v1:use
  Shr64RI8 v51:usedef #32
  Mov64MR [v47+-*1+40 x0 f0 m0 c-] v51:use
  Mov64MI32 [v47+-*1+48 x0 f0 m0 c-] #0
  Mov64MI32 [v47+-*1+56 x0 f0 m0 c-] #0
  Mov32MR [v47+-*1+48 x0 f0 m0 c-] v3:use
  Mov64MI32 [v47+-*1+64 x0 f0 m0 c-] #0
  Mov64MI32 [v47+-*1+72 x0 f0 m0 c-] #0
  Mov32MR [v47+-*1+64 x0 f0 m0 c-] v4:use
  Mov32RI v52:def #556
  Mov32RI v53:def #0
  Mov32RI v54:def #0
  Mov64RR v55:def p0.15:use
  Mov64RR v56:def p0.14:use
  Mov64MR [p0.4+-*1+32 x0 f0 m0 c-] v53:use
  Mov64MR [p0.4+-*1+40 x0 f0 m0 c-] v54:use
  Lea64RM v57:def [p0.4+-*1+48 x0 f0 m0 c-]
  call-stub #27 v57:use v55:use v56:use v52:use ? #0
  Mov64RM v58:def [p0.4+-*1+48 x0 f0 m0 c-]
  Mov64RM v59:def [p0.4+-*1+56 x0 f0 m0 c-]
  Test64RR v58:use v58:use
  trap-if-pending #5
  Jmp L2
constants: 0x0
register constants: 0x22c 0x0 0x0
)text" },
