// SPDX-License-Identifier: Apache-2.0
// What arm64's C++ stub call (FunctionSelection::callStubOf() by emitCall(), emitStubCall()'s storeToCell()) selected
// for stubCallCases(), captured before stub calls went through the call rows (#541's L6) by
// Arm64Steps.captureOldStubCallEmissions at 20b44ab0e, since removed: each case's name, then labelledTextOf() its
// function. Selection reads no OS ABI (pseudoRows::Host is arm64's one stub convention); the bytes under each ABI are
// OldStubCallBytes.inc's.
// Since #576 the interrupt is read at offset 7, its step word's last byte (runtime::Interrupter).
// clang-format off
    { "struct.new i32",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #16 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #1 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #1 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 L2
B L3
LdrX vg31:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,8]
StrW vg1:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,16]
StrX pg32:u [vg31,-,s1,x0,f0,c-,24]
StrW vg2:u [vg31,-,s1,x0,f0,c-,16]
MoveConstant vg32:d #539 #1
MoveConstant vg33:d #0 #1
MoveConstant vg34:d #0 #1
OrrX vg35:d pg32:u pg28:u
OrrX vg36:d pg32:u pg27:u
CallStub #26 vg35:u vg36:u vg32:u vg33:u vg34:u #0 #0 #0 ?6 vg37:d vg38:d
TrapIfPending vg37:u
B L4
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
UbfmX vg25:d vg18:u #32 #63
SubW vg26:d vg25:u vg23:u
AddImmediateX vg27:d vg26:u #16 #0
SubsX pg32:d vg27:u vg24:u
TrapIf #8 #28
AddExtendedX vg28:d vg22:u vg25:u #2
SturW vg2:u [vg28,-,s1,x0,f0,c-,12]
SturW vg1:u [vg28,-,s1,x0,f0,c-,8]
LdrX vg29:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg30:d [vg29,-,s1,x0,f0,c-,0]
SturW vg30:u [vg28,-,s1,x0,f0,c-,0]
B L4
LdrX vg40:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg41:d vg42:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg43:d vg42:u #1 #0
AddImmediateX vg44:d vg41:u #5 #0
StpX vg44:u vg43:u [pg28,-,s1,x0,f0,c-,16]
Return vg39:u #0 #0 #0
)text" },
    { "struct.new i64",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #24 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #1 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #1 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 L2
B L3
LdrX vg31:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,8]
StrX vg1:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,16]
StrX pg32:u [vg31,-,s1,x0,f0,c-,24]
StrW vg2:u [vg31,-,s1,x0,f0,c-,16]
MoveConstant vg32:d #539 #1
MoveConstant vg33:d #0 #1
MoveConstant vg34:d #0 #1
OrrX vg35:d pg32:u pg28:u
OrrX vg36:d pg32:u pg27:u
CallStub #26 vg35:u vg36:u vg32:u vg33:u vg34:u #0 #0 #0 ?6 vg37:d vg38:d
TrapIfPending vg37:u
B L4
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
UbfmX vg25:d vg18:u #32 #63
SubW vg26:d vg25:u vg23:u
AddImmediateX vg27:d vg26:u #20 #0
SubsX pg32:d vg27:u vg24:u
TrapIf #8 #28
AddExtendedX vg28:d vg22:u vg25:u #2
SturW vg2:u [vg28,-,s1,x0,f0,c-,16]
SturX vg1:u [vg28,-,s1,x0,f0,c-,8]
LdrX vg29:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg30:d [vg29,-,s1,x0,f0,c-,0]
SturW vg30:u [vg28,-,s1,x0,f0,c-,0]
B L4
LdrX vg40:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg41:d vg42:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg43:d vg42:u #1 #0
AddImmediateX vg44:d vg41:u #5 #0
StpX vg44:u vg43:u [pg28,-,s1,x0,f0,c-,16]
Return vg39:u #0 #0 #0
)text" },
    { "struct.new f32",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #16 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #1 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #1 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 L2
B L3
LdrX vg31:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,8]
StrS vf1:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,16]
StrX pg32:u [vg31,-,s1,x0,f0,c-,24]
StrW vg2:u [vg31,-,s1,x0,f0,c-,16]
MoveConstant vg32:d #539 #1
MoveConstant vg33:d #0 #1
MoveConstant vg34:d #0 #1
OrrX vg35:d pg32:u pg28:u
OrrX vg36:d pg32:u pg27:u
CallStub #26 vg35:u vg36:u vg32:u vg33:u vg34:u #0 #0 #0 ?6 vg37:d vg38:d
TrapIfPending vg37:u
B L4
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
UbfmX vg25:d vg18:u #32 #63
SubW vg26:d vg25:u vg23:u
AddImmediateX vg27:d vg26:u #16 #0
SubsX pg32:d vg27:u vg24:u
TrapIf #8 #28
AddExtendedX vg28:d vg22:u vg25:u #2
SturW vg2:u [vg28,-,s1,x0,f0,c-,12]
SturS vf1:u [vg28,-,s1,x0,f0,c-,8]
LdrX vg29:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg30:d [vg29,-,s1,x0,f0,c-,0]
SturW vg30:u [vg28,-,s1,x0,f0,c-,0]
B L4
LdrX vg40:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg41:d vg42:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg43:d vg42:u #1 #0
AddImmediateX vg44:d vg41:u #5 #0
StpX vg44:u vg43:u [pg28,-,s1,x0,f0,c-,16]
Return vg39:u #0 #0 #0
)text" },
    { "struct.new f64",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
FmovD vf1:d pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #24 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #1 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #1 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 L2
B L3
LdrX vg31:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,8]
StrD vf1:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,16]
StrX pg32:u [vg31,-,s1,x0,f0,c-,24]
StrW vg2:u [vg31,-,s1,x0,f0,c-,16]
MoveConstant vg32:d #539 #1
MoveConstant vg33:d #0 #1
MoveConstant vg34:d #0 #1
OrrX vg35:d pg32:u pg28:u
OrrX vg36:d pg32:u pg27:u
CallStub #26 vg35:u vg36:u vg32:u vg33:u vg34:u #0 #0 #0 ?6 vg37:d vg38:d
TrapIfPending vg37:u
B L4
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
UbfmX vg25:d vg18:u #32 #63
SubW vg26:d vg25:u vg23:u
AddImmediateX vg27:d vg26:u #20 #0
SubsX pg32:d vg27:u vg24:u
TrapIf #8 #28
AddExtendedX vg28:d vg22:u vg25:u #2
SturW vg2:u [vg28,-,s1,x0,f0,c-,16]
SturD vf1:u [vg28,-,s1,x0,f0,c-,8]
LdrX vg29:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg30:d [vg29,-,s1,x0,f0,c-,0]
SturW vg30:u [vg28,-,s1,x0,f0,c-,0]
B L4
LdrX vg40:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg41:d vg42:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg43:d vg42:u #1 #0
AddImmediateX vg44:d vg41:u #5 #0
StpX vg44:u vg43:u [pg28,-,s1,x0,f0,c-,16]
Return vg39:u #0 #0 #0
)text" },
    { "struct.new v128",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrSixteenBytes vf1:d pf0:u pf0:u
OrrX vg2:d pg32:u pg0:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #32 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #1 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #1 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 L2
B L3
LdrX vg31:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,8]
StrQ vf1:u [vg31,-,s1,x0,f0,c-,0]
StrX pg32:u [vg31,-,s1,x0,f0,c-,16]
StrX pg32:u [vg31,-,s1,x0,f0,c-,24]
StrW vg2:u [vg31,-,s1,x0,f0,c-,16]
MoveConstant vg32:d #539 #1
MoveConstant vg33:d #0 #1
MoveConstant vg34:d #0 #1
OrrX vg35:d pg32:u pg28:u
OrrX vg36:d pg32:u pg27:u
CallStub #26 vg35:u vg36:u vg32:u vg33:u vg34:u #0 #0 #0 ?6 vg37:d vg38:d
TrapIfPending vg37:u
B L4
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
UbfmX vg25:d vg18:u #32 #63
SubW vg26:d vg25:u vg23:u
AddImmediateX vg27:d vg26:u #28 #0
SubsX pg32:d vg27:u vg24:u
TrapIf #8 #28
AddExtendedX vg28:d vg22:u vg25:u #2
SturW vg2:u [vg28,-,s1,x0,f0,c-,24]
SturQ vf1:u [vg28,-,s1,x0,f0,c-,8]
LdrX vg29:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg30:d [vg29,-,s1,x0,f0,c-,0]
SturW vg30:u [vg28,-,s1,x0,f0,c-,0]
B L4
LdrX vg40:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg41:d vg42:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg43:d vg42:u #1 #0
AddImmediateX vg44:d vg41:u #5 #0
StpX vg44:u vg43:u [pg28,-,s1,x0,f0,c-,16]
Return vg39:u #0 #0 #0
)text" },
    { "struct.new anyref",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #24 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #1 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #1 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 L2
B L3
LdrX vg31:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg32:d vg1:u #0 #15
StrX vg32:u [vg31,-,s1,x0,f0,c-,0]
UbfmX vg33:d vg1:u #32 #63
StrX vg33:u [vg31,-,s1,x0,f0,c-,8]
StrX pg32:u [vg31,-,s1,x0,f0,c-,16]
StrX pg32:u [vg31,-,s1,x0,f0,c-,24]
StrW vg2:u [vg31,-,s1,x0,f0,c-,16]
MoveConstant vg34:d #539 #1
MoveConstant vg35:d #0 #1
MoveConstant vg36:d #0 #1
OrrX vg37:d pg32:u pg28:u
OrrX vg38:d pg32:u pg27:u
CallStub #26 vg37:u vg38:u vg34:u vg35:u vg36:u #0 #0 #0 ?6 vg39:d vg40:d
TrapIfPending vg39:u
B L4
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
UbfmX vg25:d vg18:u #32 #63
SubW vg26:d vg25:u vg23:u
AddImmediateX vg27:d vg26:u #20 #0
SubsX pg32:d vg27:u vg24:u
TrapIf #8 #28
AddExtendedX vg28:d vg22:u vg25:u #2
SturW vg2:u [vg28,-,s1,x0,f0,c-,16]
SturX vg1:u [vg28,-,s1,x0,f0,c-,8]
LdrX vg29:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg30:d [vg29,-,s1,x0,f0,c-,0]
SturW vg30:u [vg28,-,s1,x0,f0,c-,0]
B L4
LdrX vg42:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg43:d vg44:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg45:d vg44:u #1 #0
AddImmediateX vg46:d vg43:u #5 #0
StpX vg46:u vg45:u [pg28,-,s1,x0,f0,c-,16]
Return vg41:u #0 #0 #0
)text" },
    { "struct.new funcref",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg4:d [vg3,-,s1,x0,f0,c-,24]
LdrX vg5:d [vg3,-,s1,x0,f0,c-,32]
AddImmediateX vg6:d vg4:u #24 #0
SubsX pg32:d vg6:u vg5:u
CsincW vg7:d pg32:u pg32:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg8:u #1 #0
CsincW vg9:d pg32:u pg32:u #3
LdrX vg10:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg11:d [vg10,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg11:u #0 #0
CsincW vg12:d pg32:u pg32:u #1
AndW vg13:d vg7:u vg9:u
AndW vg14:d vg13:u vg12:u
MoveConstant vg15:d #1796 #1
AddShiftedX vg16:d vg15:u vg4:u #0 #32
SubImmediateX vg17:d vg8:u #1 #0
SubsImmediateW pg32:d vg14:u #0 #0
CselX vg18:d vg16:u pg32:u #1
CselX vg19:d vg6:u vg4:u #1
CselX vg20:d vg17:u vg8:u #1
StrX vg19:u [vg3,-,s1,x0,f0,c-,24]
StrX vg20:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg18:u #255
BCond #0 L2
B L3
LdrX vg31:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg32:d vg1:u #0 #15
StrX vg32:u [vg31,-,s1,x0,f0,c-,0]
UbfmX vg33:d vg1:u #32 #63
StrX vg33:u [vg31,-,s1,x0,f0,c-,8]
StrX pg32:u [vg31,-,s1,x0,f0,c-,16]
StrX pg32:u [vg31,-,s1,x0,f0,c-,24]
StrW vg2:u [vg31,-,s1,x0,f0,c-,16]
MoveConstant vg34:d #539 #1
MoveConstant vg35:d #0 #1
MoveConstant vg36:d #0 #1
OrrX vg37:d pg32:u pg28:u
OrrX vg38:d pg32:u pg27:u
CallStub #26 vg37:u vg38:u vg34:u vg35:u vg36:u #0 #0 #0 ?6 vg39:d vg40:d
TrapIfPending vg39:u
B L4
LdrX vg21:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg22:d [vg21,-,s1,x0,f0,c-,0]
LdrW vg23:d [vg21,-,s1,x0,f0,c-,8]
LdrX vg24:d [vg21,-,s1,x0,f0,c-,16]
UbfmX vg25:d vg18:u #32 #63
SubW vg26:d vg25:u vg23:u
AddImmediateX vg27:d vg26:u #20 #0
SubsX pg32:d vg27:u vg24:u
TrapIf #8 #28
AddExtendedX vg28:d vg22:u vg25:u #2
SturW vg2:u [vg28,-,s1,x0,f0,c-,16]
SturX vg1:u [vg28,-,s1,x0,f0,c-,8]
LdrX vg29:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg30:d [vg29,-,s1,x0,f0,c-,0]
SturW vg30:u [vg28,-,s1,x0,f0,c-,0]
B L4
LdrX vg42:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg43:d vg44:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg45:d vg44:u #1 #0
AddImmediateX vg46:d vg43:u #5 #0
StpX vg46:u vg45:u [pg28,-,s1,x0,f0,c-,16]
Return vg41:u #0 #0 #0
)text" },
    { "struct.new_default",
      R"text(Entry #1 #1 #2
OrrX vg0:d pg32:u pg15:u
B L1
LdrX vg1:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg2:d [vg1,-,s1,x0,f0,c-,24]
LdrX vg3:d [vg1,-,s1,x0,f0,c-,32]
AddImmediateX vg4:d vg2:u #24 #0
SubsX pg32:d vg4:u vg3:u
CsincW vg5:d pg32:u pg32:u #8
LdrX vg6:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg6:u #1 #0
CsincW vg7:d pg32:u pg32:u #3
LdrX vg8:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg9:d [vg8,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg9:u #0 #0
CsincW vg10:d pg32:u pg32:u #1
AndW vg11:d vg5:u vg7:u
AndW vg12:d vg11:u vg10:u
MoveConstant vg13:d #1796 #1
AddShiftedX vg14:d vg13:u vg2:u #0 #32
SubImmediateX vg15:d vg6:u #1 #0
SubsImmediateW pg32:d vg12:u #0 #0
CselX vg16:d vg14:u pg32:u #1
CselX vg17:d vg4:u vg2:u #1
CselX vg18:d vg15:u vg6:u #1
StrX vg17:u [vg1,-,s1,x0,f0,c-,24]
StrX vg18:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg16:u #255
BCond #0 L2
B L3
MoveConstant vg29:d #540 #1
MoveConstant vg30:d #0 #1
MoveConstant vg31:d #0 #1
OrrX vg32:d pg32:u pg28:u
OrrX vg33:d pg32:u pg27:u
CallStub #26 vg32:u vg33:u vg29:u vg30:u vg31:u #0 #0 #0 ?6 vg34:d vg35:d
TrapIfPending vg34:u
B L4
LdrX vg19:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg20:d [vg19,-,s1,x0,f0,c-,0]
LdrW vg21:d [vg19,-,s1,x0,f0,c-,8]
LdrX vg22:d [vg19,-,s1,x0,f0,c-,16]
LdrX vg23:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg24:d [vg23,-,s1,x0,f0,c-,0]
UbfmX vg25:d vg16:u #32 #63
SubW vg26:d vg25:u vg21:u
AddImmediateX vg27:d vg26:u #4 #0
SubsX pg32:d vg27:u vg22:u
TrapIf #8 #28
AddExtendedX vg28:d vg20:u vg25:u #2
SturW vg24:u [vg28,-,s1,x0,f0,c-,0]
B L4
LdrX vg37:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg38:d vg39:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg40:d vg39:u #1 #0
AddImmediateX vg41:d vg38:u #2 #0
StpX vg41:u vg40:u [pg28,-,s1,x0,f0,c-,16]
Return vg36:u #0 #0 #0
)text" },
    { "array.new",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
OrrW vg2:d pg32:u vg1:u
UbfmX vg3:d vg2:u #62 #61
AddImmediateX vg4:d vg3:u #23 #0
AndImmediateX vg5:d vg4:u #-8
MoveConstant vg6:d #65544 #1
SubsImmediateW pg32:d vg1:u #64 #0
CselX vg7:d vg6:u vg5:u #8
LdrX vg8:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg9:d [vg8,-,s1,x0,f0,c-,24]
LdrX vg10:d [vg8,-,s1,x0,f0,c-,32]
AddX vg11:d vg9:u vg7:u
SubsX pg32:d vg11:u vg10:u
CsincW vg12:d pg32:u pg32:u #8
AddImmediateX vg13:d vg7:u #63 #0
UbfmX vg14:d vg13:u #6 #63
LdrX vg15:d [pg28,-,s1,x0,f0,c-,8]
SubsX pg32:d vg15:u vg14:u
CsincW vg16:d pg32:u pg32:u #3
LdrX vg17:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg18:d [vg17,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg18:u #0 #0
CsincW vg19:d pg32:u pg32:u #1
AndW vg20:d vg12:u vg16:u
AndW vg21:d vg20:u vg19:u
MoveConstant vg22:d #1797 #1
AddShiftedX vg23:d vg22:u vg9:u #0 #32
SubX vg24:d vg15:u vg14:u
SubsImmediateW pg32:d vg21:u #0 #0
CselX vg25:d vg23:u pg32:u #1
CselX vg26:d vg11:u vg9:u #1
CselX vg27:d vg24:u vg15:u #1
StrX vg26:u [vg8,-,s1,x0,f0,c-,24]
StrX vg27:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg25:u #255
BCond #0 L2
B L3
LdrX vg56:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg56,-,s1,x0,f0,c-,0]
StrX pg32:u [vg56,-,s1,x0,f0,c-,8]
StrW vg1:u [vg56,-,s1,x0,f0,c-,0]
StrX pg32:u [vg56,-,s1,x0,f0,c-,16]
StrX pg32:u [vg56,-,s1,x0,f0,c-,24]
StrW vg1:u [vg56,-,s1,x0,f0,c-,16]
MoveConstant vg57:d #545 #1
MoveConstant vg58:d #0 #1
MoveConstant vg59:d #0 #1
OrrX vg60:d pg32:u pg28:u
OrrX vg61:d pg32:u pg27:u
CallStub #26 vg60:u vg61:u vg57:u vg58:u vg59:u #0 #0 #0 ?6 vg62:d vg63:d
TrapIfPending vg62:u
B L7
LdrX vg28:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg29:d [vg28,-,s1,x0,f0,c-,0]
LdrW vg30:d [vg28,-,s1,x0,f0,c-,8]
LdrX vg31:d [vg28,-,s1,x0,f0,c-,16]
LdrX vg32:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg33:d [vg32,-,s1,x0,f0,c-,0]
UbfmX vg34:d vg25:u #32 #63
SubW vg35:d vg34:u vg30:u
AddImmediateX vg36:d vg35:u #4 #0
SubsX pg32:d vg36:u vg31:u
TrapIf #8 #28
AddExtendedX vg37:d vg29:u vg34:u #2
SturW vg33:u [vg37,-,s1,x0,f0,c-,0]
AddImmediateX vg38:d vg35:u #12 #0
SubsX pg32:d vg38:u vg31:u
TrapIf #8 #28
SturW vg1:u [vg37,-,s1,x0,f0,c-,8]
MoveConstant vg39:d #0 #0
B L4
SubsW pg32:d vg40:u vg1:u
BCond #3 L5
B L6
LdrX vg41:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg42:d [vg41,-,s1,x0,f0,c-,0]
LdrW vg43:d [vg41,-,s1,x0,f0,c-,8]
LdrX vg44:d [vg41,-,s1,x0,f0,c-,16]
UbfmX vg45:d vg25:u #32 #63
SubW vg46:d vg45:u vg43:u
AddImmediateX vg47:d vg46:u #16 #0
SubsX pg32:d vg47:u vg44:u
TrapIf #8 #28
AddExtendedX vg48:d vg42:u vg45:u #2
LdrW vg49:d [vg48,-,s1,x0,f0,c-,8]
SubsW pg32:d vg40:u vg49:u
TrapIf #2 #23
CselW vg50:d vg40:u pg32:u #3
AddShiftedX vg51:d vg46:u vg50:u #0 #2
AddImmediateX vg52:d vg51:u #20 #0
SubsX pg32:d vg52:u vg44:u
TrapIf #8 #28
AddShiftedX vg53:d vg42:u vg50:u #0 #2
AddExtendedX vg54:d vg53:u vg45:u #2
SturW vg1:u [vg54,-,s1,x0,f0,c-,16]
AddImmediateW vg55:d vg40:u #1 #0
B L4
B L7
LdrX vg65:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg66:d vg67:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg68:d vg67:u #1 #0
AddImmediateX vg69:d vg66:u #4 #0
StpX vg69:u vg68:u [pg28,-,s1,x0,f0,c-,16]
Return vg64:u #0 #0 #0
)text" },
    { "array.new_default",
      R"text(Entry #1 #1 #3
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
OrrW vg2:d pg32:u vg1:u
UbfmX vg3:d vg2:u #62 #61
AddImmediateX vg4:d vg3:u #23 #0
AndImmediateX vg5:d vg4:u #-8
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,24]
LdrX vg8:d [vg6,-,s1,x0,f0,c-,32]
AddX vg9:d vg7:u vg5:u
SubsX pg32:d vg9:u vg8:u
CsincW vg10:d pg32:u pg32:u #8
AddImmediateX vg11:d vg5:u #63 #0
UbfmX vg12:d vg11:u #6 #63
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
SubsX pg32:d vg13:u vg12:u
CsincW vg14:d pg32:u pg32:u #3
LdrX vg15:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg16:d [vg15,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg16:u #0 #0
CsincW vg17:d pg32:u pg32:u #1
AndW vg18:d vg10:u vg14:u
AndW vg19:d vg18:u vg17:u
MoveConstant vg20:d #1797 #1
AddShiftedX vg21:d vg20:u vg7:u #0 #32
SubX vg22:d vg13:u vg12:u
SubsImmediateW pg32:d vg19:u #0 #0
CselX vg23:d vg21:u pg32:u #1
CselX vg24:d vg9:u vg7:u #1
CselX vg25:d vg22:u vg13:u #1
StrX vg24:u [vg6,-,s1,x0,f0,c-,24]
StrX vg25:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg23:u #255
BCond #0 L2
B L3
LdrX vg37:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg37,-,s1,x0,f0,c-,0]
StrX pg32:u [vg37,-,s1,x0,f0,c-,8]
StrW vg1:u [vg37,-,s1,x0,f0,c-,0]
MoveConstant vg38:d #546 #1
MoveConstant vg39:d #0 #1
MoveConstant vg40:d #0 #1
OrrX vg41:d pg32:u pg28:u
OrrX vg42:d pg32:u pg27:u
CallStub #26 vg41:u vg42:u vg38:u vg39:u vg40:u #0 #0 #0 ?6 vg43:d vg44:d
TrapIfPending vg43:u
B L4
LdrX vg26:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg27:d [vg26,-,s1,x0,f0,c-,0]
LdrW vg28:d [vg26,-,s1,x0,f0,c-,8]
LdrX vg29:d [vg26,-,s1,x0,f0,c-,16]
LdrX vg30:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg31:d [vg30,-,s1,x0,f0,c-,0]
UbfmX vg32:d vg23:u #32 #63
SubW vg33:d vg32:u vg28:u
AddImmediateX vg34:d vg33:u #4 #0
SubsX pg32:d vg34:u vg29:u
TrapIf #8 #28
AddExtendedX vg35:d vg27:u vg32:u #2
SturW vg31:u [vg35,-,s1,x0,f0,c-,0]
AddImmediateX vg36:d vg33:u #12 #0
SubsX pg32:d vg36:u vg29:u
TrapIf #8 #28
SturW vg1:u [vg35,-,s1,x0,f0,c-,8]
B L4
LdrX vg46:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg47:d vg48:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg49:d vg48:u #1 #0
AddImmediateX vg50:d vg47:u #3 #0
StpX vg50:u vg49:u [pg28,-,s1,x0,f0,c-,16]
Return vg45:u #0 #0 #0
)text" },
    { "array.new_fixed 3",
      R"text(Entry #1 #1 #5
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg3:d [vg2,-,s1,x0,f0,c-,24]
LdrX vg4:d [vg2,-,s1,x0,f0,c-,32]
AddImmediateX vg5:d vg3:u #32 #0
SubsX pg32:d vg5:u vg4:u
CsincW vg6:d pg32:u pg32:u #8
LdrX vg7:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg7:u #1 #0
CsincW vg8:d pg32:u pg32:u #3
LdrX vg9:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg10:d [vg9,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg10:u #0 #0
CsincW vg11:d pg32:u pg32:u #1
AndW vg12:d vg6:u vg8:u
AndW vg13:d vg12:u vg11:u
MoveConstant vg14:d #1797 #1
AddShiftedX vg15:d vg14:u vg3:u #0 #32
SubImmediateX vg16:d vg7:u #1 #0
SubsImmediateW pg32:d vg13:u #0 #0
CselX vg17:d vg15:u pg32:u #1
CselX vg18:d vg5:u vg3:u #1
CselX vg19:d vg16:u vg7:u #1
StrX vg18:u [vg2,-,s1,x0,f0,c-,24]
StrX vg19:u [pg28,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg17:u #255
BCond #0 L2
B L3
LdrX vg35:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg35,-,s1,x0,f0,c-,0]
StrX pg32:u [vg35,-,s1,x0,f0,c-,8]
StrW vg1:u [vg35,-,s1,x0,f0,c-,0]
StrX pg32:u [vg35,-,s1,x0,f0,c-,16]
StrX pg32:u [vg35,-,s1,x0,f0,c-,24]
StrW vg1:u [vg35,-,s1,x0,f0,c-,16]
StrX pg32:u [vg35,-,s1,x0,f0,c-,32]
StrX pg32:u [vg35,-,s1,x0,f0,c-,40]
StrW vg1:u [vg35,-,s1,x0,f0,c-,32]
MoveConstant vg36:d #547 #1
MoveConstant vg37:d #0 #1
MoveConstant vg38:d #3 #1
OrrX vg39:d pg32:u pg28:u
OrrX vg40:d pg32:u pg27:u
CallStub #26 vg39:u vg40:u vg36:u vg37:u vg38:u #0 #0 #0 ?6 vg41:d vg42:d
TrapIfPending vg41:u
B L4
LdrX vg20:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg21:d [vg20,-,s1,x0,f0,c-,0]
LdrW vg22:d [vg20,-,s1,x0,f0,c-,8]
LdrX vg23:d [vg20,-,s1,x0,f0,c-,16]
LdrX vg24:d [pg27,-,s1,x0,f0,c-,32]
LdrW vg25:d [vg24,-,s1,x0,f0,c-,0]
UbfmX vg26:d vg17:u #32 #63
SubW vg27:d vg26:u vg22:u
AddImmediateX vg28:d vg27:u #4 #0
SubsX pg32:d vg28:u vg23:u
TrapIf #8 #28
AddExtendedX vg29:d vg21:u vg26:u #2
SturW vg25:u [vg29,-,s1,x0,f0,c-,0]
MoveConstant vg30:d #3 #0
AddImmediateX vg31:d vg27:u #12 #0
SubsX pg32:d vg31:u vg23:u
TrapIf #8 #28
SturW vg30:u [vg29,-,s1,x0,f0,c-,8]
AddImmediateX vg32:d vg27:u #20 #0
SubsX pg32:d vg32:u vg23:u
TrapIf #8 #28
SturW vg1:u [vg29,-,s1,x0,f0,c-,16]
AddImmediateX vg33:d vg27:u #24 #0
SubsX pg32:d vg33:u vg23:u
TrapIf #8 #28
SturW vg1:u [vg29,-,s1,x0,f0,c-,20]
AddImmediateX vg34:d vg27:u #28 #0
SubsX pg32:d vg34:u vg23:u
TrapIf #8 #28
SturW vg1:u [vg29,-,s1,x0,f0,c-,24]
B L4
LdrX vg44:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg45:d vg46:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg47:d vg46:u #1 #0
AddImmediateX vg48:d vg45:u #5 #0
StpX vg48:u vg47:u [pg28,-,s1,x0,f0,c-,16]
Return vg43:u #0 #0 #0
)text" },
    { "array.new_fixed 300",
      R"text(Entry #1 #1 #302
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg2,-,s1,x0,f0,c-,0]
StrX pg32:u [vg2,-,s1,x0,f0,c-,8]
StrW vg1:u [vg2,-,s1,x0,f0,c-,0]
StrX pg32:u [vg2,-,s1,x0,f0,c-,16]
StrX pg32:u [vg2,-,s1,x0,f0,c-,24]
StrW vg1:u [vg2,-,s1,x0,f0,c-,16]
StrX pg32:u [vg2,-,s1,x0,f0,c-,32]
StrX pg32:u [vg2,-,s1,x0,f0,c-,40]
StrW vg1:u [vg2,-,s1,x0,f0,c-,32]
StrX pg32:u [vg2,-,s1,x0,f0,c-,48]
StrX pg32:u [vg2,-,s1,x0,f0,c-,56]
StrW vg1:u [vg2,-,s1,x0,f0,c-,48]
StrX pg32:u [vg2,-,s1,x0,f0,c-,64]
StrX pg32:u [vg2,-,s1,x0,f0,c-,72]
StrW vg1:u [vg2,-,s1,x0,f0,c-,64]
StrX pg32:u [vg2,-,s1,x0,f0,c-,80]
StrX pg32:u [vg2,-,s1,x0,f0,c-,88]
StrW vg1:u [vg2,-,s1,x0,f0,c-,80]
StrX pg32:u [vg2,-,s1,x0,f0,c-,96]
StrX pg32:u [vg2,-,s1,x0,f0,c-,104]
StrW vg1:u [vg2,-,s1,x0,f0,c-,96]
StrX pg32:u [vg2,-,s1,x0,f0,c-,112]
StrX pg32:u [vg2,-,s1,x0,f0,c-,120]
StrW vg1:u [vg2,-,s1,x0,f0,c-,112]
StrX pg32:u [vg2,-,s1,x0,f0,c-,128]
StrX pg32:u [vg2,-,s1,x0,f0,c-,136]
StrW vg1:u [vg2,-,s1,x0,f0,c-,128]
StrX pg32:u [vg2,-,s1,x0,f0,c-,144]
StrX pg32:u [vg2,-,s1,x0,f0,c-,152]
StrW vg1:u [vg2,-,s1,x0,f0,c-,144]
StrX pg32:u [vg2,-,s1,x0,f0,c-,160]
StrX pg32:u [vg2,-,s1,x0,f0,c-,168]
StrW vg1:u [vg2,-,s1,x0,f0,c-,160]
StrX pg32:u [vg2,-,s1,x0,f0,c-,176]
StrX pg32:u [vg2,-,s1,x0,f0,c-,184]
StrW vg1:u [vg2,-,s1,x0,f0,c-,176]
StrX pg32:u [vg2,-,s1,x0,f0,c-,192]
StrX pg32:u [vg2,-,s1,x0,f0,c-,200]
StrW vg1:u [vg2,-,s1,x0,f0,c-,192]
StrX pg32:u [vg2,-,s1,x0,f0,c-,208]
StrX pg32:u [vg2,-,s1,x0,f0,c-,216]
StrW vg1:u [vg2,-,s1,x0,f0,c-,208]
StrX pg32:u [vg2,-,s1,x0,f0,c-,224]
StrX pg32:u [vg2,-,s1,x0,f0,c-,232]
StrW vg1:u [vg2,-,s1,x0,f0,c-,224]
StrX pg32:u [vg2,-,s1,x0,f0,c-,240]
StrX pg32:u [vg2,-,s1,x0,f0,c-,248]
StrW vg1:u [vg2,-,s1,x0,f0,c-,240]
StrX pg32:u [vg2,-,s1,x0,f0,c-,256]
StrX pg32:u [vg2,-,s1,x0,f0,c-,264]
StrW vg1:u [vg2,-,s1,x0,f0,c-,256]
StrX pg32:u [vg2,-,s1,x0,f0,c-,272]
StrX pg32:u [vg2,-,s1,x0,f0,c-,280]
StrW vg1:u [vg2,-,s1,x0,f0,c-,272]
StrX pg32:u [vg2,-,s1,x0,f0,c-,288]
StrX pg32:u [vg2,-,s1,x0,f0,c-,296]
StrW vg1:u [vg2,-,s1,x0,f0,c-,288]
StrX pg32:u [vg2,-,s1,x0,f0,c-,304]
StrX pg32:u [vg2,-,s1,x0,f0,c-,312]
StrW vg1:u [vg2,-,s1,x0,f0,c-,304]
StrX pg32:u [vg2,-,s1,x0,f0,c-,320]
StrX pg32:u [vg2,-,s1,x0,f0,c-,328]
StrW vg1:u [vg2,-,s1,x0,f0,c-,320]
StrX pg32:u [vg2,-,s1,x0,f0,c-,336]
StrX pg32:u [vg2,-,s1,x0,f0,c-,344]
StrW vg1:u [vg2,-,s1,x0,f0,c-,336]
StrX pg32:u [vg2,-,s1,x0,f0,c-,352]
StrX pg32:u [vg2,-,s1,x0,f0,c-,360]
StrW vg1:u [vg2,-,s1,x0,f0,c-,352]
StrX pg32:u [vg2,-,s1,x0,f0,c-,368]
StrX pg32:u [vg2,-,s1,x0,f0,c-,376]
StrW vg1:u [vg2,-,s1,x0,f0,c-,368]
StrX pg32:u [vg2,-,s1,x0,f0,c-,384]
StrX pg32:u [vg2,-,s1,x0,f0,c-,392]
StrW vg1:u [vg2,-,s1,x0,f0,c-,384]
StrX pg32:u [vg2,-,s1,x0,f0,c-,400]
StrX pg32:u [vg2,-,s1,x0,f0,c-,408]
StrW vg1:u [vg2,-,s1,x0,f0,c-,400]
StrX pg32:u [vg2,-,s1,x0,f0,c-,416]
StrX pg32:u [vg2,-,s1,x0,f0,c-,424]
StrW vg1:u [vg2,-,s1,x0,f0,c-,416]
StrX pg32:u [vg2,-,s1,x0,f0,c-,432]
StrX pg32:u [vg2,-,s1,x0,f0,c-,440]
StrW vg1:u [vg2,-,s1,x0,f0,c-,432]
StrX pg32:u [vg2,-,s1,x0,f0,c-,448]
StrX pg32:u [vg2,-,s1,x0,f0,c-,456]
StrW vg1:u [vg2,-,s1,x0,f0,c-,448]
StrX pg32:u [vg2,-,s1,x0,f0,c-,464]
StrX pg32:u [vg2,-,s1,x0,f0,c-,472]
StrW vg1:u [vg2,-,s1,x0,f0,c-,464]
StrX pg32:u [vg2,-,s1,x0,f0,c-,480]
StrX pg32:u [vg2,-,s1,x0,f0,c-,488]
StrW vg1:u [vg2,-,s1,x0,f0,c-,480]
StrX pg32:u [vg2,-,s1,x0,f0,c-,496]
StrX pg32:u [vg2,-,s1,x0,f0,c-,504]
StrW vg1:u [vg2,-,s1,x0,f0,c-,496]
StrX pg32:u [vg2,-,s1,x0,f0,c-,512]
StrX pg32:u [vg2,-,s1,x0,f0,c-,520]
StrW vg1:u [vg2,-,s1,x0,f0,c-,512]
StrX pg32:u [vg2,-,s1,x0,f0,c-,528]
StrX pg32:u [vg2,-,s1,x0,f0,c-,536]
StrW vg1:u [vg2,-,s1,x0,f0,c-,528]
StrX pg32:u [vg2,-,s1,x0,f0,c-,544]
StrX pg32:u [vg2,-,s1,x0,f0,c-,552]
StrW vg1:u [vg2,-,s1,x0,f0,c-,544]
StrX pg32:u [vg2,-,s1,x0,f0,c-,560]
StrX pg32:u [vg2,-,s1,x0,f0,c-,568]
StrW vg1:u [vg2,-,s1,x0,f0,c-,560]
StrX pg32:u [vg2,-,s1,x0,f0,c-,576]
StrX pg32:u [vg2,-,s1,x0,f0,c-,584]
StrW vg1:u [vg2,-,s1,x0,f0,c-,576]
StrX pg32:u [vg2,-,s1,x0,f0,c-,592]
StrX pg32:u [vg2,-,s1,x0,f0,c-,600]
StrW vg1:u [vg2,-,s1,x0,f0,c-,592]
StrX pg32:u [vg2,-,s1,x0,f0,c-,608]
StrX pg32:u [vg2,-,s1,x0,f0,c-,616]
StrW vg1:u [vg2,-,s1,x0,f0,c-,608]
StrX pg32:u [vg2,-,s1,x0,f0,c-,624]
StrX pg32:u [vg2,-,s1,x0,f0,c-,632]
StrW vg1:u [vg2,-,s1,x0,f0,c-,624]
StrX pg32:u [vg2,-,s1,x0,f0,c-,640]
StrX pg32:u [vg2,-,s1,x0,f0,c-,648]
StrW vg1:u [vg2,-,s1,x0,f0,c-,640]
StrX pg32:u [vg2,-,s1,x0,f0,c-,656]
StrX pg32:u [vg2,-,s1,x0,f0,c-,664]
StrW vg1:u [vg2,-,s1,x0,f0,c-,656]
StrX pg32:u [vg2,-,s1,x0,f0,c-,672]
StrX pg32:u [vg2,-,s1,x0,f0,c-,680]
StrW vg1:u [vg2,-,s1,x0,f0,c-,672]
StrX pg32:u [vg2,-,s1,x0,f0,c-,688]
StrX pg32:u [vg2,-,s1,x0,f0,c-,696]
StrW vg1:u [vg2,-,s1,x0,f0,c-,688]
StrX pg32:u [vg2,-,s1,x0,f0,c-,704]
StrX pg32:u [vg2,-,s1,x0,f0,c-,712]
StrW vg1:u [vg2,-,s1,x0,f0,c-,704]
StrX pg32:u [vg2,-,s1,x0,f0,c-,720]
StrX pg32:u [vg2,-,s1,x0,f0,c-,728]
StrW vg1:u [vg2,-,s1,x0,f0,c-,720]
StrX pg32:u [vg2,-,s1,x0,f0,c-,736]
StrX pg32:u [vg2,-,s1,x0,f0,c-,744]
StrW vg1:u [vg2,-,s1,x0,f0,c-,736]
StrX pg32:u [vg2,-,s1,x0,f0,c-,752]
StrX pg32:u [vg2,-,s1,x0,f0,c-,760]
StrW vg1:u [vg2,-,s1,x0,f0,c-,752]
StrX pg32:u [vg2,-,s1,x0,f0,c-,768]
StrX pg32:u [vg2,-,s1,x0,f0,c-,776]
StrW vg1:u [vg2,-,s1,x0,f0,c-,768]
StrX pg32:u [vg2,-,s1,x0,f0,c-,784]
StrX pg32:u [vg2,-,s1,x0,f0,c-,792]
StrW vg1:u [vg2,-,s1,x0,f0,c-,784]
StrX pg32:u [vg2,-,s1,x0,f0,c-,800]
StrX pg32:u [vg2,-,s1,x0,f0,c-,808]
StrW vg1:u [vg2,-,s1,x0,f0,c-,800]
StrX pg32:u [vg2,-,s1,x0,f0,c-,816]
StrX pg32:u [vg2,-,s1,x0,f0,c-,824]
StrW vg1:u [vg2,-,s1,x0,f0,c-,816]
StrX pg32:u [vg2,-,s1,x0,f0,c-,832]
StrX pg32:u [vg2,-,s1,x0,f0,c-,840]
StrW vg1:u [vg2,-,s1,x0,f0,c-,832]
StrX pg32:u [vg2,-,s1,x0,f0,c-,848]
StrX pg32:u [vg2,-,s1,x0,f0,c-,856]
StrW vg1:u [vg2,-,s1,x0,f0,c-,848]
StrX pg32:u [vg2,-,s1,x0,f0,c-,864]
StrX pg32:u [vg2,-,s1,x0,f0,c-,872]
StrW vg1:u [vg2,-,s1,x0,f0,c-,864]
StrX pg32:u [vg2,-,s1,x0,f0,c-,880]
StrX pg32:u [vg2,-,s1,x0,f0,c-,888]
StrW vg1:u [vg2,-,s1,x0,f0,c-,880]
StrX pg32:u [vg2,-,s1,x0,f0,c-,896]
StrX pg32:u [vg2,-,s1,x0,f0,c-,904]
StrW vg1:u [vg2,-,s1,x0,f0,c-,896]
StrX pg32:u [vg2,-,s1,x0,f0,c-,912]
StrX pg32:u [vg2,-,s1,x0,f0,c-,920]
StrW vg1:u [vg2,-,s1,x0,f0,c-,912]
StrX pg32:u [vg2,-,s1,x0,f0,c-,928]
StrX pg32:u [vg2,-,s1,x0,f0,c-,936]
StrW vg1:u [vg2,-,s1,x0,f0,c-,928]
StrX pg32:u [vg2,-,s1,x0,f0,c-,944]
StrX pg32:u [vg2,-,s1,x0,f0,c-,952]
StrW vg1:u [vg2,-,s1,x0,f0,c-,944]
StrX pg32:u [vg2,-,s1,x0,f0,c-,960]
StrX pg32:u [vg2,-,s1,x0,f0,c-,968]
StrW vg1:u [vg2,-,s1,x0,f0,c-,960]
StrX pg32:u [vg2,-,s1,x0,f0,c-,976]
StrX pg32:u [vg2,-,s1,x0,f0,c-,984]
StrW vg1:u [vg2,-,s1,x0,f0,c-,976]
StrX pg32:u [vg2,-,s1,x0,f0,c-,992]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1000]
StrW vg1:u [vg2,-,s1,x0,f0,c-,992]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1008]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1016]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1008]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1024]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1032]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1024]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1040]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1048]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1040]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1056]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1064]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1056]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1072]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1080]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1072]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1088]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1096]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1088]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1104]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1112]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1104]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1120]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1128]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1120]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1136]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1144]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1136]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1152]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1160]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1152]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1168]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1176]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1168]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1184]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1192]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1184]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1200]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1208]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1200]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1216]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1224]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1216]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1232]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1240]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1232]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1248]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1256]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1248]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1264]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1272]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1264]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1280]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1288]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1280]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1296]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1304]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1296]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1312]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1320]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1312]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1328]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1336]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1328]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1344]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1352]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1344]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1360]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1368]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1360]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1376]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1384]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1376]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1392]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1400]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1392]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1408]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1416]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1408]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1424]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1432]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1424]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1440]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1448]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1440]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1456]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1464]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1456]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1472]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1480]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1472]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1488]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1496]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1488]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1504]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1512]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1504]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1520]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1528]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1520]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1536]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1544]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1536]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1552]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1560]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1552]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1568]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1576]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1568]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1584]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1592]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1584]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1600]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1608]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1600]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1616]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1624]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1616]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1632]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1640]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1632]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1648]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1656]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1648]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1664]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1672]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1664]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1680]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1688]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1680]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1696]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1704]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1696]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1712]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1720]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1712]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1728]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1736]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1728]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1744]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1752]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1744]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1760]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1768]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1760]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1776]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1784]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1776]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1792]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1800]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1792]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1808]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1816]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1808]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1824]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1832]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1824]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1840]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1848]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1840]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1856]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1864]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1856]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1872]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1880]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1872]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1888]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1896]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1888]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1904]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1912]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1904]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1920]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1928]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1920]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1936]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1944]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1936]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1952]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1960]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1952]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1968]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1976]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1968]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1984]
StrX pg32:u [vg2,-,s1,x0,f0,c-,1992]
StrW vg1:u [vg2,-,s1,x0,f0,c-,1984]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2000]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2008]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2000]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2016]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2024]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2016]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2032]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2040]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2032]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2048]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2056]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2048]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2064]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2072]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2064]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2080]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2088]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2080]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2096]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2104]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2096]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2112]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2120]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2112]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2128]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2136]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2128]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2144]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2152]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2144]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2160]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2168]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2160]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2176]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2184]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2176]
)text" R"text(StrX pg32:u [vg2,-,s1,x0,f0,c-,2192]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2200]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2192]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2208]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2216]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2208]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2224]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2232]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2224]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2240]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2248]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2240]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2256]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2264]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2256]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2272]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2280]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2272]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2288]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2296]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2288]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2304]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2312]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2304]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2320]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2328]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2320]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2336]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2344]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2336]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2352]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2360]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2352]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2368]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2376]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2368]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2384]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2392]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2384]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2400]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2408]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2400]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2416]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2424]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2416]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2432]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2440]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2432]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2448]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2456]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2448]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2464]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2472]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2464]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2480]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2488]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2480]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2496]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2504]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2496]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2512]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2520]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2512]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2528]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2536]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2528]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2544]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2552]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2544]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2560]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2568]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2560]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2576]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2584]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2576]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2592]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2600]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2592]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2608]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2616]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2608]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2624]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2632]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2624]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2640]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2648]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2640]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2656]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2664]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2656]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2672]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2680]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2672]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2688]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2696]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2688]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2704]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2712]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2704]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2720]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2728]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2720]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2736]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2744]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2736]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2752]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2760]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2752]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2768]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2776]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2768]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2784]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2792]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2784]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2800]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2808]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2800]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2816]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2824]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2816]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2832]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2840]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2832]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2848]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2856]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2848]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2864]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2872]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2864]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2880]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2888]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2880]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2896]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2904]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2896]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2912]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2920]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2912]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2928]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2936]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2928]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2944]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2952]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2944]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2960]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2968]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2960]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2976]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2984]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2976]
StrX pg32:u [vg2,-,s1,x0,f0,c-,2992]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3000]
StrW vg1:u [vg2,-,s1,x0,f0,c-,2992]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3008]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3016]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3008]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3024]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3032]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3024]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3040]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3048]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3040]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3056]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3064]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3056]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3072]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3080]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3072]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3088]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3096]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3088]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3104]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3112]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3104]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3120]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3128]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3120]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3136]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3144]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3136]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3152]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3160]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3152]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3168]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3176]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3168]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3184]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3192]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3184]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3200]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3208]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3200]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3216]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3224]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3216]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3232]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3240]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3232]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3248]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3256]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3248]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3264]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3272]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3264]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3280]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3288]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3280]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3296]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3304]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3296]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3312]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3320]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3312]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3328]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3336]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3328]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3344]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3352]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3344]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3360]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3368]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3360]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3376]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3384]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3376]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3392]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3400]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3392]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3408]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3416]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3408]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3424]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3432]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3424]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3440]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3448]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3440]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3456]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3464]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3456]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3472]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3480]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3472]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3488]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3496]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3488]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3504]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3512]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3504]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3520]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3528]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3520]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3536]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3544]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3536]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3552]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3560]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3552]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3568]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3576]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3568]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3584]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3592]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3584]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3600]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3608]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3600]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3616]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3624]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3616]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3632]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3640]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3632]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3648]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3656]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3648]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3664]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3672]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3664]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3680]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3688]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3680]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3696]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3704]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3696]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3712]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3720]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3712]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3728]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3736]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3728]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3744]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3752]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3744]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3760]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3768]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3760]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3776]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3784]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3776]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3792]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3800]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3792]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3808]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3816]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3808]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3824]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3832]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3824]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3840]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3848]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3840]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3856]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3864]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3856]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3872]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3880]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3872]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3888]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3896]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3888]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3904]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3912]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3904]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3920]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3928]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3920]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3936]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3944]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3936]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3952]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3960]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3952]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3968]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3976]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3968]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3984]
StrX pg32:u [vg2,-,s1,x0,f0,c-,3992]
StrW vg1:u [vg2,-,s1,x0,f0,c-,3984]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4000]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4008]
StrW vg1:u [vg2,-,s1,x0,f0,c-,4000]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4016]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4024]
StrW vg1:u [vg2,-,s1,x0,f0,c-,4016]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4032]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4040]
StrW vg1:u [vg2,-,s1,x0,f0,c-,4032]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4048]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4056]
StrW vg1:u [vg2,-,s1,x0,f0,c-,4048]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4064]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4072]
StrW vg1:u [vg2,-,s1,x0,f0,c-,4064]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4080]
StrX pg32:u [vg2,-,s1,x0,f0,c-,4088]
StrW vg1:u [vg2,-,s1,x0,f0,c-,4080]
MoveConstant vg3:d #4096 #1
AddX vg4:d vg2:u vg3:u
StrX pg32:u [vg4,-,s1,x0,f0,c-,0]
StrX pg32:u [vg4,-,s1,x0,f0,c-,8]
StrW vg1:u [vg4,-,s1,x0,f0,c-,0]
MoveConstant vg5:d #4112 #1
AddX vg6:d vg2:u vg5:u
StrX pg32:u [vg6,-,s1,x0,f0,c-,0]
StrX pg32:u [vg6,-,s1,x0,f0,c-,8]
StrW vg1:u [vg6,-,s1,x0,f0,c-,0]
MoveConstant vg7:d #4128 #1
AddX vg8:d vg2:u vg7:u
StrX pg32:u [vg8,-,s1,x0,f0,c-,0]
StrX pg32:u [vg8,-,s1,x0,f0,c-,8]
StrW vg1:u [vg8,-,s1,x0,f0,c-,0]
MoveConstant vg9:d #4144 #1
AddX vg10:d vg2:u vg9:u
StrX pg32:u [vg10,-,s1,x0,f0,c-,0]
StrX pg32:u [vg10,-,s1,x0,f0,c-,8]
StrW vg1:u [vg10,-,s1,x0,f0,c-,0]
MoveConstant vg11:d #4160 #1
AddX vg12:d vg2:u vg11:u
StrX pg32:u [vg12,-,s1,x0,f0,c-,0]
StrX pg32:u [vg12,-,s1,x0,f0,c-,8]
StrW vg1:u [vg12,-,s1,x0,f0,c-,0]
MoveConstant vg13:d #4176 #1
AddX vg14:d vg2:u vg13:u
StrX pg32:u [vg14,-,s1,x0,f0,c-,0]
StrX pg32:u [vg14,-,s1,x0,f0,c-,8]
StrW vg1:u [vg14,-,s1,x0,f0,c-,0]
MoveConstant vg15:d #4192 #1
AddX vg16:d vg2:u vg15:u
StrX pg32:u [vg16,-,s1,x0,f0,c-,0]
StrX pg32:u [vg16,-,s1,x0,f0,c-,8]
StrW vg1:u [vg16,-,s1,x0,f0,c-,0]
MoveConstant vg17:d #4208 #1
AddX vg18:d vg2:u vg17:u
StrX pg32:u [vg18,-,s1,x0,f0,c-,0]
StrX pg32:u [vg18,-,s1,x0,f0,c-,8]
StrW vg1:u [vg18,-,s1,x0,f0,c-,0]
MoveConstant vg19:d #4224 #1
AddX vg20:d vg2:u vg19:u
StrX pg32:u [vg20,-,s1,x0,f0,c-,0]
StrX pg32:u [vg20,-,s1,x0,f0,c-,8]
StrW vg1:u [vg20,-,s1,x0,f0,c-,0]
MoveConstant vg21:d #4240 #1
AddX vg22:d vg2:u vg21:u
StrX pg32:u [vg22,-,s1,x0,f0,c-,0]
StrX pg32:u [vg22,-,s1,x0,f0,c-,8]
StrW vg1:u [vg22,-,s1,x0,f0,c-,0]
MoveConstant vg23:d #4256 #1
AddX vg24:d vg2:u vg23:u
StrX pg32:u [vg24,-,s1,x0,f0,c-,0]
StrX pg32:u [vg24,-,s1,x0,f0,c-,8]
StrW vg1:u [vg24,-,s1,x0,f0,c-,0]
MoveConstant vg25:d #4272 #1
AddX vg26:d vg2:u vg25:u
StrX pg32:u [vg26,-,s1,x0,f0,c-,0]
StrX pg32:u [vg26,-,s1,x0,f0,c-,8]
StrW vg1:u [vg26,-,s1,x0,f0,c-,0]
MoveConstant vg27:d #4288 #1
)text" R"text(AddX vg28:d vg2:u vg27:u
StrX pg32:u [vg28,-,s1,x0,f0,c-,0]
StrX pg32:u [vg28,-,s1,x0,f0,c-,8]
StrW vg1:u [vg28,-,s1,x0,f0,c-,0]
MoveConstant vg29:d #4304 #1
AddX vg30:d vg2:u vg29:u
StrX pg32:u [vg30,-,s1,x0,f0,c-,0]
StrX pg32:u [vg30,-,s1,x0,f0,c-,8]
StrW vg1:u [vg30,-,s1,x0,f0,c-,0]
MoveConstant vg31:d #4320 #1
AddX vg32:d vg2:u vg31:u
StrX pg32:u [vg32,-,s1,x0,f0,c-,0]
StrX pg32:u [vg32,-,s1,x0,f0,c-,8]
StrW vg1:u [vg32,-,s1,x0,f0,c-,0]
MoveConstant vg33:d #4336 #1
AddX vg34:d vg2:u vg33:u
StrX pg32:u [vg34,-,s1,x0,f0,c-,0]
StrX pg32:u [vg34,-,s1,x0,f0,c-,8]
StrW vg1:u [vg34,-,s1,x0,f0,c-,0]
MoveConstant vg35:d #4352 #1
AddX vg36:d vg2:u vg35:u
StrX pg32:u [vg36,-,s1,x0,f0,c-,0]
StrX pg32:u [vg36,-,s1,x0,f0,c-,8]
StrW vg1:u [vg36,-,s1,x0,f0,c-,0]
MoveConstant vg37:d #4368 #1
AddX vg38:d vg2:u vg37:u
StrX pg32:u [vg38,-,s1,x0,f0,c-,0]
StrX pg32:u [vg38,-,s1,x0,f0,c-,8]
StrW vg1:u [vg38,-,s1,x0,f0,c-,0]
MoveConstant vg39:d #4384 #1
AddX vg40:d vg2:u vg39:u
StrX pg32:u [vg40,-,s1,x0,f0,c-,0]
StrX pg32:u [vg40,-,s1,x0,f0,c-,8]
StrW vg1:u [vg40,-,s1,x0,f0,c-,0]
MoveConstant vg41:d #4400 #1
AddX vg42:d vg2:u vg41:u
StrX pg32:u [vg42,-,s1,x0,f0,c-,0]
StrX pg32:u [vg42,-,s1,x0,f0,c-,8]
StrW vg1:u [vg42,-,s1,x0,f0,c-,0]
MoveConstant vg43:d #4416 #1
AddX vg44:d vg2:u vg43:u
StrX pg32:u [vg44,-,s1,x0,f0,c-,0]
StrX pg32:u [vg44,-,s1,x0,f0,c-,8]
StrW vg1:u [vg44,-,s1,x0,f0,c-,0]
MoveConstant vg45:d #4432 #1
AddX vg46:d vg2:u vg45:u
StrX pg32:u [vg46,-,s1,x0,f0,c-,0]
StrX pg32:u [vg46,-,s1,x0,f0,c-,8]
StrW vg1:u [vg46,-,s1,x0,f0,c-,0]
MoveConstant vg47:d #4448 #1
AddX vg48:d vg2:u vg47:u
StrX pg32:u [vg48,-,s1,x0,f0,c-,0]
StrX pg32:u [vg48,-,s1,x0,f0,c-,8]
StrW vg1:u [vg48,-,s1,x0,f0,c-,0]
MoveConstant vg49:d #4464 #1
AddX vg50:d vg2:u vg49:u
StrX pg32:u [vg50,-,s1,x0,f0,c-,0]
StrX pg32:u [vg50,-,s1,x0,f0,c-,8]
StrW vg1:u [vg50,-,s1,x0,f0,c-,0]
MoveConstant vg51:d #4480 #1
AddX vg52:d vg2:u vg51:u
StrX pg32:u [vg52,-,s1,x0,f0,c-,0]
StrX pg32:u [vg52,-,s1,x0,f0,c-,8]
StrW vg1:u [vg52,-,s1,x0,f0,c-,0]
MoveConstant vg53:d #4496 #1
AddX vg54:d vg2:u vg53:u
StrX pg32:u [vg54,-,s1,x0,f0,c-,0]
StrX pg32:u [vg54,-,s1,x0,f0,c-,8]
StrW vg1:u [vg54,-,s1,x0,f0,c-,0]
MoveConstant vg55:d #4512 #1
AddX vg56:d vg2:u vg55:u
StrX pg32:u [vg56,-,s1,x0,f0,c-,0]
StrX pg32:u [vg56,-,s1,x0,f0,c-,8]
StrW vg1:u [vg56,-,s1,x0,f0,c-,0]
MoveConstant vg57:d #4528 #1
AddX vg58:d vg2:u vg57:u
StrX pg32:u [vg58,-,s1,x0,f0,c-,0]
StrX pg32:u [vg58,-,s1,x0,f0,c-,8]
StrW vg1:u [vg58,-,s1,x0,f0,c-,0]
MoveConstant vg59:d #4544 #1
AddX vg60:d vg2:u vg59:u
StrX pg32:u [vg60,-,s1,x0,f0,c-,0]
StrX pg32:u [vg60,-,s1,x0,f0,c-,8]
StrW vg1:u [vg60,-,s1,x0,f0,c-,0]
MoveConstant vg61:d #4560 #1
AddX vg62:d vg2:u vg61:u
StrX pg32:u [vg62,-,s1,x0,f0,c-,0]
StrX pg32:u [vg62,-,s1,x0,f0,c-,8]
StrW vg1:u [vg62,-,s1,x0,f0,c-,0]
MoveConstant vg63:d #4576 #1
AddX vg64:d vg2:u vg63:u
StrX pg32:u [vg64,-,s1,x0,f0,c-,0]
StrX pg32:u [vg64,-,s1,x0,f0,c-,8]
StrW vg1:u [vg64,-,s1,x0,f0,c-,0]
MoveConstant vg65:d #4592 #1
AddX vg66:d vg2:u vg65:u
StrX pg32:u [vg66,-,s1,x0,f0,c-,0]
StrX pg32:u [vg66,-,s1,x0,f0,c-,8]
StrW vg1:u [vg66,-,s1,x0,f0,c-,0]
MoveConstant vg67:d #4608 #1
AddX vg68:d vg2:u vg67:u
StrX pg32:u [vg68,-,s1,x0,f0,c-,0]
StrX pg32:u [vg68,-,s1,x0,f0,c-,8]
StrW vg1:u [vg68,-,s1,x0,f0,c-,0]
MoveConstant vg69:d #4624 #1
AddX vg70:d vg2:u vg69:u
StrX pg32:u [vg70,-,s1,x0,f0,c-,0]
StrX pg32:u [vg70,-,s1,x0,f0,c-,8]
StrW vg1:u [vg70,-,s1,x0,f0,c-,0]
MoveConstant vg71:d #4640 #1
AddX vg72:d vg2:u vg71:u
StrX pg32:u [vg72,-,s1,x0,f0,c-,0]
StrX pg32:u [vg72,-,s1,x0,f0,c-,8]
StrW vg1:u [vg72,-,s1,x0,f0,c-,0]
MoveConstant vg73:d #4656 #1
AddX vg74:d vg2:u vg73:u
StrX pg32:u [vg74,-,s1,x0,f0,c-,0]
StrX pg32:u [vg74,-,s1,x0,f0,c-,8]
StrW vg1:u [vg74,-,s1,x0,f0,c-,0]
MoveConstant vg75:d #4672 #1
AddX vg76:d vg2:u vg75:u
StrX pg32:u [vg76,-,s1,x0,f0,c-,0]
StrX pg32:u [vg76,-,s1,x0,f0,c-,8]
StrW vg1:u [vg76,-,s1,x0,f0,c-,0]
MoveConstant vg77:d #4688 #1
AddX vg78:d vg2:u vg77:u
StrX pg32:u [vg78,-,s1,x0,f0,c-,0]
StrX pg32:u [vg78,-,s1,x0,f0,c-,8]
StrW vg1:u [vg78,-,s1,x0,f0,c-,0]
MoveConstant vg79:d #4704 #1
AddX vg80:d vg2:u vg79:u
StrX pg32:u [vg80,-,s1,x0,f0,c-,0]
StrX pg32:u [vg80,-,s1,x0,f0,c-,8]
StrW vg1:u [vg80,-,s1,x0,f0,c-,0]
MoveConstant vg81:d #4720 #1
AddX vg82:d vg2:u vg81:u
StrX pg32:u [vg82,-,s1,x0,f0,c-,0]
StrX pg32:u [vg82,-,s1,x0,f0,c-,8]
StrW vg1:u [vg82,-,s1,x0,f0,c-,0]
MoveConstant vg83:d #4736 #1
AddX vg84:d vg2:u vg83:u
StrX pg32:u [vg84,-,s1,x0,f0,c-,0]
StrX pg32:u [vg84,-,s1,x0,f0,c-,8]
StrW vg1:u [vg84,-,s1,x0,f0,c-,0]
MoveConstant vg85:d #4752 #1
AddX vg86:d vg2:u vg85:u
StrX pg32:u [vg86,-,s1,x0,f0,c-,0]
StrX pg32:u [vg86,-,s1,x0,f0,c-,8]
StrW vg1:u [vg86,-,s1,x0,f0,c-,0]
MoveConstant vg87:d #4768 #1
AddX vg88:d vg2:u vg87:u
StrX pg32:u [vg88,-,s1,x0,f0,c-,0]
StrX pg32:u [vg88,-,s1,x0,f0,c-,8]
StrW vg1:u [vg88,-,s1,x0,f0,c-,0]
MoveConstant vg89:d #4784 #1
AddX vg90:d vg2:u vg89:u
StrX pg32:u [vg90,-,s1,x0,f0,c-,0]
StrX pg32:u [vg90,-,s1,x0,f0,c-,8]
StrW vg1:u [vg90,-,s1,x0,f0,c-,0]
MoveConstant vg91:d #547 #1
MoveConstant vg92:d #0 #1
MoveConstant vg93:d #300 #1
OrrX vg94:d pg32:u pg28:u
OrrX vg95:d pg32:u pg27:u
CallStub #26 vg94:u vg95:u vg91:u vg92:u vg93:u #0 #0 #0 ?6 vg96:d vg97:d
TrapIfPending vg96:u
LdrX vg98:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg99:d vg100:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg101:d vg100:u #1 #0
AddImmediateX vg102:d vg99:u #302 #0
StpX vg102:u vg101:u [pg28,-,s1,x0,f0,c-,16]
Return vg97:u #0 #0 #0
)text" },
    { "array.new_data",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg2,-,s1,x0,f0,c-,0]
StrX pg32:u [vg2,-,s1,x0,f0,c-,8]
StrW vg1:u [vg2,-,s1,x0,f0,c-,0]
StrX pg32:u [vg2,-,s1,x0,f0,c-,16]
StrX pg32:u [vg2,-,s1,x0,f0,c-,24]
StrW vg1:u [vg2,-,s1,x0,f0,c-,16]
MoveConstant vg3:d #548 #1
MoveConstant vg4:d #0 #1
MoveConstant vg5:d #0 #1
OrrX vg6:d pg32:u pg28:u
OrrX vg7:d pg32:u pg27:u
CallStub #26 vg6:u vg7:u vg3:u vg4:u vg5:u #0 #0 #0 ?6 vg8:d vg9:d
TrapIfPending vg8:u
LdrX vg10:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #4 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return vg9:u #0 #0 #0
)text" },
    { "array.new_elem",
      R"text(Entry #1 #1 #4
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
B L1
LdrX vg2:d [pg28,-,s1,x0,f0,c-,80]
StrX pg32:u [vg2,-,s1,x0,f0,c-,0]
StrX pg32:u [vg2,-,s1,x0,f0,c-,8]
StrW vg1:u [vg2,-,s1,x0,f0,c-,0]
StrX pg32:u [vg2,-,s1,x0,f0,c-,16]
StrX pg32:u [vg2,-,s1,x0,f0,c-,24]
StrW vg1:u [vg2,-,s1,x0,f0,c-,16]
MoveConstant vg3:d #549 #1
MoveConstant vg4:d #1 #1
MoveConstant vg5:d #0 #1
OrrX vg6:d pg32:u pg28:u
OrrX vg7:d pg32:u pg27:u
CallStub #26 vg6:u vg7:u vg3:u vg4:u vg5:u #0 #0 #0 ?6 vg8:d vg9:d
TrapIfPending vg8:u
LdrX vg10:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg11:d vg12:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg13:d vg12:u #1 #0
AddImmediateX vg14:d vg11:u #4 #0
StpX vg14:u vg13:u [pg28,-,s1,x0,f0,c-,16]
Return vg9:u #0 #0 #0
)text" },
    { "array.fill",
      R"text(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg4:d vg1:u #0 #15
StrX vg4:u [vg3,-,s1,x0,f0,c-,0]
UbfmX vg5:d vg1:u #32 #63
StrX vg5:u [vg3,-,s1,x0,f0,c-,8]
StrX pg32:u [vg3,-,s1,x0,f0,c-,16]
StrX pg32:u [vg3,-,s1,x0,f0,c-,24]
StrW vg2:u [vg3,-,s1,x0,f0,c-,16]
StrX pg32:u [vg3,-,s1,x0,f0,c-,32]
StrX pg32:u [vg3,-,s1,x0,f0,c-,40]
StrW vg2:u [vg3,-,s1,x0,f0,c-,32]
StrX pg32:u [vg3,-,s1,x0,f0,c-,48]
StrX pg32:u [vg3,-,s1,x0,f0,c-,56]
StrW vg2:u [vg3,-,s1,x0,f0,c-,48]
MoveConstant vg6:d #555 #1
MoveConstant vg7:d #0 #1
MoveConstant vg8:d #0 #1
OrrX vg9:d pg32:u pg28:u
OrrX vg10:d pg32:u pg27:u
CallStub #27 vg9:u vg10:u vg6:u vg7:u vg8:u #0 #0 #0 ?6 vg11:d vg12:d
TrapIfPending vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #7 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)text" },
    { "array.init_data",
      R"text(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg4:d vg1:u #0 #15
StrX vg4:u [vg3,-,s1,x0,f0,c-,0]
UbfmX vg5:d vg1:u #32 #63
StrX vg5:u [vg3,-,s1,x0,f0,c-,8]
StrX pg32:u [vg3,-,s1,x0,f0,c-,16]
StrX pg32:u [vg3,-,s1,x0,f0,c-,24]
StrW vg2:u [vg3,-,s1,x0,f0,c-,16]
StrX pg32:u [vg3,-,s1,x0,f0,c-,32]
StrX pg32:u [vg3,-,s1,x0,f0,c-,40]
StrW vg2:u [vg3,-,s1,x0,f0,c-,32]
StrX pg32:u [vg3,-,s1,x0,f0,c-,48]
StrX pg32:u [vg3,-,s1,x0,f0,c-,56]
StrW vg2:u [vg3,-,s1,x0,f0,c-,48]
MoveConstant vg6:d #557 #1
MoveConstant vg7:d #0 #1
MoveConstant vg8:d #0 #1
OrrX vg9:d pg32:u pg28:u
OrrX vg10:d pg32:u pg27:u
CallStub #27 vg9:u vg10:u vg6:u vg7:u vg8:u #0 #0 #0 ?6 vg11:d vg12:d
TrapIfPending vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #7 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)text" },
    { "array.init_elem",
      R"text(Entry #1 #1 #7
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
B L1
LdrX vg3:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg4:d vg1:u #0 #15
StrX vg4:u [vg3,-,s1,x0,f0,c-,0]
UbfmX vg5:d vg1:u #32 #63
StrX vg5:u [vg3,-,s1,x0,f0,c-,8]
StrX pg32:u [vg3,-,s1,x0,f0,c-,16]
StrX pg32:u [vg3,-,s1,x0,f0,c-,24]
StrW vg2:u [vg3,-,s1,x0,f0,c-,16]
StrX pg32:u [vg3,-,s1,x0,f0,c-,32]
StrX pg32:u [vg3,-,s1,x0,f0,c-,40]
StrW vg2:u [vg3,-,s1,x0,f0,c-,32]
StrX pg32:u [vg3,-,s1,x0,f0,c-,48]
StrX pg32:u [vg3,-,s1,x0,f0,c-,56]
StrW vg2:u [vg3,-,s1,x0,f0,c-,48]
MoveConstant vg6:d #558 #1
MoveConstant vg7:d #1 #1
MoveConstant vg8:d #0 #1
OrrX vg9:d pg32:u pg28:u
OrrX vg10:d pg32:u pg27:u
CallStub #27 vg9:u vg10:u vg6:u vg7:u vg8:u #0 #0 #0 ?6 vg11:d vg12:d
TrapIfPending vg11:u
LdrX vg13:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg14:d vg15:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg16:d vg15:u #1 #0
AddImmediateX vg17:d vg14:u #7 #0
StpX vg17:u vg16:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
)text" },
