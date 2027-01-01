// Since #576 the interrupt is read at offset 7, its step word's last byte (runtime::Interrupter).
    { "copy i8",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #0
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #0
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #65535 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #0 #63
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #0
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #0
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #11 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
    { "copy i16",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #1
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #1
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #32767 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #63 #62
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #1
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #1
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #11 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
    { "copy i32",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #2
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #2
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #16383 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #62 #61
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #2
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #2
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #11 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
    { "copy i32 unguarded",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #2
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #2
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #16383 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #62 #61
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #2
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #2
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #11 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
    { "copy i32 barrier",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #2
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #2
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #16383 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #62 #61
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #2
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #2
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #11 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
    { "copy f64",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #3
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #3
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #8191 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #61 #60
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #3
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #3
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #11 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
    { "copy v128",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #4
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #4
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #4095 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #60 #59
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #4
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #4
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #11 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
    { "copy both checked",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
SubsW pg32:d vg3:u vg19:u
TrapIf #2 #23
CselW vg20:d vg3:u pg32:u #3
AddShiftedX vg21:d vg16:u vg20:u #0 #3
AddImmediateX vg22:d vg21:u #24 #0
SubsX pg32:d vg22:u vg9:u
TrapIf #8 #28
AddShiftedX vg23:d vg7:u vg20:u #0 #3
AddExtendedX vg24:d vg23:u vg15:u #2
LdurX vg25:d [vg24,-,s1,x0,f0,c-,16]
AddShiftedX vg26:d vg11:u vg14:u #0 #3
AddImmediateX vg27:d vg26:u #16 #0
SubsX pg32:d vg27:u vg9:u
TrapIf #8 #28
AddShiftedX vg28:d vg16:u vg19:u #0 #3
AddImmediateX vg29:d vg28:u #16 #0
SubsX pg32:d vg29:u vg9:u
TrapIf #8 #28
OrrW vg30:d pg32:u vg3:u
OrrW vg31:d pg32:u vg4:u
OrrW vg32:d pg32:u vg5:u
AddX vg33:d vg30:u vg32:u
SubsX pg32:d vg33:u vg14:u
CsincW vg34:d pg32:u pg32:u #8
AddX vg35:d vg31:u vg32:u
SubsX pg32:d vg35:u vg19:u
CsincW vg36:d pg32:u pg32:u #8
SubImmediateX vg37:d vg32:u #1 #0
MoveConstant vg38:d #8191 #1
SubsX pg32:d vg37:u vg38:u
CsincW vg39:d pg32:u pg32:u #8
LdrX vg40:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg40:u #0 #0
CsincW vg41:d pg32:u pg32:u #0
LdrX vg42:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg43:d [vg42,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg43:u #0 #0
CsincW vg44:d pg32:u pg32:u #1
AndW vg45:d vg34:u vg36:u
AndW vg46:d vg45:u vg39:u
AndW vg47:d vg46:u vg41:u
AndW vg48:d vg47:u vg44:u
SubX vg49:d vg40:u vg48:u
StrX vg49:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg50:d vg32:u #61 #60
SubsImmediateW pg32:d vg48:u #0 #0
CselX vg51:d vg50:u pg32:u #1
AddShiftedX vg52:d vg10:u vg30:u #0 #3
AddImmediateX vg53:d vg52:u #16 #0
AddShiftedX vg54:d vg15:u vg31:u #0 #3
AddImmediateX vg55:d vg54:u #16 #0
OrrX vg56:d pg32:u pg28:u
OrrX vg57:d pg32:u pg27:u
CallStub #29 vg56:u vg57:u vg53:u vg55:u vg51:u #0 #0 #0 ?6 vg58:d vg59:d
TrapIfPending vg58:u
CbnzW vg48:u L3
B L4
LdrX vg72:d [pg28,-,s1,x0,f0,c-,8]
LdrX vg73:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg74:d [vg73,-,s1,x0,f0,c-,0]
LdrW vg75:d [vg73,-,s1,x0,f0,c-,8]
LdrX vg76:d [vg73,-,s1,x0,f0,c-,16]
UbfmX vg77:d vg2:u #32 #63
SubW vg78:d vg77:u vg75:u
AddImmediateX vg79:d vg78:u #16 #0
SubsX pg32:d vg79:u vg76:u
TrapIf #8 #28
AddExtendedX vg80:d vg74:u vg77:u #2
LdrW vg81:d [vg80,-,s1,x0,f0,c-,8]
LdpX vg82:d vg83:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg84:d vg83:u #1 #0
AddImmediateX vg85:d vg82:u #11 #0
StpX vg85:u vg84:u [pg28,-,s1,x0,f0,c-,16]
Return vg81:u #0 #0 #0
B L2
LdrX vg60:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg61:d vg1:u #0 #15
StrX vg61:u [vg60,-,s1,x0,f0,c-,0]
UbfmX vg62:d vg1:u #32 #63
StrX vg62:u [vg60,-,s1,x0,f0,c-,8]
StrX pg32:u [vg60,-,s1,x0,f0,c-,16]
StrX pg32:u [vg60,-,s1,x0,f0,c-,24]
StrW vg3:u [vg60,-,s1,x0,f0,c-,16]
UbfmX vg63:d vg2:u #0 #15
StrX vg63:u [vg60,-,s1,x0,f0,c-,32]
UbfmX vg64:d vg2:u #32 #63
StrX vg64:u [vg60,-,s1,x0,f0,c-,40]
StrX pg32:u [vg60,-,s1,x0,f0,c-,48]
StrX pg32:u [vg60,-,s1,x0,f0,c-,56]
StrW vg4:u [vg60,-,s1,x0,f0,c-,48]
StrX pg32:u [vg60,-,s1,x0,f0,c-,64]
StrX pg32:u [vg60,-,s1,x0,f0,c-,72]
StrW vg5:u [vg60,-,s1,x0,f0,c-,64]
MoveConstant vg65:d #556 #1
MoveConstant vg66:d #0 #1
MoveConstant vg67:d #0 #1
OrrX vg68:d pg32:u pg28:u
OrrX vg69:d pg32:u pg27:u
CallStub #27 vg68:u vg69:u vg65:u vg66:u vg67:u #0 #0 #0 ?6 vg70:d vg71:d
TrapIfPending vg70:u
B L2
)text" },
    { "copy source checked",
      R"text(Entry #1 #1 #11
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
OrrX vg5:d pg32:u pg4:u
B L1
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg2:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
UbfmX vg15:d vg1:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg16:u vg19:u #0 #1
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg11:u vg14:u #0 #1
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg3:u
OrrW vg25:d pg32:u vg4:u
OrrW vg26:d pg32:u vg5:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg19:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg14:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #32767 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #63 #62
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg15:u vg24:u #0 #1
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg10:u vg25:u #0 #1
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #11 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg3:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg4:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg5:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
    { "copy within one array",
      R"text(Entry #1 #1 #10
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
OrrX vg4:d pg32:u pg3:u
B L1
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
LdrX vg5:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg6:d [vg5,-,s1,x0,f0,c-,0]
LdrW vg7:d [vg5,-,s1,x0,f0,c-,8]
LdrX vg8:d [vg5,-,s1,x0,f0,c-,16]
UbfmX vg9:d vg1:u #32 #63
SubW vg10:d vg9:u vg7:u
AddImmediateX vg11:d vg10:u #16 #0
SubsX pg32:d vg11:u vg8:u
TrapIf #8 #28
AddExtendedX vg12:d vg6:u vg9:u #2
LdrW vg13:d [vg12,-,s1,x0,f0,c-,8]
AddShiftedX vg14:d vg10:u vg13:u #0 #2
AddImmediateX vg15:d vg14:u #16 #0
SubsX pg32:d vg15:u vg8:u
TrapIf #8 #28
AddShiftedX vg16:d vg10:u vg13:u #0 #2
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg8:u
TrapIf #8 #28
OrrW vg18:d pg32:u vg2:u
OrrW vg19:d pg32:u vg3:u
OrrW vg20:d pg32:u vg4:u
AddX vg21:d vg18:u vg20:u
SubsX pg32:d vg21:u vg13:u
CsincW vg22:d pg32:u pg32:u #8
AddX vg23:d vg19:u vg20:u
SubsX pg32:d vg23:u vg13:u
CsincW vg24:d pg32:u pg32:u #8
SubImmediateX vg25:d vg20:u #1 #0
MoveConstant vg26:d #16383 #1
SubsX pg32:d vg25:u vg26:u
CsincW vg27:d pg32:u pg32:u #8
LdrX vg28:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg28:u #0 #0
CsincW vg29:d pg32:u pg32:u #0
LdrX vg30:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg31:d [vg30,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg31:u #0 #0
CsincW vg32:d pg32:u pg32:u #1
AndW vg33:d vg22:u vg24:u
AndW vg34:d vg33:u vg27:u
AndW vg35:d vg34:u vg29:u
AndW vg36:d vg35:u vg32:u
SubX vg37:d vg28:u vg36:u
StrX vg37:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg38:d vg20:u #62 #61
SubsImmediateW pg32:d vg36:u #0 #0
CselX vg39:d vg38:u pg32:u #1
AddShiftedX vg40:d vg9:u vg18:u #0 #2
AddImmediateX vg41:d vg40:u #16 #0
AddShiftedX vg42:d vg9:u vg19:u #0 #2
AddImmediateX vg43:d vg42:u #16 #0
OrrX vg44:d pg32:u pg28:u
OrrX vg45:d pg32:u pg27:u
CallStub #29 vg44:u vg45:u vg41:u vg43:u vg39:u #0 #0 #0 ?6 vg46:d vg47:d
TrapIfPending vg46:u
CbnzW vg36:u L3
B L4
LdrX vg60:d [pg28,-,s1,x0,f0,c-,8]
LdrX vg61:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg62:d [vg61,-,s1,x0,f0,c-,0]
LdrW vg63:d [vg61,-,s1,x0,f0,c-,8]
LdrX vg64:d [vg61,-,s1,x0,f0,c-,16]
UbfmX vg65:d vg1:u #32 #63
SubW vg66:d vg65:u vg63:u
AddImmediateX vg67:d vg66:u #16 #0
SubsX pg32:d vg67:u vg64:u
TrapIf #8 #28
AddExtendedX vg68:d vg62:u vg65:u #2
LdrW vg69:d [vg68,-,s1,x0,f0,c-,8]
AddShiftedX vg70:d vg66:u vg69:u #0 #2
AddImmediateX vg71:d vg70:u #16 #0
SubsX pg32:d vg71:u vg64:u
TrapIf #8 #28
AddShiftedX vg72:d vg66:u vg69:u #0 #2
AddImmediateX vg73:d vg72:u #16 #0
SubsX pg32:d vg73:u vg64:u
TrapIf #8 #28
OrrW vg74:d pg32:u vg3:u
OrrW vg75:d pg32:u vg2:u
OrrW vg76:d pg32:u vg4:u
AddX vg77:d vg74:u vg76:u
SubsX pg32:d vg77:u vg69:u
CsincW vg78:d pg32:u pg32:u #8
AddX vg79:d vg75:u vg76:u
SubsX pg32:d vg79:u vg69:u
CsincW vg80:d pg32:u pg32:u #8
SubImmediateX vg81:d vg76:u #1 #0
MoveConstant vg82:d #16383 #1
SubsX pg32:d vg81:u vg82:u
CsincW vg83:d pg32:u pg32:u #8
LdrX vg84:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg84:u #0 #0
CsincW vg85:d pg32:u pg32:u #0
LdrX vg86:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg87:d [vg86,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg87:u #0 #0
CsincW vg88:d pg32:u pg32:u #1
AndW vg89:d vg78:u vg80:u
AndW vg90:d vg89:u vg83:u
AndW vg91:d vg90:u vg85:u
AndW vg92:d vg91:u vg88:u
SubX vg93:d vg84:u vg92:u
StrX vg93:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg94:d vg76:u #62 #61
SubsImmediateW pg32:d vg92:u #0 #0
CselX vg95:d vg94:u pg32:u #1
AddShiftedX vg96:d vg65:u vg74:u #0 #2
AddImmediateX vg97:d vg96:u #16 #0
AddShiftedX vg98:d vg65:u vg75:u #0 #2
AddImmediateX vg99:d vg98:u #16 #0
OrrX vg100:d pg32:u pg28:u
OrrX vg101:d pg32:u pg27:u
CallStub #29 vg100:u vg101:u vg97:u vg99:u vg95:u #0 #0 #0 ?6 vg102:d vg103:d
TrapIfPending vg102:u
CbnzW vg92:u L6
B L7
B L2
LdrX vg48:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg49:d vg1:u #0 #15
StrX vg49:u [vg48,-,s1,x0,f0,c-,0]
UbfmX vg50:d vg1:u #32 #63
StrX vg50:u [vg48,-,s1,x0,f0,c-,8]
StrX pg32:u [vg48,-,s1,x0,f0,c-,16]
StrX pg32:u [vg48,-,s1,x0,f0,c-,24]
StrW vg2:u [vg48,-,s1,x0,f0,c-,16]
UbfmX vg51:d vg1:u #0 #15
StrX vg51:u [vg48,-,s1,x0,f0,c-,32]
UbfmX vg52:d vg1:u #32 #63
StrX vg52:u [vg48,-,s1,x0,f0,c-,40]
StrX pg32:u [vg48,-,s1,x0,f0,c-,48]
StrX pg32:u [vg48,-,s1,x0,f0,c-,56]
StrW vg3:u [vg48,-,s1,x0,f0,c-,48]
StrX pg32:u [vg48,-,s1,x0,f0,c-,64]
StrX pg32:u [vg48,-,s1,x0,f0,c-,72]
StrW vg4:u [vg48,-,s1,x0,f0,c-,64]
MoveConstant vg53:d #556 #1
MoveConstant vg54:d #0 #1
MoveConstant vg55:d #0 #1
OrrX vg56:d pg32:u pg28:u
OrrX vg57:d pg32:u pg27:u
CallStub #27 vg56:u vg57:u vg53:u vg54:u vg55:u #0 #0 #0 ?6 vg58:d vg59:d
TrapIfPending vg58:u
B L2
LdrX vg116:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg117:d vg118:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg119:d vg118:u #1 #0
AddImmediateX vg120:d vg117:u #10 #0
StpX vg120:u vg119:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L5
LdrX vg104:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg105:d vg1:u #0 #15
StrX vg105:u [vg104,-,s1,x0,f0,c-,0]
UbfmX vg106:d vg1:u #32 #63
StrX vg106:u [vg104,-,s1,x0,f0,c-,8]
StrX pg32:u [vg104,-,s1,x0,f0,c-,16]
StrX pg32:u [vg104,-,s1,x0,f0,c-,24]
StrW vg3:u [vg104,-,s1,x0,f0,c-,16]
UbfmX vg107:d vg1:u #0 #15
StrX vg107:u [vg104,-,s1,x0,f0,c-,32]
UbfmX vg108:d vg1:u #32 #63
StrX vg108:u [vg104,-,s1,x0,f0,c-,40]
StrX pg32:u [vg104,-,s1,x0,f0,c-,48]
StrX pg32:u [vg104,-,s1,x0,f0,c-,56]
StrW vg2:u [vg104,-,s1,x0,f0,c-,48]
StrX pg32:u [vg104,-,s1,x0,f0,c-,64]
StrX pg32:u [vg104,-,s1,x0,f0,c-,72]
StrW vg4:u [vg104,-,s1,x0,f0,c-,64]
MoveConstant vg109:d #556 #1
MoveConstant vg110:d #0 #1
MoveConstant vg111:d #0 #1
OrrX vg112:d pg32:u pg28:u
OrrX vg113:d pg32:u pg27:u
CallStub #27 vg112:u vg113:u vg109:u vg110:u vg111:u #0 #0 #0 ?6 vg114:d vg115:d
TrapIfPending vg114:u
B L5
)text" },
    { "copy of constants",
      R"text(Entry #1 #1 #9
OrrX vg0:d pg32:u pg15:u
OrrX vg1:d pg32:u pg0:u
OrrX vg2:d pg32:u pg1:u
OrrX vg3:d pg32:u pg2:u
B L1
MoveConstant vg4:d #0 #0
MoveConstant vg5:d #4 #0
AndsImmediateX pg32:d vg1:u #255
TrapIf #0 #25
AndsImmediateX pg32:d vg2:u #255
TrapIf #0 #25
LdrX vg6:d [pg28,-,s1,x0,f0,c-,304]
LdrX vg7:d [vg6,-,s1,x0,f0,c-,0]
LdrW vg8:d [vg6,-,s1,x0,f0,c-,8]
LdrX vg9:d [vg6,-,s1,x0,f0,c-,16]
UbfmX vg10:d vg1:u #32 #63
SubW vg11:d vg10:u vg8:u
AddImmediateX vg12:d vg11:u #16 #0
SubsX pg32:d vg12:u vg9:u
TrapIf #8 #28
AddExtendedX vg13:d vg7:u vg10:u #2
LdrW vg14:d [vg13,-,s1,x0,f0,c-,8]
UbfmX vg15:d vg2:u #32 #63
SubW vg16:d vg15:u vg8:u
AddImmediateX vg17:d vg16:u #16 #0
SubsX pg32:d vg17:u vg9:u
TrapIf #8 #28
AddExtendedX vg18:d vg7:u vg15:u #2
LdrW vg19:d [vg18,-,s1,x0,f0,c-,8]
AddShiftedX vg20:d vg11:u vg14:u #0 #0
AddImmediateX vg21:d vg20:u #16 #0
SubsX pg32:d vg21:u vg9:u
TrapIf #8 #28
AddShiftedX vg22:d vg16:u vg19:u #0 #0
AddImmediateX vg23:d vg22:u #16 #0
SubsX pg32:d vg23:u vg9:u
TrapIf #8 #28
OrrW vg24:d pg32:u vg4:u
OrrW vg25:d pg32:u vg5:u
OrrW vg26:d pg32:u vg3:u
AddX vg27:d vg24:u vg26:u
SubsX pg32:d vg27:u vg14:u
CsincW vg28:d pg32:u pg32:u #8
AddX vg29:d vg25:u vg26:u
SubsX pg32:d vg29:u vg19:u
CsincW vg30:d pg32:u pg32:u #8
SubImmediateX vg31:d vg26:u #1 #0
MoveConstant vg32:d #65535 #1
SubsX pg32:d vg31:u vg32:u
CsincW vg33:d pg32:u pg32:u #8
LdrX vg34:d [pg28,-,s1,x0,f0,c-,8]
SubsImmediateX pg32:d vg34:u #0 #0
CsincW vg35:d pg32:u pg32:u #0
LdrX vg36:d [pg28,-,s1,x0,f0,c-,0]
LdrB vg37:d [vg36,-,s1,x0,f0,c-,7]
SubsImmediateW pg32:d vg37:u #0 #0
CsincW vg38:d pg32:u pg32:u #1
AndW vg39:d vg28:u vg30:u
AndW vg40:d vg39:u vg33:u
AndW vg41:d vg40:u vg35:u
AndW vg42:d vg41:u vg38:u
SubX vg43:d vg34:u vg42:u
StrX vg43:u [pg28,-,s1,x0,f0,c-,8]
UbfmX vg44:d vg26:u #0 #63
SubsImmediateW pg32:d vg42:u #0 #0
CselX vg45:d vg44:u pg32:u #1
AddShiftedX vg46:d vg10:u vg24:u #0 #0
AddImmediateX vg47:d vg46:u #16 #0
AddShiftedX vg48:d vg15:u vg25:u #0 #0
AddImmediateX vg49:d vg48:u #16 #0
OrrX vg50:d pg32:u pg28:u
OrrX vg51:d pg32:u pg27:u
CallStub #29 vg50:u vg51:u vg47:u vg49:u vg45:u #0 #0 #0 ?6 vg52:d vg53:d
TrapIfPending vg52:u
CbnzW vg42:u L3
B L4
LdrX vg66:d [pg28,-,s1,x0,f0,c-,8]
LdpX vg67:d vg68:d [pg28,-,s1,x0,f0,c-,16]
AddImmediateW vg69:d vg68:u #1 #0
AddImmediateX vg70:d vg67:u #9 #0
StpX vg70:u vg69:u [pg28,-,s1,x0,f0,c-,16]
Return #0 #0 #0 #0
B L2
LdrX vg54:d [pg28,-,s1,x0,f0,c-,80]
UbfmX vg55:d vg1:u #0 #15
StrX vg55:u [vg54,-,s1,x0,f0,c-,0]
UbfmX vg56:d vg1:u #32 #63
StrX vg56:u [vg54,-,s1,x0,f0,c-,8]
StrX pg32:u [vg54,-,s1,x0,f0,c-,16]
StrX pg32:u [vg54,-,s1,x0,f0,c-,24]
StrW vg4:u [vg54,-,s1,x0,f0,c-,16]
UbfmX vg57:d vg2:u #0 #15
StrX vg57:u [vg54,-,s1,x0,f0,c-,32]
UbfmX vg58:d vg2:u #32 #63
StrX vg58:u [vg54,-,s1,x0,f0,c-,40]
StrX pg32:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,56]
StrW vg5:u [vg54,-,s1,x0,f0,c-,48]
StrX pg32:u [vg54,-,s1,x0,f0,c-,64]
StrX pg32:u [vg54,-,s1,x0,f0,c-,72]
StrW vg3:u [vg54,-,s1,x0,f0,c-,64]
MoveConstant vg59:d #556 #1
MoveConstant vg60:d #0 #1
MoveConstant vg61:d #0 #1
OrrX vg62:d pg32:u pg28:u
OrrX vg63:d pg32:u pg27:u
CallStub #27 vg62:u vg63:u vg59:u vg60:u vg61:u #0 #0 #0 ?6 vg64:d vg65:d
TrapIfPending vg64:u
B L2
)text" },
